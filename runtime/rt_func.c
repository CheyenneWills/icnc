/*
 * rt_func.c -- C helpers for the I/O functions (rt_io.ticn): a line from a
 * C stream (getc's inlined buffer access), directory entries, the
 * directory test and wait statuses; and checks of rt.h's layouts.
 */
#include "rt.h"
#include "version.h"
#include "errjump.h"
#include <stdlib.h>
#include <time.h>

/* icnc's version, kept in every compiled program ("strings prog") */
__attribute__((used)) const char icnc_version[] = "icnc version " ICNC_VERSION;

/*
 * &error: compiled code sets rt_errbuf on entry to each step (icnc.icn,
 * ERRJUMP), and rt_error (rt_main.ticn) converts an error to failure by
 * jumping back through rt_error_jump.  builtin: LLVM's sjlj intrinsics,
 * whose buffer is five words; libc: _setjmp and _longjmp.
 */
#ifdef ICNC_ERRJUMP_LIBC
# include <setjmp.h>
jmp_buf rt_errbuf;
__attribute__((noreturn)) void
rt_error_jump(void)
{
    _longjmp(rt_errbuf, 1);
}
#else
void *rt_errbuf[5];
__attribute__((noreturn)) void
rt_error_jump(void)
{
    __builtin_longjmp(rt_errbuf, 1);
}
#endif
const word rt_errbuf_size = sizeof(rt_errbuf);

/* sort n words (the places of string descriptors, rt_str.ticn) */
static int
cmp_words(const void *a, const void *b)
{
    uword x = *(const uword *)a, y = *(const uword *)b;
    return x < y ? -1 : x > y;
}

void
rt_sort_words(uword *a, uword n)
{
    qsort(a, (size_t)n, sizeof(uword), cmp_words);
}

/* processor time used, in microseconds (the collector's statistics) */
word
rt_cpu_usec(void)
{
    return (word)((double)clock() * 1e6 / CLOCKS_PER_SEC);
}

/* the text of &version (rt_keyword.ticn), in Icon's form */
const char *rt_version_text = "Icon/LLVM stackless compiler (icnc), Version " ICNC_VERSION_NUMBER;

#include <errno.h>
#include <stdlib.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>

/* the layouts compiled code and typed Icon depend on */
_Static_assert(offsetof(Frame, rp) == FRAME_RP_OFF, "frame layout");
_Static_assert(offsetof(Frame, sig) == FRAME_SIG_OFF, "frame layout");
_Static_assert(offsetof(Frame, caller) == 16, "frame caller layout");
_Static_assert(offsetof(Frame, retdest) == 32, "frame retdest layout");
_Static_assert(offsetof(Frame, line) == FRAME_LINE_OFF, "frame layout");
_Static_assert(offsetof(Frame, slots) == FRAME_SLOTS_OFF, "frame layout");
_Static_assert(offsetof(Proc, kind) == 8, "proc kind layout");
_Static_assert(offsetof(Proc, nparam) == 12, "proc nparam layout");
_Static_assert(offsetof(Proc, nstatics) == 88, "proc nstatics layout");
_Static_assert(offsetof(Proc, statics) == 96, "proc statics layout");
_Static_assert(sizeof(StaticVar) == 24, "staticvar layout");
_Static_assert(offsetof(Record, rt) == 16, "record rt layout");
_Static_assert(offsetof(Record, fields) == 24, "record fields layout");
_Static_assert(offsetof(List, size) == 8, "list size layout (Icon b_list)");
_Static_assert(offsetof(File, status) == 16 && offsetof(File, name) == 24, "file layout (Icon b_file)");
_Static_assert(offsetof(List, head) == 24, "list head layout");
_Static_assert(offsetof(Lelem, next) == 8, "lelem next layout");
_Static_assert(offsetof(Lelem, nslots) == 24, "lelem nslots layout");
_Static_assert(offsetof(Lelem, first) == 32, "lelem first layout");
_Static_assert(offsetof(Lelem, nused) == 40, "lelem nused layout");
_Static_assert(offsetof(Lelem, slots) == 48, "lelem slots layout");
_Static_assert(offsetof(Cset, bits) == 16, "cset bits layout");
_Static_assert(sizeof(Desc) == 16, "descriptor size");

/* the next entry of a directory opened for reading, at most n bytes of it */
int
rt_dir_next(File *f, Desc *out, word n)
{
    struct dirent *e = f->fp ? readdir((DIR *)f->fp) : NULL;
    if (!e) {
        return 0;
    }
    word len = (word)strlen(e->d_name);
    *out = rt_strdup(e->d_name, len < n ? len : n);
    return 1;
}

int
rt_isdir(const char *name)
{
    struct stat sb;
    return stat(name, &sb) == 0 && S_ISDIR(sb.st_mode);
}

/* Unicon's &errortext is a stored string (rt_keyword.ticn): a run-time
 * error converted to failure stores its message, a failed system call the
 * system's (with &errno), open() "Success" as it starts (set_syserrortext(0)
 * in Unicon), errorclear() "".  Shown when &errornumber or &errno is set */
