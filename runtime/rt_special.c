/*
 * rt_special.c -- dispatch for Unicon's special files: sockets, windows,
 * DBM databases, messaging (HTTP) connections and ODBC handles.
 */
#include "rt.h"
#include <errno.h>
#include <unistd.h>

extern word k_errno;

/* each kind lives in its own module; a module that is not built
 * provides these weak defaults */
__attribute__((weak)) int
rt_window_open(Desc name, const char *mode, int nargs, Desc *argv, Desc *res)
{
    (void)name;
    (void)mode;
    (void)nargs;
    (void)argv;
    (void)res;
    return S_Fail;
}
__attribute__((weak)) void
rt_window_write(File *f, const char *s, word n)
{
    (void)f;
    (void)s;
    (void)n;
}
__attribute__((weak)) int
rt_window_read(File *f, word n, int line, Desc *out)
{
    (void)f;
    (void)n;
    (void)line;
    (void)out;
    return 0;
}
__attribute__((weak)) int
rt_window_close(File *f)
{
    (void)f;
    return S_Ret;
}
__attribute__((weak)) void
rt_window_flush(File *f)
{
    (void)f;
}
__attribute__((weak)) int
rt_window_pending(File *f)
{
    (void)f;
    return 0;
}
extern int rt_dbm_open(Desc name, const char *mode, int nargs, Desc *argv, Desc *res);
extern int rt_dbm_close(File *f);
extern int rt_msg_open(Desc name, const char *mode, int nargs, Desc *argv, Desc *res);
extern int rt_msg_read(File *f, word n, int line, Desc *out);
extern void rt_msg_write(File *f, const char *s, word n);
extern int rt_msg_close(File *f, Desc *res);
extern int rt_odbc_open(Desc name, const char *mode, int nargs, Desc *argv, Desc *res);
extern int rt_odbc_close(File *f, Desc *res);

int
rt_special_open(Desc name, const char *mode, int nargs, Desc *argv, Desc *res)
{
    for (const char *m = mode; *m; m++) {
        switch (*m) {
            case 'g':
            case 'G':
            case 'x':
            case 'X':
                return rt_window_open(name, mode, nargs, argv, res);
            case 'd':
            case 'D':
                return rt_dbm_open(name, mode, nargs, argv, res);
            case 'm':
            case 'M':
                return rt_msg_open(name, mode, nargs, argv, res);
            case 'o':
            case 'O':
                return rt_odbc_open(name, mode, nargs, argv, res);
        }
    }
    rt_error(209, &name);
}

void
rt_special_write(File *f, const char *s, word n)
{
    if (f->status & Fs_Window) {
        rt_window_write(f, s, n);
        return;
    }
    if (f->status & Fs_Messaging) {
        rt_msg_write(f, s, n);
        return;
    }
    if (f->status & Fs_Socket) {
        while (n > 0) {
            ssize_t w = write(f->fd, s, (size_t)n);
            if (w < 0) {
                if (errno == EINTR) {
                    continue;
                }
                rt_set_syserr(errno);
                Desc d = mkptr(D_File, f);
                rt_error(214, &d);
            }
            s += w;
            n -= w;
        }
    }
}

int
rt_special_readline(File *f, Desc *out)
{
    if (f->status & Fs_Window) {
        return rt_window_read(f, 0, 1, out);
    }
    if (f->status & Fs_Messaging) {
        return rt_msg_read(f, 0, 1, out);
    }
    Desc d = mkptr(D_File, f);
    rt_error(174, &d);
}

int
rt_special_reads(File *f, word n, Desc *out)
{
    if (f->status & Fs_Window) {
        return rt_window_read(f, n, 0, out);
    }
    if (f->status & Fs_Messaging) {
        return rt_msg_read(f, n, 0, out);
    }
    Desc d = mkptr(D_File, f);
    rt_error(174, &d);
}

int
rt_special_close(File *f, Desc *res)
{
    int r = S_Ret;
    *res = nulldesc;
    if (f->status & Fs_Window) {
        r = rt_window_close(f);
    } else if (f->status & Fs_Dbm) {
        r = rt_dbm_close(f);
    } else if (f->status & Fs_Messaging) {
        r = rt_msg_close(f, res);
    } else if (f->status & Fs_ODBC) {
        r = rt_odbc_close(f, res);
    }
    f->status = 0;
    return r;
}

__attribute__((weak)) int
rt_thread_send(Desc *res, int nargs, Desc *argv)
{
    (void)res;
    (void)nargs;
    (void)argv;
    rt_error(183, NULL);
}
__attribute__((weak)) int
rt_thread_receive(Desc *res, int nargs, Desc *argv)
{
    (void)res;
    (void)nargs;
    (void)argv;
    rt_error(183, NULL);
}

/* the monitoring keywords, when no program is being monitored */
__attribute__((weak)) int
rt_event_keyword(const char *kn, Desc *res)
{
    (void)kn;
    *res = nulldesc;
    return S_Ret;
}

/* for typed Icon, which passes descriptors by address */
int
rt_special_open_p(const Desc *name, const char *mode, int nargs, Desc *argv, Desc *res)
{
    return rt_special_open(*name, mode, nargs, argv, res);
}

extern int rt_sock_open(Desc name, const char *mode, word timeout, Desc *res);
int
rt_sock_open_p(const Desc *name, const char *mode, word timeout, Desc *res)
{
    return rt_sock_open(*name, mode, timeout, res);
}

/* a window system's own color names (X11: XParseColor), for parsecolor()
 * in rt_color.ticn */
__attribute__((weak)) int
nativecolor(void *w, char *s, long *r, long *g, long *b)
{
    (void)w;
    (void)s;
    (void)r;
    (void)g;
    (void)b;
    return 0;
}
