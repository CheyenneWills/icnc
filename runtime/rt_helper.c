/*
 * rt_helper.c -- input from pipes, sockets and terminals, and the helper
 * threads that take blocking reads off Unicon's green threads
 * (doc/threads.md).
 *
 * Pipes and sockets (streams) are read through a buffer of icnc's own per
 * file, filled with read(2) on the descriptor, by every read of the file
 * (read, reads, ready, and select's test for buffered input), with or
 * without threads; the C library's FILE is used for them only to write.
 * Terminals and devices, and other files, are read through their FILE as
 * before.
 *
 * With threads (ICNC_THREADS), a green thread that would wait reading a
 * stream hands the read to the poll helper, which waits with poll(2) on
 * every stream being read and completes each read from its buffer when
 * data arrives; a read of a terminal or device goes to a small pool of
 * helpers, which read through the FILE.  Either way the green thread
 * parks (W_Io, rt_thread.ticn) and the others run; a finished read is
 * queued, and the main thread, at a safe point or in the scheduler
 * (rt_io_poll), turns it into an Icon value and wakes the thread
 * (rt_io_finish).
 *
 * Helpers never touch Icon memory: a job holds the FILE, the descriptor,
 * the file's buffer (a C allocation), sizes and its own result buffer,
 * and the waiting thread only as an opaque token the main thread hands
 * back.  While a job on a file is waiting or running, that file and its
 * buffer belong to the helpers: jobs on one file run in order, one at a
 * time, and the main thread waits (rt_io_quiesce) before reading the file
 * itself or closing it.  No FILE lock is held while waiting for data, so a
 * write to the same pipe or socket is never held up by a pending read.
 * Helpers block every signal, so signals still go to the main thread.
 *
 * Without ICNC_THREADS (THREADS=no) nothing is handed off: rt_io_submit
 * returns 0 and every read is made directly.
 */
#include "rt.h"
#include "threads.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

volatile int rt_io_ready; /* finished jobs are waiting (read at safe points) */

/* the waiting thread's read is finished (rt_thread.ticn) */
void rt_io_finish_open(void *thread, File *f, int ok, int st);
extern volatile int rt_gc_pending;
extern word k_errno;

/* ---------------------------------------------------------------------
 * Which files are streams, and which reads may block.
 */

/* decide, once per file: a pipe or socket (not UDP) is a stream, read
 * through a buffer of icnc's own; a stream, terminal or device may block
 * for long; ICNC_IO_HANDOFF=all makes every file count as one that may */
static void
classify(File *f)
{
    static int all = -1;
    struct stat st;
    int fd;
    if (f->status & Fs_IoChecked) {
        return;
    }
    f->status |= Fs_IoChecked;
    if (all < 0) {
        const char *e = getenv("ICNC_IO_HANDOFF");
        all = e && strcmp(e, "all") == 0;
    }
    fd = (f->status & Fs_Socket) ? f->fd : (f->fp ? fileno(f->fp) : -1);
    if (fd < 0 || fstat(fd, &st) != 0) {
        return;
    }
    if ((S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode)) && !(f->status & Fs_Udp)) {
        f->status |= Fs_IoStream | Fs_IoBlocks;
    } else if (S_ISCHR(st.st_mode) || S_ISSOCK(st.st_mode) || all) {
        f->status |= Fs_IoBlocks;
    }
}

int
rt_io_mayblock(File *f)
{
    classify(f);
    return (f->status & Fs_IoBlocks) != 0;
}

int
rt_io_stream(File *f)
{
    classify(f);
    return (f->status & Fs_IoStream) != 0;
}

static int
stream_fd(File *f)
{
    return (f->status & Fs_Socket) ? f->fd : fileno(f->fp);
}

/* ---------------------------------------------------------------------
 * A stream's buffer.  Only one thread uses a file's buffer at a time: the
 * main thread, or the helper performing a job on the file.
 */

typedef struct IoBuf {
    File *owner;            /* the file it holds input for (descriptors are reused) */
    char *b;
    size_t start, end, cap; /* the unread bytes are b[start .. end-1] */
    int eof, err;           /* end of file seen; the read error */
} IoBuf;

static IoBuf **bufs;        /* by descriptor */
static int nbufs;

static IoBuf *
iobuf(File *f, int fd)
{
    if (fd >= nbufs) {
        int n = fd + 16;
        IoBuf **nb = realloc(bufs, (size_t)n * sizeof(IoBuf *));
        if (!nb) {
            rt_fatal("out of memory (input buffers)");
        }
        memset(nb + nbufs, 0, (size_t)(n - nbufs) * sizeof(IoBuf *));
        bufs = nb;
        nbufs = n;
    }
    if (!bufs[fd]) {
        IoBuf *q = calloc(1, sizeof(IoBuf));
        if (!q || !(q->b = malloc(4096))) {
            rt_fatal("out of memory (input buffers)");
        }
        q->cap = 4096;
        bufs[fd] = q;
    }
    if (bufs[fd]->owner != f) { /* another file had this descriptor */
        IoBuf *q = bufs[fd];
        q->owner = f;
        q->start = q->end = 0;
        q->eof = q->err = 0;
    }
    return bufs[fd];
}

