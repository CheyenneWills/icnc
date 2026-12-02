/*
 * minidrv.c -- a minimal ODBC driver over SQLite, only for testing
 * icnc's SQL support (tests/odbc.sh) through the unixODBC driver manager
 * when no real driver is installed.  It implements what rt_odbc.c uses:
 * connect, direct execution, column description, fetch, get data (as
 * text), row count, the SQLTables/SQLColumns/SQLPrimaryKeys catalogs and
 * a little of SQLGetInfo.  The database is the DSN's Database= file.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sqlite3.h>
#include <sql.h>
#include <sqlext.h>
#include <odbcinst.h>

typedef struct {
    int magic;
} Env;
typedef struct {
    sqlite3 *db;
} Dbc;
typedef struct {
    Dbc *dbc;
    sqlite3_stmt *st;
    int done, ncols, haverow;
    SQLLEN changes;
    /* catalog results: rows of text, held in memory */
    int crows, ccols, cpos;
    char **cells;
    const char **cnames;
} Stmt;

#define DRV __attribute__((visibility("default")))

DRV SQLRETURN
SQLAllocHandle(SQLSMALLINT type, SQLHANDLE in, SQLHANDLE *out)
{
    if (type == SQL_HANDLE_ENV) {
        *out = calloc(1, sizeof(Env));
    } else if (type == SQL_HANDLE_DBC) {
        *out = calloc(1, sizeof(Dbc));
    } else if (type == SQL_HANDLE_STMT) {
        Stmt *s = calloc(1, sizeof(Stmt));
        s->dbc = in;
        *out = s;
    } else {
        return SQL_ERROR;
    }
    return SQL_SUCCESS;
}

static void
cat_free(Stmt *s)
{
    for (int i = 0; i < s->crows * s->ccols; i++) {
        free(s->cells[i]);
    }
    free(s->cells);
    s->cells = NULL;
    s->crows = s->ccols = s->cpos = 0;
}

DRV SQLRETURN
SQLFreeHandle(SQLSMALLINT type, SQLHANDLE h)
{
    if (type == SQL_HANDLE_STMT) {
        Stmt *s = h;
        if (s->st) {
            sqlite3_finalize(s->st);
        }
        cat_free(s);
    }
    free(h);
    return SQL_SUCCESS;
}

DRV SQLRETURN
SQLSetEnvAttr(SQLHENV e, SQLINTEGER a, SQLPOINTER v, SQLINTEGER l)
{
    (void)e;
    (void)a;
    (void)v;
    (void)l;
    return SQL_SUCCESS;
}
DRV SQLRETURN
SQLSetConnectAttr(SQLHDBC d, SQLINTEGER a, SQLPOINTER v, SQLINTEGER l)
{
    (void)d;
    (void)a;
    (void)v;
    (void)l;
    return SQL_SUCCESS;
}

DRV SQLRETURN
SQLConnect(SQLHDBC h, SQLCHAR *dsn, SQLSMALLINT n1, SQLCHAR *u, SQLSMALLINT n2,
           SQLCHAR *p, SQLSMALLINT n3)
{
    (void)n1;
    (void)u;
    (void)n2;
    (void)p;
    (void)n3;
    char file[1024] = "";
    SQLGetPrivateProfileString((char *)dsn, "Database", "", file, sizeof file, "odbc.ini");
    if (!*file) {
        return SQL_ERROR;
    }
    return sqlite3_open(file, &((Dbc *)h)->db) == SQLITE_OK ? SQL_SUCCESS : SQL_ERROR;
}

DRV SQLRETURN
SQLDisconnect(SQLHDBC h)
{
    sqlite3_close(((Dbc *)h)->db);
    return SQL_SUCCESS;
}

DRV SQLRETURN
SQLExecDirect(SQLHSTMT h, SQLCHAR *q, SQLINTEGER n)
{
    Stmt *s = h;
    (void)n;
    if (s->st) {
        sqlite3_finalize(s->st);
        s->st = NULL;
    }
    cat_free(s);
    if (sqlite3_prepare_v2(s->dbc->db, (char *)q, -1, &s->st, NULL) != SQLITE_OK) {
        return SQL_ERROR;
    }
    s->ncols = sqlite3_column_count(s->st);
    s->done = 0;
    s->haverow = 0;
    if (s->ncols == 0) {
        int r = sqlite3_step(s->st);
        s->done = 1;
        if (r != SQLITE_DONE) {
            return SQL_ERROR;
        }
        s->changes = sqlite3_changes(s->dbc->db);
    } else {
        s->changes = -1;
    }
    return SQL_SUCCESS;
}

