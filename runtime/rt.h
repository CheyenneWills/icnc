/*
 * rt.h -- runtime for the stackless LLVM Icon compiler.
 *
 * Every Icon procedure activation is a heap Frame.  Compiled code for a
 * procedure is a "step" function: void step(Frame *f).  It switches on
 * f->rp (the resume point) and runs until it must transfer control (call,
 * return, suspend, fail, co-expression switch).  A transfer is a
 * guaranteed tail call:
 *
 *        musttail call void %next->code(%next)
 *
 * so the native stack never grows and never holds Icon state across a
 * transfer.  Runtime helpers that decide where control goes return the
 * next Frame*; the compiled code performs the tail call.
 */
#ifndef RT_H
#define RT_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef int64_t word;
_Noreturn void rt_fatal(const char *msg);
typedef uint64_t uword;

/* ---------------------------------------------------------------------
 * Descriptors (same scheme as Icon: a string qualifier has F_Nqual clear
 * and its length in dword).
 */
#define F_Nqual    0x8000000000000000ULL
#define F_Var      0x4000000000000000ULL
#define F_Typecode 0x2000000000000000ULL
#define F_Ptr      0x1000000000000000ULL
#define TypeMask   0xffULL

enum {
    T_Null = 0,
    T_Integer = 1,
    T_Lrgint = 2,
    T_Real = 3,
    T_Cset = 4,
    T_File = 5,
    T_Proc = 6,
    T_Record = 7,
    T_List = 8,
    T_Set = 10,
    T_Table = 12,
    T_Coexpr = 18,
    T_External = 19,
    /* trapped variables */
    T_Tvsubs = 20,
    T_Tvtbl = 21,
    T_Tvkywd = 22,
    /* internal */
    T_Frame = 30,
    T_Gen = 31,
    T_Lelem = 32,
    T_Telem = 33,
    T_Method = 34 /* a method bound to its object (o.m in o.m(...)) */
};

#define D_Null     (F_Nqual|F_Typecode|T_Null)
#define D_Integer  (F_Nqual|F_Typecode|T_Integer)
#define D_Real     (F_Nqual|F_Typecode|T_Real)
#define D_Lrgint   (F_Nqual|F_Typecode|F_Ptr|T_Lrgint)
#define D_Cset     (F_Nqual|F_Typecode|F_Ptr|T_Cset)
#define D_File     (F_Nqual|F_Typecode|F_Ptr|T_File)
#define D_Proc     (F_Nqual|F_Typecode|F_Ptr|T_Proc)
#define D_Record   (F_Nqual|F_Typecode|F_Ptr|T_Record)
#define D_List     (F_Nqual|F_Typecode|F_Ptr|T_List)
#define D_Set      (F_Nqual|F_Typecode|F_Ptr|T_Set)
#define D_Table    (F_Nqual|F_Typecode|F_Ptr|T_Table)
#define D_Coexpr   (F_Nqual|F_Typecode|F_Ptr|T_Coexpr)
#define D_Var      (F_Nqual|F_Var|F_Ptr)
#define D_Tvsubs   (F_Nqual|F_Var|F_Typecode|F_Ptr|T_Tvsubs)
#define D_Tvtbl    (F_Nqual|F_Var|F_Typecode|F_Ptr|T_Tvtbl)
#define D_Tvkywd   (F_Nqual|F_Var|F_Typecode|F_Ptr|T_Tvkywd)
#define D_Frame    (F_Nqual|F_Typecode|F_Ptr|T_Frame)
#define D_Gen      (F_Nqual|F_Typecode|F_Ptr|T_Gen)
#define D_Method   (F_Nqual|F_Typecode|F_Ptr|T_Method)

typedef struct Desc {
    uword dw;
    union {
        word i;
        double r;
        void *p;
        char *s;
        struct Desc *d;
    } v;
} Desc;

#define Qual(d)     (!((d).dw & F_Nqual))
#define IsVar(d)    (((d).dw & (F_Nqual|F_Var)) == (F_Nqual|F_Var))
#define Type(d)     ((int)((d).dw & TypeMask))
#define StrLen(d)   ((word)(d).dw)
#define StrLoc(d)   ((d).v.s)
#define IsNull(d)   ((d).dw == D_Null)
#define IsInt(d)    ((d).dw == D_Integer)
#define IsReal(d)   ((d).dw == D_Real)