/* one read(2) into q: the bytes read, 0 at end of file, < 0 on an error */
static ssize_t
fill(IoBuf *q, int fd)
{
    ssize_t r;
    if (q->start > 0 && (q->end == q->start || q->start > q->cap / 2)) {
        memmove(q->b, q->b + q->start, q->end - q->start);
        q->end -= q->start;
        q->start = 0;
    }
    if (q->cap - q->end < 1024) {
        char *nb = realloc(q->b, q->cap * 2);
        if (!nb) {
            rt_fatal("out of memory (input buffers)");
        }
        q->b = nb;
        q->cap *= 2;
    }
    do {
        r = read(fd, q->b + q->end, q->cap - q->end);
    } while (r < 0 && errno == EINTR);
    if (r > 0) {
        q->end += (size_t)r;
    } else if (r == 0) {
        q->eof = 1;
    } else {
        q->err = errno;
        q->eof = 1;
    }
    return r;
}

/* a line from q, without its end: 1 (the line is p[0 .. n-1], consumed),
 * 0 (more data is needed), -1 (end of file, nothing left).  In translated
 * mode \r\n and a lone \r also end a line, as rt_read_line's do */
static int
take_line(IoBuf *q, int untrans, char **p, size_t *n)
{
    char *s = q->b + q->start, *e = q->b + q->end, *c;
    for (c = s; c < e; c++) {
        if (*c == '\n') {
            *p = s;
            *n = (size_t)(c - s);
            q->start += *n + 1;
            return 1;
        }
        if (*c == '\r' && !untrans) {
            if (c + 1 == e && !q->eof) {
                return 0; /* is \n next? */
            }
            *p = s;
            *n = (size_t)(c - s);
            q->start += *n + 1 + (c + 1 < e && c[1] == '\n');
            return 1;
        }
    }
    if (!q->eof) {
        return 0;
    }
    if (e == s) {
        return -1;
    }
    *p = s; /* the last line, without an end */
    *n = (size_t)(e - s);
    q->start = q->end;
    return 1;
}

/* reads(f, want) from q, likewise: a pipe gives want bytes (fewer only at
 * end of file), a socket what has arrived, up to want */
static int
take_bytes(IoBuf *q, int sock, size_t want, char **p, size_t *n)
{
    size_t avail = q->end - q->start;
    if (avail == 0) {
        return q->eof ? -1 : 0;
    }
    if (avail < want && !sock && !q->eof) {
        return 0;
    }
    *p = q->b + q->start;
    *n = avail < want ? avail : want;
    q->start += *n;
    return 1;
}

static void io_wait_file(FILE *fp);

/* read(f) of a stream, by the main thread: 1 with the line in *out, 0 at
 * end of file */
int
rt_stream_readline(File *f, Desc *out)
{
    int fd = stream_fd(f), r;
    IoBuf *q = iobuf(f, fd);
    char *p;
    size_t n;
    io_wait_file(f->fp);
    while ((r = take_line(q, (f->status & Fs_Untrans) != 0, &p, &n)) == 0) {
        fill(q, fd);
    }
    if (r < 0) {
        if (q->err) {
            rt_set_syserr(q->err);
        }
        return 0;
    }
    *out = rt_strdup(p, (word)n);
    return 1;
}

/* reads(f, n) of a stream, by the main thread */
int
rt_stream_reads(File *f, word want, Desc *out)
{
    int fd = stream_fd(f), r;
    IoBuf *q = iobuf(f, fd);
    char *p;
    size_t n;
    io_wait_file(f->fp);
    while ((r = take_bytes(q, (f->status & Fs_Socket) != 0, (size_t)want, &p, &n)) == 0) {
        fill(q, fd);
    }
    if (r < 0) {
        if (q->err) {
            rt_set_syserr(q->err);
        }
        return 0;
    }
    *out = rt_strdup(p, (word)n);
    return 1;
}

/* ready(f, n) of a stream: the bytes it has without waiting, up to n (all
 * of them for n = 0); 0 if none */
int
rt_stream_ready(File *f, word want, Desc *out)
{
    int fd = stream_fd(f);
    IoBuf *q = iobuf(f, fd);
    size_t avail;
    io_wait_file(f->fp);
    if (q->end == q->start && !q->eof) {
        struct timeval tv = {0, 0};
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(fd, &rs);
        if (select(fd + 1, &rs, NULL, NULL, &tv) == 1) {
            fill(q, fd);
        }
    }
    avail = q->end - q->start;
    if (avail == 0) {
        return 0;
    }
    if (want > 0 && (size_t)want < avail) {
        avail = (size_t)want;
    }
    *out = rt_strdup(q->b + q->start, (word)avail);
    q->start += avail;
    return 1;
}

/* open() of a pipe, Unicon semantics (rt_io.ticn): wait for the command's
 * first byte, keeping it in the stream's buffer; 0 if there is none */