DRV SQLRETURN
SQLNumResultCols(SQLHSTMT h, SQLSMALLINT *n)
{
    Stmt *s = h;
    *n = (SQLSMALLINT)(s->cells || s->ccols ? s->ccols : s->ncols);
    return SQL_SUCCESS;
}

static SQLSMALLINT
sqltype(const char *decl)
{
    if (!decl) {
        return SQL_VARCHAR;
    }
    if (strcasestr(decl, "int")) {
        return SQL_INTEGER;
    }
    if (strcasestr(decl, "real") || strcasestr(decl, "floa") || strcasestr(decl, "doub")) {
        return SQL_DOUBLE;
    }
    return SQL_VARCHAR;
}

DRV SQLRETURN
SQLDescribeCol(SQLHSTMT h, SQLUSMALLINT i, SQLCHAR *name, SQLSMALLINT max,
               SQLSMALLINT *len, SQLSMALLINT *type, SQLULEN *size,
               SQLSMALLINT *dd, SQLSMALLINT *nullable)
{
    Stmt *s = h;
    const char *nm;
    if (s->ccols) {
        nm = s->cnames[i - 1];
        if (type) {
            *type = SQL_VARCHAR;
        }
    } else {
        nm = sqlite3_column_name(s->st, i - 1);
        if (type) {
            *type = sqltype(sqlite3_column_decltype(s->st, i - 1));
        }
    }
    snprintf((char *)name, (size_t)max, "%s", nm);
    if (len) {
        *len = (SQLSMALLINT)strlen(nm);
    }
    if (size) {
        *size = 255;
    }
    if (dd) {
        *dd = 0;
    }
    if (nullable) {
        *nullable = SQL_NULLABLE_UNKNOWN;
    }
    return SQL_SUCCESS;
}

DRV SQLRETURN
SQLFetch(SQLHSTMT h)
{
    Stmt *s = h;
    if (s->ccols) {
        if (s->cpos >= s->crows) {
            return SQL_NO_DATA;
        }
        s->cpos++;
        return SQL_SUCCESS;
    }
    if (!s->st || s->done) {
        return SQL_NO_DATA;
    }
    int r = sqlite3_step(s->st);
    if (r == SQLITE_ROW) {
        return SQL_SUCCESS;
    }
    s->done = 1;
    return r == SQLITE_DONE ? SQL_NO_DATA : SQL_ERROR;
}

DRV SQLRETURN
SQLGetData(SQLHSTMT h, SQLUSMALLINT i, SQLSMALLINT ct, SQLPOINTER buf,
           SQLLEN max, SQLLEN *ind)
{
    Stmt *s = h;
    (void)ct;
    const char *t;
    if (s->ccols) {
        t = s->cells[(s->cpos - 1) * s->ccols + (i - 1)];
    } else if (sqlite3_column_type(s->st, i - 1) == SQLITE_NULL) {
        t = NULL;
    } else {
        t = (const char *)sqlite3_column_text(s->st, i - 1);
    }
    if (!t) {
        *ind = SQL_NULL_DATA;
        return SQL_SUCCESS;
    }
    snprintf(buf, (size_t)max, "%s", t);
    *ind = (SQLLEN)strlen(t);
    return (SQLLEN)strlen(t) >= max ? SQL_SUCCESS_WITH_INFO : SQL_SUCCESS;
}

DRV SQLRETURN
SQLRowCount(SQLHSTMT h, SQLLEN *n)
{
    *n = ((Stmt *)h)->changes;
    return SQL_SUCCESS;
}

DRV SQLRETURN
SQLFreeStmt(SQLHSTMT h, SQLUSMALLINT opt)
{
    (void)h;
    (void)opt;
    return SQL_SUCCESS;
}

/* a catalog result from a query whose rows are its cells */
static SQLRETURN
catalog(Stmt *s, const char *q, int ncols, const char **names)
{
    sqlite3_stmt *st;
    cat_free(s);
    if (sqlite3_prepare_v2(s->dbc->db, q, -1, &st, NULL) != SQLITE_OK) {
        return SQL_ERROR;
    }
    int cap = 0;
    s->ccols = ncols;
    s->cnames = names;
    while (sqlite3_step(st) == SQLITE_ROW) {
        if (s->crows == cap) {
            cap = cap ? 2 * cap : 8;
            s->cells = realloc(s->cells, sizeof(char *) * (size_t)(cap * ncols));
        }
        for (int c = 0; c < ncols; c++) {
            const char *t = (const char *)sqlite3_column_text(st, c);
            s->cells[s->crows * ncols + c] = t ? strdup(t) : NULL;
        }
        s->crows++;
    }
    sqlite3_finalize(st);
    return SQL_SUCCESS;
}

