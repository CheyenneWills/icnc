/*
 * rt_posix.c -- Unicon's POSIX interface: processes, users and groups,
 * files and directories, time, signals, sockets, and &errno.
 *
 * Semantics follow Unicon's fxposix.ri: a failed system call sets &errno
 * and fails; misuse is a run-time error.
 */
#include "rt.h"
#include <errno.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <pwd.h>
#include <grp.h>
#include <netdb.h>
#include <crypt.h>
#include <utime.h>
#include <math.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/resource.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define ARG(i) ((i) < nargs ? &argv[i] : (Desc *)&nulldesc)
#define ISNULLARG(i) ((i) >= nargs || IsNull(argv[i]))
#define FUNC(name) \
   static int f_##name(Desc *res, int nargs, Desc *argv, Desc *site); \
   Proc bi_##name = { T_Proc, P_Builtin, -1, 0, 0, 0, 0, NULL, f_##name, NULL, \
                      { sizeof(#name) - 1, { .s = (char *)#name } }, NULL, NULL, 0, NULL }; \
   static int f_##name(Desc *res, int nargs, Desc *argv, Desc *site)
#define UNUSED (void)site; (void)nargs; (void)argv

word k_errno;

#define SYSFAIL() do { rt_set_syserr(errno); return S_Fail; } while (0)
#define RETNULL() do { *res = nulldesc; return S_Ret; } while (0)

Desc
rt_cstr(const char *s)
{
    return rt_strdup(s, (word)strlen(s));
}

char *
rt_cname(const Desc *d)
{
    Desc s = get_str(d);
    char *c = rt_strbuf(StrLen(s));
    if (StrLen(s) > 0) {
        memcpy(c, StrLoc(s), (size_t)StrLen(s));
    }
    c[StrLen(s)] = 0;
    return c;
}

static File *
getfile(const Desc *d)
{
    if (Qual(*d) || Type(*d) != T_File) {
        rt_error(105, d);
    }
    return d->v.p;
}

/* the Unix descriptor of an open file, or -1 */
int
rt_file_fd(File *f)
{
    if (!f->status || (f->status & Fs_Dir)) {
        return -1;
    }
    if (f->status & Fs_Socket) {
        return f->fd;
    }
    return f->fp ? fileno(f->fp) : -1;
}

static int
getfd(const Desc *d)
{
    int fd = rt_file_fd(getfile(d));
    if (fd < 0) {
        rt_error(174, d);
    }
    return fd;
}

File *
rt_file_new(FILE *fp, Desc name, int status)
{
    File *f = rt_alloc_block(sizeof(File));
    f->title = T_File;
    f->fp = fp;
    f->name = name;
    f->status = status;
    f->fd = fp ? fileno(fp) : -1;
    f->extra = nulldesc;
    return f;
}

/* ---------------------------------------------------------------------
 * Records of runtime-defined types.
 */
Record *
rt_mkrec(RecType *rt)
{
    Record *r = rt_alloc_block(sizeof(Record) + (size_t)rt->nfields * sizeof(Desc));
    r->title = T_Record;
    r->rt = rt;
    r->id = ++rt->serial;
    for (word i = 0; i < rt->nfields; i++) {
        r->fields[i] = nulldesc;
    }
    return r;
}

#define S(x) { sizeof(x) - 1, { .s = x } }
static Desc tv_f[] = {S("sec"), S("usec")};
static Desc ru_f[] = {S("utime"), S("stime"), S("maxrss"), S("minflt"), S("majflt"),
                      S("inblock"), S("oublock"), S("nvcsw"), S("nivcsw")};
static Desc pw_f[] = {S("name"), S("passwd"), S("uid"), S("gid"), S("gecos"), S("dir"), S("shell")};
static Desc gr_f[] = {S("name"), S("passwd"), S("gid"), S("members")};
static Desc he_f[] = {S("name"), S("aliases"), S("addresses")};
static Desc se_f[] = {S("name"), S("aliases"), S("port"), S("proto")};
static Desc lk_f[] = {S("value"), S("pid")};
static Desc msg_f[] = {S("addr"), S("msg")};
static RecType tv_rt = {0, 2, 0, NULL, S("posix_timeval"), tv_f};
static RecType ru_rt = {0, 9, 0, NULL, S("posix_rusage"), ru_f};
static RecType pw_rt = {0, 7, 0, NULL, S("posix_passwd"), pw_f};
static RecType gr_rt = {0, 4, 0, NULL, S("posix_group"), gr_f};
static RecType he_rt = {0, 3, 0, NULL, S("posix_hostent"), he_f};
static RecType se_rt = {0, 4, 0, NULL, S("posix_servent"), se_f};
static RecType lk_rt = {0, 2, 0, NULL, S("posix_lock"), lk_f};
static RecType msg_rt = {0, 2, 0, NULL, S("posix_message"), msg_f};
#undef S

static Desc
joinstrs(char **v)
{
    size_t n = 0;
    for (char **p = v; p && *p; p++) {
        n += strlen(*p) + 1;
    }
    char *b = rt_strbuf((word)n);
    size_t k = 0;
    for (char **p = v; p && *p; p++) {
        if (k) {
            b[k++] = ',';
        }
        size_t l = strlen(*p);
        memcpy(b + k, *p, l);
        k += l;
    }
    return mkstr(b, (word)k);
}

/* ---------------------------------------------------------------------
 * Signals.
 */
static const struct {
    const char *name;
    int sig;
} signames[] = {
  {  "SIGABRT",   SIGABRT},
  {  "SIGALRM",   SIGALRM},
  {   "SIGBUS",    SIGBUS},
  {  "SIGCHLD",   SIGCHLD},
  {   "SIGCLD",   SIGCHLD},
  {  "SIGCONT",   SIGCONT},
  {   "SIGFPE",    SIGFPE},
  {   "SIGHUP",    SIGHUP},
  {   "SIGILL",    SIGILL},
  {   "SIGINT",    SIGINT},
  {    "SIGIO",     SIGIO},
  {   "SIGIOT",    SIGIOT},
  {  "SIGKILL",   SIGKILL},
  {  "SIGPIPE",   SIGPIPE},
  {  "SIGPOLL",   SIGPOLL},
  {  "SIGPROF",   SIGPROF},
  {   "SIGPWR",    SIGPWR},
  {  "SIGQUIT",   SIGQUIT},
  {  "SIGSEGV",   SIGSEGV},
  {  "SIGSTOP",   SIGSTOP},
  {   "SIGSYS",    SIGSYS},
  {  "SIGTERM",   SIGTERM},
  {  "SIGTRAP",   SIGTRAP},
  {  "SIGTSTP",   SIGTSTP},
  {  "SIGTTIN",   SIGTTIN},
  {  "SIGTTOU",   SIGTTOU},
  {   "SIGURG",    SIGURG},
  {  "SIGUSR1",   SIGUSR1},
  {  "SIGUSR2",   SIGUSR2},
  {"SIGVTALRM", SIGVTALRM},
  { "SIGWINCH",  SIGWINCH},
  {  "SIGXCPU",   SIGXCPU},
  {  "SIGXFSZ",   SIGXFSZ},
  {       NULL,         0}
};

const char *
rt_signame(int sig)
{
    for (int i = 0; signames[i].name; i++) {
        if (signames[i].sig == sig) {
            return signames[i].name;
        }
    }
    return "SIGUNKNOWN";
}

static int
getsig(const Desc *d)
{
    int sig = -1;
    if (Qual(*d)) {
        char *n = rt_cname(d);
        for (int i = 0; signames[i].name; i++) {
            if (strcmp(signames[i].name, n) == 0) {
                sig = signames[i].sig;
                break;
            }
        }
        if (sig < 0) {
            rt_error(1043, d);
        }
    } else if (IsInt(*d)) {
        sig = (int)d->v.i;
        if (sig < 0 || sig > 50) {
            rt_error(1043, d);
        }
    } else {
        rt_error(170, d);
    }
    return sig;
}

FUNC(kill)
{
    UNUSED;
    word pid = get_int(ARG(0));
    int sig = getsig(ARG(1));
    if (sig == 0) {
        rt_set_syserr(EINVAL);
        return S_Fail;
    }
    k_errno = 0;
    if (kill((pid_t)pid, sig) != 0) {
        SYSFAIL();
    }
    RETNULL();
}

extern Desc rt_sighandlers[65];
extern void rt_sigcatch(int sig);

FUNC(trap)
{
    UNUSED;
    int sig = getsig(ARG(0));
    if (sig == 0) {
        rt_set_syserr(EINVAL);
        return S_Fail;
    }
    Desc *h = ARG(1);
    if (IsNull(*h)) {
        signal(sig, SIG_DFL);
    } else if (!Qual(*h) && Type(*h) == T_Proc) {
        Proc *p = h->v.p;
        if (p->nparam != 1 && p->nparam != -1) {
            rt_error(172, h);
        }
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = rt_sigcatch;
        sa.sa_flags = SA_RESTART;
        sigemptyset(&sa.sa_mask);
        sigaction(sig, &sa, NULL);
    } else {
        rt_error(106, h);
    }
    *res = rt_sighandlers[sig];
    rt_sighandlers[sig] = *h;
    return S_Ret;
}

/* ---------------------------------------------------------------------
 * Processes, users and groups.
 */
FUNC(getpid)
{
    UNUSED;
    *res = mkint(getpid());
    return S_Ret;
}
FUNC(getppid)
{
    UNUSED;
    *res = mkint(getppid());
    return S_Ret;
}
FUNC(getpgrp)
{
    UNUSED;
    *res = mkint(getpgrp());
    return S_Ret;
}
/* Unicon's identity functions return names (or the number as a string
 * when there is no name) */
static Desc
username(uid_t u)
{
    struct passwd *pw = getpwuid(u);
    char b[24];
    if (pw) {
        return rt_cstr(pw->pw_name);
    }
    snprintf(b, sizeof b, "%d", (int)u);
    return rt_cstr(b);
}
static Desc
groupname(gid_t g)
{
    struct group *gr = getgrgid(g);
    char b[24];
    if (gr) {
        return rt_cstr(gr->gr_name);
    }
    snprintf(b, sizeof b, "%d", (int)g);
    return rt_cstr(b);
}
FUNC(getuid)
{
    UNUSED;
    *res = username(getuid());
    return S_Ret;
}
FUNC(geteuid)
{
    UNUSED;
    *res = username(geteuid());
    return S_Ret;
}
FUNC(getgid)
{
    UNUSED;
    *res = groupname(getgid());
    return S_Ret;
}
FUNC(getegid)
{
    UNUSED;
    *res = groupname(getegid());
    return S_Ret;
}

FUNC(setpgrp)
{
    UNUSED;
    k_errno = 0;
    if (setpgid(0, 0) != 0) {
        SYSFAIL();
    }
    RETNULL();
}

FUNC(setuid)
{
    UNUSED;
    word u = get_int(ARG(0));
    k_errno = 0;
    if (setuid((uid_t)u) != 0) {
        SYSFAIL();
    }
    RETNULL();
}

FUNC(setgid)
{
    UNUSED;
    word g = get_int(ARG(0));
    k_errno = 0;
    if (setgid((gid_t)g) != 0) {
        SYSFAIL();
    }
    RETNULL();
}

FUNC(fork)
{
    UNUSED;
    extern void rt_flush_all(void);
    rt_flush_all();
    k_errno = 0;
    pid_t p = fork();
    if (p < 0) {
        SYSFAIL();
    }
    *res = mkint(p);
    return S_Ret;
}

FUNC(exec)
{
    UNUSED;
    char *prog = rt_cname(ARG(0));
    char **av = rt_alloc_atomic((size_t)(nargs + 1) * sizeof(char *));
    for (int i = 1; i < nargs; i++) {
        av[i - 1] = rt_cname(&argv[i]);
    }
    av[nargs > 0 ? nargs - 1 : 0] = NULL;
    if (nargs <= 1) {
        av[0] = prog;
        av[1] = NULL;
    }
    extern void rt_flush_all(void);
    rt_flush_all();
    k_errno = 0;
    execvp(prog, av);
    SYSFAIL();
}

/* open() of a pipe, Unicon semantics (rt_io.ticn): is the command's first
 * word, up to the first space, a program on PATH?  A word with a '/' is
 * not checked.  As Unicon decides it, shell syntax there (a built-in, an
 * assignment, a quote, a leading space, "echo;") is "command not found" */
static int
is_program(const char *path)
{
    struct stat sb;
    return stat(path, &sb) == 0 && S_ISREG(sb.st_mode) && access(path, X_OK) == 0;
}

int
rt_cmd_found(const char *cmd)
{
    const char *sp = strchr(cmd, ' '), *path, *p;
    size_t n = sp ? (size_t)(sp - cmd) : strlen(cmd);
    char *w, *buf;
    int found = 0;
    if (n == 0 || !(w = malloc(n + 1))) {
        return 0;
    }
    memcpy(w, cmd, n);
    w[n] = 0;
    if (strchr(w, '/')) {
        free(w);
        return 1;
    }
    path = getenv("PATH");
    if (!path) {
        path = "/bin:/usr/bin";
    }
    for (p = path; !found; p++) {
        const char *e = strchr(p, ':');
        size_t dl = e ? (size_t)(e - p) : strlen(p);
        if (!(buf = malloc(dl + n + 2))) {
            break;
        }
        if (dl == 0) {
            strcpy(buf, w); /* an empty entry is the current directory */
        } else {
            memcpy(buf, p, dl);
            buf[dl] = '/';
            strcpy(buf + dl + 1, w);
        }
        found = is_program(buf);
        free(buf);
        if (!e) {
            break;
        }
        p = e;
    }
    free(w);
    return found;
}

/* wait()'s result for process w with status (also made by the helper
 * that waits, rt_helper.c) */
void
rt_wait_status(char *buf, size_t n, int w, int status)
{
    if (WIFSTOPPED(status)) {
        snprintf(buf, n, "%d stopped:%s", w, rt_signame(WSTOPSIG(status)));
    } else if (WIFSIGNALED(status)) {
        snprintf(buf, n, "%d terminated:%s", w, rt_signame(WTERMSIG(status)));
    } else if (WIFEXITED(status)) {
        snprintf(buf, n, "%d exited:%d", w, WEXITSTATUS(status));
    } else {
        snprintf(buf, n, "???");
    }
    if (WIFSIGNALED(status) && WCOREDUMP(status)) {
        strncat(buf, ":core", n - strlen(buf) - 1);
    }
}

/* wait(pid, options): from wait() in rt_thread.ticn */
int
rt_posix_wait(Desc *res, int nargs, Desc *argv, Desc *site)
{
    (void)site;
    word pid = ISNULLARG(0) ? -1 : get_int(&argv[0]);
    char *opts = ISNULLARG(1) ? "" : rt_cname(&argv[1]);
    int option = 0, status = 0;
    for (char *p = opts; *p; p++) {
        if (*p == 'n') {
            option |= WNOHANG;
        } else if (*p == 'u') {
            option |= WUNTRACED;
        }
    }
    k_errno = 0;
    /* with threads, a wait that may block goes to a helper (doc/threads.md
     * stage 4); the thread waits, the others run */
    if (!(option & WNOHANG)) {
        void *t = rt_io_waiter();
        if (t && rt_io_submit_proc(IO_WAITPID, pid, option, NULL, NULL, t)) {
            rt_io_park(res);
            return S_Block;
        }
    }
    pid_t w = waitpid((pid_t)pid, &status, option);
    if (w < 0) {
        SYSFAIL();
    }
    if (w == 0) {
        rt_set_syserr(EAGAIN);
        return S_Fail;
    }
    char buf[96];
    rt_wait_status(buf, sizeof buf, (int)w, status);
    *res = rt_cstr(buf);
    return S_Ret;
}

static Desc
mkpw(struct passwd *pw)
{
    Record *r = rt_mkrec(&pw_rt);
    Desc rd = mkptr(D_Record, r);
    r->fields[0] = rt_cstr(pw->pw_name);
    r->fields[1] = rt_cstr(pw->pw_passwd);
    r->fields[2] = mkint(pw->pw_uid);
    r->fields[3] = mkint(pw->pw_gid);
    r->fields[4] = rt_cstr(pw->pw_gecos ? pw->pw_gecos : "");
    r->fields[5] = rt_cstr(pw->pw_dir);
    r->fields[6] = rt_cstr(pw->pw_shell);
    return rd;
}

FUNC(getpw)
{
    UNUSED;
    struct passwd *pw;
    Desc *u = ARG(0);
    if (IsNull(*u)) {
        pw = getpwent();
    } else if (Qual(*u)) {
        pw = getpwnam(rt_cname(u));
    } else if (IsInt(*u)) {
        pw = getpwuid((uid_t)u->v.i);
    } else {
        rt_error(170, u);
    }
    if (!pw) {
        return S_Fail;
    }
    *res = mkpw(pw);
    return S_Ret;
}

static Desc
mkgr(struct group *g)
{
    Record *r = rt_mkrec(&gr_rt);
    Desc rd = mkptr(D_Record, r);
    r->fields[0] = rt_cstr(g->gr_name);
    r->fields[1] = rt_cstr(g->gr_passwd);
    r->fields[2] = mkint(g->gr_gid);
    r->fields[3] = joinstrs(g->gr_mem);
    return rd;
}

FUNC(getgr)
{
    UNUSED;
    struct group *g;
    Desc *u = ARG(0);
    if (IsNull(*u)) {
        g = getgrent();
    } else if (Qual(*u)) {
        g = getgrnam(rt_cname(u));
    } else if (IsInt(*u)) {
        g = getgrgid((gid_t)u->v.i);
    } else {
        rt_error(170, u);
    }
    if (!g) {
        return S_Fail;
    }
    *res = mkgr(g);
    return S_Ret;
}

FUNC(setpwent)
{
    UNUSED;
    setpwent();
    RETNULL();
}
FUNC(setgrent)
{
    UNUSED;
    setgrent();
    RETNULL();
}
FUNC(sethostent)
{
    UNUSED;
    sethostent(ISNULLARG(0) ? 0 : 1);
    RETNULL();
}
FUNC(setservent)
{
    UNUSED;
    setservent(ISNULLARG(0) ? 0 : 1);
    RETNULL();
}

FUNC(crypt)
{
    UNUSED;
    char *k = rt_cname(ARG(0)), *s = rt_cname(ARG(1));
    char *r = crypt(k, s);
    if (!r) {
        SYSFAIL();
    }
    *res = rt_cstr(r);
    return S_Ret;
}

FUNC(getrusage)
{
    UNUSED;
    char *who = ISNULLARG(0) ? "self" : rt_cname(&argv[0]);
    int w;
    if (!*who || !strcmp(who, "self")) {
        w = RUSAGE_SELF;
    } else if (!strcmp(who, "thread")) {
        w = RUSAGE_THREAD;
    } else if (!strcmp(who, "children")) {
        w = RUSAGE_CHILDREN;
    } else {
        return S_Fail;
    }
    struct rusage u;
    k_errno = 0;
    if (getrusage(w, &u) != 0) {
        SYSFAIL();
    }
    Record *r = rt_mkrec(&ru_rt);
    *res = mkptr(D_Record, r);
    Record *t1 = rt_mkrec(&tv_rt);
    r->fields[0] = mkptr(D_Record, t1);
    t1->fields[0] = mkint(u.ru_utime.tv_sec);
    t1->fields[1] = mkint(u.ru_utime.tv_usec);
    Record *t2 = rt_mkrec(&tv_rt);
    r->fields[1] = mkptr(D_Record, t2);
    t2->fields[0] = mkint(u.ru_stime.tv_sec);
    t2->fields[1] = mkint(u.ru_stime.tv_usec);
    r->fields[2] = mkint(u.ru_maxrss);
    r->fields[3] = mkint(u.ru_minflt);
    r->fields[4] = mkint(u.ru_majflt);
    r->fields[5] = mkint(u.ru_inblock);
    r->fields[6] = mkint(u.ru_oublock);
    r->fields[7] = mkint(u.ru_nvcsw);
    r->fields[8] = mkint(u.ru_nivcsw);
    return S_Ret;
}

FUNC(sys_errstr)
{
    UNUSED;
    word e = ISNULLARG(0) ? k_errno : get_int(&argv[0]);
    *res = rt_cstr(strerror((int)e));
    return S_Ret;
}

/* ---------------------------------------------------------------------
 * Time.
 */
FUNC(gettimeofday)
{
    UNUSED;
    struct timeval tv;
    k_errno = 0;
    if (gettimeofday(&tv, NULL) < 0) {
        SYSFAIL();
    }
    Record *r = rt_mkrec(&tv_rt);
    r->fields[0] = mkint(tv.tv_sec);
    r->fields[1] = mkint(tv.tv_usec);
    *res = mkptr(D_Record, r);
    return S_Ret;
}

static int
timestr(Desc *res, int nargs, Desc *argv, int local)
{
    time_t t = (time_t)get_int(ARG(0));
    char buf[64];
    struct tm tm;
    if (local ? !localtime_r(&t, &tm) : !gmtime_r(&t, &tm)) {
        rt_error(205, ARG(0));
    }
    if (!asctime_r(&tm, buf)) {
        rt_error(205, ARG(0));
    }
    size_t n = strlen(buf);
    if (n && buf[n - 1] == '\n') {
        n--;
    }
    *res = rt_strdup(buf, (word)n);
    return S_Ret;
}
FUNC(ctime)
{
    (void)site;
    return timestr(res, nargs, argv, 1);
}
FUNC(gtime)
{
    (void)site;
    return timestr(res, nargs, argv, 0);
}

/* ---------------------------------------------------------------------
 * Files and directories.
 */
FUNC(chdir)
{
    UNUSED;
    if (!ISNULLARG(0)) {
        char *d = rt_cname(&argv[0]);
        char path[4096];
        if (strlen(d) > 2 && d[0] == '~' && d[1] == '/' && getenv("HOME")) {
            snprintf(path, sizeof path, "%s%s", getenv("HOME"), d + 1);
            d = path;
        }
        if (chdir(d) != 0) {
            SYSFAIL();
        }
    }
    char cwd[4096];
    if (!getcwd(cwd, sizeof cwd)) {
        SYSFAIL();
    }
    *res = rt_cstr(cwd);
    return S_Ret;
}

FUNC(hardlink)
{
    UNUSED;
    char *a = rt_cname(ARG(0)), *b = rt_cname(ARG(1));
    k_errno = 0;
    if (link(a, b) != 0) {
        SYSFAIL();
    }
    RETNULL();
}

FUNC(symlink)
{
    UNUSED;
    char *a = rt_cname(ARG(0)), *b = rt_cname(ARG(1));
    k_errno = 0;
    if (symlink(a, b) != 0) {
        SYSFAIL();
    }
    RETNULL();
}

FUNC(readlink)
{
    UNUSED;
    char buf[4096];
    k_errno = 0;
    ssize_t n = readlink(rt_cname(ARG(0)), buf, sizeof buf);
    if (n < 0) {
        SYSFAIL();
    }
    *res = rt_strdup(buf, (word)n);
    return S_Ret;
}

/* ---------------------------------------------------------------------
 * Mode strings for chmod().  Two forms are accepted:
 *
 * - the nine permission characters of ls -l, optionally after a file type
 *   character.  As in Unicon, a position holding its letter leaves that
 *   permission clear and a '-' grants it; s, S, t and T in the execute
 *   positions also set the set-user-ID, set-group-ID or sticky bit (S and
 *   T grant execute as well).
 *
 * - a symbolic mode, as POSIX specifies for the chmod utility: clauses
 *   separated by commas, each [ugoa]* followed by one or more actions, an
 *   action being an operator (+, - or =) and either permission letters
 *   (r w x X s t) or one of u, g, o to copy that class's permissions.
 *   With no who letters the clause applies to everyone, except for bits
 *   in the process's umask.
 *
 * The result is the new mode, or -1 if the string is neither form.
 */
#define CLASS_U (S_ISUID | S_IRWXU)
#define CLASS_G (S_ISGID | S_IRWXG)
#define CLASS_O (S_ISVTX | S_IRWXO)
#define CLASS_ALL (CLASS_U | CLASS_G | CLASS_O)

static int
lsmode(const char *s)
{
    size_t n = strlen(s);
    if (n == 10 && strchr("-dlcbps|", s[0])) {
        s++;
        n--;
    }
    if (n != 9) {
        return -1;
    }
    int mode = 0;
    for (int i = 0; i < 9; i++) {
        int bit = 0400 >> i, c = (unsigned char)s[i];
        if (c == '-') {
            mode |= bit;
        } else if (c == "rwxrwxrwx"[i]) {
            continue;
        } else if (i % 3 == 2) {
            int special = i == 2 ? S_ISUID : i == 5 ? S_ISGID
                                                    : S_ISVTX;
            int letter = i == 8 ? 't' : 's';
            if (c == letter) {
                mode |= special;
            } else if (c == letter - 'a' + 'A') {
                mode |= special | bit;
            } else {
                return -1;
            }
        } else {
            return -1;
        }
    }
    return mode;
}

static int
symbolicmode(const char *s, mode_t cur)
{
    mode_t mode = cur & 07777, um = umask(0);
    umask(um);
    do {
        mode_t who = 0;
        for (; *s && strchr("ugoa", *s); s++) {
            who |= *s == 'u' ? CLASS_U : *s == 'g' ? CLASS_G
                                       : *s == 'o' ? CLASS_O
                                                   : CLASS_ALL;
        }
        mode_t affect = who ? who : CLASS_ALL & ~um;
        if (!*s || !strchr("+-=", *s)) {
            return -1;
        }
        while (*s && strchr("+-=", *s)) {
            char op = *s++;
            mode_t perm = 0;
            if (*s && strchr("ugo", *s)) {
                /* the permissions another class has now */
                mode_t c = *s == 'u' ? (mode >> 6) & 7 : *s == 'g' ? (mode >> 3) & 7
                                                                   : mode & 7;
                perm = c << 6 | c << 3 | c;
                s++;
            } else {
                for (; *s && strchr("rwxXst", *s); s++) {
                    switch (*s) {
                        case 'r':
                            perm |= S_IRUSR | S_IRGRP | S_IROTH;
                            break;
                        case 'w':
                            perm |= S_IWUSR | S_IWGRP | S_IWOTH;
                            break;
                        case 'x':
                            perm |= S_IXUSR | S_IXGRP | S_IXOTH;
                            break;
                        case 'X': /* execute for directories, or if anyone has it */
                            if (S_ISDIR(cur) || (mode & (S_IXUSR | S_IXGRP | S_IXOTH))) {
                                perm |= S_IXUSR | S_IXGRP | S_IXOTH;
                            }
                            break;
                        case 's':
                            perm |= S_ISUID | S_ISGID;
                            break;
                        case 't':
                            perm |= S_ISVTX;
                            break;
                    }
                }
            }
            perm &= affect;
            if (op == '=') {
                mode &= ~(who ? who : (mode_t)CLASS_ALL);
            }
            if (op == '-') {
                mode &= ~perm;
            } else {
                mode |= perm;
            }
        }
    } while (*s == ',' && *++s);
    return *s ? -1 : (int)mode;
}

static int
parsemode(const char *s, mode_t cur)
{
    int m = lsmode(s);
    return m >= 0 ? m : symbolicmode(s, cur);
}

FUNC(chmod)
{
    UNUSED;
    Desc *f = ARG(0), *md = ARG(1);
    if (!Qual(*md) && !IsInt(*md)) {
        rt_error(170, md);
    }
    struct stat sb;
    int isfile = !Qual(*f) && Type(*f) == T_File;
    int fd = -1;
    char *name = NULL;
    if (isfile) {
        fd = getfd(f);
    } else if (Qual(*f)) {
        name = rt_cname(f);
    } else {
        rt_error(109, f);
    }
    int m;
    k_errno = 0;
    if (Qual(*md)) {
        if ((isfile ? fstat(fd, &sb) : stat(name, &sb)) != 0) {
            SYSFAIL();
        }
        m = parsemode(rt_cname(md), sb.st_mode);
        if (m < 0) {
            rt_error(1045, md);
        }
    } else {
        m = (int)md->v.i;
    }
    if ((isfile ? fchmod(fd, (mode_t)m) : chmod(name, (mode_t)m)) != 0) {
        SYSFAIL();
    }
    RETNULL();
}

FUNC(chown)
{
    UNUSED;
    Desc *f = ARG(0);
    uid_t u = (uid_t)-1;
    gid_t g = (gid_t)-1;
    Desc *ud = ARG(1), *gd = ARG(2);
    if (Qual(*ud)) {
        struct passwd *pw = getpwnam(rt_cname(ud));
        if (!pw) {
            rt_set_syserr(EINVAL);
            return S_Fail;
        }
        u = pw->pw_uid;
    } else if (IsInt(*ud)) {
        u = (uid_t)ud->v.i;
    } else if (!IsNull(*ud)) {
        rt_error(170, ud);
    }
    if (Qual(*gd)) {
        struct group *gr = getgrnam(rt_cname(gd));
        if (!gr) {
            rt_set_syserr(EINVAL);
            return S_Fail;
        }
        g = gr->gr_gid;
    } else if (IsInt(*gd)) {
        g = (gid_t)gd->v.i;
    } else if (!IsNull(*gd)) {
        rt_error(170, gd);
    }
    k_errno = 0;
    int r;
    if (!Qual(*f) && Type(*f) == T_File) {
        r = fchown(getfd(f), u, g);
    } else if (Qual(*f)) {
        r = chown(rt_cname(f), u, g);
    } else {
        rt_error(109, f);
    }
    if (r != 0) {
        SYSFAIL();
    }
    RETNULL();
}

FUNC(chroot)
{
    UNUSED;
    k_errno = 0;
    if (chroot(rt_cname(ARG(0))) != 0) {
        SYSFAIL();
    }
    RETNULL();
}

FUNC(rmdir)
{
    UNUSED;
    k_errno = 0;
    if (rmdir(rt_cname(ARG(0))) != 0) {
        SYSFAIL();
    }
    RETNULL();
}

FUNC(mkdir)
{
    UNUSED;
    char *d = rt_cname(ARG(0));
    int mode = 0777;
    Desc *m = ARG(1);
    if (Qual(*m)) {
        mode = parsemode(rt_cname(m), 0);
        if (mode == -2) {
            rt_error(1045, m);
        }
    } else if (IsInt(*m)) {
        mode = (int)m->v.i;
    } else if (!IsNull(*m)) {
        rt_error(170, m);
    }
    k_errno = 0;
    if (mkdir(d, (mode_t)mode) != 0) {
        SYSFAIL();
    }
    RETNULL();
}

FUNC(truncate)
{
    UNUSED;
    Desc *f = ARG(0);
    word len = get_int(ARG(1));
    k_errno = 0;
    int r;
    if (!Qual(*f) && Type(*f) == T_File) {
        File *fl = f->v.p;
        if (fl->fp && !(fl->status & (Fs_Dir | Fs_Socket))) {
            fflush(fl->fp);
        }
        r = ftruncate(getfd(f), (off_t)len);
    } else if (Qual(*f)) {
        r = truncate(rt_cname(f), (off_t)len);
    } else {
        rt_error(109, f);
    }
    if (r != 0) {
        SYSFAIL();
    }
    RETNULL();
}

FUNC(utime)
{
    UNUSED;
    char *f = rt_cname(ARG(0));
    struct utimbuf u;
    time_t now = time(NULL);
    u.actime = ISNULLARG(1) ? now : (time_t)get_int(&argv[1]);
    u.modtime = ISNULLARG(2) ? now : (time_t)get_int(&argv[2]);
    k_errno = 0;
    if (utime(f, &u) != 0) {
        SYSFAIL();
    }
    RETNULL();
}

static void
permstr(int m, char *b)
{
    strcpy(b, "rwxrwxrwx");
    for (int i = 0; i < 9; i++) {
        if (m & (1 << (8 - i))) {
            b[i] = '-';
        }
    }
}

FUNC(umask)
{
    UNUSED;
    Desc *m = ARG(0);
    char b[10];
    if (IsInt(*m)) {
        *res = mkint(umask((mode_t)m->v.i));
        return S_Ret;
    }
    if (IsNull(*m)) {
        mode_t old = umask(0);
        umask(old);
        permstr((int)old, b);
        *res = rt_cstr(b);
        return S_Ret;
    }
    if (!Qual(*m)) {
        rt_error(170, m);
    }
    char *p = rt_cname(m);
    int cm = lsmode(p);
    if (cm < 0 || (cm & ~0777)) {
        rt_error(1046, m);
    }
    permstr((int)umask((mode_t)cm), b);
    *res = rt_cstr(b);
    return S_Ret;
}

extern void rt_stat_record(struct stat *sb, Desc *res, const char *linkname);

FUNC(lstat)
{
    UNUSED;
    char *n = rt_cname(ARG(0));
    struct stat sb;
    k_errno = 0;
    if (lstat(n, &sb) != 0) {
        SYSFAIL();
    }
    rt_stat_record(&sb, res, NULL);
    return S_Ret;
}

FUNC(flock)
{
    UNUSED;
    int fd = getfd(ARG(0));
    char *c = rt_cname(ARG(1));
    int op = 0;
    for (; *c; c++) {
        switch (*c) {
            case 'x':
                op |= LOCK_EX;
                break;
            case 's':
                op |= LOCK_SH;
                break;
            case 'b':
                op |= LOCK_NB;
                break;
            case 'u':
                op |= LOCK_UN;
                break;
            default:
                rt_error(1044, ARG(1));
        }
    }
    k_errno = 0;
    if (flock(fd, op) != 0) {
        SYSFAIL();
    }
    RETNULL();
}

FUNC(fcntl)
{
    UNUSED;
    Desc *fa = ARG(0), *act = ARG(1), *opt = ARG(2);
    if (!Qual(*act)) {
        rt_error(103, act);
    }
    int fd = getfd(fa);
    if (!Qual(*opt) && !IsInt(*opt)) {
        rt_error(1044, opt);
    }
    char *c = rt_cname(act);
    int cmd;
    switch (*c) {
        case 'F':
            cmd = F_SETFL;
            break;
        case 'f':
            cmd = F_GETFL;
            break;
        case 'X':
            cmd = F_SETFD;
            break;
        case 'x':
            cmd = F_GETFD;
            break;
        case 'L':
            cmd = F_SETLK;
            break;
        case 'l':
            cmd = F_GETLK;
            break;
        case 'W':
            cmd = F_SETLKW;
            break;
        case 'O':
            cmd = F_SETOWN;
            break;
        case 'o':
            cmd = F_GETOWN;
            break;
        default:
            rt_error(1044, act);
    }
    if (cmd == F_SETLK || cmd == F_GETLK || cmd == F_SETLKW) {
        struct flock fl;
        char *lock = rt_cname(opt), *start, *len, *p;
        if (!(start = strchr(lock, ','))) {
            rt_error(1044, opt);
        }
        start++;
        if (!(len = strchr(start, ','))) {
            rt_error(1044, opt);
        }
        len++;
        switch (lock[0]) {
            case 'r':
                fl.l_type = F_RDLCK;
                break;
            case 'w':
                fl.l_type = F_WRLCK;
                break;
            case 'u':
                fl.l_type = F_UNLCK;
                break;
            default:
                rt_error(1044, opt);
        }
        if (lock[1] != ',') {
            rt_error(1044, opt);
        }
        switch (start[0]) {
            case '+':
                fl.l_whence = SEEK_CUR;
                fl.l_start = strtol(start + 1, &p, 10);
                break;
            case '-':
                fl.l_whence = SEEK_END;
                fl.l_start = strtol(start + 1, &p, 10);
                break;
            default:
                fl.l_whence = SEEK_SET;
                fl.l_start = strtol(start, &p, 10);
                break;
        }
        if (*p != ',') {
            rt_error(1044, opt);
        }
        fl.l_len = strtol(len, &p, 10);
        if (*p) {
            rt_error(1044, opt);
        }
        k_errno = 0;
        if (fcntl(fd, cmd, &fl) < 0) {
            SYSFAIL();
        }
        char buf[64], *q = buf;
        *q++ = fl.l_type == F_RDLCK ? 'r' : fl.l_type == F_WRLCK ? 'w'
                                                                 : 'u';
        *q++ = ',';
        if (fl.l_whence == SEEK_CUR) {
            *q++ = '+';
        } else if (fl.l_whence == SEEK_END) {
            *q++ = '-';
        }
        snprintf(q, sizeof buf - 4, "%ld,%ld", (long)fl.l_start, (long)fl.l_len);
        Record *r = rt_mkrec(&lk_rt);
        *res = mkptr(D_Record, r);
        r->fields[0] = rt_cstr(buf);
        r->fields[1] = mkint(fl.l_pid);
        return S_Ret;
    }
    long o = 0;
    if (cmd == F_SETFL) {
        for (char *q = rt_cname(opt); *q; q++) {
            if (*q == 'd') {
                o |= O_NDELAY;
            } else if (*q == 'a') {
                o |= O_APPEND;
            } else {
                rt_error(1044, opt);
            }
        }
    } else if (!ISNULLARG(2)) {
        o = (long)get_int(opt);
    }
    k_errno = 0;
    int rv = fcntl(fd, cmd, o);
    if (rv < 0) {
        SYSFAIL();
    }
    if (cmd == F_GETFL) {
        char b[4], *q = b;
        if (rv & O_APPEND) {
            *q++ = 'a';
        }
        if (rv & O_NDELAY) {
            *q++ = 'd';
        }
        *q = 0;
        *res = rt_cstr(b);
        return S_Ret;
    }
    *res = mkint(rv);
    return S_Ret;
}

FUNC(ioctl)
{
    UNUSED;
    int fd = getfd(ARG(0));
    word act = get_int(ARG(1));
    word opt = ISNULLARG(2) ? 0 : get_int(&argv[2]);
    k_errno = 0;
    int r = ioctl(fd, (unsigned long)act, (long)opt);
    if (r < 0) {
        SYSFAIL();
    }
    *res = mkint(r);
    return S_Ret;
}

static Desc
filelist(File *a, File *b)
{
    List *l = list_new(0, NULL);
    Desc d = mkptr(D_List, l);
    Desc x = mkptr(D_File, a);
    list_put(l, &x);
    x = mkptr(D_File, b);
    list_put(l, &x);
    return d;
}

File *rt_socket_file(int fd, Desc name, int status);

FUNC(pipe)
{
    UNUSED;
    int fds[2];
    k_errno = 0;
    if (pipe(fds) != 0) {
        SYSFAIL();
    }
    Desc nm = rt_cstr("pipe");
    File *r = rt_file_new(fdopen(fds[0], "r"), nm, Fs_Read);
    rt_pushroot(&nm);
    Desc rd = mkptr(D_File, r);
    rt_pushroot(&rd);
    File *w = rt_file_new(fdopen(fds[1], "w"), nm, Fs_Write);
    *res = filelist(r, w);
    rt_poproots(2);
    return S_Ret;
}

FUNC(filepair)
{
    UNUSED;
    int fds[2];
    k_errno = 0;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        SYSFAIL();
    }
    Desc nm = rt_cstr("filepair");
    rt_pushroot(&nm);
    File *a = rt_socket_file(fds[0], nm, Fs_Read | Fs_Write);
    Desc ad = mkptr(D_File, a);
    rt_pushroot(&ad);
    File *b = rt_socket_file(fds[1], nm, Fs_Read | Fs_Write);
    *res = filelist(a, b);
    rt_poproots(2);
    return S_Ret;
}

FUNC(fdup)
{
    UNUSED;
    File *s = getfile(ARG(0)), *d = getfile(ARG(1));
    if (!s->status) {
        rt_error(1042, ARG(0));
    }
    int sfd = getfd(ARG(0));
    int dfd = rt_file_fd(d);
    if (dfd < 0) {
        rt_error(174, ARG(1));
    }
    if (d->fp && !(d->status & Fs_Socket)) {
        fflush(d->fp);
    }
    if (s->fp && !(s->status & Fs_Socket)) {
        fflush(s->fp);
    }
    k_errno = 0;
    if (dup2(sfd, dfd) < 0) {
        SYSFAIL();
    }
    /* the destination keeps its FILE (its descriptor now refers to the
     * source's open file); only its status and name change */
    d->status = s->status;
    d->name = s->name;
    RETNULL();
}

/* ---------------------------------------------------------------------
 * Low-level I/O.
 */
static int
buffered_input(File *f)
{
    if (f->fp && rt_io_stream(f)) { /* pipes and sockets: icnc's buffer (rt_helper.c) */
        return rt_stream_buffered(f);
    }
    return f->fp && !(f->status & Fs_Socket) && f->fp->_IO_read_ptr < f->fp->_IO_read_end;
}

FUNC(ready)
{
    UNUSED;
    Desc *fa = ARG(0);
    File *f = IsNull(*fa) ? k_input.v.p : getfile(fa);
    word n = ISNULLARG(1) ? 0 : get_int(&argv[1]);
    if (!(f->status & Fs_Read)) {
        rt_error(212, fa);
    }
    /* a socket (unbuffered in Unicon): first what icnc's buffer holds; a
     * pipe with buffered input is error 1048, as for Unicon's stdio buffer */
    if (f->fp && rt_io_stream(f)) {
        if (f->status & Fs_Socket) {
            return rt_stream_ready(f, n, res) ? S_Ret : S_Fail;
        }
        rt_io_quiesce(f->fp);
    }
    if (buffered_input(f)) {
        rt_error(1048, fa);
    }
    int fd = rt_file_fd(f);
    if (fd < 0) {
        return S_Fail;
    }
    fd_set rs;
    FD_ZERO(&rs);
    FD_SET(fd, &rs);
    struct timeval tv = {0, 0};
    if (select(fd + 1, &rs, NULL, NULL, &tv) <= 0) {
        return S_Fail;
    }
    int avail = 0;
    if (ioctl(fd, FIONREAD, &avail) < 0 || avail <= 0) {
        avail = 1;
    }
    if (n == 0 || n > avail) {
        n = avail;
    }
    char *b = rt_strbuf(n);
    ssize_t got = read(fd, b, (size_t)n);
    if (got <= 0) {
        if (got < 0) {
            rt_set_syserr(errno);
        }
        return S_Fail;
    }
    *res = mkstr(b, (word)got);
    return S_Ret;
}

FUNC(syswrite)
{
    UNUSED;
    Desc *fa = ARG(0);
    File *f = IsNull(*fa) ? k_output.v.p : getfile(fa);
    Desc s;
    if (!cnv_str(ARG(1), &s)) {
        rt_error(103, ARG(1));
    }
    if (!f->status || !(f->status & Fs_Write)) {
        rt_error(213, fa);
    }
    int fd = rt_file_fd(f);
    if (fd < 0) {
        rt_error(174, fa);
    }
    if (f->fp && !(f->status & Fs_Socket)) {
        fflush(f->fp);
    }
    k_errno = 0;
    ssize_t r = write(fd, StrLoc(s), (size_t)StrLen(s));
    if (r < 0) {
        SYSFAIL();
    }
    *res = mkint(r);
    return S_Ret;
}

/* select(files..., timeout): the files ready for reading */
static void
sel_add(const Desc *d, fd_set *fds, int *maxfd, List *all)
{
    if (Qual(*d) || Type(*d) != T_File) {
        rt_error(105, d);
    }
    File *f = d->v.p;
    extern int rt_window_pending(File * f);
    if (f->status & Fs_Window) {
        list_put(all, d);
        return;
    }
    int fd = rt_file_fd(f);
    if (fd < 0) {
        rt_error(174, d);
    }
    FD_SET(fd, fds);
    if (fd + 1 > *maxfd) {
        *maxfd = fd + 1;
    }
    list_put(all, d);
}

FUNC(select)
{
    UNUSED;
    word timeout = -1;
    fd_set fds;
    int maxfd = 0;
    FD_ZERO(&fds);
    List *all = list_new(0, NULL);
    Desc alld = mkptr(D_List, all);
    rt_pushroot(&alld);
    for (int k = 0; k < nargs; k++) {
        Desc *a = &argv[k];
        if (k + 1 == nargs && IsInt(*a)) {
            timeout = a->v.i;
            continue;
        }
        if (!Qual(*a) && Type(*a) == T_List) {
            List *l = a->v.p;
            for (word i = 1; i <= l->size; i++) {
                sel_add(list_elem(l, i), &fds, &maxfd, all);
            }
        } else if (!Qual(*a) && Type(*a) == T_Set) {
            Table *t = a->v.p;
            for (word b = 0; b < t->nbuckets; b++) {
                for (Telem *e = t->buckets[b]; e; e = e->next) {
                    sel_add(&e->key, &fds, &maxfd, all);
                }
            }
        } else {
            sel_add(a, &fds, &maxfd, all);
        }
    }
    List *out = list_new(0, NULL);
    *res = mkptr(D_List, out);
    rt_pushroot(res);
    extern int rt_window_pending(File * f);
    /* buffered input and pending window events are ready at once */
    int now = 0;
    for (word i = 1; i <= all->size; i++) {
        File *f = list_elem(all, i)->v.p;
        if (((f->status & Fs_Window) && rt_window_pending(f)) || buffered_input(f)) {
            now = 1;
        }
    }
    int haswin = 0;
    for (word i = 1; i <= all->size; i++) {
        if (((File *)list_elem(all, i)->v.p)->status & Fs_Window) {
            haswin = 1;
        }
    }
    struct timeval start, tvn;
    gettimeofday(&start, NULL);
    for (;;) {
        fd_set rs = fds;
        struct timeval tv, *ptv = NULL;
        word left = timeout;
        if (timeout >= 0) {
            gettimeofday(&tvn, NULL);
            left = timeout - ((tvn.tv_sec - start.tv_sec) * 1000 + (tvn.tv_usec - start.tv_usec) / 1000);
            if (left < 0) {
                left = 0;
            }
        }
        if (now) {
            left = 0;
        } else if (haswin && (left < 0 || left > 50)) {
            left = 50;
        }
        if (left >= 0) {
            tv.tv_sec = left / 1000;
            tv.tv_usec = (left % 1000) * 1000;
            ptv = &tv;
        }
        k_errno = 0;
        int n = select(maxfd, &rs, NULL, NULL, ptv);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            rt_set_syserr(errno);
            rt_poproots(2);
            return S_Fail;
        }
        for (word i = 1; i <= all->size; i++) {
            Desc *d = list_elem(all, i);
            File *f = d->v.p;
            int fd = rt_file_fd(f);
            if ((f->status & Fs_Window) ? rt_window_pending(f)
                                        : (buffered_input(f) || (fd >= 0 && FD_ISSET(fd, &rs)))) {
                list_put(out, d);
            }
        }
        if (out->size > 0 || now) {
            break;
        }
        if (timeout >= 0) {
            gettimeofday(&tvn, NULL);
            if ((tvn.tv_sec - start.tv_sec) * 1000 + (tvn.tv_usec - start.tv_usec) / 1000 >= timeout) {
                break;
            }
        }
    }
    rt_poproots(2);
    return S_Ret;
}

