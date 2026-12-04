/*
 * rt_msg.c -- Unicon's messaging files: open(uri, "m", header, ...) for
 * HTTP, HTTPS, finger, SMTP (mailto:) and POP, written from the
 * description in "Programming with Unicon" (Messaging Facilities).
 *
 *    http://host[:port]/path, https://...   read the resource; data
 *        written before the first read is sent as the body of a POST.
 *        Mode "ms" asks only for the header (HEAD); "m-" skips the
 *        verification of an HTTPS server's certificate.  M["Status-Code"],
 *        M["Reason-Phrase"] and M["Header-Name"] give the response;
 *        key(M) generates the names.
 *    finger://host[/user]                    read the reply.
 *    mailto:address                          write a message; close()
 *        sends it, through $UNICON_SMTPSERVER (host[:port], default
 *        localhost), from $UNICON_USERADDRESS (default user@host).
 *    pop://user:password@host[:port]         read(M) and !M produce whole
 *        messages; M[i] is message i, *M the number of messages;
 *        delete(M, i) and pop(M) remove messages when close() succeeds.
 *
 * Extra arguments to open() are header lines ("Name: value") sent with
 * the request or message.  HTTPS loads OpenSSL (libssl) when it is first
 * used, so programs that do not use it do not depend on it.
 */
#include "rt.h"
#include <errno.h>
#include <stdlib.h>
#include <strings.h>
#include <unistd.h>
#include <dlfcn.h>
#include <netdb.h>
#include <pwd.h>
#include <sys/socket.h>
#include <netinet/in.h>

extern word k_errno;

enum { P_HTTP,
       P_HTTPS,
       P_FINGER,
       P_SMTP,
       P_POP };

typedef struct Msg {
    int proto, fd, headonly, noverify;
    void *ssl;
    char *host, *path, *user, *pass;
    int port;
    /* input */
    char *rb;
    size_t rlen, rpos, rcap;
    int eof;
    /* the HTTP request (sent at the first read) and its response */
    int sent;
    char *req;
    size_t reqlen, reqcap; /* header lines from open() */
    char *body;
    size_t blen, bcap;     /* data written before reading */
    int nh, hcap;
    char **hn, **hv;       /* response headers */
    long long remain;      /* body bytes left (-1: to EOF) */
    int chunked;
    /* SMTP */
    int bol;               /* at the start of a body line */
    /* POP */
    int npop, next;
    char **popmsg, *popdel;
    int st;  /* the file's status (rt_msg_open) */
    int err; /* a system error (errno) to report on the main thread */
} Msg;

/* ---------------------------------------------------------------------
 * TLS through a dynamically loaded libssl.
 */
static struct {
    int loaded;
    void *(*client_method)(void);
    void *(*ctx_new)(void *);
    int (*ctx_default_paths)(void *);
    void (*ctx_set_verify)(void *, int, void *);
    void *(*ssl_new)(void *);
    int (*set_fd)(void *, int);
    long (*ctrl)(void *, int, long, void *);
    int (*set1_host)(void *, const char *);
    int (*connect)(void *);
    int (*read)(void *, void *, int);
    int (*write)(void *, const void *, int);
    int (*shutdown)(void *);
    void (*ssl_free)(void *);
    void *ctx[2];
} tls;

static int
tls_load(void)
{
    if (tls.loaded) {
        return tls.loaded > 0;
    }
    void *h = dlopen("libssl.so.3", RTLD_NOW | RTLD_GLOBAL);
    if (!h) {
        h = dlopen("libssl.so", RTLD_NOW | RTLD_GLOBAL);
    }
    tls.loaded = -1;
    if (!h) {
        return 0;
    }
#define SYM(field, name) if (!(*(void **)&tls.field = dlsym(h, name))) return 0
    SYM(client_method, "TLS_client_method");
    SYM(ctx_new, "SSL_CTX_new");
    SYM(ctx_default_paths, "SSL_CTX_set_default_verify_paths");
    SYM(ctx_set_verify, "SSL_CTX_set_verify");
    SYM(ssl_new, "SSL_new");
    SYM(set_fd, "SSL_set_fd");
    SYM(ctrl, "SSL_ctrl");
    SYM(set1_host, "SSL_set1_host");
    SYM(connect, "SSL_connect");
    SYM(read, "SSL_read");
    SYM(write, "SSL_write");
    SYM(shutdown, "SSL_shutdown");
    SYM(ssl_free, "SSL_free");
#undef SYM
    tls.loaded = 1;
    return 1;
}

/* the TLS library and context v, made on the main thread (before a
 * helper connects: doc/threads.md stage 6); 0 if there is none */