DRV SQLRETURN
SQLTables(SQLHSTMT h, SQLCHAR *a, SQLSMALLINT b, SQLCHAR *c, SQLSMALLINT d,
          SQLCHAR *e, SQLSMALLINT f, SQLCHAR *g, SQLSMALLINT i)
{
    (void)a;
    (void)b;
    (void)c;
    (void)d;
    (void)e;
    (void)f;
    (void)g;
    (void)i;
    static const char *n[] = {"TABLE_CAT", "TABLE_SCHEM", "TABLE_NAME", "TABLE_TYPE", "REMARKS"};
    return catalog(h, "select null, null, name, 'TABLE', null from sqlite_master "
                      "where type = 'table' order by name",
                   5, n);
}

DRV SQLRETURN
SQLColumns(SQLHSTMT h, SQLCHAR *a, SQLSMALLINT b, SQLCHAR *c, SQLSMALLINT d,
           SQLCHAR *t, SQLSMALLINT f, SQLCHAR *g, SQLSMALLINT i)
{
    (void)a;
    (void)b;
    (void)c;
    (void)d;
    (void)f;
    (void)g;
    (void)i;
    static const char *n[] = {"TABLE_CAT", "TABLE_SCHEM", "TABLE_NAME", "COLUMN_NAME",
                              "DATA_TYPE", "TYPE_NAME", "COLUMN_SIZE", "BUFFER_LENGTH", "DECIMAL_DIGITS",
                              "NUM_PREC_RADIX", "NULLABLE", "REMARKS"};
    char q[512];
    snprintf(q, sizeof q, "select null, null, '%s', name, 12, type, 255, 255, null, null, "
                          "case \"notnull\" when 1 then 0 else 1 end, null from pragma_table_info('%s')",
             (char *)t, (char *)t);
    return catalog(h, q, 12, n);
}

DRV SQLRETURN
SQLPrimaryKeys(SQLHSTMT h, SQLCHAR *a, SQLSMALLINT b, SQLCHAR *c, SQLSMALLINT d,
               SQLCHAR *t, SQLSMALLINT f)
{
    (void)a;
    (void)b;
    (void)c;
    (void)d;
    (void)f;
    static const char *n[] = {"TABLE_CAT", "TABLE_SCHEM", "TABLE_NAME", "COLUMN_NAME",
                              "KEY_SEQ", "PK_NAME"};
    char q[512];
    snprintf(q, sizeof q, "select null, null, '%s', name, pk, null from pragma_table_info('%s') "
                          "where pk > 0 order by pk",
             (char *)t, (char *)t);
    return catalog(h, q, 6, n);
}

DRV SQLRETURN
SQLGetInfo(SQLHDBC h, SQLUSMALLINT what, SQLPOINTER v, SQLSMALLINT max,
           SQLSMALLINT *len)
{
    (void)h;
    const char *s = NULL;
    switch (what) {
        case SQL_DRIVER_NAME:
            s = "minidrv.so";
            break;
        case SQL_DRIVER_VER:
            s = "01.00.0000";
            break;
        case SQL_DRIVER_ODBC_VER:
            s = "03.00";
            break;
        case SQL_DBMS_NAME:
            s = "SQLite";
            break;
        case SQL_DBMS_VER:
            s = sqlite3_libversion();
            break;
        case SQL_MAX_ROW_SIZE_INCLUDES_LONG:
            s = "N";
            break;
        case SQL_MAX_BINARY_LITERAL_LEN:
        case SQL_MAX_CHAR_LITERAL_LEN:
        case SQL_MAX_INDEX_SIZE:
        case SQL_MAX_ROW_SIZE:
        case SQL_MAX_STATEMENT_LEN:
            *(SQLUINTEGER *)v = 1000000;
            return SQL_SUCCESS;
        default:
            *(SQLUSMALLINT *)v = what == SQL_MAX_DRIVER_CONNECTIONS ? 0 : 255;
            return SQL_SUCCESS;
    }
    snprintf(v, (size_t)max, "%s", s);
    if (len) {
        *len = (SQLSMALLINT)strlen(s);
    }
    return SQL_SUCCESS;
}

DRV SQLRETURN
SQLGetDiagRec(SQLSMALLINT t, SQLHANDLE h, SQLSMALLINT r, SQLCHAR *st,
              SQLINTEGER *ne, SQLCHAR *m, SQLSMALLINT ml, SQLSMALLINT *tl)
{
    (void)t;
    (void)h;
    (void)r;
    (void)st;
    (void)ne;
    (void)m;
    (void)ml;
    (void)tl;
    return SQL_NO_DATA;
}