int
rt_stream_peek(File *f)
{
    int fd;
    IoBuf *q;
    classify(f);
    fd = stream_fd(f);
    if (fd < 0 || !(f->status & Fs_IoStream)) {
        return 1;
    }
    q = iobuf(f, fd);
    while (q->end == q->start && !q->eof) {
        fill(q, fd);
    }
    return q->end > q->start;
}

/* does a read of stream f have data (or end of file) waiting in its
 * buffer? (select) */
int
rt_stream_buffered(File *f)
{
    int fd = stream_fd(f);
    IoBuf *q;
    if (fd < 0 || fd >= nbufs || !(q = bufs[fd]) || q->owner != f) {
        return 0;
    }
    return q->end > q->start || q->eof;
}

/* close(f): its buffer goes (after any helper is done with the file) */
void
rt_stream_close(File *f)
{
    int fd;
    if (!(f->status & Fs_IoStream) || !f->fp) {
        return;
    }
    io_wait_file(f->fp);
    fd = stream_fd(f);
    if (fd >= 0 && fd < nbufs && bufs[fd]) {
        free(bufs[fd]->b);
        free(bufs[fd]);
        bufs[fd] = NULL;
    }
}

#ifdef ICNC_THREADS
# include <poll.h>
# include <pthread.h>
# include <signal.h>
# include <time.h>

# define NHELPERS 4

typedef struct Job {
    struct Job *next;
    int op;                            /* IO_LINE, IO_READS */
    FILE *fp;                          /* the file */
    int fd;                            /* its descriptor (a stream's, or a socket's) */
    int stream;                        /* read through q by the poll helper */
    IoBuf *q;                          /* the stream's buffer */
    int sock, untrans;
    size_t want;                       /* reads(): at most this many bytes */
    void *thread;
    File *file;                        /* IO_PEEK: the file being opened */
    word pid;                          /* IO_WAITPID: the process, the options */
    int opts;
    char *cmd;                         /* IO_SYSTEM: the command (a copy) */
    char *buf;                         /* the result: bytes, count, whether there was one */
    size_t len;
    int ok, err;
    int isint;                         /* ... or an integer (IO_SYSTEM, IO_PCLOSE) */
    word ival;
    int udp, fam;                      /* IO_CONNECT (cmd: the address), IO_GETHOST (cmd: the name) */
    word timeout;
    char *canon;                       /* IO_GETHOST: the canonical name (buf: the addresses) */
    int (*fn)(void *);                 /* IO_CALL: fn(arg) on a helper, */
    void (*done)(void *, void *, int); /* then done(thread, arg, its result) */
    void *arg;
} Job;

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t work = PTHREAD_COND_INITIALIZER; /* a job for the pool */
static pthread_cond_t done = PTHREAD_COND_INITIALIZER; /* a job finished */
static Job *todo, *todo_tail;                          /* the pool's, in order */
static Job *active[NHELPERS];                          /* being performed */
static Job *streams, *streams_tail;                    /* the poll helper's, in order */
static Job *finished, *finished_tail;
static int nhelpers, npending, poller;                 /* npending: submitted, not yet drained */
static int wake[2] = {-1, -1};                         /* a new job for the poll helper */

static char *
heap_grow(char *old, size_t used, size_t cap)
{
    char *nb = realloc(old, cap);
    (void)used;
    if (!nb) {
        rt_fatal("out of memory (helper thread)");
    }
    return nb;
}

static char *
copy_out(const char *p, size_t n)
{
    char *b = heap_grow(NULL, 0, n ? n : 1);
    memcpy(b, p, n);
    return b;
}

/* a finished job, for the main thread (under mu) */
static void
finish(Job *j)
{
    j->next = NULL;
    if (finished_tail) {
        finished_tail->next = j;
    } else {
        finished = j;
    }
    finished_tail = j;
    /* the main thread looks at the next safe point (as for the time-slice
     * timer), or wakes up in the scheduler */
    __atomic_store_n(&rt_io_ready, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&rt_gc_pending, 1, __ATOMIC_SEQ_CST);
    pthread_cond_broadcast(&done);
}

/* is a pool job on fp being performed? (under mu) */
static int
busy(FILE *fp)
{
    for (int i = 0; i < NHELPERS; i++) {
        if (active[i] && active[i]->fp == fp) {
            return 1;
        }
    }
    return 0;
}

/* the pool: the first submitted job whose file is not busy, taken off the
 * queue (under mu) */
static Job *
take(void)
{
    Job *prev = NULL;
    for (Job *j = todo; j; prev = j, j = j->next) {
        if (!busy(j->fp)) {
            if (prev) {
                prev->next = j->next;
            } else {
                todo = j->next;
            }
            if (todo_tail == j) {
                todo_tail = prev;
            }
            j->next = NULL;
            return j;
        }
    }
    return NULL;
}