static int
tls_prepare(int v)
{
    if (!tls_load()) {
        return 0;
    }
    if (!tls.ctx[v]) {
        tls.ctx[v] = tls.ctx_new(tls.client_method());
        if (!tls.ctx[v]) {
            return 0;
        }
        tls.ctx_default_paths(tls.ctx[v]);
        tls.ctx_set_verify(tls.ctx[v], v ? 1 : 0, NULL); /* SSL_VERIFY_PEER */
    }
    return 1;
}

static int
tls_start(Msg *m)
{
    int v = m->noverify ? 0 : 1;
    if (tls.loaded <= 0 || !tls.ctx[v]) { /* (tls_prepare failed) */
        return 0;
    }
    void *s = tls.ssl_new(tls.ctx[v]);
    if (!s) {
        return 0;
    }
    tls.set_fd(s, m->fd);
    tls.ctrl(s, 55, 0, m->host); /* SSL_set_tlsext_host_name: SNI */
    if (v) {
        tls.set1_host(s, m->host);
    }
    if (tls.connect(s) != 1) {
        tls.ssl_free(s);
        return 0;
    }
    m->ssl = s;
    return 1;
}

/* ---------------------------------------------------------------------
 * The connection.
 */
/* the connection's descriptor, or -1; errors go to m->err (a helper may
 * run this: the runtime's globals are the main thread's) */
static int
tcp_connect(Msg *m, const char *host, int port)
{
    struct addrinfo hints, *ai, *p;
    char ps[16];
    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_STREAM;
    snprintf(ps, sizeof ps, "%d", port);
    int rc = getaddrinfo(host, ps, &hints, &ai);
    if (rc != 0) {
        m->err = rc == EAI_SYSTEM ? errno : ENOENT;
        return -1;
    }
    int fd = -1;
    for (p = ai; p; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) {
            continue;
        }
        if (connect(fd, p->ai_addr, p->ai_addrlen) == 0) {
            break;
        }
        m->err = errno;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(ai);
    return fd;
}

static int
sendall(Msg *m, const char *s, size_t n)
{
    while (n > 0) {
        ssize_t w = m->ssl ? tls.write(m->ssl, s, (int)n) : write(m->fd, s, n);
        if (w <= 0) {
            if (!m->ssl && w < 0 && errno == EINTR) {
                continue;
            }
            m->err = errno;
            return 0;
        }
        s += w;
        n -= (size_t)w;
    }
    return 1;
}

static int
sendstr(Msg *m, const char *s)
{
    return sendall(m, s, strlen(s));
}

/* more input into the buffer; 0 at end of file */
static int
fill(Msg *m)
{
    if (m->eof) {
        return 0;
    }
    if (m->rpos > 0) {
        memmove(m->rb, m->rb + m->rpos, m->rlen - m->rpos);
        m->rlen -= m->rpos;
        m->rpos = 0;
    }
    if (m->rlen == m->rcap) {
        m->rcap = m->rcap ? 2 * m->rcap : 8192;
        m->rb = realloc(m->rb, m->rcap);
    }
    ssize_t r;
    do {
        r = m->ssl ? tls.read(m->ssl, m->rb + m->rlen, (int)(m->rcap - m->rlen))
                   : read(m->fd, m->rb + m->rlen, m->rcap - m->rlen);
    } while (r < 0 && !m->ssl && errno == EINTR);
    if (r <= 0) {
        m->eof = 1;
        return 0;
    }
    m->rlen += (size_t)r;
    return 1;
}

/* the next protocol line, without its CR LF, in a malloc'd string */
static char *
getline1(Msg *m)
{
    for (;;) {
        char *nl = memchr(m->rb + m->rpos, '\n', m->rlen - m->rpos);
        if (nl) {
            size_t n = (size_t)(nl - (m->rb + m->rpos));
            char *s = malloc(n + 1);
            memcpy(s, m->rb + m->rpos, n);
            if (n > 0 && s[n - 1] == '\r') {
                n--;
            }
            s[n] = 0;
            m->rpos += (size_t)(nl - (m->rb + m->rpos)) + 1;
            return s;
        }
        if (!fill(m)) {
            if (m->rpos == m->rlen) {
                return NULL;
            }
            size_t n = m->rlen - m->rpos;
            char *s = malloc(n + 1);
            memcpy(s, m->rb + m->rpos, n);
            s[n] = 0;
            m->rpos = m->rlen;
            return s;
        }
    }
}