static inline Desc
mkint(word i)
{
    Desc d;
    d.dw = D_Integer;
    d.v.i = i;
    return d;
}
static inline Desc
mkreal(double r)
{
    Desc d;
    d.dw = D_Real;
    d.v.r = r;
    return d;
}
static inline Desc
mkstr(const char *s, word n)
{
    Desc d;
    d.dw = (uword)n;
    d.v.s = (char *)s;
    return d;
}
static inline Desc
mkptr(uword dw, void *p)
{
    Desc d;
    d.dw = dw;
    d.v.p = p;
    return d;
}
extern const Desc nulldesc, emptystr;

/* ---------------------------------------------------------------------
 * Signals.
 */
enum { S_Ret = 0,
       S_Fail = 1,
       S_Susp = 2,
       S_Block = 3 };

/* ---------------------------------------------------------------------
 * Blocks.  Every heap block starts with a title word (type code) so that
 * a precise collector can later walk the heap.
 */
typedef struct Frame Frame;
typedef void (*StepFn)(Frame *);
typedef int (*BiFn)(Desc *res, int nargs, Desc *argv, Desc *site);

typedef struct Cset {
    word title;
    word size; /* -1 if not yet computed */
    uword bits[4];
} Cset;

typedef struct RecType RecType;

enum { P_Icon = 0,
       P_Builtin = 1,
       P_Record = 2 };
#define PF_Raw 1
#define PF_Extern 2               /* loadfunc(): code is an icall.h C function */

typedef struct StaticVar {
    Desc name;
    Desc *var;
} StaticVar;

typedef struct Proc {
    word title;
    int32_t kind;
    int32_t nparam;     /* < 0: varargs, last param gets a list */
    int32_t nlocals;    /* params + locals */
    int32_t nslots;     /* total frame slots */
    int32_t ncs;        /* control-stack capacity */
    int32_t flags;      /* PF_Raw: builtin takes undereferenced args */
    StepFn code;        /* P_Icon */
    BiFn bfn;           /* P_Builtin */
    RecType *rec;       /* P_Record */
    Desc name;
    const char *file;
    const Desc *lnames; /* names of params and locals (P_Icon) */
    int32_t nstatics;   /* static variables (P_Icon) */
    const StaticVar *statics;
} Proc;

struct RecType {
    word title;
    word nfields;
    word serial;
    Proc *ctor;
    Desc name;
    Desc *fnames;
};

typedef struct Record {
    word title;
    word id;
    RecType *rt;
    Desc fields[];
} Record;

/* Unicon objects: instances are records with __s (self) and __m (the
 * methods vector) fields; o.m for a method m yields a bound method */
typedef struct Method {
    word title;
    Desc proc;
    Desc self;
} Method;
int rt_is_object(const RecType *rt);
/* external values (rt_extern.c) */
Desc rt_ext_name(const Desc *d);
Desc rt_ext_image(const Desc *d);
word rt_ext_cmp(const Desc *a, const Desc *b);
Desc rt_ext_copy(const Desc *d);

/* Lists: a chain of element blocks, so element addresses are stable. */
typedef struct Lelem {
    word title;
    struct Lelem *next, *prev;
    word nslots, first, nused;
    Desc slots[];
} Lelem;

typedef struct List { /* as Icon's b_list, for external C functions */
    word title;
    word size;
    word id;
    Lelem *head, *tail;
} List;

/* Tables and sets share one hashed representation. */
typedef struct Telem {
    word title;
    struct Telem *next;
    uword hash;
    Desc key;
    Desc val;
} Telem;

typedef struct Table {
    word title; /* T_Table or T_Set */
    word id;
    word size;
    word nbuckets;
    Telem **buckets;
    Desc def;
} Table;

typedef struct File { /* starts as Icon's b_file, for external C functions */
    word title;
    FILE *fp;         /* DIR * for Fs_Dir */
    word status;      /* Fs_* bits */
    Desc name;
    int fd;           /* Unix descriptor (sockets) */
    void *aux;        /* window, DBM handle, messaging state */
    Desc extra;       /* Icon values owned by the file (marked) */
} File;