static void
perform(Job *j)
{
    errno = 0;
    if (j->op == IO_CALL) {
        j->ival = j->fn(j->arg);
        return;
    }
    if (j->op == IO_CONNECT) {
        int fd = rt_sock_connect(j->cmd, j->udp, j->fam, j->timeout);
        j->err = errno;
        j->ok = fd >= 0;
        j->ival = fd;
        return;
    }
    if (j->op == IO_GETHOST) {
        j->ok = rt_host_lookup(j->cmd, j->fam, &j->canon, &j->buf, &j->len);
        return;
    }
    if (j->op == IO_PEEK) { /* the command wrote nothing: its status */
        j->ival = pclose(j->fp);
        j->ok = 0;
        return;
    }
    if (j->op == IO_WAITPID) {
        int status = 0;
        pid_t w;
        char b[96];
        do {
            w = waitpid((pid_t)j->pid, &status, j->opts);
        } while (w < 0 && errno == EINTR);
        j->err = errno;
        j->ok = w > 0;
        if (w > 0) {
            rt_wait_status(b, sizeof b, (int)w, status);
            j->len = strlen(b);
            j->buf = copy_out(b, j->len);
        }
        return;
    }
    if (j->op == IO_SYSTEM || j->op == IO_PCLOSE) {
        int st = j->op == IO_SYSTEM ? system(j->cmd) : pclose(j->fp);
        j->err = errno;
        j->ok = 1;
        j->isint = 1;
        j->ival = st; /* the wait status: rt_proc_status on the main thread */
        return;
    }
    if (j->op == IO_LINE) {
        j->ok = rt_read_line(j->fp, j->untrans, heap_grow, &j->buf, &j->len);
    } else if (j->sock) {
        ssize_t r;
        j->buf = heap_grow(NULL, 0, j->want ? j->want : 1);
        do {
            r = read(j->fd, j->buf, j->want);
        } while (r < 0 && errno == EINTR);
        j->ok = r > 0;
        j->len = r > 0 ? (size_t)r : 0;
    } else {
        j->buf = heap_grow(NULL, 0, j->want ? j->want : 1);
        j->len = fread(j->buf, 1, j->want, j->fp);
        j->ok = j->len > 0;
    }
    j->err = errno;
}

static void *
helper(void *arg)
{
    int me = (int)(intptr_t)arg;
    pthread_mutex_lock(&mu);
    for (;;) {
        Job *j;
        while (!(j = take())) {
            pthread_cond_wait(&work, &mu);
        }
        active[me] = j;
        pthread_mutex_unlock(&mu);
        perform(j);
        pthread_mutex_lock(&mu);
        active[me] = NULL;
        finish(j);
        pthread_cond_broadcast(&work); /* a job on the same file may go now */
    }
    return NULL;
}

/* a stream job's result from its buffer, if the buffer has it: 1 done, 0
 * more data needed (the buffer belongs to the poll helper meanwhile) */
static int
try_stream(Job *j)
{
    char *p;
    size_t n;
    int r;
    if (j->op == IO_ACCEPT) { /* the listener does not block (rt_posix.c) */
        int fd = accept(j->fd, NULL, NULL);
        if (fd < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            return 0;
        }
        j->ok = fd >= 0;
        j->err = errno;
        if (fd >= 0) {
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK); /* (BSD: inherited) */
        }
        j->ival = fd;
        return 1;
    }
    if (j->op == IO_PEEK) { /* the first byte stays in the buffer */
        if (j->q->end > j->q->start) {
            j->ok = 1;
            return 1;
        }
        return j->q->eof ? 2 : 0; /* none: a pool thread closes the pipe */
    }
    r = j->op == IO_LINE ? take_line(j->q, j->untrans, &p, &n) : take_bytes(j->q, j->sock, j->want, &p, &n);
    if (r == 0) {
        return 0;
    }
    j->ok = r > 0;
    if (r > 0) {
        j->buf = copy_out(p, n);
        j->len = n;
    } else {
        j->err = j->q->err;
    }
    return 1;
}

/* the poll helper: the first job on each stream is its file's current
 * one; complete those the buffers can, wait with poll for the others'
 * descriptors (and the wake pipe), read whichever are ready, repeat */