/* a server reply line: the SMTP code, or 1 for POP +OK, else 0 */
static int
reply(Msg *m)
{
    int code = 0;
    for (;;) {
        char *s = getline1(m);
        if (!s) {
            return 0;
        }
        if (m->proto == P_POP) {
            code = strncmp(s, "+OK", 3) == 0;
            free(s);
            return code;
        }
        code = atoi(s);
        int more = strlen(s) > 3 && s[3] == '-'; /* a multi-line SMTP reply */
        free(s);
        if (!more) {
            return code;
        }
    }
}

static void
addheader(Msg *m, const char *n, size_t nl, const char *v)
{
    if (m->nh == m->hcap) {
        m->hcap = m->hcap ? 2 * m->hcap : 16;
        m->hn = realloc(m->hn, m->hcap * sizeof(char *));
        m->hv = realloc(m->hv, m->hcap * sizeof(char *));
    }
    m->hn[m->nh] = strndup(n, nl);
    m->hv[m->nh] = strdup(v);
    m->nh++;
}

static void
reqappend(char **buf, size_t *len, size_t *cap, const char *s, size_t n)
{
    if (*len + n + 1 > *cap) {
        *cap = (*len + n + 1) * 2;
        *buf = realloc(*buf, *cap);
    }
    memcpy(*buf + *len, s, n);
    *len += n;
    (*buf)[*len] = 0;
}

/* does the user's header list name header h? */
static int
hasheader(Msg *m, const char *h)
{
    size_t n = strlen(h);
    for (const char *p = m->req; p && *p;) {
        if (strncasecmp(p, h, n) == 0 && p[n] == ':') {
            return 1;
        }
        p = strchr(p, '\n');
        if (p) {
            p++;
        }
    }
    return 0;
}

/* HTTP: send the request and read the response header */
static int
http_request(Msg *m)
{
    if (m->sent) {
        return 1;
    }
    m->sent = 1;
    char line[1024];
    const char *method = m->headonly ? "HEAD" : m->blen > 0 ? "POST"
                                                            : "GET";
    snprintf(line, sizeof line, "%s %s HTTP/1.1\r\n", method, m->path);
    if (!sendstr(m, line)) {
        return 0;
    }
    if (!hasheader(m, "Host")) {
        int defport = m->proto == P_HTTPS ? 443 : 80;
        if (m->port == defport) {
            snprintf(line, sizeof line, "Host: %s\r\n", m->host);
        } else {
            snprintf(line, sizeof line, "Host: %s:%d\r\n", m->host, m->port);
        }
        if (!sendstr(m, line)) {
            return 0;
        }
    }
    if (!hasheader(m, "User-Agent") && !sendstr(m, "User-Agent: Unicon Messaging/10.0\r\n")) {
        return 0;
    }
    if (m->req && !sendstr(m, m->req)) {
        return 0;
    }
    if (m->blen > 0) {
        if (!hasheader(m, "Content-Type") &&
            !sendstr(m, "Content-Type: application/x-www-form-urlencoded\r\n")) {
            return 0;
        }
        snprintf(line, sizeof line, "Content-Length: %zu\r\n", m->blen);
        if (!sendstr(m, line)) {
            return 0;
        }
    }
    if (!sendstr(m, "Connection: close\r\n\r\n")) {
        return 0;
    }
    if (m->blen > 0 && !sendall(m, m->body, m->blen)) {
        return 0;
    }
    /* the status line and the header */
    char *s = getline1(m);
    if (!s) {
        return 0;
    }
    char *sp = strchr(s, ' ');
    if (sp) {
        char *code = sp + 1, *reason = strchr(code, ' ');
        addheader(m, "Status-Code", 11, "");
        free(m->hv[m->nh - 1]);
        m->hv[m->nh - 1] = strndup(code, reason ? (size_t)(reason - code) : strlen(code));
        addheader(m, "Reason-Phrase", 13, reason ? reason + 1 : "");
    }
    free(s);
    m->remain = -1;
    while ((s = getline1(m)) && *s) {
        char *c = strchr(s, ':');
        if (c) {
            char *v = c + 1;
            while (*v == ' ' || *v == '\t') {
                v++;
            }
            addheader(m, s, (size_t)(c - s), v);
            if (strncasecmp(s, "Content-Length", 14) == 0 && c - s == 14) {
                m->remain = atoll(v);
            }
            if (strncasecmp(s, "Transfer-Encoding", 17) == 0 && strcasestr(v, "chunked")) {
                m->chunked = 1;
            }
        }
        free(s);
    }
    free(s);
    if (m->headonly) {
        m->remain = 0;
    }
    return 1;
}