/* Icon's values where Icon has the flag (icall.h exposes them) */
enum { Fs_Read = 01,
       Fs_Write = 02,
       Fs_Pipe = 020,
       Fs_Window = 0400,
       Fs_Untrans = 01000,
       Fs_Dir = 02000,
       Fs_Socket = 010000,
       Fs_Listen = 020000,
       Fs_Udp = 040000,
       Fs_Dbm = 0100000,
       Fs_Messaging = 0200000,
       Fs_ODBC = 0400000,
       Fs_IoChecked = 01000000,  /* rt_io_mayblock has looked at the file */
       Fs_IoBlocks = 02000000,   /* ... and reads of it may block */
       Fs_IoStream = 04000000 }; /* ... it is a pipe or socket, read through icnc's buffer */
File *rt_file_new(FILE *fp, Desc name, int status);
/* conversions keep these names free for icall.h's external C API */
#define cnv_int rt_cnv_int
#define cnv_real rt_cnv_real
#define cnv_str rt_cnv_str
int rt_file_fd(File *f);
/* DBM files (rt_dbm.c); a DBM subscript is a Tvtbl whose "table" is the File */
void rt_dbm_deref(File *f, const Desc *k, Desc *out);
int rt_dbm_store(File *f, const Desc *k, const Desc *v);
int rt_dbm_fetch(File *f, const Desc *k, Desc *out);
int rt_dbm_member(File *f, const Desc *k);
void rt_dbm_delete(File *f, const Desc *k);
word rt_dbm_size(File *f);
List *rt_dbm_list(File *f, int values);
#define IsDbm(d) (!Qual(d) && Type(d) == T_File && (((File *)(d).v.p)->status & Fs_Dbm))

typedef struct ActRec {
    struct CoExpr *ce;
    word count;
} ActRec;

typedef struct CoExpr {
    word title;
    word id;
    word size;                /* number of results produced */
    Frame *cur;               /* frame where this co-expression is paused */
    Frame *pristine;          /* copy of initial frame, for refresh */
    struct CoExpr *activator; /* top of activator stack (for &source) */
    struct ActRec *astk;      /* activator stack, as in iconx */
    word nact, actcap;
    Desc *tvalloc;            /* where a transmitted value goes */
    word xslot;               /* slot receiving the first transmitted value */
    /* Unicon threads (rt_thread.ticn) */
    word tstate, isthread, joined;
    struct CoExpr *tnext, *tall, *tcur;
    Desc inbox, outbox;
    word inlimit, outlimit;
    word wkind;
    Desc wq, wval;
    Desc *wdest;
    word wakeat, wid, wcount;
    Desc tsubj;
    word tpos, tlevel;
    void *prog; /* its program (rt_main.ticn) */
} CoExpr;

typedef struct Tvsubs {
    word title;
    word len;
    word pos; /* 1-based */
    Desc var; /* variable holding the string */
} Tvsubs;

typedef struct Tvtbl {
    word title;
    Table *t;
    Desc key;
} Tvtbl;

enum { KW_Subject,
       KW_Pos,
       KW_Random,
       KW_Trace,
       KW_Error,
       KW_Dump,
       KW_Progname };
typedef struct Tvkywd {
    word title;
    int kind;
} Tvkywd;

/* Built-in generator state: the user's "state structure" idea. */
typedef struct Gen Gen;
typedef int (*GenResume)(Desc *res, Gen *g);
struct Gen {
    word title;
    GenResume resume;
    Desc d[4];
    word w[4];
    void *p;
};

/* ---------------------------------------------------------------------
 * Frames and the control stack.
 */
enum { CS_Mark = 0,
       CS_Gen = 1,
       CS_Bscan = 2,
       CS_Escan = 3 };

typedef struct CsEntry {
    int32_t kind;
    int32_t id;  /* failure label or resume point */
    int32_t efp, gfp;
    int32_t aux; /* scanning save slot */
    int32_t pad;
} CsEntry;

struct Frame {
    StepFn code;        /*  0 */
    int32_t rp;         /*  8 resume point */
    int32_t sig;        /* 12 signal from callee */
    Frame *caller;      /* 16 */
    Proc *proc;         /* 24 */
    Desc *retdest;      /* 32 */
    CsEntry *cs;        /* 40 */
    int32_t efp, gfp;   /* 48, 52 */
    int32_t csp, cscap; /* 56, 60 */
    int32_t line;       /* 64 */
    int32_t scan_saved; /* 68 */
    int32_t nslots;     /* 72 */
    int32_t level;      /* 76 &level */
    Desc slots[];       /* 80 */
};

#define FRAME_RP_OFF    8
#define FRAME_SIG_OFF   12
#define FRAME_LINE_OFF  64
#define FRAME_SLOTS_OFF 80

