/*
 * rt_dbm.c -- Unicon's DBM database files, stored with LMDB (OpenLDAP's
 * Lightning memory-mapped database, under its BSD-style license):
 * open(name, "d"/"dr"/"dw"), d[key] (a trapped variable: a fetch on
 * dereference, a store on assignment), *d, key(d), !d, insert, delete,
 * member and fetch.
 *
 * As with ndbm, a database is two files: name.pag holds the data and
 * name.dir marks it.  Also like ndbm, there is no locking unless the
 * open asks for "lock=yes" (LMDB's lock file is then name.pag-lock).
 * Each operation is its own transaction; writes
 * are not synced to disk until close() or exit, as with ndbm.  Keys are
 * 1 to 511 bytes (LMDB's limit); a store of any other key fails.
 */
#include "rt.h"
#include <lmdb.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>

extern word k_errno;

typedef struct {
    MDB_env *env;
    MDB_dbi dbi;
    int rdonly;
} Db;

static Db *
getdb(File *f)
{
    if (!(f->status & Fs_Dbm) || !f->aux) {
        Desc d = mkptr(D_File, f);
        rt_error(190, &d);
    }
    return f->aux;
}

static MDB_val
keyof(const Desc *k, Desc *keep)
{
    if (!cnv_str(k, keep)) {
        rt_error(103, k);
    }
    MDB_val v = {(size_t)StrLen(*keep), StrLoc(*keep)};
    return v;
}

static int
validkey(const MDB_val *k)
{
    return k->mv_size > 0 && k->mv_size <= 511;
}

/* open(name, mode, [timeout | "lock=yes|no"]): "d" alone is read/write */
int
rt_dbm_open(Desc name, const char *mode, int nargs, Desc *argv, Desc *res)
{
    int r = 0, w = 0, lock = 0;
    for (const char *m = mode; *m; m++) {
        if (*m == 'r' || *m == 'R') {
            r = 1;
        } else if (*m == 'w' || *m == 'W') {
            w = 1;
        }
    }
    int rdonly = r && !w;
    int st = Fs_Dbm | (rdonly ? Fs_Read : w && !r ? Fs_Write
                                                  : Fs_Read | Fs_Write);
    for (int i = 2; i < nargs; i++) {
        Desc *a = &argv[i];
        if (IsNull(*a) || (i == 2 && IsInt(*a))) {
            continue;
        }
        Desc s;
        if (!cnv_str(a, &s)) {
            rt_error(103, a);
        }
        if (StrLen(s) == 8 && memcmp(StrLoc(s), "lock=yes", 8) == 0) {
            lock = 1;
        } else if (!(StrLen(s) == 7 && memcmp(StrLoc(s), "lock=no", 7) == 0)) {
            return S_Fail;
        }
    }
    MDB_env *env;
    if (mdb_env_create(&env) != 0) {
        return S_Fail;
    }
    mdb_env_set_mapsize(env, (size_t)1 << 30); /* the most it may grow to */
    unsigned flags = MDB_NOSUBDIR | MDB_NOSYNC | MDB_NOTLS | (rdonly ? MDB_RDONLY : 0) |
                     (lock ? 0 : MDB_NOLOCK);
    const char *base = rt_cname(&name);
    size_t n = strlen(base);
    char *path = malloc(n + 5);
    memcpy(path, base, n);
    memcpy(path + n, ".pag", 5);
    int rc = mdb_env_open(env, path, flags, 0666);
    if (rc == 0 && !rdonly) {
        /* the ndbm-style companion file */
        memcpy(path + n, ".dir", 5);
        int fd = open(path, O_WRONLY | O_CREAT, 0666);
        if (fd >= 0) {
            close(fd);
        }
    }
    free(path);
    MDB_txn *t;
    MDB_dbi dbi;
    if (rc == 0) {
        rc = mdb_txn_begin(env, NULL, rdonly ? MDB_RDONLY : 0, &t);
    }
    if (rc == 0) {
        rc = mdb_dbi_open(t, NULL, 0, &dbi);
        if (rc == 0) {
            rc = mdb_txn_commit(t);
        } else {
            mdb_txn_abort(t);
        }
    }
    if (rc != 0) {
        if (rc > 0) {
            rt_set_syserr(rc);
        }
        mdb_env_close(env);
        return S_Fail;
    }
    Db *db = malloc(sizeof *db);
    db->env = env;
    db->dbi = dbi;
    db->rdonly = rdonly;
    File *f = rt_file_new(NULL, name, st);
    f->aux = db;
    *res = mkptr(D_File, f);
    return S_Ret;
}