/* the next n bytes or fewer of an HTTP body (chunked or not) into out;
 * the number read, 0 at the end */
static size_t
http_body(Msg *m, char *out, size_t n)
{
    if (m->chunked) {
        if (m->remain <= 0) {
            if (m->remain == 0) {
                char *s = getline1(m);
                free(s);
            } /* the chunk's CR LF */
            char *s = getline1(m);
            if (!s) {
                return 0;
            }
            m->remain = strtoll(s, NULL, 16);
            free(s);
            if (m->remain == 0) {
                m->chunked = 0;
                return 0;
            }
        }
    } else if (m->remain == 0) {
        return 0;
    }
    if (m->rpos == m->rlen && !fill(m)) {
        return 0;
    }
    size_t k = m->rlen - m->rpos;
    if (k > n) {
        k = n;
    }
    if (m->remain >= 0 && (long long)k > m->remain) {
        k = (size_t)m->remain;
    }
    memcpy(out, m->rb + m->rpos, k);
    m->rpos += k;
    if (m->remain > 0) {
        m->remain -= (long long)k;
        if (m->chunked && m->remain == 0) {
            m->remain = 0;
        }
    }
    return k;
}

/* ---------------------------------------------------------------------
 * POP.
 */
static int
pop_cmd(Msg *m, const char *cmd)
{
    return sendstr(m, cmd) && sendstr(m, "\r\n") && reply(m);
}

/* message i (1-based), fetched once */
static char *
pop_get(Msg *m, int i)
{
    if (i < 1 || i > m->npop) {
        return NULL;
    }
    if (m->popmsg[i - 1]) {
        return m->popmsg[i - 1];
    }
    char cmd[32];
    snprintf(cmd, sizeof cmd, "RETR %d", i);
    if (!pop_cmd(m, cmd)) {
        return NULL;
    }
    char *buf = NULL;
    size_t len = 0, cap = 0;
    char *s;
    while ((s = getline1(m))) {
        if (strcmp(s, ".") == 0) {
            free(s);
            break;
        }
        const char *t = s[0] == '.' ? s + 1 : s; /* dot-stuffing */
        reqappend(&buf, &len, &cap, t, strlen(t));
        reqappend(&buf, &len, &cap, "\n", 1);
        free(s);
    }
    if (!buf) {
        buf = strdup("");
    }
    m->popmsg[i - 1] = buf;
    return buf;
}

/* ---------------------------------------------------------------------
 * Opening and closing.
 */
static int
parse_uri(Msg *m, const char *uri)
{
    const char *p = strstr(uri, "://"), *scheme_end;
    if (strncasecmp(uri, "mailto:", 7) == 0) {
        m->proto = P_SMTP;
        m->path = strdup(uri + 7);
        return 1;
    }
    if (!p) {
        return 0;
    }
    scheme_end = p;
    p += 3;
    size_t sl = (size_t)(scheme_end - uri);
    if (sl == 4 && strncasecmp(uri, "http", 4) == 0) {
        m->proto = P_HTTP;
        m->port = 80;
    } else if (sl == 5 && strncasecmp(uri, "https", 5) == 0) {
        m->proto = P_HTTPS;
        m->port = 443;
    } else if (sl == 6 && strncasecmp(uri, "finger", 6) == 0) {
        m->proto = P_FINGER;
        m->port = 79;
    } else if (sl == 3 && strncasecmp(uri, "pop", 3) == 0) {
        m->proto = P_POP;
        m->port = 110;
    } else {
        return 0;
    }
    const char *slash = strchr(p, '/');
    const char *hostend = slash ? slash : p + strlen(p);
    const char *at = memchr(p, '@', (size_t)(hostend - p));
    if (at) {
        const char *colon = memchr(p, ':', (size_t)(at - p));
        m->user = strndup(p, (size_t)((colon ? colon : at) - p));
        if (colon) {
            m->pass = strndup(colon + 1, (size_t)(at - colon - 1));
        }
        p = at + 1;
    }
    const char *colon = memchr(p, ':', (size_t)(hostend - p));
    m->host = strndup(p, (size_t)((colon ? colon : hostend) - p));
    if (colon) {
        m->port = atoi(colon + 1);
    }
    m->path = strdup(slash ? slash : "/");
    return *m->host != 0;
}