/* ---------------------------------------------------------------------
 * Sockets.  A socket file reads through an unbuffered FILE (so select()
 * and reads() see exactly what has arrived) and writes with write(2).
 */
static struct listener {
    char *name;
    int fd;
} listeners[64];
static int nlisteners;

File *
rt_socket_file(int fd, Desc name, int status)
{
    FILE *fp = fdopen(fd, "r");
    if (fp) {
        setvbuf(fp, NULL, _IONBF, 0);
    }
    File *f = rt_file_new(fp, name, status | Fs_Socket);
    f->fd = fd;
    return f;
}

static int
split_hostport(char *spec, char **host, char **port)
{
    char *c = strrchr(spec, ':');
    if (!c) {
        return 0;
    }
    *c = 0;
    *host = spec[0] ? spec : NULL;
    *port = c + 1;
    if (*host && (*host)[0] == '[') { /* [ipv6]:port */
        (*host)++;
        char *e = strchr(*host, ']');
        if (e) {
            *e = 0;
        }
    }
    return 1;
}

/* the connection's descriptor, or -1 with errno; pure C, so a helper can
 * run it (doc/threads.md stage 5) */
int
rt_sock_connect(char *spec, int udp, int fam, word timeout)
{
    char *host, *port;
    if (!split_hostport(spec, &host, &port)) { /* Unix-domain socket */
        struct sockaddr_un sa;
        memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX;
        strncpy(sa.sun_path, spec, sizeof sa.sun_path - 1);
        int fd = socket(AF_UNIX, udp ? SOCK_DGRAM : SOCK_STREAM, 0);
        if (fd < 0) {
            return -1;
        }
        if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
            close(fd);
            return -1;
        }
        return fd;
    }
    struct addrinfo hints, *ai, *p;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = fam;
    hints.ai_socktype = udp ? SOCK_DGRAM : SOCK_STREAM;
    if (getaddrinfo(host ? host : "localhost", port, &hints, &ai) != 0) {
        errno = EHOSTUNREACH;
        return -1;
    }
    int fd = -1;
    for (p = ai; p; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) {
            continue;
        }
        if (timeout > 0) {
            int fl = fcntl(fd, F_GETFL);
            fcntl(fd, F_SETFL, fl | O_NONBLOCK);
            int r = connect(fd, p->ai_addr, p->ai_addrlen);
            if (r < 0 && errno == EINPROGRESS) {
                fd_set ws;
                FD_ZERO(&ws);
                FD_SET(fd, &ws);
                struct timeval tv = {timeout / 1000, (timeout % 1000) * 1000};
                int err = 0;
                socklen_t el = sizeof err;
                if (select(fd + 1, NULL, &ws, NULL, &tv) == 1 &&
                    getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) == 0 && err == 0) {
                    r = 0;
                } else if (err) {
                    errno = err;
                } else {
                    errno = ETIMEDOUT;
                }
            }
            fcntl(fd, F_SETFL, fl);
            if (r == 0) {
                break;
            }
        } else if (connect(fd, p->ai_addr, p->ai_addrlen) == 0) {
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(ai);
    return fd;
}

