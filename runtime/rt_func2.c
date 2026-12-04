/*
 * rt_func2.c -- stat(): Unicon's POSIX file information.  (The other
 * functions once here are in typed Icon: rt_fn2.ticn.)
 */
#include "rt.h"
#include <errno.h>
#include <unistd.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <pwd.h>
#include <grp.h>

#define ARG(i) ((i) < nargs ? &argv[i] : (Desc *)&nulldesc)
#define FUNC(name) \
   static int f_##name(Desc *res, int nargs, Desc *argv, Desc *site); \
   Proc bi_##name = { T_Proc, P_Builtin, -1, 0, 0, 0, 0, NULL, f_##name, NULL, \
                      { sizeof(#name) - 1, { .s = (char *)#name } }, NULL, NULL, 0, NULL }; \
   static int f_##name(Desc *res, int nargs, Desc *argv, Desc *site)
#define UNUSED (void)site; (void)nargs; (void)argv

/* ---------------------------------------------------------------------
 * stat(f): Unicon's POSIX file information, as a posix_stat record
 */
static Desc st_fnames[] = {
  {3,     {.s = "dev"}},
  {3,     {.s = "ino"}},
  {4,    {.s = "mode"}},
  {5,   {.s = "nlink"}},
  {3,     {.s = "uid"}},
  {3,     {.s = "gid"}},
  {4,    {.s = "rdev"}},
  {4,    {.s = "size"}},
  {5,   {.s = "atime"}},
  {5,   {.s = "mtime"}},
  {5,   {.s = "ctime"}},
  {7, {.s = "blksize"}},
  {6,  {.s = "blocks"}},
  {7, {.s = "symlink"}}
};
static RecType st_rt = {
  0, 14, 0, NULL, {10, {.s = "posix_stat"}},
      st_fnames
};

static void
mode_string(mode_t m, char *b)
{
    strcpy(b, "----------");
    b[0] = S_ISLNK(m) ? 'l' : S_ISREG(m)  ? '-'
                            : S_ISDIR(m)  ? 'd'
                            : S_ISCHR(m)  ? 'c'
                            : S_ISBLK(m)  ? 'b'
                            : S_ISFIFO(m) ? '|'
                            : S_ISSOCK(m) ? 's'
                                          : '-';
    const char *rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; i++) {
        if (m & (0400 >> i)) {
            b[i + 1] = rwx[i];
        }
    }
    if (m & S_ISUID) {
        b[3] = b[3] == 'x' ? 's' : 'S';
    }
    if (m & S_ISGID) {
        b[6] = b[6] == 'x' ? 's' : 'S';
    }
    if (m & S_ISVTX) {
        b[9] = b[9] == 'x' ? 't' : 'T';
    }
    b[10] = 0;
}

void
rt_stat_record(struct stat *sb, Desc *res, const char *linkname)
{
    Record *rec = rt_mkrec(&st_rt);
    *res = mkptr(D_Record, rec);
    char mb[16];
    mode_string(sb->st_mode, mb);
    Desc *v = rec->fields;
    v[0] = mkint((word)sb->st_dev);
    v[1] = mkint((word)sb->st_ino);
    v[2] = rt_strdup(mb, 10);
    v[3] = mkint((word)sb->st_nlink);
    {
        /* owner and group by name, as Unicon's stat2rec */
        char nb[24];
        struct passwd *pw = getpwuid(sb->st_uid);
        if (!pw) {
            snprintf(nb, sizeof nb, "%d", (int)sb->st_uid);
        }
        v[4] = rt_cstr(pw ? pw->pw_name : nb);
        struct group *gr = getgrgid(sb->st_gid);
        if (!gr) {
            snprintf(nb, sizeof nb, "%d", (int)sb->st_gid);
        }
        v[5] = rt_cstr(gr ? gr->gr_name : nb);
    }
    v[6] = mkint((word)sb->st_rdev);
    v[7] = mkint((word)sb->st_size);
    v[8] = mkint((word)sb->st_atime);
    v[9] = mkint((word)sb->st_mtime);
    v[10] = mkint((word)sb->st_ctime);
    v[11] = mkint((word)sb->st_blksize);
    v[12] = mkint((word)sb->st_blocks);
    v[13] = linkname ? rt_strdup(linkname, (word)strlen(linkname)) : nulldesc;
}

FUNC(stat)
{
    UNUSED;
    struct stat sb;
    Desc *a = ARG(0);
    int r;
    char lb[4096];
    const char *ln = NULL;
    extern word k_errno;
    k_errno = 0;
    if (!Qual(*a) && Type(*a) == T_File) {
        File *f = a->v.p;
        int fd = rt_file_fd(f);
        if (fd < 0) {
            return S_Fail;
        }
        r = fstat(fd, &sb);
    } else {
        char *n = rt_cname(a);
        r = lstat(n, &sb);
        if (r == 0 && S_ISLNK(sb.st_mode)) {
            ssize_t k = readlink(n, lb, sizeof lb - 1);
            if (k >= 0) {
                lb[k] = 0;
                ln = lb;
            } /* Unicon reports the link itself */
        }
    }
    if (r != 0) {
        rt_set_syserr(errno);
        return S_Fail;
    }
    rt_stat_record(&sb, res, ln);
    return S_Ret;
}