const char *rt_errtext = "";
static char syserr_text[256];

/* a system call failed with error e (0: open() resets): &errno and the text */
void
rt_set_syserr(int e)
{
    k_errno = e;
    if (e == 0) {
        rt_errtext = "Success";
    } else {
        snprintf(syserr_text, sizeof syserr_text, "%s", strerror(e));
        rt_errtext = syserr_text;
    }
}

/* the text of run-time error n, or "" (errorclear) */
void
rt_errtext_num(int n)
{
    extern char *rt_errmsg(int);
    rt_errtext = n ? rt_errmsg(n) : "";
}

/* errno, for typed Icon (errno is a macro, which typed Icon cannot use
 * portably) */
int
rt_errno(void)
{
    return errno;
}

void
rt_errno_clear(void)
{
    errno = 0;
}

/* the result of system() (op IO_SYSTEM) or of close() of a pipe
 * (IO_PCLOSE) from the command's wait status st.  close(): the exit
 * status's byte, 0 when the command was killed, in Icon and Unicon alike.
 * [dialect] system(): Icon 9.5 gives the wait status itself (exit 6 is
 * 1536), Unicon the exit status, or the status (the signal) when killed */
word
rt_proc_status(int op, int st)
{
    extern int icn_compat;
    if (op == IO_PCLOSE) {
        return (st >> 8) & 0xff;
    }
    if (icn_compat == DIALECT_ICON) {
        return st;
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : st;
}

extern int rt_special_readline(File *f, Desc *out);
#define SPECIAL_IN (Fs_Window | Fs_Dbm | Fs_Messaging | Fs_ODBC)

static char *str_grow(char *old, size_t used, size_t cap);

int
file_readline(File *f, Desc *out)
{
    if (!(f->status & Fs_Read)) {
        Desc d = mkptr(D_File, f);
        rt_error(212, &d);
    }
    if (f->status & Fs_Dir) {
        return rt_dir_next(f, out, (word)1 << 62);
    }
    if (f->status & SPECIAL_IN) {
        return rt_special_readline(f, out);
    }
    if (rt_io_stream(f)) { /* a pipe or socket: icnc's buffer (rt_helper.c) */
        return rt_stream_readline(f, out);
    }
    char *buf;
    size_t n;
    if (!rt_read_line(f->fp, f->status & Fs_Untrans, str_grow, &buf, &n)) {
        return 0;
    }
    *out = mkstr(buf, (word)n);
    return 1;
}

/* a line buffer's growth in string memory: a new buffer, the line so far
 * copied (the old one is garbage) */
static char *
str_grow(char *old, size_t used, size_t cap)
{
    char *nb = rt_str_alloc(cap);
    if (used > 0) {
        memcpy(nb, old, used);
    }
    return nb;
}

/*
 * Read a line from fp into a buffer that grow makes (grow(NULL, 0, cap)
 * for the first one, then grow(old, used, cap) to enlarge it): its bytes
 * in *buf and *len, without the line end; 0 at end of file.  In
 * translated mode \r\n and a lone \r also end a line.  Used by read()
 * directly (string memory) and by the helper threads (malloc, rt_helper.c).
 */
int
rt_read_line(FILE *fp, int untrans, char *(*grow)(char *, size_t, size_t), char **buf, size_t *len)
{
    size_t cap = 128, n = 0;
    char *b = grow(NULL, 0, cap);
    int c;
    while ((c = getc(fp)) != EOF && c != '\n') {
        if (c == '\r' && !untrans) {
            int d = getc(fp);
            if (d != '\n' && d != EOF) {
                ungetc(d, fp);
            }
            break;
        }
        if (n + 1 >= cap) {
            b = grow(b, n, cap * 2);
            cap *= 2;
        }
        b[n++] = (char)c;
    }
    *buf = b;
    *len = n;
    return !(c == EOF && n == 0);
}

/* a fresh copy of shared object path, for load() of a program that is
 * already loaded (dlopen would share its globals): the copy's name in
 * out, which is removed once loaded */
int
rt_temp_copy(const char *path, char *out, int n)
{
    FILE *in = fopen(path, "rb");
    if (!in) {
        return 0;
    }
    const char *tmp = getenv("TMPDIR");
    snprintf(out, (size_t)n, "%s/icnc-load.XXXXXX", tmp && *tmp ? tmp : "/tmp");
    int fd = mkstemp(out);
    if (fd < 0) {
        fclose(in);
        return 0;
    }
    char buf[65536];
    size_t k;
    int ok = 1;
    while ((k = fread(buf, 1, sizeof buf, in)) > 0) {
        if (write(fd, buf, k) != (ssize_t)k) {
            ok = 0;
            break;
        }
    }
    fclose(in);
    close(fd);
    if (!ok) {
        unlink(out);
    }
    return ok;
}