static int
sock_bind(char *spec, int udp, int fam)
{
    char *host, *port;
    int fd;
    if (!split_hostport(spec, &host, &port)) {
        struct sockaddr_un sa;
        memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX;
        strncpy(sa.sun_path, spec, sizeof sa.sun_path - 1);
        unlink(spec);
        fd = socket(AF_UNIX, udp ? SOCK_DGRAM : SOCK_STREAM, 0);
        if (fd < 0) {
            return -1;
        }
        if (bind(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
            close(fd);
            return -1;
        }
    } else {
        struct addrinfo hints, *ai;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = fam == AF_UNSPEC ? AF_INET : fam;
        hints.ai_socktype = udp ? SOCK_DGRAM : SOCK_STREAM;
        hints.ai_flags = AI_PASSIVE;
        if (getaddrinfo(host, port, &hints, &ai) != 0) {
            errno = EADDRNOTAVAIL;
            return -1;
        }
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            freeaddrinfo(ai);
            return -1;
        }
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (bind(fd, ai->ai_addr, ai->ai_addrlen) < 0) {
            close(fd);
            freeaddrinfo(ai);
            return -1;
        }
        freeaddrinfo(ai);
    }
    if (!udp && listen(fd, 16) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* open(name, mode) for a mode containing 'n': client, "na" accept,
 * "nl" listener, "nu" UDP */
int
rt_sock_open(Desc name, const char *mode, word timeout, Desc *res)
{
    int udp = 0, accept_ = 0, listen_ = 0, fam = AF_UNSPEC;
    for (const char *m = mode; *m; m++) {
        switch (*m) {
            case 'n':
            case 'N':
                break;
            case 'a':
            case 'A':
                accept_ = 1;
                break;
            case 'l':
            case 'L':
                listen_ = 1;
                break;
            case 'u':
            case 'U':
                udp = 1;
                break;
            case '4':
                fam = AF_INET;
                break;
            case '6':
                fam = AF_INET6;
                break;
            case 'r':
            case 'R':
            case 'w':
            case 'W':
                break;
            default:
                rt_error(209, &name);
        }
    }
    char *spec = rt_cname(&name);
    char *key = strdup(spec);
    int fd;
    k_errno = 0;
    if (accept_ || listen_) {
        int lfd = -1, li;
        for (li = 0; li < nlisteners; li++) {
            if (strcmp(listeners[li].name, key) == 0) {
                lfd = listeners[li].fd;
                break;
            }
        }
        if (lfd < 0) {
            lfd = sock_bind(spec, udp, fam);
            if (lfd < 0) {
                rt_set_syserr(errno);
                free(key);
                return S_Fail;
            }
            if (!udp) {
                /* accept() waits by poll(), never in accept itself: one
                 * thread's accept may take the connection another saw */
                fcntl(lfd, F_SETFL, fcntl(lfd, F_GETFL) | O_NONBLOCK);
            }
            if (!udp && nlisteners < 64) {
                listeners[nlisteners].name = key;
                listeners[nlisteners].fd = lfd;
                nlisteners++;
                key = NULL;
            }
        }
        if (udp) {
            File *f = rt_socket_file(lfd, name, Fs_Read | Fs_Write);
            f->status |= Fs_Udp;
            *res = mkptr(D_File, f);
            free(key);
            return S_Ret;
        }
        if (listen_) {
            File *f = rt_socket_file(dup(lfd), name, Fs_Read);
            f->status |= Fs_Listen;
            *res = mkptr(D_File, f);
            free(key);
            return S_Ret;
        }
        free(key);
        /* with threads, the poll helper waits for the connection */
        void *t = rt_io_waiter();
        if (t && rt_io_submit_net(IO_ACCEPT, lfd, &listeners[li], NULL, 0, 0, 0, t)) {
            *res = name;
            rt_io_park(res);
            return S_Block;
        }
        for (;;) {
            struct pollfd pf = {lfd, POLLIN, 0};
            fd = accept(lfd, NULL, NULL);
            if (fd >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                break;
            }
            poll(&pf, 1, -1);
        }
        if (fd < 0) {
            rt_set_syserr(errno);
            return S_Fail;
        }
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK); /* (BSD: inherited) */
    } else {
        free(key);
        /* with threads, the look-up and the connection are a helper's;
         * the thread waits (name is kept in res meanwhile) */
        void *t = rt_io_waiter();
        if (t && rt_io_submit_net(IO_CONNECT, -1, NULL, spec, udp, fam, timeout, t)) {
            *res = name;
            rt_io_park(res);
            return S_Block;
        }
        fd = rt_sock_connect(spec, udp, fam, timeout);
        if (fd < 0) {
            rt_set_syserr(errno);
            return S_Fail;
        }
    }
    File *f = rt_socket_file(fd, name, udp ? Fs_Write : Fs_Read | Fs_Write);
    if (udp) {
        f->status |= Fs_Udp;
    }
    *res = mkptr(D_File, f);
    return S_Ret;
}

/* send(addr, msg): a UDP datagram */
int
rt_udp_send(Desc *res, int nargs, Desc *argv)
{
    char *spec = rt_cname(ARG(0));
    Desc m;
    if (!cnv_str(ARG(1), &m)) {
        rt_error(103, ARG(1));
    }
    char *host, *port;
    if (!split_hostport(spec, &host, &port)) {
        rt_error(1040, ARG(0));
    }
    struct addrinfo hints, *ai;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET; /* as Unicon: IPv4 unless only IPv6 exists */
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host ? host : "localhost", port, &hints, &ai) != 0) {
        hints.ai_family = AF_UNSPEC;
        if (getaddrinfo(host ? host : "localhost", port, &hints, &ai) != 0) {
            rt_set_syserr(EHOSTUNREACH);
            return S_Fail;
        }
    }
    int fd = socket(ai->ai_family, SOCK_DGRAM, 0);
    ssize_t r = fd < 0 ? -1 : sendto(fd, StrLoc(m), (size_t)StrLen(m), 0, ai->ai_addr, ai->ai_addrlen);
    int e = errno;
    if (fd >= 0) {
        close(fd);
    }
    freeaddrinfo(ai);
    if (r < 0) {
        rt_set_syserr(e);
        return S_Fail;
    }
    *res = nulldesc;
    return S_Ret;
}