static void
msg_free(Msg *m)
{
    if (m->ssl) {
        tls.shutdown(m->ssl);
        tls.ssl_free(m->ssl);
    }
    if (m->fd >= 0) {
        close(m->fd);
    }
    for (int i = 0; i < m->nh; i++) {
        free(m->hn[i]);
        free(m->hv[i]);
    }
    for (int i = 0; i < m->npop; i++) {
        free(m->popmsg[i]);
    }
    free(m->hn);
    free(m->hv);
    free(m->popmsg);
    free(m->popdel);
    free(m->host);
    free(m->path);
    free(m->user);
    free(m->pass);
    free(m->rb);
    free(m->req);
    free(m->body);
    free(m);
}

static Msg *
getmsg(File *f)
{
    if (!(f->status & Fs_Messaging) || !f->aux) {
        Desc d = mkptr(D_File, f);
        rt_error(1208, &d);
    }
    rt_io_quiesce((FILE *)f->aux); /* a helper may have it (doc/threads.md stage 6) */
    return f->aux;
}

static int
smtp_start(Msg *m)
{
    char server[256], line[1024], me[256];
    const char *s = getenv("UNICON_SMTPSERVER");
    snprintf(server, sizeof server, "%s", s && *s ? s : "localhost");
    char *colon = strrchr(server, ':');
    int port = 25;
    if (colon) {
        *colon = 0;
        port = atoi(colon + 1);
    }
    m->host = strdup(server);
    if ((m->fd = tcp_connect(m, server, port)) < 0) {
        return 0;
    }
    if (gethostname(me, sizeof me) != 0) {
        strcpy(me, "localhost");
    }
    me[sizeof me - 1] = 0;
    const char *from = getenv("UNICON_USERADDRESS");
    char deffrom[512];
    if (!from || !*from) {
        struct passwd pwb, *pw = NULL;
        char pwbuf[1024];
        if (getpwuid_r(getuid(), &pwb, pwbuf, sizeof pwbuf, &pw) != 0) {
            pw = NULL; /* (getpwuid_r: a helper may run this) */
        }
        snprintf(deffrom, sizeof deffrom, "%s@%s", pw ? pw->pw_name : "unknown", me);
        from = deffrom;
    }
    if (reply(m) != 220) {
        return 0;
    }
    snprintf(line, sizeof line, "HELO %s\r\n", me);
    if (!sendstr(m, line) || reply(m) != 250) {
        return 0;
    }
    snprintf(line, sizeof line, "MAIL FROM:<%s>\r\n", from);
    if (!sendstr(m, line) || reply(m) != 250) {
        return 0;
    }
    snprintf(line, sizeof line, "RCPT TO:<%s>\r\n", m->path);
    if (!sendstr(m, line)) {
        return 0;
    }
    int c = reply(m);
    if (c != 250 && c != 251) {
        return 0;
    }
    if (!sendstr(m, "DATA\r\n") || reply(m) != 354) {
        return 0;
    }
    /* the message header: From, To, then the caller's lines */
    if (!hasheader(m, "From")) {
        snprintf(line, sizeof line, "From: %s\r\n", from);
        sendstr(m, line);
    }
    if (!hasheader(m, "To")) {
        snprintf(line, sizeof line, "To: %s\r\n", m->path);
        sendstr(m, line);
    }
    if (m->req) {
        sendstr(m, m->req);
    }
    m->bol = 1;
    return sendstr(m, "\r\n");
}

static int
pop_start(Msg *m)
{
    char cmd[600];
    if ((m->fd = tcp_connect(m, m->host, m->port)) < 0) {
        return 0;
    }
    if (!reply(m)) {
        return 0;
    }
    snprintf(cmd, sizeof cmd, "USER %s", m->user ? m->user : "");
    if (!pop_cmd(m, cmd)) {
        return 0;
    }
    snprintf(cmd, sizeof cmd, "PASS %s", m->pass ? m->pass : "");
    if (!pop_cmd(m, cmd)) {
        return 0;
    }
    if (!sendstr(m, "STAT\r\n")) {
        return 0;
    }
    char *s = getline1(m);
    if (!s || strncmp(s, "+OK", 3) != 0) {
        free(s);
        return 0;
    }
    m->npop = atoi(s + 3);
    free(s);
    m->popmsg = calloc((size_t)m->npop + 1, sizeof(char *));
    m->popdel = calloc((size_t)m->npop + 1, 1);
    m->next = 1;
    return 1;
}

/* report m's system error, on the main thread */
static void
msg_seterr(Msg *m)
{
    if (m->err) {
        rt_set_syserr(m->err);
        m->err = 0;
    }
}