/* ---------------------------------------------------------------------
 * Globals.
 */
extern Desc k_subject;
extern word k_pos;
extern word k_random;
extern word k_trace, k_error, k_dump, k_level;
extern Desc k_progname;
extern Desc k_input, k_output, k_errout;
extern CoExpr *k_current, *k_main;
extern Frame *rt_curframe;
extern word serial_list, serial_set, serial_table, serial_coexpr;

typedef struct GlobalEntry {
    const char *name;
    Desc *var;
} GlobalEntry;

/* emitted by the compiler */
extern GlobalEntry *icn_globals; /* the running program's (rt_main.ticn) */
extern int icn_nglobals;
extern Desc **icn_statics;
extern int icn_nstatics;
#include "ids.h" /* numbers shared with the compiler (from compiler/ids.icn) */
extern int icn_compat;

/* ---------------------------------------------------------------------
 * Runtime services.
 */
/* allocation (rt_gc.c): every object declares what it contains */
enum { GK_Free = 0,
       GK_Atomic,
       GK_Block,
       GK_Descs,
       GK_Ptrs,
       GK_ActRecs,
       GK_Frame };
void *rt_alloc_block(size_t n);  /* starts with a title word */
void *rt_alloc_atomic(size_t n); /* no pointers */
void *rt_str_alloc(size_t n);    /* string bytes (rt_str.ticn) */
int rt_read_line(FILE *fp, int untrans, char *(*grow)(char *, size_t, size_t), char **buf, size_t *len);
/* helper threads (rt_helper.c) */
int rt_io_mayblock(File *f);
int rt_io_stream(File *f);
int rt_stream_readline(File *f, Desc *out);
int rt_stream_reads(File *f, word want, Desc *out);
int rt_stream_ready(File *f, word want, Desc *out);
int rt_stream_buffered(File *f);
int rt_stream_peek(File *f);
int rt_cmd_found(const char *cmd);
void rt_stream_close(File *f);
int rt_timer_thread(int on);
int rt_io_submit_proc(int op, word pid, int opts, const char *cmd, FILE *fp, void *thread);
void *rt_io_waiter(void);
void rt_io_park(Desc *res);
void rt_wait_status(char *buf, size_t n, int w, int status);
word rt_proc_status(int op, int st);
int rt_sock_connect(char *spec, int udp, int fam, word timeout);
int rt_host_lookup(const char *name, int fam, char **canon, char **ips, size_t *len);
int rt_io_submit_net(int op, int fd, void *key, const char *spec, int udp, int fam, word timeout, void *thread);
void rt_sock_finish(void *thread, int ok, int fd, int status, int err);
void rt_io_finish_int(void *thread, int ok, word v, int err);
void rt_io_finish(void *thread, int ok, const char *buf, word len, int err);
int rt_io_submit_call(int (*fn)(void *), void (*done)(void *, void *, int), void *arg, void *key, void *thread);
void rt_io_quiesce(FILE *fp);
Desc *rt_io_dest(void *thread);
void rt_io_finish_val(void *thread, Desc *d);
int rt_msg_handoff(File *f, word n, int line, Desc *res);
int rt_write_handoff(Desc *res, int nargs, Desc *argv, File *f0, int nl);
int rt_flush_handoff(File *f, Desc *res);
void rt_gethost_finish(void *thread, int ok, const char *canon, const char *name, const char *ips, size_t len,
                       int err);
int rt_errno(void);
void rt_errno_clear(void);
void rt_set_syserr(int e);
void rt_errtext_num(int n);
int rt_io_submit(int op, File *f, word n, void *thread);
void rt_io_poll(void);
int rt_io_pending(void);
void rt_io_wait(word ms);
void rt_io_quiesce(FILE *fp);
void *rt_alloc_descs(size_t n);   /* array of Desc */
void *rt_alloc_ptrs(size_t n);    /* array of pointers to objects */
void *rt_alloc_actrecs(size_t n); /* array of ActRec */
void *rt_alloc_frame(size_t n);
void rt_gc_collect(Frame *f);
void rt_free_frame(Frame *f);     /* a returned or failed frame */
extern volatile int rt_gc_pending;
extern word rt_gc_count;
char *rt_strbuf(word n);
/* GC roots for C code that holds values across an allocation or a call
 * into Icon code */