/* receive() on a helper (doc/threads.md stage 7): wait for a datagram
 * (up to timeout ms, if >= 0) and take it; a helper may run this */
typedef struct {
    int fd, err;
    word timeout;
    char *buf;
    ssize_t n;
    char addr[NI_MAXHOST + NI_MAXSERV + 2];
} RecvArg;

static int
recv_call(void *arg)
{
    RecvArg *a = arg;
    struct pollfd p = {a->fd, POLLIN, 0};
    struct sockaddr_storage sa;
    socklen_t sl = sizeof sa;
    char host[NI_MAXHOST], serv[NI_MAXSERV];
    int r;
    while ((r = poll(&p, 1, a->timeout >= 0 ? (int)a->timeout : -1)) < 0 && errno == EINTR) {
    }
    if (r <= 0) {
        return 0;
    }
    if (!(a->buf = malloc(65536))) {
        return 0;
    }
    a->n = recvfrom(a->fd, a->buf, 65536, 0, (struct sockaddr *)&sa, &sl);
    if (a->n < 0) {
        a->err = errno;
        return 0;
    }
    if (getnameinfo((struct sockaddr *)&sa, sl, host, sizeof host, serv, sizeof serv,
                    NI_NUMERICHOST | NI_NUMERICSERV) != 0) {
        strcpy(host, "?"), strcpy(serv, "0");
    }
    snprintf(a->addr, sizeof a->addr, "%s:%s", host, serv);
    return 1;
}