/* connect and start the exchange (a helper may run this); 1 if done */
static int
msg_start(void *arg)
{
    Msg *m = arg;
    int ok;
    m->st = Fs_Messaging | Fs_Read | Fs_Write;
    switch (m->proto) {
        case P_SMTP:
            ok = smtp_start(m);
            m->st = Fs_Messaging | Fs_Write;
            break;
        case P_POP:
            ok = pop_start(m);
            m->st = Fs_Messaging | Fs_Read;
            break;
        default:
            ok = (m->fd = tcp_connect(m, m->host, m->port)) >= 0 && (m->proto != P_HTTPS || tls_start(m));
            if (ok && m->proto == P_FINGER) {
                const char *u = m->path[0] == '/' ? m->path + 1 : m->path;
                ok = sendstr(m, u) && sendstr(m, "\r\n");
                m->sent = 1;
                m->remain = -1;
            }
    }
    return ok;
}

/* a helper opened (or failed to open) thread t's messaging file */
static void
open_done(void *t, void *arg, int ok)
{
    Msg *m = arg;
    msg_seterr(m);
    if (!ok) {
        msg_free(m);
        rt_io_finish_int(t, 0, 0, 0);
        return;
    }
    Desc *d = rt_io_dest(t); /* the name, kept there by rt_msg_open */
    File *f = rt_file_new(NULL, *d, m->st);
    f->aux = m;
    *d = mkptr(D_File, f);
    rt_io_finish_val(t, d);
}

int
rt_msg_open(Desc name, const char *mode, int nargs, Desc *argv, Desc *res)
{
    Msg *m = calloc(1, sizeof *m);
    m->fd = -1;
    m->headonly = strchr(mode, 's') != NULL;
    m->noverify = strchr(mode, '-') != NULL;
    if (!parse_uri(m, rt_cname(&name))) {
        msg_free(m);
        rt_error(1201, &name);
    }
    /* header lines from open()'s other arguments */
    for (int i = 2; i < nargs; i++) {
        Desc s;
        if (IsNull(argv[i])) {
            continue;
        }
        if (!cnv_str(&argv[i], &s)) {
            rt_error(103, &argv[i]);
        }
        reqappend(&m->req, &m->reqlen, &m->reqcap, StrLoc(s), (size_t)StrLen(s));
        reqappend(&m->req, &m->reqlen, &m->reqcap, "\r\n", 2);
    }
    if (m->proto == P_HTTPS) {
        tls_prepare(m->noverify ? 0 : 1);
    }
    /* with threads, the connection and the exchange that opens it are a
     * helper's; the thread waits (name is kept in res meanwhile) */
    void *t = rt_io_waiter();
    if (t && rt_io_submit_call(msg_start, open_done, m, m, t)) {
        *res = name;
        rt_io_park(res);
        return S_Block;
    }
    int ok = msg_start(m);
    msg_seterr(m);
    if (!ok) {
        msg_free(m);
        return S_Fail;
    }
    File *f = rt_file_new(NULL, name, m->st);
    f->aux = m;
    *res = mkptr(D_File, f);
    return S_Ret;
}

/* finish the exchange and free m (a helper may run this): S_Ret or S_Fail;
 * the system error is left in m->err for the caller... which has freed m,
 * so it is returned through arg's err */
typedef struct {
    Msg *m;
    int err;
} CloseArg;

static int msg_finish(Msg *m);

static int
close_call(void *arg)
{
    CloseArg *a = arg;
    int r = msg_finish(a->m);
    a->err = a->m->err;
    msg_free(a->m);
    return r;
}

static void
close_done(void *t, void *arg, int r)
{
    CloseArg *a = arg;
    if (a->err) {
        rt_set_syserr(a->err);
    }
    free(a);
    if (r == S_Ret) {
        rt_io_finish_val(t, rt_io_dest(t)); /* the file (close's result) */
    } else {
        rt_io_finish_int(t, 0, 0, 0);
    }
}

int
rt_msg_close(File *f, Desc *res)
{
    Msg *m = f->aux;
    int r;
    if (!m) {
        return S_Ret;
    }
    rt_io_quiesce((FILE *)m);
    f->aux = NULL;
    if (m->proto == P_SMTP || m->proto == P_POP) { /* (others: nothing to exchange) */
        void *t = rt_io_waiter();
        CloseArg *a;
        if (t && (a = calloc(1, sizeof *a))) {
            a->m = m;
            if (rt_io_submit_call(close_call, close_done, a, m, t)) {
                *res = mkptr(D_File, f);
                rt_io_park(res);
                return S_Block;
            }
            free(a);
        }
    }
    r = msg_finish(m);
    msg_seterr(m);
    msg_free(m);
    *res = nulldesc;
    return r;
}