#define RT_MAXROOTS 4096
extern Desc *rt_roots[];
extern int rt_nroots;
static inline void
rt_pushroot(Desc *d)
{
    if (rt_nroots >= RT_MAXROOTS) {
        rt_fatal("root stack overflow");
    }
    rt_roots[rt_nroots++] = d;
}
static inline void
rt_poproots(int n)
{
    rt_nroots -= n;
}
/* call an Icon procedure (or any invocable value) from C; S_Ret or S_Fail */
int rt_callproc(const Desc *proc, int n, const Desc *args, Desc *res);
/* Unicon's &errno */
extern word k_errno;
/* a record of a runtime-defined type */
Record *rt_mkrec(RecType *rt);
Desc rt_cstr(const char *s);
/* a module's global values: fn is called with the collector's marker */
void rt_add_marker(void (*fn)(void (*mark)(const Desc *)));
/* a C string (NUL-terminated copy) of a string argument; error 103 */
char *rt_cname(const Desc *d);
Desc rt_strdup(const char *s, word n);

_Noreturn void rt_error(int n, const Desc *offending);

void deref(const Desc *src, Desc *dst);
int assign(const Desc *var, const Desc *val); /* S_Ret or S_Fail */

int cnv_int(const Desc *d, word *out);
int cnv_real(const Desc *d, double *out);
int cnv_num(const Desc *d, Desc *out); /* to integer or real */
int cnv_str(const Desc *d, Desc *out); /* value must be dereferenced */
int cnv_cset(const Desc *d, Cset **out);
word cvpos(word pos, word len);        /* 0 on failure */

word get_int(const Desc *d);           /* error 101 if not integer */
Desc get_str(const Desc *d);           /* error 103 */
Cset *get_cset(const Desc *d);         /* error 104 */

Cset *cset_new(void);
word cset_size(Cset *c);
static inline int
cset_has(const Cset *c, unsigned ch)
{
    return (c->bits[ch >> 6] >> (ch & 63)) & 1;
}
static inline void
cset_add(Cset *c, unsigned ch)
{
    c->bits[ch >> 6] |= 1ULL << (ch & 63);
}
extern Cset k_cset, k_letters, k_ucase, k_lcase, k_digits, k_ascii;

int equiv(const Desc *a, const Desc *b);
int anycmp(const Desc *a, const Desc *b);
int lexcmp(const Desc *a, const Desc *b);
uword hashdesc(const Desc *d);

/* large integers (rt_big.c) */
#define IsBig(d)    ((d).dw == D_Lrgint)
Desc big_arith(int op, const Desc *a, const Desc *b);
Desc big_neg(const Desc *a);
Desc big_abs(const Desc *a);
Desc big_shift(const Desc *a, word n);
Desc big_bitop(int op, const Desc *a, const Desc *b);
Desc big_com(const Desc *a);
Desc big_tostr(const Desc *d);
Desc big_from_real(double r);
double big_to_real(const Desc *d);
double big_powri(double a, const Desc *y);
int big_cmp(const Desc *a, const Desc *b);
uword big_hash(const Desc *d);
int big_parse(const char *digits, int base, int neg, Desc *out);

/* structures */
List *list_new(word n, const Desc *init);
void list_put(List *l, const Desc *v);
void list_push(List *l, const Desc *v);
int list_get(List *l, Desc *out);
int list_pull(List *l, Desc *out);
Desc *list_elem(List *l, word i); /* 1-based, no bounds check */
Table *table_new(int type, const Desc *def);
Telem *table_lookup(Table *t, const Desc *key, uword h);
Telem *table_insert(Table *t, const Desc *key, const Desc *val);
int table_delete(Table *t, const Desc *key);

Desc rt_image(const Desc *d);
void rt_outimage(FILE *f, const Desc *d, int noimage);
void rt_outstr(FILE *fp, const Desc *d);

/* control stack: called from generated code */
void rt_mark(Frame *f, int32_t id);
void rt_unmark(Frame *f);
int32_t rt_efail(Frame *f, int32_t next);
void rt_pushgen(Frame *f, int32_t id);
void rt_esusp(Frame *f, int32_t id);
void rt_chfail(Frame *f, int32_t id);
int rt_limit(Frame *f, Desc *counter, const Desc *src);
void rt_lsusp(Frame *f, Desc *counter);

