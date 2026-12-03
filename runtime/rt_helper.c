/*
 * rt_helper.c -- helper threads (doc/threads.md): blocking system calls
 * taken off Unicon's green threads.
 *
 * A green thread that would block reading a pipe, socket or terminal
 * hands the read to a helper (rt_io_submit) and parks (W_Io,
 * rt_thread.ticn); the other green threads run.  A helper performs the
 * read into a malloc'd buffer and queues the finished job; the main thread
 * drains the queue at a safe point or in the scheduler (rt_io_poll),
 * turns each result into an Icon value and wakes the thread that asked
 * (rt_io_finish).
 *
 * Helpers never touch Icon memory: a job holds a FILE *, a descriptor
 * number, sizes and its own buffer, and the waiting thread only as an
 * opaque token the main thread hands back.  So the collector and string
 * compaction need no coordination with them.  Jobs on the same FILE run
 * in order, one at a time.  Helpers block every signal, so signals still
 * go to the main thread.
 *
 * Without ICNC_THREADS (THREADS=no, runtime/Makefile) nothing is handed
 * off: rt_io_submit returns 0 and every read is made directly, as before.
 */
#include "rt.h"
#include "threads.h"
#include <errno.h>
#include <stdint.h>
#include <sys/stat.h>
#include <unistd.h>

volatile int rt_io_ready; /* finished jobs are waiting (read at safe points) */

/* the waiting thread's read is finished (rt_thread.ticn) */
void rt_io_finish(void *thread, int ok, const char *buf, word len, int err);
extern volatile int rt_gc_pending;

/* may a read of f block for long (a pipe, socket, terminal or device)?
 * Decided once per file */
int
rt_io_mayblock(File *f)
{
    if (!(f->status & Fs_IoChecked)) {
        struct stat st;
        int fd = (f->status & Fs_Socket) ? f->fd : (f->fp ? fileno(f->fp) : -1);
        f->status |= Fs_IoChecked;
        if (fd >= 0 && fstat(fd, &st) == 0 &&
            (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode) || S_ISCHR(st.st_mode))) {
            f->status |= Fs_IoBlocks;
        }
    }
    return (f->status & Fs_IoBlocks) != 0;
}

#ifdef ICNC_THREADS
# include <pthread.h>
# include <signal.h>
# include <stdlib.h>
# include <string.h>
# include <time.h>

# define NHELPERS 4

typedef struct Job {
    struct Job *next;
    int op;      /* IO_LINE, IO_READS */
    FILE *fp;    /* the file (with sock, fd, for a socket) */
    int fd, sock, untrans;
    size_t want; /* reads(): at most this many bytes */
    void *thread;
    char *buf; /* the result: bytes, count, whether there was one */
    size_t len;
    int ok, err;
} Job;

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t work = PTHREAD_COND_INITIALIZER; /* a job to do */
static pthread_cond_t done = PTHREAD_COND_INITIALIZER; /* a job finished */
static Job *todo, *todo_tail;                          /* submitted, in order */
static Job *active[NHELPERS];                          /* being performed */
static Job *finished, *finished_tail;
static int nhelpers, npending; /* submitted, not yet drained */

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

/* is a job on fp being performed? (under mu) */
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

/* the first submitted job whose file is not busy, taken off the queue
 * (under mu) */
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
        if (finished_tail) {
            finished_tail->next = j;
        } else {
            finished = j;
        }
        finished_tail = j;
        /* the main thread looks at the next safe point (as for the
         * time-slice timer), or wakes up in the scheduler */
        __atomic_store_n(&rt_io_ready, 1, __ATOMIC_SEQ_CST);
        __atomic_store_n(&rt_gc_pending, 1, __ATOMIC_SEQ_CST);
        pthread_cond_broadcast(&done);
        pthread_cond_broadcast(&work); /* a job on the same file may go now */
    }
    return NULL;
}

/* start the helpers, the first time; 0 if none could be started */
static int
start(void)
{
    sigset_t all, old;
    if (nhelpers > 0) {
        return 1;
    }
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &old); /* helpers inherit: no signals */
    for (int i = 0; i < NHELPERS; i++) {
        pthread_t t;
        if (pthread_create(&t, NULL, helper, (void *)(intptr_t)i) == 0) {
            pthread_detach(t);
            nhelpers++;
        }
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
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
    pthread_mutex_lock(&mu);
    if (todo_tail) {
        todo_tail->next = j;
    } else {
        todo = j;
    }
    todo_tail = j;
    npending++;
    pthread_cond_signal(&work);
    pthread_mutex_unlock(&mu);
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
        rt_io_finish(j->thread, j->ok, j->buf, (word)j->len, j->err);
        free(j->buf);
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

/* close(): wait until no job on fp is waiting or being performed */
void
rt_io_quiesce(FILE *fp)
{
    if (nhelpers == 0) {
        return;
    }
    pthread_mutex_lock(&mu);
    for (;;) {
        int waiting = busy(fp);
        for (Job *j = todo; j && !waiting; j = j->next) {
            waiting = j->fp == fp;
        }
        if (!waiting) {
            break;
        }
        pthread_cond_wait(&done, &mu);
    }
    pthread_mutex_unlock(&mu);
}

#else /* no helper threads: every read is made directly */

int
rt_io_submit(int op, File *f, word n, void *thread)
{
    (void)op, (void)f, (void)n, (void)thread;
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