static void
recv_done(void *t, void *arg, int ok)
{
    RecvArg *a = arg;
    if (!ok) {
        if (a->err) {
            rt_set_syserr(a->err);
        }
        free(a->buf);
        free(a);
        rt_io_finish_int(t, 0, 0, 0);
        return;
    }
    Desc *d = rt_io_dest(t);
    Record *r = rt_mkrec(&msg_rt);
    *d = mkptr(D_Record, r);
    r->fields[0] = rt_cstr(a->addr);
    r->fields[1] = rt_strdup(a->buf, (word)a->n);
    free(a->buf);
    free(a);
    rt_io_finish_val(t, d);
}

/* receive(f): the next datagram on a UDP socket, as a posix_message */
int
rt_udp_receive(Desc *res, File *f, word timeout)
{
    int fd = f->fd;
    /* with threads, when no datagram is waiting, a helper waits for one */
    void *t = rt_io_waiter();
    if (t && timeout != 0) {
        struct pollfd p = {fd, POLLIN, 0};
        RecvArg *a;
        if (poll(&p, 1, 0) == 0 && (a = calloc(1, sizeof *a))) {
            a->fd = fd;
            a->timeout = timeout;
            if (rt_io_submit_call(recv_call, recv_done, a, f->fp, t)) {
                rt_io_park(res);
                return S_Block;
            }
            free(a);
        }
    }
    if (timeout >= 0) {
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(fd, &rs);
        struct timeval tv = {timeout / 1000, (timeout % 1000) * 1000};
        if (select(fd + 1, &rs, NULL, NULL, &tv) <= 0) {
            return S_Fail;
        }
    }
    char buf[65536];
    struct sockaddr_storage sa;
    socklen_t sl = sizeof sa;
    ssize_t n = recvfrom(fd, buf, sizeof buf, 0, (struct sockaddr *)&sa, &sl);
    if (n < 0) {
        rt_set_syserr(errno);
        return S_Fail;
    }
    char host[NI_MAXHOST], serv[NI_MAXSERV], addr[NI_MAXHOST + NI_MAXSERV + 2];
    if (getnameinfo((struct sockaddr *)&sa, sl, host, sizeof host, serv, sizeof serv,
                    NI_NUMERICHOST | NI_NUMERICSERV) != 0) {
        strcpy(host, "?"), strcpy(serv, "0");
    }
    snprintf(addr, sizeof addr, "%s:%s", host, serv);
    Record *r = rt_mkrec(&msg_rt);
    *res = mkptr(D_Record, r);
    r->fields[0] = rt_cstr(addr);
    r->fields[1] = rt_strdup(buf, (word)n);
    return S_Ret;
}