static void *
poll_helper(void *arg)
{
    struct pollfd *pf = NULL;
    Job **pj = NULL;
    int cap = 0;
    (void)arg;
    pthread_mutex_lock(&mu);
    for (;;) {
        int n = 0;
        Job *prev = NULL, *j, *next;
        /* complete what the buffers can; the rest wait for data */
        for (j = streams; j; j = next) {
            Job *k;
            next = j->next;
            for (k = streams; k != j && k->fp != j->fp; k = k->next) {
            }
            if (k != j) { /* not its file's first job */
                prev = j;
                continue;
            }
            int r;
            if ((r = try_stream(j))) {
                if (prev) {
                    prev->next = next;
                } else {
                    streams = next;
                }
                if (streams_tail == j) {
                    streams_tail = prev;
                }
                if (r == 2) { /* pclose waits for the command: the pool's */
                    j->next = NULL;
                    if (todo_tail) {
                        todo_tail->next = j;
                    } else {
                        todo = j;
                    }
                    todo_tail = j;
                    pthread_cond_signal(&work);
                } else {
                    finish(j);
                }
                next = streams; /* a later job on the file is now first */
                prev = NULL;
                n = 0;
                continue;
            }
            prev = j;
        }
        for (j = streams; j; j = j->next) {
            Job *k;
            for (k = streams; k != j && k->fp != j->fp; k = k->next) {
            }
            if (k != j) {
                continue;
            }
            if (n + 2 > cap) {
                cap = cap * 2 + 16;
                pf = realloc(pf, (size_t)cap * sizeof *pf);
                pj = realloc(pj, (size_t)cap * sizeof *pj);
                if (!pf || !pj) {
                    rt_fatal("out of memory (poll helper)");
                }
            }
            pf[n].fd = j->fd;
            pf[n].events = POLLIN;
            pf[n].revents = 0;
            pj[n] = j;
            n++;
        }
        if (n + 1 > cap) { /* (room for the wake pipe, with no streams yet) */
            cap = cap * 2 + 16;
            pf = realloc(pf, (size_t)cap * sizeof *pf);
            pj = realloc(pj, (size_t)cap * sizeof *pj);
            if (!pf || !pj) {
                rt_fatal("out of memory (poll helper)");
            }
        }
        pf[n].fd = wake[0];
        pf[n].events = POLLIN;
        pf[n].revents = 0;
        pthread_mutex_unlock(&mu);
        while (poll(pf, (nfds_t)n + 1, -1) < 0 && errno == EINTR) {
        }
        if (pf[n].revents) {
            char c[64];
            while (read(wake[0], c, sizeof c) == (ssize_t)sizeof c) {
            }
        }
        /* the buffers of these jobs' files belong to this thread */
        for (int i = 0; i < n; i++) {
            if (pf[i].revents && pj[i]->q) { /* (an accept has no buffer) */
                fill(pj[i]->q, pj[i]->fd);
            }
        }
        pthread_mutex_lock(&mu);
    }
    return NULL;
}

/* ---------------------------------------------------------------------
 * The time slice of Unicon's threads (doc/threads.md stage 3): a thread
 * that, after each 10ms of the process's processor time, sets the flags
 * the time-slice signal set (rt_preempt, rt_gc_pending), so the next safe
 * point may switch threads.  No signal interrupts system calls.
 */
static pthread_mutex_t tmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t tcv = PTHREAD_COND_INITIALIZER;
static int timer_on, timer_started;

static long long
cpu_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void *
timer_main(void *arg)
{
    extern volatile int rt_preempt;
    long long last;
    struct timespec pause = {0, 2000000}; /* look every 2ms */
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&tmu);
        while (!timer_on) {
            pthread_cond_wait(&tcv, &tmu);
        }
        pthread_mutex_unlock(&tmu);
        last = cpu_ns();
        while (__atomic_load_n(&timer_on, __ATOMIC_SEQ_CST)) {
            long long now;
            nanosleep(&pause, NULL);
            now = cpu_ns();
            if (now - last >= 10000000LL) {
                __atomic_store_n(&rt_preempt, 1, __ATOMIC_SEQ_CST);
                __atomic_store_n(&rt_gc_pending, 1, __ATOMIC_SEQ_CST);
                last = now;
            }
        }
    }
    return NULL;
}

/* start (on) or stop the time slice; 0 if there is no timer thread (the
 * caller uses the signal) */
int
rt_timer_thread(int on)
{
    if (!timer_started) {
        sigset_t all, old;
        pthread_t t;
        if (!on) {
            return 1;
        }
        sigfillset(&all);
        pthread_sigmask(SIG_BLOCK, &all, &old);
        timer_started = pthread_create(&t, NULL, timer_main, NULL) == 0;
        pthread_sigmask(SIG_SETMASK, &old, NULL);
        if (!timer_started) {
            return 0;
        }
        pthread_detach(t);
    }
    pthread_mutex_lock(&tmu);
    __atomic_store_n(&timer_on, on, __ATOMIC_SEQ_CST);
    pthread_cond_signal(&tcv);
    pthread_mutex_unlock(&tmu);
    return 1;
}

/* start the helpers, the first time; 0 if none could be started */
static int
start(void)
{
    sigset_t all, old;
    pthread_t t;
    if (nhelpers > 0) {
        return 1;
    }
    if (pipe(wake) != 0) {
        return 0;
    }
    /* the wake pipe never blocks the main thread */
    fcntl(wake[0], F_SETFL, fcntl(wake[0], F_GETFL) | O_NONBLOCK);
    fcntl(wake[1], F_SETFL, fcntl(wake[1], F_GETFL) | O_NONBLOCK);
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &old); /* helpers inherit: no signals */
    for (int i = 0; i < NHELPERS; i++) {
        if (pthread_create(&t, NULL, helper, (void *)(intptr_t)i) == 0) {
            pthread_detach(t);
            nhelpers++;
        }
    }
    if (nhelpers > 0 && pthread_create(&t, NULL, poll_helper, NULL) == 0) {
        pthread_detach(t);
        poller = 1;
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    if (!poller) {
        nhelpers = 0; /* (both kinds or none) */
    }
    return nhelpers > 0;
}

/* hand a read of f to a helper for thread: op IO_LINE (read) or IO_READS
 * (reads(f, n)); 1 if it was handed off, 0 if the caller must read itself */