static int
msg_finish(Msg *m)
{
    int r = S_Ret;
    if (m->proto == P_SMTP) {
        if (!sendstr(m, m->bol ? ".\r\n" : "\r\n.\r\n") || reply(m) != 250) {
            r = S_Fail;
        }
        sendstr(m, "QUIT\r\n");
        reply(m);
    } else if (m->proto == P_POP) {
        char cmd[32];
        for (int i = 1; i <= m->npop; i++) {
            if (m->popdel[i - 1]) {
                snprintf(cmd, sizeof cmd, "DELE %d", i);
                if (!pop_cmd(m, cmd)) {
                    r = S_Fail;
                }
            }
        }
        if (!pop_cmd(m, "QUIT")) {
            r = S_Fail;
        }
    }
    return r;
}

/* ---------------------------------------------------------------------
 * Reading and writing.
 */

/* a line (line set) or up to n bytes, malloc'd into *bufp and *lenp; 0 at
 * end of file.  A helper may run this */
static int
msg_read_c(Msg *m, word n, int line, char **bufp, size_t *lenp)
{
    if (m->proto == P_POP) {
        /* POP: whole messages, skipping deleted ones */
        while (m->next <= m->npop && m->popdel[m->next - 1]) {
            m->next++;
        }
        if (m->next > m->npop) {
            return 0;
        }
        char *s = pop_get(m, m->next++);
        if (!s) {
            return 0;
        }
        *lenp = strlen(s);
        if (!(*bufp = malloc(*lenp + 1))) {
            return 0;
        }
        memcpy(*bufp, s, *lenp + 1); /* (pop_get's copy stays m's) */
        return 1;
    }
    if (m->proto == P_SMTP) {
        return 0;
    }
    if ((m->proto == P_HTTP || m->proto == P_HTTPS) && !http_request(m)) {
        return 0;
    }
    char *buf = NULL;
    size_t len = 0, cap = 0;
    char tmp[4096];
    if (line) {
        for (;;) {
            char c;
            size_t k = m->proto == P_FINGER ? (m->rpos < m->rlen || fill(m) ? (c = m->rb[m->rpos++], 1) : 0)
                                            : http_body(m, &c, 1);
            if (k == 0) {
                if (len == 0 && !buf) {
                    return 0;
                }
                break;
            }
            if (c == '\n') {
                break;
            }
            reqappend(&buf, &len, &cap, &c, 1);
        }
        if (len > 0 && buf[len - 1] == '\r') {
            len--;
        }
    } else {
        while ((word)len < n) {
            size_t want = (size_t)n - len < sizeof tmp ? (size_t)n - len : sizeof tmp, k;
            if (m->proto == P_FINGER) {
                if (m->rpos == m->rlen && !fill(m)) {
                    k = 0;
                } else {
                    k = m->rlen - m->rpos < want ? m->rlen - m->rpos : want;
                    memcpy(tmp, m->rb + m->rpos, k);
                    m->rpos += k;
                }
            } else {
                k = http_body(m, tmp, want);
            }
            if (k == 0) {
                break;
            }
            reqappend(&buf, &len, &cap, tmp, k);
        }
        if (len == 0) {
            free(buf);
            return 0;
        }
    }
    *bufp = buf;
    *lenp = len;
    return 1;
}

int
rt_msg_read(File *f, word n, int line, Desc *out)
{
    Msg *m = getmsg(f);
    char *buf = NULL;
    size_t len = 0;
    int r = msg_read_c(m, n, line, &buf, &len);
    msg_seterr(m);
    if (r) {
        *out = rt_strdup(buf ? buf : "", (word)len);
    }
    free(buf);
    return r;
}

/* read() and reads() of a messaging file with threads: a helper reads
 * (jobs on one file run one at a time), the thread waits; 1 if handed off */
typedef struct {
    Msg *m;
    word n;
    int line;
    char *buf;
    size_t len;
} ReadArg;

static int
read_call(void *arg)
{
    ReadArg *a = arg;
    return msg_read_c(a->m, a->n, a->line, &a->buf, &a->len);
}

static void
read_done(void *t, void *arg, int r)
{
    ReadArg *a = arg;
    msg_seterr(a->m);
    rt_io_finish(t, r, a->buf ? a->buf : "", (word)a->len, 0);
    free(a->buf);
    free(a);
}

int
rt_msg_handoff(File *f, word n, int line, Desc *res)
{
    void *t = rt_io_waiter();
    ReadArg *a;
    if (!t || !(f->status & Fs_Messaging) || !f->aux || !(a = calloc(1, sizeof *a))) {
        return 0;
    }
    a->m = f->aux;
    a->n = n;
    a->line = line;
    if (!rt_io_submit_call(read_call, read_done, a, a->m, t)) {
        free(a);
        return 0;
    }
    rt_io_park(res);
    return 1;
}