/* procedures */
Frame *rt_newframe(Proc *p);
Frame *rt_invoke(Frame *f, Desc *argv0, int32_t n, Desc *res, Desc *site, int32_t k);
Frame *rt_resume(Frame *f, Desc *res, Desc *site, int32_t k);
Frame *rt_pret(Frame *f, const Desc *val);
Frame *rt_pfail(Frame *f);
Frame *rt_psusp(Frame *f, const Desc *val, int32_t r);
void rt_psusp_resume(Frame *f);
void rt_restore_pos(word old);
int rt_genresume(Desc *res, Desc *site);
Gen *gen_new(GenResume fn);
static inline int
gen_suspend(Desc *site, Gen *g)
{
    site->dw = D_Gen;
    site->v.p = g;
    return S_Susp;
}

/* co-expressions */
void rt_create(Frame *f, int32_t entry, int32_t xslot, Desc *res);
Frame *rt_coact(Frame *f, Desc *val, Desc *ce, Desc *res, int32_t k);
Frame *rt_coret(Frame *f, Desc *val, int32_t r);
Frame *rt_cofail(Frame *f, int32_t r);

/* operators written in typed Icon (rt_arith.ticn) */
int op_plus(Desc *res, Desc *a, Desc *b);
int op_minus(Desc *res, Desc *a, Desc *b);
int op_mult(Desc *res, Desc *a, Desc *b);
int op_div(Desc *res, Desc *a, Desc *b);
int op_mod(Desc *res, Desc *a, Desc *b);
int op_numeq(Desc *res, Desc *a, Desc *b);
int op_numne(Desc *res, Desc *a, Desc *b);
int op_numlt(Desc *res, Desc *a, Desc *b);
int op_numle(Desc *res, Desc *a, Desc *b);
int op_numgt(Desc *res, Desc *a, Desc *b);
int op_numge(Desc *res, Desc *a, Desc *b);
int op_lexeq(Desc *res, Desc *a, Desc *b);
int op_lexne(Desc *res, Desc *a, Desc *b);
int op_lexlt(Desc *res, Desc *a, Desc *b);
int op_lexle(Desc *res, Desc *a, Desc *b);
int op_lexgt(Desc *res, Desc *a, Desc *b);
int op_lexge(Desc *res, Desc *a, Desc *b);
int op_eqv(Desc *res, Desc *a, Desc *b);
int op_neqv(Desc *res, Desc *a, Desc *b);
int op_cat(Desc *res, Desc *a, Desc *b);
int op_lconcat(Desc *res, Desc *a, Desc *b);
int op_unions(Desc *res, Desc *a, Desc *b);
int op_inter(Desc *res, Desc *a, Desc *b);
int op_diff(Desc *res, Desc *a, Desc *b);
int op_asgn(Desc *res, Desc *a, Desc *b);
int op_neg(Desc *res, Desc *a);
int op_number(Desc *res, Desc *a);
int op_compl(Desc *res, Desc *a);
int op_size(Desc *res, Desc *a);
int op_nonnull(Desc *res, Desc *a);
int op_null(Desc *res, Desc *a);
int op_value(Desc *res, Desc *a);
void rt_cat_reset(void);
/* and in rt_struct.ticn */
int op_power(Desc *res, Desc *a, Desc *b);
int op_swap(Desc *res, Desc *a, Desc *b);
int op_rasgn(Desc *res, Desc *site, Desc *a, Desc *b);
int op_rswap(Desc *res, Desc *site, Desc *a, Desc *b);
int op_toby(Desc *res, Desc *site, Desc *a, Desc *b, Desc *c);
int op_subsc(Desc *res, Desc *x, Desc *i);
int op_sect(Desc *res, Desc *x, Desc *i, Desc *j);
int op_field(Desc *res, Desc *r, Desc *name);
int op_llist(Desc *res, int32_t n, Desc *argv);
int op_bang(Desc *res, Desc *site, Desc *x);
int op_random(Desc *res, Desc *x);
int op_refresh(Desc *res, Desc *x);
int op_tabmat(Desc *res, Desc *site, Desc *x);
Telem **table_snapshot(Table *t, word *n);
word rt_field_index(Record *r, const Desc *name, void **cache);
int rt_strcmp(word la, const char *pa, word lb, const char *pb);
int rt_table_subsc(Desc *res, Table *t, uword kdw, word kv, int32_t direct);

/* builtins exported for the compiler */
#define BI(name) extern Proc bi_##name;
#include "builtins.def"
#undef BI

#endif