int
rt_io_submit(int op, File *f, word n, void *thread)
{
    Job *j;
    if (!start() || !(j = calloc(1, sizeof(Job)))) {
        return 0;
    }
    j->op = op;
    j->fp = f->fp;
    j->sock = (f->status & Fs_Socket) != 0;
    j->fd = f->fd;
    j->untrans = (f->status & Fs_Untrans) != 0;
    j->want = (size_t)n;
    j->thread = thread;
    j->file = f;
    if (rt_io_stream(f)) {
        j->stream = 1;
        j->fd = stream_fd(f);
        j->q = iobuf(f, j->fd); /* (made here: the table is the main thread's) */
    }
    pthread_mutex_lock(&mu);
    npending++;
    if (j->stream) {
        if (streams_tail) {
            streams_tail->next = j;
        } else {
            streams = j;
        }
        streams_tail = j;
        pthread_mutex_unlock(&mu);
        if (write(wake[1], "", 1) < 0) {
            /* full: the poll helper is about to look anyway */
        }
        return 1;
    }
    if (todo_tail) {
        todo_tail->next = j;
    } else {
        todo = j;
    }
    todo_tail = j;
    pthread_cond_signal(&work);
    pthread_mutex_unlock(&mu);
    return 1;
}

/* hand a process operation to the pool for thread: IO_WAITPID (pid,
 * opts), IO_SYSTEM (cmd, copied here) or IO_PCLOSE (fp, which the caller
 * no longer uses); 1 if handed off */
int
rt_io_submit_proc(int op, word pid, int opts, const char *cmd, FILE *fp, void *thread)
{
    Job *j;
    if (!start() || !(j = calloc(1, sizeof(Job)))) {
        return 0;
    }
    j->op = op;
    j->pid = pid;
    j->opts = opts;
    j->fp = fp;
    j->thread = thread;
    if (cmd && !(j->cmd = strdup(cmd))) {
        free(j);
        return 0;
    }
    pthread_mutex_lock(&mu);
    npending++;
    if (todo_tail) {
        todo_tail->next = j;
    } else {
        todo = j;
    }
    todo_tail = j;
    pthread_cond_signal(&work);
    pthread_mutex_unlock(&mu);
    return 1;
}

/* hand a network operation to the helpers for thread: IO_ACCEPT on
 * listener fd (key: the listener, so one accept waits at a time) to the
 * poll helper; IO_CONNECT to spec (udp, fam, timeout) and IO_GETHOST of
 * spec (fam) to the pool; 1 if handed off */
int
rt_io_submit_net(int op, int fd, void *key, const char *spec, int udp, int fam, word timeout, void *thread)
{
    Job *j;
    if (!start() || !(j = calloc(1, sizeof(Job)))) {
        return 0;
    }
    j->op = op;
    j->fd = fd;
    j->fp = key;
    j->udp = udp;
    j->fam = fam;
    j->timeout = timeout;
    j->thread = thread;
    if (spec && !(j->cmd = strdup(spec))) {
        free(j);
        return 0;
    }
    pthread_mutex_lock(&mu);
    npending++;
    if (op == IO_ACCEPT) {
        j->stream = 1;
        if (streams_tail) {
            streams_tail->next = j;
        } else {
            streams = j;
        }
        streams_tail = j;
        pthread_mutex_unlock(&mu);
        if (write(wake[1], "", 1) < 0) {
            /* full: the poll helper is about to look anyway */
        }
        return 1;
    }
    if (todo_tail) {
        todo_tail->next = j;
    } else {
        todo = j;
    }
    todo_tail = j;
    pthread_cond_signal(&work);
    pthread_mutex_unlock(&mu);
    return 1;
}

/* run fn(arg) on a helper for thread, then done(thread, arg, fn's result)
 * on the main thread; jobs with the same key run one at a time, and
 * rt_io_quiesce(key) waits for them.  fn must not touch the runtime's
 * values or globals; 1 if handed off */
int
rt_io_submit_call(int (*fn)(void *), void (*done)(void *, void *, int), void *arg, void *key, void *thread)
{
    Job *j;
    if (!start() || !(j = calloc(1, sizeof(Job)))) {
        return 0;
    }
    j->op = IO_CALL;
    j->fn = fn;
    j->done = done;
    j->arg = arg;
    j->fp = key;
    j->thread = thread;
    pthread_mutex_lock(&mu);
    npending++;
    if (todo_tail) {
        todo_tail->next = j;
    } else {
        todo = j;
    }
    todo_tail = j;
    pthread_cond_signal(&work);
    pthread_mutex_unlock(&mu);
    return 1;
}

/* ---------------------------------------------------------------------
 * Writing (doc/threads.md stage 7).  A write() or writes() to a pipe or a
 * socket that cannot take data now, or that has a write pending, goes to
 * a helper; the thread waits, the others run.  Every other write stays
 * on the main thread.  The arguments are converted here; the helper only
 * writes the bytes.
 */
static int pending_on(FILE *fp);

typedef struct {
    FILE *fp;
    int fd, sock, flush, err;
    char *buf;
    size_t len;
} WriteArg;