/* a helper made thread t's connection (fd), or failed (err): its file */
void
rt_sock_finish(void *t, int ok, int fd, int status, int err)
{
    Desc *d = rt_io_dest(t); /* the name, kept there by rt_sock_open */
    if (!ok) {
        rt_io_finish_int(t, 0, 0, err);
        return;
    }
    File *f = rt_socket_file(fd, *d, status);
    if (status & Fs_Udp) {
        f->status |= Fs_Udp;
    }
    *d = mkptr(D_File, f);
    rt_io_finish_val(t, d);
}

/* name's addresses, by getaddrinfo: the canonical name and the addresses
 * joined by commas (malloc'd); 0 if the look-up failed.  Pure C, so a
 * helper can run it */
int
rt_host_lookup(const char *name, int fam, char **canon, char **ips, size_t *lenp)
{
    struct addrinfo hints, *ai, *p;
    size_t cap = 64, len = 0;
    char *buf;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = fam;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_CANONNAME;
    if (getaddrinfo(name, NULL, &hints, &ai) != 0) {
        return 0;
    }
    for (p = ai; p; p = p->ai_next) {
        cap += INET6_ADDRSTRLEN + 1;
    }
    buf = malloc(cap);
    *canon = strdup(ai->ai_canonname ? ai->ai_canonname : name);
    if (!buf || !*canon) {
        rt_fatal("out of memory (gethost)");
    }
    buf[0] = 0;
    for (p = ai; p; p = p->ai_next) {
        char ip[INET6_ADDRSTRLEN];
        void *a = p->ai_family == AF_INET ? (void *)&((struct sockaddr_in *)p->ai_addr)->sin_addr
                                          : (void *)&((struct sockaddr_in6 *)p->ai_addr)->sin6_addr;
        if (!inet_ntop(p->ai_family, a, ip, sizeof ip)) {
            continue;
        }
        len += (size_t)snprintf(buf + len, cap - len, "%s%s", len ? "," : "", ip);
    }
    freeaddrinfo(ai);
    *ips = buf;
    *lenp = len;
    return 1;
}