int
rt_dbm_close(File *f)
{
    Db *db = f->aux;
    if (db) {
        if (!db->rdonly) {
            mdb_env_sync(db->env, 1);
        }
        mdb_env_close(db->env);
        free(db);
    }
    f->aux = NULL;
    return S_Ret;
}

/* the value of key k, as a string in out; 0 if there is none */
static int
get(Db *db, MDB_val *k, Desc *out)
{
    if (!validkey(k)) {
        return 0;
    }
    MDB_txn *t;
    MDB_val v;
    if (mdb_txn_begin(db->env, NULL, MDB_RDONLY, &t) != 0) {
        return 0;
    }
    int found = mdb_get(t, db->dbi, k, &v) == 0;
    if (found && out) {
        *out = rt_strdup(v.mv_data, (word)v.mv_size);
    }
    mdb_txn_abort(t);
    return found;
}

/* d[k]: dereference (&null for a missing key) */
void
rt_dbm_deref(File *f, const Desc *k, Desc *out)
{
    Desc keep;
    MDB_val key = keyof(k, &keep);
    if (!get(getdb(f), &key, out)) {
        *out = nulldesc;
    }
}

/* run a write: put (v non-null) or delete; the map grows when full */
static int
write1(Db *db, MDB_val *k, MDB_val *v)
{
    if (db->rdonly || !validkey(k)) {
        return 0;
    }
    for (;;) {
        MDB_txn *t;
        int rc = mdb_txn_begin(db->env, NULL, 0, &t);
        if (rc == 0) {
            rc = v ? mdb_put(t, db->dbi, k, v, 0) : mdb_del(t, db->dbi, k, NULL);
            if (rc == 0) {
                rc = mdb_txn_commit(t);
            } else {
                mdb_txn_abort(t);
            }
        }
        if (rc == MDB_MAP_FULL) {
            MDB_envinfo info;
            mdb_env_info(db->env, &info);
            if (mdb_env_set_mapsize(db->env, info.me_mapsize * 2) == 0) {
                continue;
            }
        }
        return rc == 0;
    }
}

int
rt_dbm_store(File *f, const Desc *k, const Desc *v)
{
    Desc kk, vv;
    MDB_val key = keyof(k, &kk);
    if (!cnv_str(v, &vv)) {
        rt_error(103, v);
    }
    MDB_val val = {(size_t)StrLen(vv), StrLoc(vv)};
    return write1(getdb(f), &key, &val) ? S_Ret : S_Fail;
}

int
rt_dbm_fetch(File *f, const Desc *k, Desc *out)
{
    Desc keep;
    MDB_val key = keyof(k, &keep);
    return get(getdb(f), &key, out) ? S_Ret : S_Fail;
}

int
rt_dbm_member(File *f, const Desc *k)
{
    Desc keep;
    MDB_val key = keyof(k, &keep);
    return get(getdb(f), &key, NULL) ? S_Ret : S_Fail;
}

void
rt_dbm_delete(File *f, const Desc *k)
{
    Desc keep;
    MDB_val key = keyof(k, &keep);
    write1(getdb(f), &key, NULL);
}

word
rt_dbm_size(File *f)
{
    Db *db = getdb(f);
    MDB_txn *t;
    MDB_stat s;
    if (mdb_txn_begin(db->env, NULL, MDB_RDONLY, &t) != 0) {
        return 0;
    }
    word n = mdb_stat(t, db->dbi, &s) == 0 ? (word)s.ms_entries : 0;
    mdb_txn_abort(t);
    return n;
}

/* the keys (values = 0) or the values (values = 1), as a list */
List *
rt_dbm_list(File *f, int values)
{
    Db *db = getdb(f);
    List *l = list_new(0, NULL);
    Desc ld = mkptr(D_List, l);
    rt_pushroot(&ld);
    MDB_txn *t;
    MDB_cursor *c;
    MDB_val k, v;
    if (mdb_txn_begin(db->env, NULL, MDB_RDONLY, &t) == 0) {
        if (mdb_cursor_open(t, db->dbi, &c) == 0) {
            for (int rc = mdb_cursor_get(c, &k, &v, MDB_FIRST); rc == 0;
                 rc = mdb_cursor_get(c, &k, &v, MDB_NEXT)) {
                /* (the strings are copied before the next allocation can
                 * collect: LMDB's memory is not the heap) */
                Desc d = values ? rt_strdup(v.mv_data, (word)v.mv_size)
                                : rt_strdup(k.mv_data, (word)k.mv_size);
                list_put(l, &d);
            }
            mdb_cursor_close(c);
        }
        mdb_txn_abort(t);
    }
    rt_poproots(1);
    return l;
}