static int
write_call(void *arg)
{
    WriteArg *a = arg;
    int ok = 1;
    if (a->sock) {
        size_t off = 0;
        while (off < a->len) {
            ssize_t w = write(a->fd, a->buf + off, a->len - off);
            if (w < 0) {
                if (errno == EINTR) {
                    continue;
                }
                a->err = errno;
                ok = 0;
                break;
            }
            off += (size_t)w;
        }
        return ok;
    }
    if (a->len > 0 && fwrite(a->buf, 1, a->len, a->fp) != a->len) {
        a->err = errno;
        ok = 0;
    }
    if (a->flush && fflush(a->fp) != 0) {
        a->err = errno;
        ok = 0;
    }
    return ok;
}

static void
write_done(void *t, void *arg, int ok)
{
    WriteArg *a = arg;
    int err = a->err;
    free(a->buf);
    free(a);
    if (ok) {
        rt_io_finish_val(t, rt_io_dest(t)); /* the result, put there before */
    } else {
        rt_io_finish_int(t, 0, 0, err);
    }
}

/* is f a pipe or a (stream) socket that icnc writes itself? */
static int
out_stream(File *f)
{
    if (f->status & (Fs_Window | Fs_Messaging | Fs_Udp)) {
        return 0;
    }
    if (f->status & Fs_Socket) {
        return f->fd >= 0;
    }
    if (!f->fp) {
        return 0;
    }
    classify(f);
    return (f->status & Fs_IoStream) != 0;
}

/* can f take data now without waiting?  (A pipe that polls writable has
 * room for PIPE_BUF bytes, which a stdio buffer of a pipe does not
 * exceed on the systems icnc knows) */
static int
can_write_now(File *f)
{
    struct pollfd p;
    p.fd = (f->status & Fs_Socket) ? f->fd : fileno(f->fp);
    p.events = POLLOUT;
    p.revents = 0;
    return poll(&p, 1, 0) == 1 && (p.revents & POLLOUT);
}

static int
must_wait(File *f)
{
    int pend;
    pthread_mutex_lock(&mu);
    pend = pending_on(f->fp);
    pthread_mutex_unlock(&mu);
    return pend || !can_write_now(f);
}

static int
submit_write(File *f, char *buf, size_t len, int flush, void *t)
{
    WriteArg *a = calloc(1, sizeof *a);
    if (!a) {
        return 0;
    }
    a->fp = f->fp;
    a->fd = f->fd;
    a->sock = (f->status & Fs_Socket) != 0;
    a->flush = flush;
    a->buf = buf;
    a->len = len;
    if (!rt_io_submit_call(write_call, write_done, a, f->fp, t)) {
        free(a);
        return 0;
    }
    return 1;
}

/* write(), writes() (nl: write()'s newline) to f0 or to a file given as
 * the first argument; 1 if handed to a helper (the thread waits; the
 * result is in res) */
int
rt_write_handoff(Desc *res, int nargs, Desc *argv, File *f0, int nl)
{
    File *f = f0;
    Desc result = nulldesc;
    void *t;
    int i = 0;
    if (nargs > 0 && !Qual(argv[0]) && Type(argv[0]) == T_File) {
        f = argv[0].v.p;
        result = argv[0];
        i = 1;
    }
    for (int k = i; k < nargs; k++) { /* several files: written directly */
        if (!Qual(argv[k]) && Type(argv[k]) == T_File) {
            return 0;
        }
    }
    if (!f || !(f->status & Fs_Write) || !out_stream(f) || !(t = rt_io_waiter()) || !must_wait(f)) {
        return 0;
    }
    size_t len = 0, cap = 256;
    char *buf = malloc(cap);
    if (!buf) {
        return 0;
    }
    for (; i < nargs; i++) {
        Desc s;
        if (IsNull(argv[i])) {
            result = nulldesc;        /* as do_write (rt_io.ticn) */
            continue;
        }
        if (!cnv_str(&argv[i], &s)) { /* the direct write gives the error */
            free(buf);
            return 0;
        }
        while (len + (size_t)StrLen(s) + 1 > cap) {
            char *nb = realloc(buf, cap *= 2);
            if (!nb) {
                free(buf);
                return 0;
            }
            buf = nb;
        }
        memcpy(buf + len, StrLoc(s), (size_t)StrLen(s));
        len += (size_t)StrLen(s);
        result = argv[i];
    }
    if (nl) {
        buf[len++] = '\n';
    }
    if (!submit_write(f, buf, len, 0, t)) {
        free(buf);
        return 0;
    }
    *res = result;
    rt_io_park(res);
    return 1;
}

/* flush(f) of a pipe that cannot take the buffered data now */
int
rt_flush_handoff(File *f, Desc *res)
{
    void *t;
    if ((f->status & Fs_Socket) || !out_stream(f) || !(f->status & Fs_Write) || !(t = rt_io_waiter()) ||
        !must_wait(f)) {
        return 0;
    }
    if (!submit_write(f, NULL, 0, 1, t)) {
        return 0;
    }
    *res = mkptr(D_File, f);
    rt_io_park(res);
    return 1;
}