/* gethost()'s record (on the main thread) */
static Desc
hostent(const char *canon, const char *name, const char *ips, size_t len)
{
    Record *r = rt_mkrec(&he_rt);
    Desc d = mkptr(D_Record, r);
    r->fields[0] = rt_cstr(canon);
    r->fields[1] = rt_cstr(name);
    r->fields[2] = rt_strdup(ips, (word)len);
    return d;
}

/* a helper looked up thread t's host */
void
rt_gethost_finish(void *t, int ok, const char *canon, const char *name, const char *ips, size_t len, int err)
{
    Desc *d = rt_io_dest(t);
    (void)err;
    if (!ok) {
        rt_io_finish_int(t, 0, 0, EHOSTUNREACH);
        return;
    }
    *d = hostent(canon, name, ips, len);
    rt_io_finish_val(t, d);
}

FUNC(gethost)
{
    UNUSED;
    Desc *h = ARG(0);
    if (!Qual(*h) && Type(*h) == T_File) {
        File *f = h->v.p;
        if (!(f->status & Fs_Socket)) {
            rt_error(103, h);
        }
        struct sockaddr_storage sa;
        socklen_t sl = sizeof sa;
        char host[NI_MAXHOST], serv[NI_MAXSERV], b[NI_MAXHOST + NI_MAXSERV + 2];
        if (getsockname(f->fd, (struct sockaddr *)&sa, &sl) != 0 ||
            getnameinfo((struct sockaddr *)&sa, sl, host, sizeof host, serv, sizeof serv,
                        NI_NUMERICHOST | NI_NUMERICSERV) != 0) {
            return S_Fail;
        }
        snprintf(b, sizeof b, "%s:%s", host, serv);
        *res = rt_cstr(b);
        return S_Ret;
    }
    char hn[256];
    char *name;
    if (IsNull(*h)) {
        gethostname(hn, sizeof hn);
        hn[255] = 0;
        name = hn;
    } else if (Qual(*h)) {
        name = rt_cname(h);
    } else {
        rt_error(103, h);
    }
    int fam = AF_INET;
    if (!ISNULLARG(1)) {
        char *fs = rt_cname(&argv[1]);
        if (!strcmp(fs, "ipv6")) {
            fam = AF_INET6;
        } else if (!strcmp(fs, "ip")) {
            fam = AF_UNSPEC;
        }
    }
    /* with threads, the look-up is a helper's; the thread waits */
    void *t = rt_io_waiter();
    if (t && rt_io_submit_net(IO_GETHOST, -1, NULL, name, 0, fam, 0, t)) {
        rt_io_park(res);
        return S_Block;
    }
    char *canon, *ips;
    size_t len;
    if (!rt_host_lookup(name, fam, &canon, &ips, &len)) {
        rt_set_syserr(EHOSTUNREACH);
        return S_Fail;
    }
    *res = hostent(canon, name, ips, len);
    free(canon);
    free(ips);
    return S_Ret;
}

