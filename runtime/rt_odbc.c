/*
 * rt_odbc.c -- Unicon's SQL databases through ODBC, written from the
 * description in "Programming with Unicon" (SQL Databases) and its
 * reference appendix:
 *
 *    open(dsn, "o", [table,] user, password)   a connection
 *    sql(db, s)              run s; a query's rows become the selection
 *    fetch(db)               the next row: a record whose fields are the
 *                            selection's columns (fails at the end)
 *    fetch(db, column)       a column of the current row
 *    dbtables(db), dbcolumns(db, [table]), dbkeys(db, [table]),
 *    dbdriver(db), dbproduct(db), dblimits(db)
 *
 * unixODBC (libodbc) is loaded when a program first opens a database, so
 * programs that do not use SQL do not depend on it.  Column values are
 * integers, reals, strings or &null (SQL NULL), by their SQL types.
 */
#include "rt.h"
#include <stdlib.h>
#include <dlfcn.h>
#include <sql.h>
#include <sqlext.h>

#define ARG(i) ((i) < nargs ? &argv[i] : (Desc *)&nulldesc)
#define FUNC(name) \
   static int f_##name(Desc *res, int nargs, Desc *argv, Desc *site); \
   Proc bi_##name = { T_Proc, P_Builtin, -1, 0, 0, 0, 0, NULL, f_##name, NULL, \
                      { sizeof(#name) - 1, { .s = (char *)#name } }, NULL, NULL, 0, NULL }; \
   static int f_##name(Desc *res, int nargs, Desc *argv, Desc *site)
#define UNUSED (void)site; (void)nargs; (void)argv

extern word k_errno;
extern int f_constructor(Desc *res, int nargs, Desc *argv, Desc *site);

static struct {
    int loaded;
    SQLRETURN (*AllocHandle)(SQLSMALLINT, SQLHANDLE, SQLHANDLE *);
    SQLRETURN (*FreeHandle)(SQLSMALLINT, SQLHANDLE);
    SQLRETURN (*SetEnvAttr)(SQLHENV, SQLINTEGER, SQLPOINTER, SQLINTEGER);
    SQLRETURN (*Connect)(SQLHDBC, SQLCHAR *, SQLSMALLINT, SQLCHAR *, SQLSMALLINT, SQLCHAR *, SQLSMALLINT);
    SQLRETURN (*Disconnect)(SQLHDBC);
    SQLRETURN (*ExecDirect)(SQLHSTMT, SQLCHAR *, SQLINTEGER);
    SQLRETURN (*NumResultCols)(SQLHSTMT, SQLSMALLINT *);
    SQLRETURN (*DescribeCol)(SQLHSTMT, SQLUSMALLINT, SQLCHAR *, SQLSMALLINT, SQLSMALLINT *,
                             SQLSMALLINT *, SQLULEN *, SQLSMALLINT *, SQLSMALLINT *);
    SQLRETURN (*Fetch)(SQLHSTMT);
    SQLRETURN (*GetData)(SQLHSTMT, SQLUSMALLINT, SQLSMALLINT, SQLPOINTER, SQLLEN, SQLLEN *);
    SQLRETURN (*RowCount)(SQLHSTMT, SQLLEN *);
    SQLRETURN (*FreeStmt)(SQLHSTMT, SQLUSMALLINT);
    SQLRETURN (*Tables)(SQLHSTMT, SQLCHAR *, SQLSMALLINT, SQLCHAR *, SQLSMALLINT,
                        SQLCHAR *, SQLSMALLINT, SQLCHAR *, SQLSMALLINT);
    SQLRETURN (*Columns)(SQLHSTMT, SQLCHAR *, SQLSMALLINT, SQLCHAR *, SQLSMALLINT,
                         SQLCHAR *, SQLSMALLINT, SQLCHAR *, SQLSMALLINT);
    SQLRETURN (*PrimaryKeys)(SQLHSTMT, SQLCHAR *, SQLSMALLINT, SQLCHAR *, SQLSMALLINT,
                             SQLCHAR *, SQLSMALLINT);
    SQLRETURN (*GetInfo)(SQLHDBC, SQLUSMALLINT, SQLPOINTER, SQLSMALLINT, SQLSMALLINT *);
    SQLHENV env;
} odbc;

static int
odbc_load(void)
{
    if (odbc.loaded) {
        return odbc.loaded > 0;
    }
    odbc.loaded = -1;
    void *h = dlopen("libodbc.so.2", RTLD_NOW | RTLD_GLOBAL);
    if (!h) {
        h = dlopen("libodbc.so", RTLD_NOW | RTLD_GLOBAL);
    }
    if (!h) {
        return 0;
    }
#define SYM(f) if (!(*(void **)&odbc.f = dlsym(h, "SQL" #f))) return 0
    SYM(AllocHandle);
    SYM(FreeHandle);
    SYM(SetEnvAttr);
    SYM(Connect);
    SYM(Disconnect);
    SYM(ExecDirect);
    SYM(NumResultCols);
    SYM(DescribeCol);
    SYM(Fetch);
    SYM(GetData);
    SYM(RowCount);
    SYM(FreeStmt);
    SYM(Tables);
    SYM(Columns);
    SYM(PrimaryKeys);
    SYM(GetInfo);
#undef SYM
    if (!SQL_SUCCEEDED(odbc.AllocHandle(SQL_HANDLE_ENV, SQL_NULL_HANDLE, &odbc.env))) {
        return 0;
    }
    odbc.SetEnvAttr(odbc.env, SQL_ATTR_ODBC_VERSION, (SQLPOINTER)SQL_OV_ODBC3, 0);
    odbc.loaded = 1;
    return 1;
}

typedef struct Db {
    SQLHDBC dbc;
    SQLHSTMT stmt; /* the current selection, if any */
    int ncols;
    char **colname;
    SQLSMALLINT *coltype;
    Desc row;    /* the current row (a GC root: see db_rows) */
    char *table; /* the default table */
    char *dsn;
} Db;

/* the open databases: their current rows are GC roots */
static Db **open_dbs;
static int nopen, capopen;

static void
mark_rows(void (*mark)(const Desc *))
{
    for (int i = 0; i < nopen; i++) {
        mark(&open_dbs[i]->row);
    }
}

static File *
getdbfile(Desc *d)
{
    if (Qual(*d) || Type(*d) != T_File) {
        rt_error(1100, d);
    }
    return d->v.p;
}

static Db *
getdb(File *f)
{
    if (!(f->status & Fs_ODBC) || !f->aux) {
        Desc d = mkptr(D_File, f);
        rt_error(1100, &d);
    }
    rt_io_quiesce((FILE *)f->aux); /* a helper may have it (doc/threads.md stage 6) */
    return f->aux;
}

static char *
dupdesc(const Desc *d)
{
    Desc s;
    if (!cnv_str(d, &s)) {
        rt_error(103, d);
    }
    return strndup(StrLoc(s), (size_t)StrLen(s));
}

static void
endselect(Db *db)
{
    if (db->stmt) {
        odbc.FreeHandle(SQL_HANDLE_STMT, db->stmt);
        db->stmt = NULL;
    }
    for (int i = 0; i < db->ncols; i++) {
        free(db->colname[i]);
    }
    free(db->colname);
    free(db->coltype);
    db->colname = NULL;
    db->coltype = NULL;
    db->ncols = 0;
}

/* open(dsn, "o"): connect (a helper may run this); 1 if connected, else
 * db is freed */
typedef struct {
    Db *db;
    char *user, *pass;
} OpenArg;

static Desc register_db(Db *db, Desc name);

static int
connect_call(void *arg)
{
    OpenArg *a = arg;
    Db *db = a->db;
    int ok = SQL_SUCCEEDED(odbc.AllocHandle(SQL_HANDLE_DBC, odbc.env, &db->dbc)) &&
             SQL_SUCCEEDED(odbc.Connect(db->dbc, (SQLCHAR *)db->dsn, SQL_NTS, (SQLCHAR *)(a->user ? a->user : ""),
                                        SQL_NTS, (SQLCHAR *)(a->pass ? a->pass : ""), SQL_NTS));
    free(a->user);
    free(a->pass);
    if (!ok) {
        if (db->dbc) {
            odbc.FreeHandle(SQL_HANDLE_DBC, db->dbc);
        }
        free(db->dsn);
        free(db->table);
        free(db);
    }
    return ok;
}

static void
open_done(void *t, void *arg, int ok)
{
    OpenArg *a = arg;
    Db *db = a->db;
    free(a);
    if (!ok) {
        rt_io_finish_int(t, 0, 0, 0);
        return;
    }
    Desc *d = rt_io_dest(t); /* the name, kept there by rt_odbc_open */
    *d = register_db(db, *d);
    rt_io_finish_val(t, d);
}

int
rt_odbc_open(Desc name, const char *mode, int nargs, Desc *argv, Desc *res)
{
    (void)mode;
    if (!odbc_load()) {
        return S_Fail;
    }
    /* [table,] user, password */
    char *table = NULL, *user = NULL, *pass = NULL;
    int extra = nargs - 2;
    if (extra >= 3) {
        if (!IsNull(argv[2])) {
            table = dupdesc(&argv[2]);
        }
        if (!IsNull(argv[3])) {
            user = dupdesc(&argv[3]);
        }
        if (!IsNull(argv[4])) {
            pass = dupdesc(&argv[4]);
        }
    } else if (extra == 2) {
        if (!IsNull(argv[2])) {
            user = dupdesc(&argv[2]);
        }
        if (!IsNull(argv[3])) {
            pass = dupdesc(&argv[3]);
        }
    } else if (extra == 1 && !IsNull(argv[2])) {
        user = dupdesc(&argv[2]);
    }
    OpenArg *a = calloc(1, sizeof *a);
    Db *db = calloc(1, sizeof *db);
    db->dsn = strdup(rt_cname(&name));
    db->table = table;
    db->row = nulldesc;
    a->db = db;
    a->user = user;
    a->pass = pass;
    /* with threads, the connection is a helper's; the thread waits (name
     * is kept in res meanwhile) */
    void *t = rt_io_waiter();
    if (t && rt_io_submit_call(connect_call, open_done, a, db, t)) {
        *res = name;
        rt_io_park(res);
        return S_Block;
    }
    if (!connect_call(a)) {
        free(a);
        return S_Fail;
    }
    free(a);
    *res = register_db(db, name);
    return S_Ret;
}

/* the open database's file (on the main thread) */
static Desc
register_db(Db *db, Desc name)
{
    if (nopen == capopen) {
        capopen = capopen ? 2 * capopen : 8;
        open_dbs = realloc(open_dbs, sizeof(Db *) * (size_t)capopen);
        if (capopen == 8) {
            rt_add_marker(mark_rows);
        }
    }
    open_dbs[nopen++] = db;
    File *f = rt_file_new(NULL, name, Fs_ODBC | Fs_Read | Fs_Write);
    f->aux = db;
    return mkptr(D_File, f);
}

/* disconnect and free db (a helper may run this) */
static int
disconnect_call(void *arg)
{
    Db *db = arg;
    odbc.Disconnect(db->dbc);
    odbc.FreeHandle(SQL_HANDLE_DBC, db->dbc);
    free(db->dsn);
    free(db->table);
    free(db);
    return S_Ret;
}

static void
close_done(void *t, void *arg, int r)
{
    (void)arg, (void)r;
    rt_io_finish_val(t, rt_io_dest(t)); /* the file (close's result) */
}

int
rt_odbc_close(File *f, Desc *res)
{
    Db *db = f->aux;
    if (!db) {
        return S_Ret;
    }
    rt_io_quiesce((FILE *)db);
    endselect(db);
    for (int i = 0; i < nopen; i++) {
        if (open_dbs[i] == db) {
            open_dbs[i] = open_dbs[--nopen];
            break;
        }
    }
    f->aux = NULL;
    /* with threads, the disconnection is a helper's */
    void *t = rt_io_waiter();
    if (t && rt_io_submit_call(disconnect_call, close_done, db, db, t)) {
        *res = mkptr(D_File, f);
        rt_io_park(res);
        return S_Block;
    }
    return disconnect_call(db);
}

/* ---------------------------------------------------------------------
 * Values and rows.
 */

/* column i (1-based) of the statement's current row, as an Icon value */
static Desc
getcol(SQLHSTMT st, int i, SQLSMALLINT type)
{
    char small[256], *buf = small;
    size_t cap = sizeof small, len = 0;
    SQLLEN ind;
    SQLRETURN r = odbc.GetData(st, (SQLUSMALLINT)i, SQL_C_CHAR, buf, (SQLLEN)cap, &ind);
    if (!SQL_SUCCEEDED(r) || ind == SQL_NULL_DATA) {
        return nulldesc;
    }
    /* a long value comes in pieces */
    while (r == SQL_SUCCESS_WITH_INFO && ind != SQL_NO_TOTAL && (size_t)ind >= cap - len) {
        size_t got = cap - len - 1;
        len += got;
        size_t ncap = (size_t)ind + len + 1;
        char *nb = malloc(ncap);
        memcpy(nb, buf, len);
        if (buf != small) {
            free(buf);
        }
        buf = nb;
        cap = ncap;
        r = odbc.GetData(st, (SQLUSMALLINT)i, SQL_C_CHAR, buf + len, (SQLLEN)(cap - len), &ind);
        if (!SQL_SUCCEEDED(r)) {
            break;
        }
    }
    len += strlen(buf + len);
    Desc d = rt_strdup(buf, (word)len);
    if (buf != small) {
        free(buf);
    }
    switch (type) {
        case SQL_INTEGER:
        case SQL_SMALLINT:
        case SQL_TINYINT:
        case SQL_BIGINT: {
            Desc v;
            if (cnv_int(&d, &v.v.i)) {
                return mkint(v.v.i);
            }
            return d;
        }
        case SQL_REAL:
        case SQL_FLOAT:
        case SQL_DOUBLE: {
            double x;
            if (rt_cnv_real(&d, &x)) {
                return mkreal(x);
            }
            return d;
        }
        default:
            return d;
    }
}

/* a record named name with the given fields and values */
static Desc
mkrecord(const char *name, int n, char **fields, Desc *vals)
{
    Desc *a = malloc(sizeof(Desc) * (size_t)(n + 1)), c, site = nulldesc;
    int nroots = 0;
    a[0] = rt_strdup(name, (word)strlen(name));
    rt_pushroot(&a[0]);
    nroots++;
    for (int i = 0; i < n; i++) {
        a[i + 1] = rt_strdup(fields[i], (word)strlen(fields[i]));
        rt_pushroot(&a[i + 1]);
        nroots++;
    }
    if (f_constructor(&c, n + 1, a, &site) != S_Ret) {
        rt_fatal("cannot make a row record");
    }
    rt_pushroot(&c);
    nroots++;
    Proc *p = c.v.p;
    Record *r = rt_mkrec(p->rec);
    for (int i = 0; i < n; i++) {
        r->fields[i] = vals[i];
    }
    rt_poproots(nroots);
    free(a);
    return mkptr(D_Record, r);
}

/* the rows of a catalog statement as a list of records named name, with
 * the first n columns as fields */
static Desc
catalog_list(SQLHSTMT st, const char *name, int n, char **fields)
{
    List *l = list_new(0, NULL);
    Desc ld = mkptr(D_List, l);
    rt_pushroot(&ld);
    SQLSMALLINT nc = 0;
    odbc.NumResultCols(st, &nc);
    Desc *vals = malloc(sizeof(Desc) * (size_t)n);
    for (int i = 0; i < n; i++) {
        vals[i] = nulldesc;
    }
    for (int i = 0; i < n; i++) {
        rt_pushroot(&vals[i]);
    }
    while (SQL_SUCCEEDED(odbc.Fetch(st))) {
        for (int i = 0; i < n; i++) {
            SQLSMALLINT t = SQL_VARCHAR;
            if (i < nc) {
                SQLCHAR cn[128];
                SQLSMALLINT cl, dd, nl;
                SQLULEN cs;
                odbc.DescribeCol(st, (SQLUSMALLINT)(i + 1), cn, sizeof cn, &cl, &t, &cs, &dd, &nl);
                vals[i] = getcol(st, i + 1, t);
            } else {
                vals[i] = nulldesc;
            }
        }
        Desc r = mkrecord(name, n, fields, vals);
        list_put(l, &r);
    }
    rt_poproots(n);
    free(vals);
    rt_poproots(1);
    return ld;
}

/* ---------------------------------------------------------------------
 * sql(), fetch() and the catalog functions.
 */

/* sql(db, s): run s; a query's result is the new selection; produces
 * the number of rows affected (-1 if unknown) */
typedef struct {
    Db *db;
    char *q;
    SQLLEN n;
} SqlArg;

/* run a->q on a->db (a helper may run this): 1, with the rows affected in
 * a->n, or 0 */
static int
sql_call(void *arg)
{
    SqlArg *a = arg;
    Db *db = a->db;
    if (!SQL_SUCCEEDED(odbc.AllocHandle(SQL_HANDLE_STMT, db->dbc, &db->stmt))) {
        free(a->q);
        return 0;
    }
    SQLRETURN r = odbc.ExecDirect(db->stmt, (SQLCHAR *)a->q, SQL_NTS);
    free(a->q);
    if (!SQL_SUCCEEDED(r) && r != SQL_NO_DATA) {
        endselect(db);
        return 0;
    }
    SQLSMALLINT nc = 0;
    odbc.NumResultCols(db->stmt, &nc);
    db->ncols = nc;
    db->colname = calloc((size_t)nc + 1, sizeof(char *));
    db->coltype = calloc((size_t)nc + 1, sizeof(SQLSMALLINT));
    for (int i = 0; i < nc; i++) {
        SQLCHAR cn[256];
        SQLSMALLINT cl, dd, nl;
        SQLULEN cs;
        odbc.DescribeCol(db->stmt, (SQLUSMALLINT)(i + 1), cn, sizeof cn, &cl, &db->coltype[i], &cs, &dd, &nl);
        db->colname[i] = strdup((char *)cn);
    }
    a->n = -1;
    odbc.RowCount(db->stmt, &a->n);
    if (nc == 0) {
        endselect(db);
    }
    return 1;
}

static void
sql_done(void *t, void *arg, int ok)
{
    SqlArg *a = arg;
    rt_io_finish_int(t, ok, (word)a->n, 0);
    free(a);
}

FUNC(sql)
{
    UNUSED;
    File *f = getdbfile(ARG(0));
    Db *db = getdb(f);
    SqlArg *a = calloc(1, sizeof *a);
    a->db = db;
    a->q = dupdesc(ARG(1));
    endselect(db);
    /* with threads, the statement runs on a helper; the thread waits */
    void *t = rt_io_waiter();
    if (t && rt_io_submit_call(sql_call, sql_done, a, db, t)) {
        rt_io_park(res);
        return S_Block;
    }
    int ok = sql_call(a);
    SQLLEN n = a->n;
    free(a);
    if (!ok) {
        return S_Fail;
    }
    *res = mkint((word)n);
    return S_Ret;
}

/* the next row (a helper may run this): 1 if there is one */
static int
fetch_call(void *arg)
{
    Db *db = arg;
    return SQL_SUCCEEDED(odbc.Fetch(db->stmt));
}

static Desc make_row(Db *db);

static void
fetch_done(void *t, void *arg, int ok)
{
    Db *db = arg;
    if (!ok) {
        db->row = nulldesc;
        rt_io_finish_int(t, 0, 0, 0);
        return;
    }
    Desc *d = rt_io_dest(t);
    *d = make_row(db);
    rt_io_finish_val(t, d);
}

/* fetch(db): the next row; fetch(db, col): a column of the current row */
int
rt_odbc_fetch(File *f, int nargs, Desc *argv, Desc *res)
{
    Db *db = getdb(f);
    if (nargs > 1 && !IsNull(argv[1])) {
        Desc s;
        if (!cnv_str(&argv[1], &s)) {
            rt_error(103, &argv[1]);
        }
        if (IsNull(db->row)) {
            return S_Fail;
        }
        Record *r = db->row.v.p;
        for (int i = 0; i < db->ncols; i++) {
            if ((word)strlen(db->colname[i]) == StrLen(s) &&
                strncmp(db->colname[i], StrLoc(s), (size_t)StrLen(s)) == 0) {
                *res = r->fields[i];
                return S_Ret;
            }
        }
        return S_Fail;
    }
    if (!db->stmt || db->ncols == 0) {
        db->row = nulldesc;
        return S_Fail;
    }
    /* with threads, the fetch waits on a helper; the row is made here after */
    void *t = rt_io_waiter();
    if (t && rt_io_submit_call(fetch_call, fetch_done, db, db, t)) {
        rt_io_park(res);
        return S_Block;
    }
    if (!fetch_call(db)) {
        db->row = nulldesc;
        return S_Fail;
    }
    *res = make_row(db);
    return S_Ret;
}

/* the current row as a record (on the main thread) */
static Desc
make_row(Db *db)
{
    Desc *vals = malloc(sizeof(Desc) * (size_t)db->ncols);
    for (int i = 0; i < db->ncols; i++) {
        vals[i] = nulldesc;
    }
    for (int i = 0; i < db->ncols; i++) {
        rt_pushroot(&vals[i]);
    }
    for (int i = 0; i < db->ncols; i++) {
        vals[i] = getcol(db->stmt, i + 1, db->coltype[i]);
    }
    db->row = mkrecord("row", db->ncols, db->colname, vals);
    rt_poproots(db->ncols);
    free(vals);
    return db->row;
}

/* a catalog query on a fresh statement */
static SQLHSTMT
catalog(Db *db)
{
    SQLHSTMT st;
    if (!SQL_SUCCEEDED(odbc.AllocHandle(SQL_HANDLE_STMT, db->dbc, &st))) {
        return NULL;
    }
    return st;
}

static char *
tablearg(Db *db, int nargs, Desc *argv)
{
    if (nargs > 1 && !IsNull(argv[1])) {
        return dupdesc(&argv[1]);
    }
    return db->table ? strdup(db->table) : NULL;
}

FUNC(dbtables)
{
    UNUSED;
    Db *db = getdb(getdbfile(ARG(0)));
    SQLHSTMT st = catalog(db);
    if (!st || !SQL_SUCCEEDED(odbc.Tables(st, NULL, 0, NULL, 0, (SQLCHAR *)"%", SQL_NTS, NULL, 0))) {
        if (st) {
            odbc.FreeHandle(SQL_HANDLE_STMT, st);
        }
        return S_Fail;
    }
    static char *f[] = {"qualifier", "owner", "name", "type", "remarks"};
    *res = catalog_list(st, "dbtable", 5, f);
    odbc.FreeHandle(SQL_HANDLE_STMT, st);
    return S_Ret;
}

FUNC(dbcolumns)
{
    UNUSED;
    Db *db = getdb(getdbfile(ARG(0)));
    char *t = tablearg(db, nargs, argv);
    SQLHSTMT st = catalog(db);
    if (!t || !st || !SQL_SUCCEEDED(odbc.Columns(st, NULL, 0, NULL, 0, (SQLCHAR *)t, SQL_NTS, NULL, 0))) {
        free(t);
        if (st) {
            odbc.FreeHandle(SQL_HANDLE_STMT, st);
        }
        return S_Fail;
    }
    free(t);
    static char *f[] = {"catalog", "schema", "tablename", "colname", "datatype", "typename",
                        "colsize", "buflen", "decdigits", "numprecradix", "nullable", "remarks"};
    *res = catalog_list(st, "dbcolumn", 12, f);
    odbc.FreeHandle(SQL_HANDLE_STMT, st);
    return S_Ret;
}

FUNC(dbkeys)
{
    UNUSED;
    Db *db = getdb(getdbfile(ARG(0)));
    char *t = tablearg(db, nargs, argv);
    SQLHSTMT st = catalog(db);
    if (!t || !st || !SQL_SUCCEEDED(odbc.PrimaryKeys(st, NULL, 0, NULL, 0, (SQLCHAR *)t, SQL_NTS))) {
        free(t);
        if (st) {
            odbc.FreeHandle(SQL_HANDLE_STMT, st);
        }
        return S_Fail;
    }
    free(t);
    /* SQLPrimaryKeys: catalog, schema, table, column, sequence, name */
    List *l = list_new(0, NULL);
    Desc ld = mkptr(D_List, l);
    rt_pushroot(&ld);
    static char *f[] = {"columnname", "sequencenumber"};
    Desc vals[2] = {nulldesc, nulldesc};
    rt_pushroot(&vals[0]);
    rt_pushroot(&vals[1]);
    while (SQL_SUCCEEDED(odbc.Fetch(st))) {
        vals[0] = getcol(st, 4, SQL_VARCHAR);
        vals[1] = getcol(st, 5, SQL_INTEGER);
        Desc r = mkrecord("dbkey", 2, f, vals);
        list_put(l, &r);
    }
    rt_poproots(3);
    odbc.FreeHandle(SQL_HANDLE_STMT, st);
    *res = ld;
    return S_Ret;
}

static Desc
infostr(Db *db, SQLUSMALLINT what)
{
    char buf[256];
    SQLSMALLINT n = 0;
    if (!SQL_SUCCEEDED(odbc.GetInfo(db->dbc, what, buf, sizeof buf, &n))) {
        return nulldesc;
    }
    return rt_strdup(buf, (word)strlen(buf));
}

static Desc
infonum(Db *db, SQLUSMALLINT what, int wide)
{
    SQLUINTEGER u = 0;
    SQLUSMALLINT s = 0;
    if (wide) {
        if (!SQL_SUCCEEDED(odbc.GetInfo(db->dbc, what, &u, sizeof u, NULL))) {
            return nulldesc;
        }
        return mkint((word)u);
    }
    if (!SQL_SUCCEEDED(odbc.GetInfo(db->dbc, what, &s, sizeof s, NULL))) {
        return nulldesc;
    }
    return mkint((word)s);
}

static Desc
inforec(const char *name, int n, char **fields, Desc *vals)
{
    for (int i = 0; i < n; i++) {
        rt_pushroot(&vals[i]);
    }
    Desc r = mkrecord(name, n, fields, vals);
    rt_poproots(n);
    return r;
}

FUNC(dbdriver)
{
    UNUSED;
    Db *db = getdb(getdbfile(ARG(0)));
    static char *f[] = {"name", "ver", "odbcver", "connections", "statements", "dsn"};
    Desc v[6];
    for (int i = 0; i < 6; i++) {
        v[i] = nulldesc;
    }
    for (int i = 0; i < 6; i++) {
        rt_pushroot(&v[i]);
    }
    v[0] = infostr(db, SQL_DRIVER_NAME);
    v[1] = infostr(db, SQL_DRIVER_VER);
    v[2] = infostr(db, SQL_DRIVER_ODBC_VER);
    v[3] = infonum(db, SQL_MAX_DRIVER_CONNECTIONS, 0);
    v[4] = infonum(db, SQL_MAX_CONCURRENT_ACTIVITIES, 0);
    v[5] = rt_strdup(db->dsn, (word)strlen(db->dsn));
    rt_poproots(6);
    *res = inforec("dbdriver", 6, f, v);
    return S_Ret;
}

FUNC(dbproduct)
{
    UNUSED;
    Db *db = getdb(getdbfile(ARG(0)));
    static char *f[] = {"name", "ver"};
    Desc v[2] = {nulldesc, nulldesc};
    rt_pushroot(&v[0]);
    rt_pushroot(&v[1]);
    v[0] = infostr(db, SQL_DBMS_NAME);
    v[1] = infostr(db, SQL_DBMS_VER);
    rt_poproots(2);
    *res = inforec("dbproduct", 2, f, v);
    return S_Ret;
}

FUNC(dblimits)
{
    UNUSED;
    Db *db = getdb(getdbfile(ARG(0)));
    static char *f[] = {"maxbinlitlen", "maxcharlitlen", "maxcolnamelen", "maxgroupbycols",
                        "maxorderbycols", "maxindexcols", "maxselectcols", "maxtblcols", "maxcursnamelen",
                        "maxindexsize", "maxrownamelen", "maxprocnamelen", "maxqualnamelen", "maxrowsize",
                        "maxrowsizelong", "maxstmtlen", "maxtblnamelen", "maxselecttbls", "maxusernamelen"};
    static const struct {
        SQLUSMALLINT what;
        int wide;
    } q[] = {
      {    SQL_MAX_BINARY_LITERAL_LEN, 1},
      {      SQL_MAX_CHAR_LITERAL_LEN, 1},
      {       SQL_MAX_COLUMN_NAME_LEN, 0},
      {   SQL_MAX_COLUMNS_IN_GROUP_BY, 0},
      {   SQL_MAX_COLUMNS_IN_ORDER_BY, 0},
      {      SQL_MAX_COLUMNS_IN_INDEX, 0},
      {     SQL_MAX_COLUMNS_IN_SELECT, 0},
      {      SQL_MAX_COLUMNS_IN_TABLE, 0},
      {       SQL_MAX_CURSOR_NAME_LEN, 0},
      {            SQL_MAX_INDEX_SIZE, 1},
      {       SQL_MAX_SCHEMA_NAME_LEN, 0},
      {    SQL_MAX_PROCEDURE_NAME_LEN, 0},
      {      SQL_MAX_CATALOG_NAME_LEN, 0},
      {              SQL_MAX_ROW_SIZE, 1},
      {SQL_MAX_ROW_SIZE_INCLUDES_LONG, 0},
      {         SQL_MAX_STATEMENT_LEN, 1},
      {        SQL_MAX_TABLE_NAME_LEN, 0},
      {      SQL_MAX_TABLES_IN_SELECT, 0},
      {         SQL_MAX_USER_NAME_LEN, 0}
    };
    Desc v[19];
    for (int i = 0; i < 19; i++) {
        v[i] = nulldesc;
    }
    for (int i = 0; i < 19; i++) {
        rt_pushroot(&v[i]);
    }
    for (int i = 0; i < 19; i++) {
        v[i] = q[i].what == SQL_MAX_ROW_SIZE_INCLUDES_LONG ? infostr(db, q[i].what)
                                                           : infonum(db, q[i].what, q[i].wide);
    }
    rt_poproots(19);
    *res = inforec("dblimits", 19, f, v);
    return S_Ret;
}