/* the main thread: give every finished job's result to its thread */
void
rt_io_poll(void)
{
    Job *j;
    __atomic_store_n(&rt_io_ready, 0, __ATOMIC_SEQ_CST);
    pthread_mutex_lock(&mu);
    j = finished;
    finished = finished_tail = NULL;
    pthread_mutex_unlock(&mu);
    while (j) {
        Job *next = j->next;
        pthread_mutex_lock(&mu);
        npending--;
        pthread_mutex_unlock(&mu);
        if (j->op == IO_CALL) {
            j->done(j->thread, j->arg, (int)j->ival);
        } else if (j->op == IO_ACCEPT || j->op == IO_CONNECT) {
            rt_sock_finish(j->thread, j->ok, (int)j->ival,
                           j->udp ? Fs_Write | Fs_Udp : Fs_Read | Fs_Write, j->err);
        } else if (j->op == IO_GETHOST) {
            rt_gethost_finish(j->thread, j->ok, j->canon, j->cmd, j->buf, j->len, j->err);
            free(j->canon);
        } else if (j->op == IO_PEEK) {
            if (!j->ok && j->fd < nbufs && bufs[j->fd] && bufs[j->fd]->owner == j->file) {
                free(bufs[j->fd]->b); /* (the pipe is closed: not by its FILE) */
                free(bufs[j->fd]);
                bufs[j->fd] = NULL;
            }
            rt_io_finish_open(j->thread, j->file, j->ok, (int)j->ival);
        } else if (j->isint) {
            rt_io_finish_int(j->thread, j->ok, rt_proc_status(j->op, (int)j->ival), j->err);
        } else {
            rt_io_finish(j->thread, j->ok, j->buf, (word)j->len, j->err);
        }
        free(j->buf);
        free(j->cmd);
        free(j);
        j = next;
    }
}

/* jobs handed off whose results have not been drained */
int
rt_io_pending(void)
{
    int n;
    pthread_mutex_lock(&mu);
    n = npending;
    pthread_mutex_unlock(&mu);
    return n;
}

/* the scheduler, with no thread to run: wait for a job to finish, at most
 * ms milliseconds (ms < 0: until one does) */
void
rt_io_wait(word ms)
{
    pthread_mutex_lock(&mu);
    if (!finished) {
        if (ms < 0) {
            pthread_cond_wait(&done, &mu);
        } else {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += ms / 1000;
            ts.tv_nsec += (ms % 1000) * 1000000;
            if (ts.tv_nsec >= 1000000000) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000;
            }
            pthread_cond_timedwait(&done, &mu, &ts);
        }
    }
    pthread_mutex_unlock(&mu);
}

/* is any job on fp waiting or running? (under mu) */
static int
pending_on(FILE *fp)
{
    if (busy(fp)) {
        return 1;
    }
    for (Job *j = todo; j; j = j->next) {
        if (j->fp == fp) {
            return 1;
        }
    }
    for (Job *j = streams; j; j = j->next) {
        if (j->fp == fp) {
            return 1;
        }
    }
    return 0;
}

/* wait until no job on fp is waiting or running (the main thread, before
 * reading or closing the file itself) */
static void
io_wait_file(FILE *fp)
{
    if (nhelpers == 0) {
        return;
    }
    pthread_mutex_lock(&mu);
    while (pending_on(fp)) {
        pthread_cond_wait(&done, &mu);
    }
    pthread_mutex_unlock(&mu);
}

void
rt_io_quiesce(FILE *fp)
{
    io_wait_file(fp);
}

#else /* no helper threads: every read is made directly */

int
rt_timer_thread(int on)
{
    (void)on;
    return 0; /* the time-slice signal */
}

static void
io_wait_file(FILE *fp)
{
    (void)fp;
}

int
rt_io_submit(int op, File *f, word n, void *thread)
{
    (void)op, (void)f, (void)n, (void)thread;
    return 0;
}

int
rt_io_submit_proc(int op, word pid, int opts, const char *cmd, FILE *fp, void *thread)
{
    (void)op, (void)pid, (void)opts, (void)cmd, (void)fp, (void)thread;
    return 0;
}

int
rt_io_submit_net(int op, int fd, void *key, const char *spec, int udp, int fam, word timeout, void *thread)
{
    (void)op, (void)fd, (void)key, (void)spec, (void)udp, (void)fam, (void)timeout, (void)thread;
    return 0;
}

int
rt_io_submit_call(int (*fn)(void *), void (*done)(void *, void *, int), void *arg, void *key, void *thread)
{
    (void)fn, (void)done, (void)arg, (void)key, (void)thread;
    return 0;
}

int
rt_write_handoff(Desc *res, int nargs, Desc *argv, File *f0, int nl)
{
    (void)res, (void)nargs, (void)argv, (void)f0, (void)nl;
    return 0;
}

int
rt_flush_handoff(File *f, Desc *res)
{
    (void)f, (void)res;
    return 0;
}

void
rt_io_poll(void)
{
}

int
rt_io_pending(void)
{
    return 0;
}

void
rt_io_wait(word ms)
{
    (void)ms;
}

void
rt_io_quiesce(FILE *fp)
{
    (void)fp;
}

#endif