FUNC(getserv)
{
    UNUSED;
    Desc *s = ARG(0);
    char *proto = ISNULLARG(1) ? NULL : rt_cname(&argv[1]);
    if (proto && !getprotobyname(proto)) {
        rt_error(1047, &argv[1]);
    }
    struct servent *se;
    if (IsNull(*s)) {
        se = getservent();
    } else if (Qual(*s)) {
        se = getservbyname(rt_cname(s), proto);
    } else if (IsInt(*s)) {
        se = getservbyport(htons((uint16_t)s->v.i), proto);
    } else {
        rt_error(170, s);
    }
    if (!se) {
        return S_Fail;
    }
    Record *r = rt_mkrec(&se_rt);
    *res = mkptr(D_Record, r);
    r->fields[0] = rt_cstr(se->s_name);
    r->fields[1] = joinstrs(se->s_aliases);
    r->fields[2] = mkint(ntohs((uint16_t)se->s_port));
    r->fields[3] = rt_cstr(se->s_proto);
    return S_Ret;
}

/* ---------------------------------------------------------------------
 * Keyboard functions (Icon's getch, getche, kbhit).
 */
static int
rawchar(int echo, int wait)
{
    int fd = 0;
    struct termios old, raw;
    int tty = tcgetattr(fd, &old) == 0;
    if (tty) {
        raw = old;
        raw.c_lflag &= ~(tcflag_t)(ICANON | (echo ? 0 : ECHO));
        raw.c_cc[VMIN] = wait ? 1 : 0;
        raw.c_cc[VTIME] = 0;
        tcsetattr(fd, TCSANOW, &raw);
    }
    unsigned char c;
    fflush(stdout);
    ssize_t n = read(fd, &c, 1);
    if (tty) {
        tcsetattr(fd, TCSANOW, &old);
    }
    return n == 1 ? c : -1;
}

FUNC(getch)
{
    UNUSED;
    int c = rawchar(0, 1);
    if (c < 0) {
        return S_Fail;
    }
    char b = (char)c;
    *res = rt_strdup(&b, 1);
    return S_Ret;
}

FUNC(getche)
{
    UNUSED;
    int c = rawchar(1, 1);
    if (c < 0) {
        return S_Fail;
    }
    char b = (char)c;
    *res = rt_strdup(&b, 1);
    return S_Ret;
}

FUNC(kbhit)
{
    UNUSED;
    fd_set rs;
    FD_ZERO(&rs);
    FD_SET(0, &rs);
    struct timeval tv = {0, 0};
    if (select(1, &rs, NULL, NULL, &tv) <= 0) {
        return S_Fail;
    }
    *res = nulldesc;
    return S_Ret;
}

/* ---------------------------------------------------------------------
 * Miscellany.
 */
FUNC(atanh)
{
    UNUSED;
    double x;
    if (!cnv_real(ARG(0), &x)) {
        rt_error(102, ARG(0));
    }
    double r = atanh(x);
    if (isnan(r) || isinf(r)) {
        rt_error(205, ARG(0));
    }
    *res = mkreal(r);
    return S_Ret;
}

/* send(addr, msg) and receive(f, timeout): UDP datagrams (the thread
 * forms with a null address are in rt_thread.c) */
extern int rt_thread_send(Desc *res, int nargs, Desc *argv);
extern int rt_thread_receive(Desc *res, int nargs, Desc *argv);

FUNC(send)
{
    UNUSED;
    if (!Qual(*ARG(0))) {
        return rt_thread_send(res, nargs, argv);
    }
    return rt_udp_send(res, nargs, argv);
}

FUNC(receive)
{
    UNUSED;
    Desc *fa = ARG(0);
    if (IsNull(*fa) || (!Qual(*fa) && Type(*fa) == T_Coexpr)) {
        return rt_thread_receive(res, nargs, argv);
    }
    File *f = getfile(fa);
    if (!(f->status & Fs_Socket)) {
        rt_error(171, fa);
    }
    return rt_udp_receive(res, f, ISNULLARG(1) ? -1 : get_int(&argv[1]));
}

/* the time slice of Unicon threads (rt_thread.ticn): every 10ms of CPU
 * time the next safe point may switch threads */
extern volatile int rt_preempt;
extern volatile int rt_gc_pending;
static void
tick(int sig)
{
    (void)sig;
    rt_preempt = 1;
    rt_gc_pending = 1;
}

void
rt_timeslice(int on)
{
    /* with helper threads, a timer thread (rt_helper.c): no signal to
     * interrupt system calls */
    if (rt_timer_thread(on)) {
        return;
    }
    struct itimerval it;
    memset(&it, 0, sizeof it);
    if (on) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = tick;
        sa.sa_flags = SA_RESTART;
        sigaction(SIGVTALRM, &sa, NULL);
        it.it_interval.tv_usec = it.it_value.tv_usec = 10000;
    }
    setitimer(ITIMER_VIRTUAL, &it, NULL);
}