void
rt_msg_write(File *f, const char *s, word n)
{
    Msg *m = getmsg(f);
    if (m->proto == P_SMTP) {
        /* the body, with lines that start with "." doubled */
        for (word i = 0; i < n; i++) {
            if (m->bol && s[i] == '.') {
                sendall(m, ".", 1);
            }
            if (s[i] == '\n') {
                if (!(i > 0 && s[i - 1] == '\r')) {
                    sendall(m, "\r", 1);
                }
                m->bol = 1;
            } else {
                m->bol = 0;
            }
            sendall(m, s + i, 1);
        }
        return;
    }
    if ((m->proto == P_HTTP || m->proto == P_HTTPS) && !m->sent) {
        reqappend(&m->body, &m->blen, &m->bcap, s, (size_t)n);
    } else if (m->proto != P_POP && !sendall(m, s, (size_t)n)) {
        Desc d = mkptr(D_File, f);
        rt_error(214, &d);
    }
}

/* ---------------------------------------------------------------------
 * M[x], key(M), *M, delete(M, i), pop(M).
 */
int
rt_msg_subsc(File *f, const Desc *x, Desc *out)
{
    Msg *m = getmsg(f);
    if (m->proto == P_POP) {
        word i;
        if (!cnv_int(x, &i)) {
            rt_error(101, x);
        }
        if (i < 1 || i > m->npop || m->popdel[i - 1]) {
            return S_Fail;
        }
        char *s = pop_get(m, (int)i);
        if (!s) {
            return S_Fail;
        }
        *out = rt_strdup(s, (word)strlen(s));
        return S_Ret;
    }
    Desc s;
    if (!cnv_str(x, &s)) {
        rt_error(103, x);
    }
    if ((m->proto == P_HTTP || m->proto == P_HTTPS) && !http_request(m)) {
        return S_Fail;
    }
    for (int i = 0; i < m->nh; i++) {
        if ((word)strlen(m->hn[i]) == StrLen(s) && strncasecmp(m->hn[i], StrLoc(s), (size_t)StrLen(s)) == 0) {
            *out = rt_strdup(m->hv[i], (word)strlen(m->hv[i]));
            return S_Ret;
        }
    }
    return S_Fail;
}

/* key(M): the header names, or POP message numbers */
List *
rt_msg_keys(File *f)
{
    Msg *m = getmsg(f);
    List *l = list_new(0, NULL);
    Desc ld = mkptr(D_List, l);
    rt_pushroot(&ld);
    if (m->proto == P_POP) {
        for (int i = 1; i <= m->npop; i++) {
            if (!m->popdel[i - 1]) {
                Desc d = mkint(i);
                list_put(l, &d);
            }
        }
    } else {
        if (m->proto == P_HTTP || m->proto == P_HTTPS) {
            http_request(m);
        }
        for (int i = 0; i < m->nh; i++) {
            Desc d = rt_strdup(m->hn[i], (word)strlen(m->hn[i]));
            list_put(l, &d);
        }
    }
    rt_poproots(1);
    return l;
}

word
rt_msg_size(File *f)
{
    Msg *m = getmsg(f);
    if (m->proto != P_POP) {
        return 0;
    }
    word n = 0;
    for (int i = 0; i < m->npop; i++) {
        n += !m->popdel[i];
    }
    return n;
}

void
rt_msg_delete(File *f, const Desc *x)
{
    Msg *m = getmsg(f);
    word i;
    if (m->proto != P_POP) {
        Desc d = mkptr(D_File, f);
        rt_error(1213, &d);
    }
    if (!cnv_int(x, &i)) {
        rt_error(101, x);
    }
    if (i >= 1 && i <= m->npop) {
        m->popdel[i - 1] = 1;
    }
}

/* pop(M): the first message not deleted, which is then deleted */
int
rt_msg_pop(File *f, Desc *out)
{
    Msg *m = getmsg(f);
    if (m->proto != P_POP) {
        Desc d = mkptr(D_File, f);
        rt_error(1213, &d);
    }
    for (int i = 1; i <= m->npop; i++) {
        if (!m->popdel[i - 1]) {
            char *s = pop_get(m, i);
            if (!s) {
                return S_Fail;
            }
            *out = rt_strdup(s, (word)strlen(s));
            m->popdel[i - 1] = 1;
            return S_Ret;
        }
    }
    return S_Fail;
}
