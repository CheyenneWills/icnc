/*
 * rt_window.c -- Icon's graphics facilities on X11: windows (open with
 * mode "g"), their attributes, drawing, text, events, colors, palettes
 * and images.  Behavior follows Icon 9.5 (public domain) and "Graphics
 * Programming in Icon"; the code is written for this runtime.
 *
 * libX11 is loaded when a program first opens a window, so programs that
 * do not use graphics do not depend on it.  Each canvas keeps a pixmap
 * with its contents (Pixel reads it; exposed areas are copied from it)
 * and an Icon list of events (what Pending() returns).  A window value
 * is a File whose aux points to a binding of a canvas (WState) and a
 * graphics context (WContext): Clone shares the canvas, Couple pairs a
 * canvas with another window's context.
 *
 * Differences from Icon: colors are not gamma-corrected (gamma is 1.0),
 * images are read and written as GIF only, and mutable colors (NewColor)
 * are not available on TrueColor displays.
 */
#include "rt.h"
#include <stdlib.h>
#include <ctype.h>
#include <math.h>
#include <dlfcn.h>
#include <errno.h>
#include <unistd.h>
#include <sys/select.h>
#include <sys/time.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include "rt_graphics.h"

extern word k_errno;
extern int parsecolor(void *w, char *buf, long *r, long *g, long *b);
extern const unsigned char rt_allchars[];
extern int rt_list_gen(Desc *res, Desc *site, List *l);

/* ---------------------------------------------------------------------
 * libX11, loaded at the first window.
 */
#define XFUNCS \
   F(Display *, XOpenDisplay, (const char *)) \
   F(int, XCloseDisplay, (Display *)) \
   F(Window, XCreateSimpleWindow, (Display *, Window, int, int, unsigned, unsigned, unsigned, unsigned long, unsigned long)) \
   F(int, XDestroyWindow, (Display *, Window)) \
   F(int, XMapWindow, (Display *, Window)) \
   F(int, XUnmapWindow, (Display *, Window)) \
   F(int, XRaiseWindow, (Display *, Window)) \
   F(int, XLowerWindow, (Display *, Window)) \
   F(int, XSelectInput, (Display *, Window, long)) \
   F(int, XStoreName, (Display *, Window, const char *)) \
   F(int, XSetIconName, (Display *, Window, const char *)) \
   F(Pixmap, XCreatePixmap, (Display *, Drawable, unsigned, unsigned, unsigned)) \
   F(int, XFreePixmap, (Display *, Pixmap)) \
   F(GC, XCreateGC, (Display *, Drawable, unsigned long, XGCValues *)) \
   F(int, XFreeGC, (Display *, GC)) \
   F(int, XChangeGC, (Display *, GC, unsigned long, XGCValues *)) \
   F(int, XCopyGC, (Display *, GC, unsigned long, GC)) \
   F(int, XSetClipRectangles, (Display *, GC, int, int, XRectangle *, int, int)) \
   F(int, XSetClipMask, (Display *, GC, Pixmap)) \
   F(int, XSetDashes, (Display *, GC, int, const char *, int)) \
   F(int, XDrawPoints, (Display *, Drawable, GC, XPoint *, int, int)) \
   F(int, XDrawLines, (Display *, Drawable, GC, XPoint *, int, int)) \
   F(int, XDrawSegments, (Display *, Drawable, GC, XSegment *, int)) \
   F(int, XDrawRectangles, (Display *, Drawable, GC, XRectangle *, int)) \
   F(int, XFillRectangles, (Display *, Drawable, GC, XRectangle *, int)) \
   F(int, XDrawArcs, (Display *, Drawable, GC, XArc *, int)) \
   F(int, XFillArcs, (Display *, Drawable, GC, XArc *, int)) \
   F(int, XFillPolygon, (Display *, Drawable, GC, XPoint *, int, int, int)) \
   F(int, XDrawString, (Display *, Drawable, GC, int, int, const char *, int)) \
   F(int, XDrawImageString, (Display *, Drawable, GC, int, int, const char *, int)) \
   F(int, XCopyArea, (Display *, Drawable, Drawable, GC, int, int, unsigned, unsigned, int, int)) \
   F(XFontStruct *, XLoadQueryFont, (Display *, const char *)) \
   F(int, XFreeFont, (Display *, XFontStruct *)) \
   F(int, XTextWidth, (XFontStruct *, const char *, int)) \
   F(char **, XListFonts, (Display *, const char *, int, int *)) \
   F(int, XFreeFontNames, (char **)) \
   F(int, XFlush, (Display *)) \
   F(int, XSync, (Display *, Bool)) \
   F(int, XPending, (Display *)) \
   F(int, XNextEvent, (Display *, XEvent *)) \
   F(int, XLookupString, (XKeyEvent *, char *, int, KeySym *, XComposeStatus *)) \
   F(Status, XParseColor, (Display *, Colormap, const char *, XColor *)) \
   F(Status, XAllocColor, (Display *, Colormap, XColor *)) \
   F(int, XQueryColor, (Display *, Colormap, XColor *)) \
   F(XImage *, XGetImage, (Display *, Drawable, int, int, unsigned, unsigned, unsigned long, int)) \
   F(Status, XGetGeometry, (Display *, Drawable, Window *, int *, int *, unsigned *, unsigned *, unsigned *, unsigned *)) \
   F(Bool, XTranslateCoordinates, (Display *, Window, Window, int, int, int *, int *, Window *)) \
   F(int, XMoveWindow, (Display *, Window, int, int)) \
   F(int, XResizeWindow, (Display *, Window, unsigned, unsigned)) \
   F(Bool, XQueryPointer, (Display *, Window, Window *, Window *, int *, int *, int *, int *, unsigned *)) \
   F(int, XWarpPointer, (Display *, Window, Window, int, int, unsigned, unsigned, int, int)) \
   F(int, XBell, (Display *, int)) \
   F(char *, XGetDefault, (Display *, const char *, const char *)) \
   F(int, XSetWMNormalHints, (Display *, Window, XSizeHints *)) \
   F(int, XWindowEvent, (Display *, Window, long, XEvent *)) \
   F(Atom, XInternAtom, (Display *, const char *, Bool)) \
   F(Status, XSetWMProtocols, (Display *, Window, Atom *, int)) \
   F(Pixmap, XCreateBitmapFromData, (Display *, Drawable, const char *, unsigned, unsigned)) \
   F(int, XDisplayKeycodes, (Display *, int *, int *)) \
   F(int, XPutImage, (Display *, Drawable, GC, XImage *, int, int, int, int, unsigned, unsigned)) \
   F(XImage *, XCreateImage, (Display *, Visual *, unsigned, int, int, char *, unsigned, unsigned, int, int)) \
   F(int, XFree, (void *))

#define F(ret, name, args) ret (*name) args;
static struct {
    int loaded;
    XFUNCS
} X;
#undef F

static int
x_load(void)
{
    if (X.loaded) {
        return X.loaded > 0;
    }
    X.loaded = -1;
    void *h = dlopen("libX11.so.6", RTLD_NOW | RTLD_GLOBAL);
    if (!h) {
        h = dlopen("libX11.so", RTLD_NOW | RTLD_GLOBAL);
    }
    if (!h) {
        return 0;
    }
#define F(ret, name, args) if (!(*(void **)&X.name = dlsym(h, #name))) return 0;
    XFUNCS
#undef F
    X.loaded = 1;
    return 1;
}

/* an XImage's own functions are in the structure */
#define GETPIXEL(im, x, y) ((im)->f.get_pixel((im), (x), (y)))
#define PUTPIXEL(im, x, y, p) ((im)->f.put_pixel((im), (x), (y), (p)))
#define DESTROYIMAGE(im) ((im)->f.destroy_image(im))

/* ---------------------------------------------------------------------
 * Canvases, contexts and bindings.
 */
enum { LS_SOLID,
       LS_DASHED,
       LS_STRIPED };
enum { FS_SOLID,
       FS_TEXTURED,
       FS_MASKED };

typedef struct WState {
    int refcount, serial;
    Display *disp;
    int screen;
    Window win;              /* 0: a hidden canvas */
    Pixmap pix;              /* the contents */
    int width, height;       /* canvas size */
    int posx, posy;          /* position on the screen */
    int x, y;                /* text cursor, in canvas coordinates */
    char *label, *iconlabel;
    Desc evq;                /* the event queue: an Icon list */
    unsigned long timestamp; /* of the last event, for &interval */
    int mapped, resizable, echo, cursor, closed;
    struct WState *next;
} WState;

typedef struct WContext {
    int refcount, serial;
    Display *disp;
    GC gc;
    unsigned long fg, bg;
    char fgname[128], bgname[128];
    XFontStruct *font;
    char fontname[256];
    int leading;
    int linewidth, linestyle, fillstyle, drawop, reverse;
    Pixmap stipple;
    char *patternname;
    int dx, dy;
    int clipx, clipy, clipw, cliph; /* clipw < 0: no clipping */
} WContext;

typedef struct WBinding {
    WState *ws;
    WContext *wc;
} WBinding;

static Display *display; /* one display connection */
static WState *wstates;  /* every canvas */
static int canvas_serial, context_serial;
static Atom wm_delete;

/* the window keywords */
static Desc kw_window = {D_Null, {0}}; /* &window */
static word kw_x, kw_y, kw_row, kw_col, kw_interval;
static int kw_control, kw_meta, kw_shift;

static void
mark_windows(void (*mark)(const Desc *))
{
    for (WState *ws = wstates; ws; ws = ws->next) {
        mark(&ws->evq);
    }
    mark(&kw_window);
}

#define FWIDTH(wc) ((wc)->font->max_bounds.width)
#define ASCENT(wc) ((wc)->font->ascent)
#define DESCENT(wc) ((wc)->font->descent)
#define FHEIGHT(wc) ((wc)->font->ascent + (wc)->font->descent)
#define LEADING(wc) ((wc)->leading)
#define ROWTOY(wc, row) (((row) - 1) * LEADING(wc) + ASCENT(wc))
#define COLTOX(wc, col) (((col) - 1) * FWIDTH(wc))
#define YTOROW(wc, y) ((y) > 0 ? (y) / LEADING(wc) + 1 : (y) / LEADING(wc))
#define XTOCOL(wc, x) (FWIDTH(wc) ? (x) / FWIDTH(wc) : (x))

static int
isWindow(const Desc *d)
{
    return !Qual(*d) && Type(*d) == T_File && (((File *)d->v.p)->status & Fs_Window);
}

static WBinding *
getwb(const Desc *d)
{
    File *f = d->v.p;
    if (!f->aux || ((WBinding *)f->aux)->ws->closed) {
        rt_error(142, d);
    }
    return f->aux;
}

/* the window argument: argv[0] if it is a window (then *warg = 1), else
 * &window */
static WBinding *
optwin(int nargs, Desc *argv, int *warg)
{
    if (nargs > 0 && isWindow(&argv[0])) {
        *warg = 1;
        return getwb(&argv[0]);
    }
    *warg = 0;
    if (!isWindow(&kw_window)) {
        rt_error(140, &kw_window);
    }
    return getwb(&kw_window);
}

static word
getint(const Desc *d)
{
    word i;
    if (!cnv_int(d, &i)) {
        rt_error(101, d);
    }
    return i;
}

static word
defint(int nargs, Desc *argv, int i, word def)
{
    if (i >= nargs || IsNull(argv[i])) {
        return def;
    }
    return getint(&argv[i]);
}

static double
getreal(const Desc *d)
{
    double r;
    if (!rt_cnv_real(d, &r)) {
        rt_error(102, d);
    }
    return r;
}

static char *
cstr(const Desc *d, char *buf, int n)
{
    Desc s;
    if (!cnv_str(d, &s)) {
        rt_error(103, d);
    }
    int k = StrLen(s) < n - 1 ? (int)StrLen(s) : n - 1;
    memcpy(buf, StrLoc(s), (size_t)k);
    buf[k] = 0;
    return buf;
}

static Desc
cstrdesc(const char *s)
{
    return rt_strdup(s, (word)strlen(s));
}

/* ---------------------------------------------------------------------
 * Colors.  Icon colors are 16-bit r,g,b values.
 */
static Visual *
visual(void)
{
    return DefaultVisual(display, DefaultScreen(display));
}
static Colormap
colormap(void)
{
    return DefaultColormap(display, DefaultScreen(display));
}

static int
shiftof(unsigned long mask)
{
    int s = 0;
    while (mask && !(mask & 1)) {
        mask >>= 1;
        s++;
    }
    return s;
}
static int
bitsof(unsigned long mask)
{
    int n = 0;
    mask >>= shiftof(mask);
    while (mask & 1) {
        mask >>= 1;
        n++;
    }
    return n;
}

static unsigned long
rgbpixel(long r, long g, long b)
{
    Visual *v = visual();
    if (v->class == TrueColor || v->class == DirectColor) {
        unsigned long p = 0;
        unsigned long m[3] = {v->red_mask, v->green_mask, v->blue_mask};
        long c[3] = {r, g, b};
        for (int i = 0; i < 3; i++) {
            int n = bitsof(m[i]);
            p |= ((unsigned long)(c[i] >> (16 - n)) << shiftof(m[i])) & m[i];
        }
        return p;
    }
    XColor xc;
    xc.red = (unsigned short)r;
    xc.green = (unsigned short)g;
    xc.blue = (unsigned short)b;
    xc.flags = DoRed | DoGreen | DoBlue;
    if (X.XAllocColor(display, colormap(), &xc)) {
        return xc.pixel;
    }
    return (r + g + b) / 3 > 32767 ? WhitePixel(display, DefaultScreen(display))
                                   : BlackPixel(display, DefaultScreen(display));
}

static void
pixelrgb(unsigned long p, long *r, long *g, long *b)
{
    Visual *v = visual();
    if (v->class == TrueColor || v->class == DirectColor) {
        unsigned long m[3] = {v->red_mask, v->green_mask, v->blue_mask};
        long *c[3] = {r, g, b};
        for (int i = 0; i < 3; i++) {
            int n = bitsof(m[i]);
            unsigned long x = (p & m[i]) >> shiftof(m[i]);
            unsigned long max = (1UL << n) - 1;
            *c[i] = max ? (long)(x * 65535 / max) : 0;
        }
        return;
    }
    XColor xc;
    xc.pixel = p;
    X.XQueryColor(display, colormap(), &xc);
    *r = xc.red;
    *g = xc.green;
    *b = xc.blue;
}

/* the X server's own color names, for parsecolor() (rt_color.ticn) */
int
nativecolor(void *w, char *s, long *r, long *g, long *b)
{
    (void)w;
    XColor xc;
    if (!display || !X.XParseColor(display, colormap(), s, &xc)) {
        return 0;
    }
    *r = xc.red;
    *g = xc.green;
    *b = xc.blue;
    return 1;
}

static int
getcolor(const char *s, long *r, long *g, long *b)
{
    char buf[256];
    snprintf(buf, sizeof buf, "%s", s);
    return parsecolor(NULL, buf, r, g, b);
}

/* ---------------------------------------------------------------------
 * Fonts.  An Icon font name is "family[,style...][,size]" with the
 * families fixed, mono, typewriter, sans and serif, or an X font name.
 */
static XFontStruct *
loadfont(const char *spec, char *name, int namelen)
{
    XFontStruct *f;
    if ((f = X.XLoadQueryFont(display, spec))) {
        snprintf(name, (size_t)namelen, "%s", spec);
        return f;
    }
    /* family, styles, size */
    char buf[256], *tok[8];
    int nt = 0;
    snprintf(buf, sizeof buf, "%s", spec);
    for (char *p = strtok(buf, ","); p && nt < 8; p = strtok(NULL, ",")) {
        while (*p == ' ') {
            p++;
        }
        tok[nt++] = p;
    }
    if (nt == 0) {
        return NULL;
    }
    const char *weight = "medium", *slant = "r";
    int size = 14, bold = 0, italic = 0;
    for (int i = 1; i < nt; i++) {
        if (isdigit((unsigned char)tok[i][0])) {
            size = atoi(tok[i]);
        } else if (!strcmp(tok[i], "bold") || !strcmp(tok[i], "demibold")) {
            bold = 1;
        } else if (!strcmp(tok[i], "italic") || !strcmp(tok[i], "oblique")) {
            italic = 1;
        }
    }
    if (bold) {
        weight = "bold";
    }
    static const char *mono[] = {"lucidatypewriter", "courier", "fixed", NULL};
    static const char *typewriter[] = {"courier", "lucidatypewriter", "fixed", NULL};
    static const char *sans[] = {"helvetica", "lucida", "lucidatypewriter", "fixed", NULL};
    static const char *serif[] = {"times", "new century schoolbook", "lucidabright", "fixed", NULL};
    const char *one[2] = {tok[0], NULL};
    const char **fams = !strcmp(tok[0], "mono") ? mono : !strcmp(tok[0], "typewriter") ? typewriter
                                                       : !strcmp(tok[0], "sans")       ? sans
                                                       : !strcmp(tok[0], "serif")      ? serif
                                                                                       : one;
    for (int i = 0; fams[i]; i++) {
        for (int s = 0; s < 2; s++) {
            const char *sl = italic ? (s ? "o" : "i") : slant;
            char pat[256];
            snprintf(pat, sizeof pat, "-*-%s-%s-%s-normal-*-%d-*-*-*-*-*-iso8859-1", fams[i], weight, sl, size);
            int n = 0;
            char **names = X.XListFonts(display, pat, 1, &n);
            if (names && n > 0) {
                f = X.XLoadQueryFont(display, names[0]);
                if (f) {
                    snprintf(name, (size_t)namelen, "%s", names[0]);
                }
                X.XFreeFontNames(names);
                if (f) {
                    return f;
                }
            } else if (names) {
                X.XFreeFontNames(names);
            }
        }
    }
    return NULL;
}

/* ---------------------------------------------------------------------
 * Drawing: every operation goes to the pixmap and, if mapped, the window.
 */
static void
gcsync(WContext *wc)
{
    XGCValues v;
    v.foreground = wc->drawop ? (wc->fg ^ wc->bg) : wc->fg;
    v.background = wc->bg;
    v.function = wc->drawop ? GXxor : GXcopy;
    v.line_width = wc->linewidth;
    v.cap_style = CapProjecting; /* as Icon */
    v.join_style = JoinMiter;
    v.line_style = wc->linestyle == LS_SOLID ? LineSolid : wc->linestyle == LS_DASHED ? LineOnOffDash
                                                                                      : LineDoubleDash;
    v.fill_style = wc->fillstyle == FS_SOLID || !wc->stipple ? FillSolid : wc->fillstyle == FS_TEXTURED ? FillOpaqueStippled
                                                                                                        : FillStippled;
    v.font = wc->font->fid;
    unsigned long mask = GCForeground | GCBackground | GCFunction | GCLineWidth | GCLineStyle | GCFillStyle | GCFont |
                         GCCapStyle | GCJoinStyle;
    if (wc->stipple) {
        v.stipple = wc->stipple;
        mask |= GCStipple;
    }
    X.XChangeGC(wc->disp, wc->gc, mask, &v);
    if (wc->clipw >= 0) {
        XRectangle r = {(short)(wc->clipx + wc->dx), (short)(wc->clipy + wc->dy),
                        (unsigned short)wc->clipw, (unsigned short)wc->cliph};
        X.XSetClipRectangles(wc->disp, wc->gc, 0, 0, &r, 1, Unsorted);
    } else {
        X.XSetClipMask(wc->disp, wc->gc, None);
    }
}

/* run a drawing operation on both drawables */
#define DRAW(wb, call) do { \
   WState *ws_ = (wb)->ws; WContext *wc_ = (wb)->wc; (void)wc_; \
   Drawable d_ = ws_->pix; call; \
   if (ws_->win && ws_->mapped) { d_ = ws_->win; call; } \
} while (0)

static void
wflush(WBinding *wb)
{
    (void)wb;
    X.XFlush(display);
}

/* fill a rectangle with the background (EraseArea) */
static void
erase(WBinding *wb, int x, int y, int w, int h)
{
    WContext *wc = wb->wc;
    XGCValues v, old;
    v.foreground = wc->bg;
    v.function = GXcopy;
    v.fill_style = FillSolid;
    old.foreground = wc->drawop ? (wc->fg ^ wc->bg) : wc->fg;
    old.function = wc->drawop ? GXxor : GXcopy;
    old.fill_style = wc->fillstyle == FS_SOLID || !wc->stipple ? FillSolid : wc->fillstyle == FS_TEXTURED ? FillOpaqueStippled
                                                                                                          : FillStippled;
    X.XChangeGC(display, wc->gc, GCForeground | GCFunction | GCFillStyle, &v);
    XRectangle r = {(short)x, (short)y, (unsigned short)w, (unsigned short)h};
    DRAW(wb, X.XFillRectangles(display, d_, wc_->gc, &r, 1));
    X.XChangeGC(display, wc->gc, GCForeground | GCFunction | GCFillStyle, &old);
}

/* ---------------------------------------------------------------------
 * Text output to a window, with the text cursor.
 */
/* scroll the text up n pixels */
static void
scroll(WBinding *wb, int n)
{
    WState *ws = wb->ws;
    WContext *wc = wb->wc;
    if (n <= 0) {
        return;
    }
    XGCValues v, old;
    v.function = GXcopy;
    old.function = wc->drawop ? GXxor : GXcopy;
    X.XChangeGC(display, wc->gc, GCFunction, &v);
    X.XSetClipMask(display, wc->gc, None);
    DRAW(wb, X.XCopyArea(display, ws_->pix, d_, wc_->gc, 0, n, (unsigned)ws->width,
                         (unsigned)(ws->height - n), 0, 0));
    X.XChangeGC(display, wc->gc, GCFunction, &old);
    gcsync(wc);
    erase(wb, 0, ws->height - n, ws->width, n);
    ws->y -= n;
}

static void
newline(WBinding *wb)
{
    WState *ws = wb->ws;
    WContext *wc = wb->wc;
    ws->x = wc->dx;
    ws->y += LEADING(wc);
    if (ws->y + DESCENT(wc) > ws->height) {
        scroll(wb, ws->y + DESCENT(wc) - ws->height);
    }
}

static void
wputs(WBinding *wb, const char *s, word n)
{
    WState *ws = wb->ws;
    WContext *wc = wb->wc;
    while (n > 0) {
        word k = 0;
        while (k < n && isprint((unsigned char)s[k])) {
            k++;
        }
        if (k > 0) {
            /* the text, over a background-filled box as in Icon */
            int w = X.XTextWidth(wc->font, s, (int)k);
            if (ws->x + w > ws->width && ws->x > wc->dx) {
                newline(wb);
            }
            int x = ws->x, y = ws->y;
            DRAW(wb, X.XDrawImageString(display, d_, wc_->gc, x, y, s, (int)k));
            ws->x += w;
            s += k;
            n -= k;
            continue;
        }
        switch (*s) {
            case '\n':
                newline(wb);
                break;
            case '\r':
                ws->x = wc->dx;
                break;
            case '\t': {
                int col = XTOCOL(wc, ws->x - wc->dx);
                ws->x = wc->dx + COLTOX(wc, (col / 8 + 1) * 8 + 1);
                break;
            }
            case '\b':
                if (ws->x - wc->dx >= FWIDTH(wc)) {
                    ws->x -= FWIDTH(wc);
                }
                break;
            case '\f':
                erase(wb, 0, 0, ws->width, ws->height);
                ws->x = wc->dx;
                ws->y = wc->dy + ASCENT(wc);
                break;
            default:
                break;
        }
        s++;
        n--;
    }
}

/* ---------------------------------------------------------------------
 * Events.
 */
#define EQ_MOD_CONTROL (1L << 16)
#define EQ_MOD_META (1L << 17)
#define EQ_MOD_SHIFT (1L << 18)

static WState *
findws(Window w)
{
    for (WState *ws = wstates; ws; ws = ws->next) {
        if (ws->win == w && !ws->closed) {
            return ws;
        }
    }
    return NULL;
}

static void
qevent(WState *ws, Desc *code, int x, int y, unsigned long t, unsigned int state)
{
    word mod = 0;
    if (state & ControlMask) {
        mod |= EQ_MOD_CONTROL;
    }
    if (state & Mod1Mask) {
        mod |= EQ_MOD_META;
    }
    if (state & ShiftMask) {
        mod |= EQ_MOD_SHIFT;
    }
    unsigned long ivl = 0;
    if (t) {
        if (ws->timestamp == 0) {
            ws->timestamp = t;
        }
        if (t < ws->timestamp) {
            t = ws->timestamp;
        }
        ivl = t - ws->timestamp;
        ws->timestamp = t;
        word expo = 0;
        while (ivl >= 0x1000) {
            ivl >>= 4;
            expo += 0x1000;
        }
        ivl += (unsigned long)expo;
    }
    List *l = ws->evq.v.p;
    list_put(l, code);
    Desc d = mkint(mod | (x & 0xFFFF));
    list_put(l, &d);
    d = mkint((word)(ivl << 16) | (y & 0xFFFF));
    list_put(l, &d);
}

static void
handle(XEvent *e)
{
    WState *ws = findws(e->xany.window);
    if (!ws) {
        return;
    }
    Desc code;
    switch (e->type) {
        case Expose:
            if (ws->mapped) {
                GC gc = DefaultGC(display, ws->screen);
                X.XCopyArea(display, ws->pix, ws->win, gc, e->xexpose.x, e->xexpose.y,
                            (unsigned)e->xexpose.width, (unsigned)e->xexpose.height, e->xexpose.x, e->xexpose.y);
            }
            return;
        case MapNotify:
            ws->mapped = 1;
            return;
        case UnmapNotify:
            ws->mapped = 0;
            return;
        case ConfigureNotify: {
            int w = e->xconfigure.width, h = e->xconfigure.height;
            if (w != ws->width || h != ws->height) {
                /* a bigger pixmap, keeping the contents */
                Pixmap p = X.XCreatePixmap(display, ws->win, (unsigned)w, (unsigned)h,
                                           (unsigned)DefaultDepth(display, ws->screen));
                GC gc = DefaultGC(display, ws->screen);
                XGCValues v;
                v.foreground = WhitePixel(display, ws->screen);
                X.XChangeGC(display, gc, GCForeground, &v);
                XRectangle r = {0, 0, (unsigned short)w, (unsigned short)h};
                X.XFillRectangles(display, p, gc, &r, 1);
                X.XCopyArea(display, ws->pix, p, gc, 0, 0, (unsigned)ws->width, (unsigned)ws->height, 0, 0);
                X.XFreePixmap(display, ws->pix);
                ws->pix = p;
                ws->width = w;
                ws->height = h;
                code = mkint(-10); /* &resize */
                qevent(ws, &code, w, h, 0, 0);
            }
            ws->posx = e->xconfigure.x;
            ws->posy = e->xconfigure.y;
            return;
        }
        case KeyPress: {
            char buf[16];
            KeySym ks;
            int n = X.XLookupString(&e->xkey, buf, sizeof buf, &ks, NULL);
            if (n == 1) {
                code = rt_strdup(buf, 1);
            } else if (ks == NoSymbol || IsModifierKey(ks)) {
                return;
            } else {
                code = mkint((word)ks);
            }
            qevent(ws, &code, e->xkey.x, e->xkey.y, e->xkey.time, e->xkey.state);
            return;
        }
        case ButtonPress:
        case ButtonRelease: {
            int b = (int)e->xbutton.button;
            if (b > 3) {
                return;
            }
            code = mkint(e->type == ButtonPress ? -b : -3 - b);
            qevent(ws, &code, e->xbutton.x, e->xbutton.y, e->xbutton.time, e->xbutton.state);
            return;
        }
        case MotionNotify: {
            unsigned s = e->xmotion.state;
            int b = (s & Button1Mask) ? 1 : (s & Button2Mask) ? 2
                                          : (s & Button3Mask) ? 3
                                                              : 0;
            if (!b) {
                return;
            }
            code = mkint(-6 - b); /* &ldrag ... */
            qevent(ws, &code, e->xmotion.x, e->xmotion.y, e->xmotion.time, s);
            return;
        }
        case ClientMessage:
            if ((Atom)e->xclient.data.l[0] == wm_delete) {
                fflush(stdout);
                exit(0); /* closed by the window manager */
            }
            return;
    }
}

/* handle the events the server has sent */
static void
pollevents(void)
{
    if (!display) {
        return;
    }
    XEvent e;
    while (X.XPending(display) > 0) {
        X.XNextEvent(display, &e);
        handle(&e);
    }
}

/* wait for events, at most ms milliseconds (ms < 0: no limit) */
static void
waitevents(int ms)
{
    X.XFlush(display);
    int fd = ConnectionNumber(display);
    fd_set r;
    FD_ZERO(&r);
    FD_SET(fd, &r);
    struct timeval tv = {ms / 1000, (ms % 1000) * 1000};
    select(fd + 1, &r, NULL, NULL, ms < 0 ? NULL : &tv);
    pollevents();
}

/* the next event on ws's queue into *res, setting the keywords; 0 if
 * none came within ms milliseconds */
static int
getevent(WBinding *wb, Desc *res, int ms)
{
    WState *ws = wb->ws;
    WContext *wc = wb->wc;
    List *l;
    pollevents();
    struct timeval t0;
    gettimeofday(&t0, NULL);
    while ((l = ws->evq.v.p)->size == 0) {
        int left = -1;
        if (ms >= 0) {
            struct timeval t;
            gettimeofday(&t, NULL);
            left = ms - (int)((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_usec - t0.tv_usec) / 1000);
            if (left <= 0) {
                return 0;
            }
        }
        waitevents(left);
    }
    Desc xd, yd;
    list_get(l, res);
    if (l->size < 2) {
        rt_error(143, &ws->evq);
    }
    list_get(l, &xd);
    list_get(l, &yd);
    if (xd.dw != D_Integer || yd.dw != D_Integer) {
        rt_error(143, &ws->evq);
    }
    word x = xd.v.i & 0xFFFF, y = yd.v.i & 0xFFFF;
    if (x >= 0x8000) {
        x -= 0x10000;
    }
    if (y >= 0x8000) {
        y -= 0x10000;
    }
    kw_x = x - wc->dx;
    kw_y = y - wc->dy;
    kw_col = 1 + XTOCOL(wc, kw_x);
    kw_row = YTOROW(wc, kw_y);
    kw_control = (xd.v.i & EQ_MOD_CONTROL) != 0;
    kw_meta = (xd.v.i & EQ_MOD_META) != 0;
    kw_shift = (xd.v.i & EQ_MOD_SHIFT) != 0;
    uword i = ((uword)yd.v.i >> 16) & 0xFFF;
    i <<= 4 * (((uword)yd.v.i >> 28) & 0x7);
    kw_interval = (word)i;
    return 1;
}

/* the next typed character (mouse events are dropped), echoed if on */
static int
getch(WBinding *wb, Desc *res, int echo)
{
    for (;;) {
        if (!getevent(wb, res, -1)) {
            return 0;
        }
        if (Qual(*res)) {
            if (echo && wb->ws->echo && StrLen(*res) == 1) {
                char c = StrLoc(*res)[0];
                if (c == '\r') {
                    wputs(wb, "\n", 1);
                } else if (c == '\b' || c == 127) {
                    wputs(wb, "\b \b", 3);
                } else {
                    wputs(wb, &c, 1);
                }
                wflush(wb);
            }
            return 1;
        }
    }
}

/* ---------------------------------------------------------------------
 * Attributes.
 */
static int
setsize(WBinding *wb, int w, int h)
{
    WState *ws = wb->ws;
    if (w < 1 || h < 1) {
        return 0;
    }
    if (w == ws->width && h == ws->height) {
        return 1;
    }
    Pixmap p = X.XCreatePixmap(display, RootWindow(display, ws->screen), (unsigned)w, (unsigned)h,
                               (unsigned)DefaultDepth(display, ws->screen));
    GC gc = DefaultGC(display, ws->screen);
    XGCValues v;
    v.foreground = wb->wc->bg;
    v.function = GXcopy;
    X.XChangeGC(display, gc, GCForeground | GCFunction, &v);
    XRectangle r = {0, 0, (unsigned short)w, (unsigned short)h};
    X.XFillRectangles(display, p, gc, &r, 1);
    X.XCopyArea(display, ws->pix, p, gc, 0, 0, (unsigned)ws->width, (unsigned)ws->height, 0, 0);
    X.XFreePixmap(display, ws->pix);
    ws->pix = p;
    ws->width = w;
    ws->height = h;
    if (ws->win) {
        if (!ws->resizable) {
            XSizeHints hints;
            memset(&hints, 0, sizeof hints);
            hints.flags = PMinSize | PMaxSize;
            hints.min_width = hints.max_width = w;
            hints.min_height = hints.max_height = h;
            X.XSetWMNormalHints(display, ws->win, &hints);
        }
        X.XResizeWindow(display, ws->win, (unsigned)w, (unsigned)h);
    }
    return 1;
}

/* a color's name: black and white are always known by those names (Icon
 * keeps them as fixed entries); any other color by the name it was given */
static const char *
colorname(const char *s, long r, long g, long b)
{
    if (r == 0 && g == 0 && b == 0) {
        return "black";
    }
    if (r == 65535 && g == 65535 && b == 65535) {
        return "white";
    }
    return s;
}

static int
setfg(WBinding *wb, const char *s, int bg)
{
    long r, g, b;
    if (!getcolor(s, &r, &g, &b)) {
        return 0;
    }
    s = colorname(s, r, g, b);
    WContext *wc = wb->wc;
    if (bg) {
        wc->bg = rgbpixel(r, g, b);
        snprintf(wc->bgname, sizeof wc->bgname, "%s", s);
    } else {
        wc->fg = rgbpixel(r, g, b);
        snprintf(wc->fgname, sizeof wc->fgname, "%s", s);
    }
    gcsync(wc);
    return 1;
}

static int
setfont(WBinding *wb, const char *s)
{
    char name[256];
    XFontStruct *f = loadfont(s, name, sizeof name);
    if (!f) {
        return 0;
    }
    WContext *wc = wb->wc;
    wc->font = f;
    snprintf(wc->fontname, sizeof wc->fontname, "%s", name);
    wc->leading = f->ascent + f->descent;
    gcsync(wc);
    return 1;
}

/* a pattern: "black", "gray", ... or "width,#hex" / "width,digits" */
static int
setpattern(WBinding *wb, const char *s)
{
    static const struct {
        const char *name;
        int w;
        unsigned bits[8];
    } named[] = {
      {     "black", 8, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}},
      {  "verydark", 8, {0xFF, 0x77, 0xFF, 0xDD, 0xFF, 0x77, 0xFF, 0xDD}},
      {  "darkgray", 8, {0x77, 0xDD, 0x77, 0xDD, 0x77, 0xDD, 0x77, 0xDD}},
      {      "gray", 8, {0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA}},
      { "lightgray", 8, {0x88, 0x22, 0x88, 0x22, 0x88, 0x22, 0x88, 0x22}},
      { "verylight", 8, {0x00, 0x88, 0x00, 0x22, 0x00, 0x88, 0x00, 0x22}},
      {     "white", 8,                         {0, 0, 0, 0, 0, 0, 0, 0}},
      {  "vertical", 8, {0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55}},
      {  "diagonal", 8, {0x11, 0x22, 0x44, 0x88, 0x11, 0x22, 0x44, 0x88}},
      {"horizontal", 8,             {0xFF, 0, 0xFF, 0, 0xFF, 0, 0xFF, 0}},
      {      "grid", 8, {0x55, 0xFF, 0x55, 0xFF, 0x55, 0xFF, 0x55, 0xFF}},
      {   "trellis", 8, {0x55, 0x22, 0x55, 0x88, 0x55, 0x22, 0x55, 0x88}},
      {  "checkers", 8, {0x0F, 0x0F, 0x0F, 0x0F, 0xF0, 0xF0, 0xF0, 0xF0}},
      {    "grains", 8, {0x88, 0x00, 0x22, 0x00, 0x88, 0x00, 0x22, 0x00}},
      {    "scales", 8, {0x22, 0x14, 0x08, 0x00, 0x88, 0x41, 0x80, 0x00}},
      {     "waves", 8, {0x00, 0x00, 0x88, 0x55, 0x22, 0x00, 0x00, 0x00}},
    };
    WContext *wc = wb->wc;
    int w = 0, h = 0;
    unsigned rows[32];
    for (size_t i = 0; i < sizeof named / sizeof named[0]; i++) {
        if (!strcmp(s, named[i].name)) {
            w = h = 8;
            for (int j = 0; j < 8; j++) {
                rows[j] = named[i].bits[j];
            }
        }
    }
    if (!w) {
        /* width,#hex rows (or width,decimal rows) */
        const char *p = s;
        while (isdigit((unsigned char)*p)) {
            w = w * 10 + *p++ - '0';
        }
        if (w < 1 || w > 32 || *p++ != ',') {
            return 0;
        }
        if (*p == '#') {
            p++;
            int per = (w + 3) / 4;
            int n = (int)strlen(p);
            if (n == 0 || n % per) {
                return 0;
            }
            h = n / per;
            if (h > 32) {
                return 0;
            }
            for (int r = 0; r < h; r++) {
                unsigned v = 0;
                for (int k = 0; k < per; k++) {
                    int c = p[r * per + k];
                    if (!isxdigit(c)) {
                        return 0;
                    }
                    v = (v << 4) | (unsigned)(isdigit(c) ? c - '0' : tolower(c) - 'a' + 10);
                }
                rows[r] = v;
            }
        } else {
            while (*p && h < 32) {
                unsigned v = 0;
                while (isdigit((unsigned char)*p)) {
                    v = v * 10 + (unsigned)(*p++ - '0');
                }
                rows[h++] = v;
                if (*p == ',') {
                    p++;
                } else if (*p) {
                    return 0;
                }
            }
            if (h == 0) {
                return 0;
            }
        }
    }
    /* an X bitmap: low bit leftmost */
    unsigned char data[32 * 4];
    int bpr = (w + 7) / 8;
    memset(data, 0, sizeof data);
    for (int r = 0; r < h; r++) {
        for (int c = 0; c < w; c++) {
            if (rows[r] & (1u << (w - 1 - c))) {
                data[r * bpr + c / 8] |= (unsigned char)(1 << (c % 8));
            }
        }
    }
    Pixmap pm = X.XCreateBitmapFromData(display, RootWindow(display, DefaultScreen(display)),
                                        (char *)data, (unsigned)w, (unsigned)h);
    if (wc->stipple) {
        X.XFreePixmap(display, wc->stipple);
    }
    wc->stipple = pm;
    free(wc->patternname);
    wc->patternname = strdup(s);
    gcsync(wc);
    return 1;
}

static int
onoff(const char *v)
{
    return !strcmp(v, "on") ? 1 : !strcmp(v, "off") ? 0
                                                    : -1;
}

/* set (s contains "=") or get attribute s; 0 fails, -1 error 145/147 */
static int
wattrib(WBinding *wb, const char *s, Desc *res)
{
    WState *ws = wb->ws;
    WContext *wc = wb->wc;
    char name[64], val[512], buf[600];
    const char *eq = strchr(s, '=');
    pollevents();
    if (eq) {
        int n = (int)(eq - s) < 63 ? (int)(eq - s) : 63;
        memcpy(name, s, (size_t)n);
        name[n] = 0;
        snprintf(val, sizeof val, "%s", eq + 1);
        char *end;
        long iv = strtol(val, &end, 10);
        int isint = *val && !*end;
        if (!strcmp(name, "fg") || !strcmp(name, "bg")) {
            if (!setfg(wb, val, name[0] == 'b')) {
                return 0;
            }
        } else if (!strcmp(name, "font")) {
            if (!setfont(wb, val)) {
                return 0;
            }
        } else if (!strcmp(name, "size")) {
            int w, h;
            if (sscanf(val, "%d,%d", &w, &h) != 2 || !setsize(wb, w, h)) {
                return 0;
            }
        } else if (!strcmp(name, "width")) {
            if (!isint || !setsize(wb, (int)iv, ws->height)) {
                return 0;
            }
        } else if (!strcmp(name, "height")) {
            if (!isint || !setsize(wb, ws->width, (int)iv)) {
                return 0;
            }
        } else if (!strcmp(name, "rows") || !strcmp(name, "lines")) {
            if (!isint || iv < 1 || !setsize(wb, ws->width, ROWTOY(wc, (int)iv) + DESCENT(wc))) {
                return 0;
            }
        } else if (!strcmp(name, "columns")) {
            if (!isint || iv < 1 || !setsize(wb, COLTOX(wc, (int)iv + 1), ws->height)) {
                return 0;
            }
        } else if (!strcmp(name, "label") || !strcmp(name, "windowlabel")) {
            free(ws->label);
            ws->label = strdup(val);
            if (ws->win) {
                X.XStoreName(display, ws->win, val);
            }
        } else if (!strcmp(name, "iconlabel")) {
            free(ws->iconlabel);
            ws->iconlabel = strdup(val);
            if (ws->win) {
                X.XSetIconName(display, ws->win, val);
            }
        } else if (!strcmp(name, "pos")) {
            int x, y;
            if (sscanf(val, "%d,%d", &x, &y) != 2) {
                return 0;
            }
            ws->posx = x;
            ws->posy = y;
            if (ws->win) {
                X.XMoveWindow(display, ws->win, x, y);
            }
        } else if (!strcmp(name, "posx") || !strcmp(name, "posy")) {
            if (!isint) {
                return 0;
            }
            if (name[3] == 'x') {
                ws->posx = (int)iv;
            } else {
                ws->posy = (int)iv;
            }
            if (ws->win) {
                X.XMoveWindow(display, ws->win, ws->posx, ws->posy);
            }
        } else if (!strcmp(name, "x")) {
            if (!isint) {
                return 0;
            }
            ws->x = (int)iv + wc->dx;
        } else if (!strcmp(name, "y")) {
            if (!isint) {
                return 0;
            }
            ws->y = (int)iv + wc->dy;
        } else if (!strcmp(name, "row")) {
            if (!isint) {
                return 0;
            }
            ws->y = ROWTOY(wc, (int)iv) + wc->dy;
        } else if (!strcmp(name, "col")) {
            if (!isint) {
                return 0;
            }
            ws->x = COLTOX(wc, (int)iv) + wc->dx;
        } else if (!strcmp(name, "dx")) {
            if (!isint) {
                return 0;
            }
            wc->dx = (int)iv;
            gcsync(wc);
        } else if (!strcmp(name, "dy")) {
            if (!isint) {
                return 0;
            }
            wc->dy = (int)iv;
            gcsync(wc);
        } else if (!strcmp(name, "leading")) {
            if (!isint) {
                return 0;
            }
            wc->leading = (int)iv;
        } else if (!strcmp(name, "linewidth")) {
            if (!isint || iv < 0) {
                return 0;
            }
            wc->linewidth = (int)iv;
            gcsync(wc);
        } else if (!strcmp(name, "linestyle")) {
            int k = !strcmp(val, "solid") ? LS_SOLID : !strcmp(val, "dashed")  ? LS_DASHED
                                                     : !strcmp(val, "striped") ? LS_STRIPED
                                                                               : -1;
            if (k < 0) {
                return 0;
            }
            wc->linestyle = k;
            gcsync(wc);
        } else if (!strcmp(name, "fillstyle")) {
            int k = !strcmp(val, "solid") ? FS_SOLID : !strcmp(val, "textured") ? FS_TEXTURED
                                                     : !strcmp(val, "masked")   ? FS_MASKED
                                                                                : -1;
            if (k < 0) {
                return 0;
            }
            wc->fillstyle = k;
            gcsync(wc);
        } else if (!strcmp(name, "pattern")) {
            if (!setpattern(wb, val)) {
                return 0;
            }
        } else if (!strcmp(name, "drawop")) {
            int k = !strcmp(val, "copy") ? 0 : !strcmp(val, "reverse") ? 1
                                                                       : -1;
            if (k < 0) {
                return 0;
            }
            wc->drawop = k;
            gcsync(wc);
        } else if (!strcmp(name, "reverse")) {
            int k = onoff(val);
            if (k < 0) {
                return 0;
            }
            if (k != wc->reverse) {
                unsigned long t = wc->fg;
                wc->fg = wc->bg;
                wc->bg = t;
                char tn[128];
                memcpy(tn, wc->fgname, 128);
                memcpy(wc->fgname, wc->bgname, 128);
                memcpy(wc->bgname, tn, 128);
                wc->reverse = k;
                gcsync(wc);
            }
        } else if (!strcmp(name, "echo")) {
            int k = onoff(val);
            if (k < 0) {
                return 0;
            }
            ws->echo = k;
        } else if (!strcmp(name, "cursor")) {
            int k = onoff(val);
            if (k < 0) {
                return 0;
            }
            ws->cursor = k;
        } else if (!strcmp(name, "resize")) {
            int k = onoff(val);
            if (k < 0) {
                return 0;
            }
            ws->resizable = k;
        } else if (!strcmp(name, "canvas")) {
            if (!strcmp(val, "normal")) {
                if (ws->win) {
                    X.XMapWindow(display, ws->win);
                }
            } else if (!strcmp(val, "hidden")) {
                if (ws->win) {
                    X.XUnmapWindow(display, ws->win);
                }
            } else if (strcmp(val, "maximal") && strcmp(val, "iconic")) {
                return 0;
            }
        } else if (!strcmp(name, "clipx") || !strcmp(name, "clipy") || !strcmp(name, "clipw") || !strcmp(name, "cliph")) {
            if (!*val) {
                wc->clipx = wc->clipy = 0;
                wc->clipw = wc->cliph = -1;
            } else {
                if (!isint) {
                    return 0;
                }
                if (wc->clipw < 0) {
                    wc->clipx = wc->clipy = 0;
                    wc->clipw = ws->width;
                    wc->cliph = ws->height;
                }
                switch (name[4]) {
                    case 'x':
                        wc->clipx = (int)iv;
                        break;
                    case 'y':
                        wc->clipy = (int)iv;
                        break;
                    case 'w':
                        wc->clipw = (int)iv;
                        break;
                    case 'h':
                        wc->cliph = (int)iv;
                        break;
                }
            }
            gcsync(wc);
        } else if (!strcmp(name, "pointer") || !strcmp(name, "display") || !strcmp(name, "image") ||
                   !strcmp(name, "iconpos") || !strcmp(name, "iconimage") || !strcmp(name, "iconic") ||
                   !strcmp(name, "gamma") || !strcmp(name, "geometry")) {
            if (!strcmp(name, "geometry")) {
                int w, h, x, y, k = sscanf(val, "%dx%d+%d+%d", &w, &h, &x, &y);
                if (k >= 2 && !setsize(wb, w, h)) {
                    return 0;
                }
                if (k == 4) {
                    ws->posx = x;
                    ws->posy = y;
                    if (ws->win) {
                        X.XMoveWindow(display, ws->win, x, y);
                    }
                }
            }
            /* accepted, without effect here */
        } else if (!strcmp(name, "pointerx") || !strcmp(name, "pointery") ||
                   !strcmp(name, "pointerrow") || !strcmp(name, "pointercol")) {
            if (!isint || !ws->win) {
                return 0;
            }
            int px, py;
            Window rw, cw;
            int rx, ry;
            unsigned m;
            X.XQueryPointer(display, ws->win, &rw, &cw, &rx, &ry, &px, &py, &m);
            if (name[7] == 'x') {
                px = (int)iv + wc->dx;
            } else if (name[7] == 'y') {
                py = (int)iv + wc->dy;
            } else if (name[7] == 'c') {
                px = COLTOX(wc, (int)iv) + wc->dx;
            } else {
                py = ROWTOY(wc, (int)iv) + wc->dy;
            }
            X.XWarpPointer(display, None, ws->win, 0, 0, 0, 0, px, py);
        } else if (!strcmp(name, "ascent") || !strcmp(name, "descent") || !strcmp(name, "fheight") ||
                   !strcmp(name, "fwidth") || !strcmp(name, "depth") || !strcmp(name, "displaywidth") ||
                   !strcmp(name, "displayheight")) {
            return -2; /* 147: read-only */
        } else {
            return -1; /* 145 */
        }
        wflush(wb);
        /* the result is the attribute's new value */
        snprintf(name, sizeof name, "%s", s);
        name[eq - s < 63 ? eq - s : 63] = 0;
        if (wattrib(wb, name, res) != 1) {
            *res = cstrdesc(val);
        }
        return 1;
    }
    /* get */
    snprintf(name, sizeof name, "%s", s);
#define INT(v) do { *res = mkint((word)(v)); return 1; } while (0)
#define STR(v) do { *res = cstrdesc(v); return 1; } while (0)
    if (!strcmp(name, "width")) {
        INT(ws->width);
    }
    if (!strcmp(name, "height")) {
        INT(ws->height);
    }
    if (!strcmp(name, "size")) {
        snprintf(buf, sizeof buf, "%d,%d", ws->width, ws->height);
        STR(buf);
    }
    if (!strcmp(name, "fg")) {
        STR(wc->fgname);
    }
    if (!strcmp(name, "bg")) {
        STR(wc->bgname);
    }
    if (!strcmp(name, "font")) {
        STR(wc->fontname);
    }
    if (!strcmp(name, "fheight")) {
        INT(FHEIGHT(wc));
    }
    if (!strcmp(name, "fwidth")) {
        INT(FWIDTH(wc));
    }
    if (!strcmp(name, "ascent")) {
        INT(ASCENT(wc));
    }
    if (!strcmp(name, "descent")) {
        INT(DESCENT(wc));
    }
    if (!strcmp(name, "leading")) {
        INT(LEADING(wc));
    }
    if (!strcmp(name, "rows") || !strcmp(name, "lines")) {
        INT(YTOROW(wc, ws->height - DESCENT(wc)));
    }
    if (!strcmp(name, "columns")) {
        INT(XTOCOL(wc, ws->width));
    }
    if (!strcmp(name, "row")) {
        INT(YTOROW(wc, ws->y - wc->dy));
    }
    if (!strcmp(name, "col")) {
        INT(1 + XTOCOL(wc, ws->x - wc->dx));
    }
    if (!strcmp(name, "x")) {
        INT(ws->x - wc->dx);
    }
    if (!strcmp(name, "y")) {
        INT(ws->y - wc->dy);
    }
    if (!strcmp(name, "dx")) {
        INT(wc->dx);
    }
    if (!strcmp(name, "dy")) {
        INT(wc->dy);
    }
    if (!strcmp(name, "linewidth")) {
        INT(wc->linewidth);
    }
    if (!strcmp(name, "linestyle")) {
        STR(wc->linestyle == LS_SOLID ? "solid" : wc->linestyle == LS_DASHED ? "dashed"
                                                                             : "striped");
    }
    if (!strcmp(name, "fillstyle")) {
        STR(wc->fillstyle == FS_SOLID ? "solid" : wc->fillstyle == FS_TEXTURED ? "textured"
                                                                               : "masked");
    }
    if (!strcmp(name, "drawop")) {
        STR(wc->drawop ? "reverse" : "copy");
    }
    if (!strcmp(name, "reverse")) {
        STR(wc->reverse ? "on" : "off");
    }
    if (!strcmp(name, "echo")) {
        STR(ws->echo ? "on" : "off");
    }
    if (!strcmp(name, "cursor")) {
        STR(ws->cursor ? "on" : "off");
    }
    if (!strcmp(name, "resize")) {
        STR(ws->resizable ? "on" : "off");
    }
    if (!strcmp(name, "label") || !strcmp(name, "windowlabel")) {
        if (!ws->label) {
            return 0;
        }
        STR(ws->label);
    }
    if (!strcmp(name, "iconlabel")) {
        if (!ws->iconlabel) {
            return 0;
        }
        STR(ws->iconlabel);
    }
    if (!strcmp(name, "canvas")) {
        STR(ws->win && ws->mapped ? "normal" : ws->win ? "normal"
                                                       : "hidden");
    }
    if (!strcmp(name, "depth")) {
        INT(DefaultDepth(display, ws->screen));
    }
    if (!strcmp(name, "display")) {
        STR(DisplayString(display));
    }
    if (!strcmp(name, "displaywidth")) {
        INT(DisplayWidth(display, ws->screen));
    }
    if (!strcmp(name, "displayheight")) {
        INT(DisplayHeight(display, ws->screen));
    }
    if (!strcmp(name, "pattern")) {
        STR(wc->patternname ? wc->patternname : "black");
    }
    if (!strcmp(name, "gamma")) {
        *res = mkreal(1.0);
        return 1;
    }
    if (!strcmp(name, "pos")) {
        snprintf(buf, sizeof buf, "%d,%d", ws->posx, ws->posy);
        STR(buf);
    }
    if (!strcmp(name, "posx")) {
        INT(ws->posx);
    }
    if (!strcmp(name, "posy")) {
        INT(ws->posy);
    }
    if (!strcmp(name, "geometry")) {
        snprintf(buf, sizeof buf, "%dx%d+%d+%d", ws->width, ws->height, ws->posx, ws->posy);
        STR(buf);
    }
    if (!strcmp(name, "pointer")) {
        STR("left ptr");
    }
    if (!strcmp(name, "iconpos") || !strcmp(name, "iconic") || !strcmp(name, "iconimage")) {
        if (!strcmp(name, "iconic")) {
            STR("window");
        }
        if (!strcmp(name, "iconimage")) {
            STR("");
        }
        return 0;
    }
    if (!strncmp(name, "pointer", 7)) {
        if (!ws->win) {
            return 0;
        }
        int px, py;
        Window rw, cw;
        int rx, ry;
        unsigned m;
        X.XQueryPointer(display, ws->win, &rw, &cw, &rx, &ry, &px, &py, &m);
        if (!strcmp(name, "pointerx")) {
            INT(px - wc->dx);
        }
        if (!strcmp(name, "pointery")) {
            INT(py - wc->dy);
        }
        if (!strcmp(name, "pointercol")) {
            INT(1 + XTOCOL(wc, px - wc->dx));
        }
        if (!strcmp(name, "pointerrow")) {
            INT(YTOROW(wc, py - wc->dy));
        }
    }
    if (!strncmp(name, "clip", 4) && strlen(name) == 5) {
        if (wc->clipw < 0) {
            *res = nulldesc;
            return 1;
        }
        switch (name[4]) {
            case 'x':
                INT(wc->clipx);
            case 'y':
                INT(wc->clipy);
            case 'w':
                INT(wc->clipw);
            case 'h':
                INT(wc->cliph);
        }
    }
    if (!strcmp(name, "image")) {
        return -2;
    }
    return -1;
#undef INT
#undef STR
}

/* apply the attribute arguments argv[i..] (open, Clone): error on a bad
 * name, failure if a value cannot be set */
static int
attributes(WBinding *wb, int nargs, Desc *argv, int i)
{
    for (; i < nargs; i++) {
        if (IsNull(argv[i])) {
            continue;
        }
        char s[600];
        Desc r;
        cstr(&argv[i], s, sizeof s);
        int k = wattrib(wb, s, &r);
        if (k == -1) {
            rt_error(145, &argv[i]);
        }
        if (k == -2) {
            rt_error(147, &argv[i]);
        }
        if (k == 0) {
            return 0;
        }
    }
    return 1;
}

/* ---------------------------------------------------------------------
 * Opening and closing.
 */
static WContext *
newcontext(WState *ws)
{
    WContext *wc = calloc(1, sizeof *wc);
    wc->refcount = 1;
    wc->serial = ++context_serial;
    wc->disp = display;
    wc->gc = X.XCreateGC(display, ws->pix, 0, NULL);
    wc->clipw = wc->cliph = -1;
    return wc;
}

static Desc
mkwindow(WBinding *wb, Desc name)
{
    File *f = rt_file_new(NULL, name, Fs_Window | Fs_Read | Fs_Write);
    f->aux = wb;
    return mkptr(D_File, f);
}

int
rt_window_open(Desc name, const char *mode, int nargs, Desc *argv, Desc *res)
{
    (void)mode;
    if (!x_load()) {
        return S_Fail;
    }
    if (!display) {
        if (!(display = X.XOpenDisplay(NULL))) {
            return S_Fail;
        }
        wm_delete = X.XInternAtom(display, "WM_DELETE_WINDOW", False);
        rt_add_marker(mark_windows);
    }
    int screen = DefaultScreen(display);
    WState *ws = calloc(1, sizeof *ws);
    ws->refcount = 1;
    ws->serial = ++canvas_serial;
    ws->disp = display;
    ws->screen = screen;
    ws->echo = 1;
    ws->label = strdup(rt_cname(&name));
    ws->evq = mkptr(D_List, list_new(0, NULL));
    ws->next = wstates;
    wstates = ws;
    ws->width = ws->height = 1;
    ws->pix = X.XCreatePixmap(display, RootWindow(display, screen), 1, 1, (unsigned)DefaultDepth(display, screen));
    WContext *wc = newcontext(ws);
    wc->fg = BlackPixel(display, screen);
    wc->bg = WhitePixel(display, screen);
    strcpy(wc->fgname, colorname("black", 0, 0, 0));
    strcpy(wc->bgname, colorname("white", 65535, 65535, 65535));
    wc->linewidth = 1;
    WBinding *wb = malloc(sizeof *wb);
    wb->ws = ws;
    wb->wc = wc;
    char fn[256];
    if (!(wc->font = loadfont("fixed", fn, sizeof fn))) {
        rt_fatal("cannot load the font \"fixed\"");
    }
    snprintf(wc->fontname, sizeof wc->fontname, "fixed");
    wc->leading = FHEIGHT(wc);
    gcsync(wc);
    /* the default size: 12 lines of 80 columns */
    ws->width = COLTOX(wc, 81);
    ws->height = ROWTOY(wc, 12) + DESCENT(wc);
    X.XFreePixmap(display, ws->pix);
    ws->pix = X.XCreatePixmap(display, RootWindow(display, screen), (unsigned)ws->width,
                              (unsigned)ws->height, (unsigned)DefaultDepth(display, screen));
    /* the attributes; a hidden canvas has no window */
    int hidden = 0;
    for (int i = 2; i < nargs; i++) {
        char s[600];
        if (!IsNull(argv[i]) && !strcmp(cstr(&argv[i], s, sizeof s), "canvas=hidden")) {
            hidden = 1;
        }
    }
    Desc wd = mkwindow(wb, name);
    rt_pushroot(&wd);
    erase(wb, 0, 0, ws->width, ws->height);
    if (!attributes(wb, nargs, argv, 2)) {
        rt_poproots(1);
        ws->closed = 1;
        return S_Fail;
    }
    erase(wb, 0, 0, ws->width, ws->height);
    ws->x = wc->dx;
    ws->y = wc->dy + ASCENT(wc);
    if (!hidden) {
        ws->win = X.XCreateSimpleWindow(display, RootWindow(display, screen), ws->posx, ws->posy,
                                        (unsigned)ws->width, (unsigned)ws->height, 0, wc->fg, wc->bg);
        X.XSelectInput(display, ws->win, ExposureMask | KeyPressMask | ButtonPressMask | ButtonReleaseMask | ButtonMotionMask | StructureNotifyMask);
        X.XStoreName(display, ws->win, ws->label);
        X.XSetWMProtocols(display, ws->win, &wm_delete, 1);
        if (!ws->resizable) {
            XSizeHints hints;
            memset(&hints, 0, sizeof hints);
            hints.flags = PMinSize | PMaxSize | PPosition;
            hints.min_width = hints.max_width = ws->width;
            hints.min_height = hints.max_height = ws->height;
            hints.x = ws->posx;
            hints.y = ws->posy;
            X.XSetWMNormalHints(display, ws->win, &hints);
        }
        X.XMapWindow(display, ws->win);
        /* wait until it is visible, so drawing shows */
        XEvent e;
        X.XWindowEvent(display, ws->win, StructureNotifyMask, &e);
        while (e.type != MapNotify) {
            handle(&e);
            X.XWindowEvent(display, ws->win, StructureNotifyMask, &e);
        }
        ws->mapped = 1;
        X.XCopyArea(display, ws->pix, ws->win, wc->gc, 0, 0, (unsigned)ws->width, (unsigned)ws->height, 0, 0);
    }
    X.XFlush(display);
    rt_poproots(1);
    *res = wd;
    return S_Ret;
}

/* image(w): window_canvas:context(label) */
Desc
rt_window_image(const Desc *d)
{
    File *f = d->v.p;
    WBinding *wb = f->aux;
    char buf[600];
    if (!wb) {
        snprintf(buf, sizeof buf, "window_-1:-1(%.*s)", (int)StrLen(f->name), StrLoc(f->name));
    } else {
        snprintf(buf, sizeof buf, "window_%d:%d(%s)", wb->ws->serial, wb->wc->serial,
                 wb->ws->label ? wb->ws->label : "");
    }
    return cstrdesc(buf);
}

int
rt_window_close(File *f)
{
    WBinding *wb = f->aux;
    if (!wb) {
        return S_Ret;
    }
    WState *ws = wb->ws;
    if (--ws->refcount <= 0 && !ws->closed) {
        ws->closed = 1;
        if (ws->win) {
            X.XDestroyWindow(display, ws->win);
        }
        ws->win = 0;
        X.XFlush(display);
    }
    if (isWindow(&kw_window) && kw_window.v.p == f) {
        kw_window = nulldesc;
    }
    f->aux = NULL;
    free(wb);
    return S_Ret;
}

void
rt_window_write(File *f, const char *s, word n)
{
    Desc d = mkptr(D_File, f);
    WBinding *wb = getwb(&d);
    wputs(wb, s, n);
    wflush(wb);
}

void
rt_window_flush(File *f)
{
    (void)f;
    if (display) {
        X.XFlush(display);
    }
}

int
rt_window_pending(File *f)
{
    Desc d = mkptr(D_File, f);
    WBinding *wb = getwb(&d);
    pollevents();
    return ((List *)wb->ws->evq.v.p)->size > 0;
}

/* read(w): a line typed in the window (echoed); reads(w, n): n chars */
int
rt_window_read(File *f, word n, int line, Desc *out)
{
    Desc d = mkptr(D_File, f);
    WBinding *wb = getwb(&d);
    char *buf = NULL;
    size_t len = 0, cap = 0;
    Desc c;
    for (;;) {
        if (!line && (word)len >= n) {
            break;
        }
        if (!getch(wb, &c, 1)) {
            break;
        }
        char ch = StrLoc(c)[0];
        if (line && (ch == '\r' || ch == '\n')) {
            break;
        }
        if (line && (ch == '\b' || ch == 127)) {
            if (len > 0) {
                len--;
            }
            continue;
        }
        if (len + 1 >= cap) {
            cap = cap ? 2 * cap : 64;
            buf = realloc(buf, cap);
        }
        buf[len++] = ch;
    }
    *out = rt_strdup(buf ? buf : "", (word)len);
    free(buf);
    return 1;
}

/* ---------------------------------------------------------------------
 * The window keywords (rt_value.ticn: kinds 10-14 are &window, &x, &y,
 * &row, &col; rt_keyword.ticn: ids 47-50 are &interval, &control, &meta,
 * &shift).
 */
void
rt_window_kw_get(int kind, Desc *d)
{
    switch (kind) {
        case KW_Window:
            *d = kw_window;
            return;
        case KW_X:
            *d = mkint(kw_x);
            return;
        case KW_Y:
            *d = mkint(kw_y);
            return;
        case KW_Row:
            *d = mkint(kw_row);
            return;
        case KW_Col:
            *d = mkint(kw_col);
            return;
    }
}

int
rt_window_kw_set(int kind, const Desc *v)
{
    if (kind == KW_Window) {
        if (!IsNull(*v) && !isWindow(v)) {
            rt_error(140, v);
        }
        kw_window = *v;
        return S_Ret;
    }
    word i = getint(v);
    WContext *wc = isWindow(&kw_window) && ((File *)kw_window.v.p)->aux ? ((WBinding *)((File *)kw_window.v.p)->aux)->wc : NULL;
    switch (kind) {
        case KW_X:
            kw_x = i;
            if (wc) {
                kw_col = 1 + XTOCOL(wc, i);
            }
            break;
        case KW_Y:
            kw_y = i;
            if (wc) {
                kw_row = YTOROW(wc, i);
            }
            break;
        case KW_Row:
            kw_row = i;
            if (wc) {
                kw_y = ROWTOY(wc, i);
            }
            break;
        case KW_Col:
            kw_col = i;
            if (wc) {
                kw_x = COLTOX(wc, i);
            }
            break;
    }
    return S_Ret;
}

int
rt_window_keyword(int id, Desc *res)
{
    switch (id) {
        case KEY_INTERVAL: /* fails until there is a display, as without graphics */
            if (!display) {
                return S_Fail;
            }
            *res = mkint(kw_interval);
            return S_Ret;
        case KEY_CONTROL:
            if (!kw_control) {
                return S_Fail;
            }
            *res = nulldesc;
            return S_Ret;
        case KEY_META:
            if (!kw_meta) {
                return S_Fail;
            }
            *res = nulldesc;
            return S_Ret;
        case KEY_SHIFT:
            if (!kw_shift) {
                return S_Fail;
            }
            *res = nulldesc;
            return S_Ret;
    }
    return S_Fail;
}

/* ---------------------------------------------------------------------
 * The functions.
 */
#define ARG(i) ((i) < nargs ? &argv[i] : (Desc *)&nulldesc)
#define FUNC(name) \
   static int f_##name(Desc *res, int nargs, Desc *argv, Desc *site); \
   Proc bi_##name = { T_Proc, P_Builtin, -1, 0, 0, 0, 0, NULL, f_##name, NULL, \
                      { sizeof(#name) - 1, { .s = (char *)#name } }, NULL, NULL, 0, NULL }; \
   static int f_##name(Desc *res, int nargs, Desc *argv, Desc *site)
#define UNUSED (void)site
#define WIN(wb) int warg; WBinding *wb = optwin(nargs, argv, &warg)
#define RETWIN() do { *res = warg ? argv[0] : kw_window; return S_Ret; } while (0)

static int
defx(WBinding *wb, int nargs, Desc *argv, int i)
{
    return (int)defint(nargs, argv, i, -wb->wc->dx) + wb->wc->dx;
}
static int
defy(WBinding *wb, int nargs, Desc *argv, int i)
{
    return (int)defint(nargs, argv, i, -wb->wc->dy) + wb->wc->dy;
}

/* x, y, w, h from argv[i...] (Icon's rectargs) */
static void
rectargs(WBinding *wb, int nargs, Desc *argv, int i, int *x, int *y, int *w, int *h)
{
    *x = defx(wb, nargs, argv, i);
    *y = defy(wb, nargs, argv, i + 1);
    *w = (int)defint(nargs, argv, i + 2, wb->ws->width - *x);
    *h = (int)defint(nargs, argv, i + 3, wb->ws->height - *y);
    if (*w < 0) {
        *x -= (*w = -*w);
    }
    if (*h < 0) {
        *y -= (*h = -*h);
    }
}

FUNC(WAttrib)
{
    UNUSED;
    WIN(wb);
    List *l = list_new(0, NULL);
    Desc ld = mkptr(D_List, l);
    rt_pushroot(&ld);
    for (int i = warg; i < nargs; i++) {
        char s[600];
        Desc r;
        cstr(&argv[i], s, sizeof s);
        int k = wattrib(wb, s, &r);
        if (k == -1) {
            rt_error(145, &argv[i]);
        }
        if (k == -2) {
            rt_error(147, &argv[i]);
        }
        if (k == 0) {
            continue;
        }
        list_put(l, &r);
    }
    rt_poproots(1);
    if (l->size == 0) {
        return S_Fail;
    }
    if (nargs - warg == 1) {
        list_get(l, res);
        return S_Ret;
    }
    return rt_list_gen(res, site, l);
}

FUNC(Fg)
{
    UNUSED;
    WIN(wb);
    if (warg < nargs && !IsNull(argv[warg])) {
        char s[256];
        word i;
        if (cnv_int(&argv[warg], &i) && i < 0) {
            return S_Fail;
        }
        if (!setfg(wb, cstr(&argv[warg], s, sizeof s), 0)) {
            return S_Fail;
        }
    }
    *res = cstrdesc(wb->wc->fgname);
    return S_Ret;
}

FUNC(Bg)
{
    UNUSED;
    WIN(wb);
    if (warg < nargs && !IsNull(argv[warg])) {
        char s[256];
        word i;
        if (cnv_int(&argv[warg], &i) && i < 0) {
            return S_Fail;
        }
        if (!setfg(wb, cstr(&argv[warg], s, sizeof s), 1)) {
            return S_Fail;
        }
    }
    *res = cstrdesc(wb->wc->bgname);
    return S_Ret;
}

FUNC(Font)
{
    UNUSED;
    WIN(wb);
    if (warg < nargs && !IsNull(argv[warg])) {
        char s[256];
        if (!setfont(wb, cstr(&argv[warg], s, sizeof s))) {
            return S_Fail;
        }
    }
    *res = cstrdesc(wb->wc->fontname);
    return S_Ret;
}

FUNC(TextWidth)
{
    UNUSED;
    WIN(wb);
    Desc s;
    if (!cnv_str(ARG(warg), &s)) {
        rt_error(103, ARG(warg));
    }
    *res = mkint(X.XTextWidth(wb->wc->font, StrLoc(s), (int)StrLen(s)));
    return S_Ret;
}

FUNC(ColorValue)
{
    UNUSED;
    int warg = (nargs > 0 && isWindow(&argv[0])) ? 1 : 0;
    char s[256], buf[64];
    long r, g, b;
    if (!getcolor(cstr(ARG(warg), s, sizeof s), &r, &g, &b)) {
        return S_Fail;
    }
    snprintf(buf, sizeof buf, "%ld,%ld,%ld", r, g, b);
    *res = cstrdesc(buf);
    return S_Ret;
}

FUNC(DrawPoint)
{
    UNUSED;
    WIN(wb);
    int n = (nargs - warg) / 2;
    if ((nargs - warg) % 2) {
        rt_error(146, NULL);
    }
    XPoint *p = malloc(sizeof(XPoint) * (size_t)(n + 1));
    for (int i = 0; i < n; i++) {
        p[i].x = (short)(getint(&argv[warg + 2 * i]) + wb->wc->dx);
        p[i].y = (short)(getint(&argv[warg + 2 * i + 1]) + wb->wc->dy);
    }
    DRAW(wb, X.XDrawPoints(display, d_, wc_->gc, p, n, CoordModeOrigin));
    free(p);
    wflush(wb);
    RETWIN();
}

static XPoint *
points(WBinding *wb, int nargs, Desc *argv, int warg, int *np)
{
    if ((nargs - warg) % 2) {
        rt_error(146, NULL);
    }
    int n = (nargs - warg) / 2;
    XPoint *p = malloc(sizeof(XPoint) * (size_t)(n + 3));
    for (int i = 0; i < n; i++) {
        p[i].x = (short)(getint(&argv[warg + 2 * i]) + wb->wc->dx);
        p[i].y = (short)(getint(&argv[warg + 2 * i + 1]) + wb->wc->dy);
    }
    *np = n;
    return p;
}

FUNC(DrawLine)
{
    UNUSED;
    WIN(wb);
    int n;
    XPoint *p = points(wb, nargs, argv, warg, &n);
    if (n == 1) {
        DRAW(wb, X.XDrawPoints(display, d_, wc_->gc, p, 1, CoordModeOrigin));
    } else if (n > 1) {
        DRAW(wb, X.XDrawLines(display, d_, wc_->gc, p, n, CoordModeOrigin));
    }
    free(p);
    wflush(wb);
    RETWIN();
}

FUNC(DrawPolygon)
{
    UNUSED;
    WIN(wb);
    int n;
    XPoint *p = points(wb, nargs, argv, warg, &n);
    if (n > 0) {
        p[n] = p[0];
        DRAW(wb, X.XDrawLines(display, d_, wc_->gc, p, n + 1, CoordModeOrigin));
    }
    free(p);
    wflush(wb);
    RETWIN();
}

FUNC(FillPolygon)
{
    UNUSED;
    WIN(wb);
    int n;
    XPoint *p = points(wb, nargs, argv, warg, &n);
    if (n > 2) {
        DRAW(wb, X.XFillPolygon(display, d_, wc_->gc, p, n, Complex, CoordModeOrigin));
    }
    free(p);
    wflush(wb);
    RETWIN();
}

FUNC(DrawSegment)
{
    UNUSED;
    WIN(wb);
    if ((nargs - warg) % 4) {
        rt_error(146, NULL);
    }
    int n = (nargs - warg) / 4;
    XSegment *s = malloc(sizeof(XSegment) * (size_t)(n + 1));
    for (int i = 0; i < n; i++) {
        s[i].x1 = (short)(getint(&argv[warg + 4 * i]) + wb->wc->dx);
        s[i].y1 = (short)(getint(&argv[warg + 4 * i + 1]) + wb->wc->dy);
        s[i].x2 = (short)(getint(&argv[warg + 4 * i + 2]) + wb->wc->dx);
        s[i].y2 = (short)(getint(&argv[warg + 4 * i + 3]) + wb->wc->dy);
    }
    DRAW(wb, X.XDrawSegments(display, d_, wc_->gc, s, n));
    free(s);
    wflush(wb);
    RETWIN();
}

/* a smooth curve (Catmull-Rom spline; Barry and Goldman, 1988, as in Icon) */
static void
curve(WBinding *wb, XPoint *p, int n)
{
    XPoint *pts = NULL;
    int cap = 0;
    for (int i = 3; i < n; i++) {
        float ax = p[i].x - 3 * p[i - 1].x + 3 * p[i - 2].x - p[i - 3].x;
        float ay = p[i].y - 3 * p[i - 1].y + 3 * p[i - 2].y - p[i - 3].y;
        float bx = 2 * p[i - 3].x - 5 * p[i - 2].x + 4 * p[i - 1].x - p[i].x;
        float by = 2 * p[i - 3].y - 5 * p[i - 2].y + 4 * p[i - 1].y - p[i].y;
        int ddx = abs(p[i - 1].x - p[i - 2].x), ddy = abs(p[i - 1].y - p[i - 2].y);
        int steps = (ddx > ddy ? ddx : ddy) + 10;
        if (steps + 4 > cap) {
            cap = steps + 4;
            pts = realloc(pts, sizeof(XPoint) * (size_t)cap);
        }
        float st = 1.0f / steps, st2 = st * st, st3 = st * st2;
        float x = pts[0].x = p[i - 2].x, y = pts[0].y = p[i - 2].y;
        float dx = (st3 * 0.5f) * ax + (st2 * 0.5f) * bx + (st * 0.5f) * (p[i - 1].x - p[i - 3].x);
        float dy = (st3 * 0.5f) * ay + (st2 * 0.5f) * by + (st * 0.5f) * (p[i - 1].y - p[i - 3].y);
        float d2x = (st3 * 3) * ax + st2 * bx, d2y = (st3 * 3) * ay + st2 * by;
        float d3x = (st3 * 3) * ax, d3y = (st3 * 3) * ay;
        for (int j = 0; j < steps; j++) {
            x += dx;
            y += dy;
            dx += d2x;
            dy += d2y;
            d2x += d3x;
            d2y += d3y;
            pts[j + 1].x = (short)(int)x;
            pts[j + 1].y = (short)(int)y;
        }
        DRAW(wb, X.XDrawLines(display, d_, wc_->gc, pts, steps + 1, CoordModeOrigin));
    }
    free(pts);
}

FUNC(DrawCurve)
{
    UNUSED;
    WIN(wb);
    if ((nargs - warg) % 2) {
        rt_error(146, NULL);
    }
    int n = (nargs - warg) / 2;
    if (n > 1) {
        XPoint *p = malloc(sizeof(XPoint) * (size_t)(n + 2));
        for (int i = 1; i <= n; i++) {
            p[i].x = (short)(getint(&argv[warg + 2 * (i - 1)]) + wb->wc->dx);
            p[i].y = (short)(getint(&argv[warg + 2 * (i - 1) + 1]) + wb->wc->dy);
        }
        int closed = p[1].x == p[n].x && p[1].y == p[n].y;
        p[0] = closed ? p[n - 1] : p[1];
        p[n + 1] = closed ? p[2] : p[n];
        if (n < 3) {
            DRAW(wb, X.XDrawLines(display, d_, wc_->gc, p + 1, n, CoordModeOrigin));
        } else {
            curve(wb, p, n + 2);
        }
        free(p);
    }
    wflush(wb);
    RETWIN();
}

static void
rects(WBinding *wb, int nargs, Desc *argv, int warg, int fill)
{
    int i = warg;
    do {
        int x, y, w, h;
        rectargs(wb, nargs, argv, i, &x, &y, &w, &h);
        XRectangle r = {(short)x, (short)y, (unsigned short)w, (unsigned short)h};
        if (fill) {
            DRAW(wb, X.XFillRectangles(display, d_, wc_->gc, &r, 1));
        } else {
            DRAW(wb, X.XDrawRectangles(display, d_, wc_->gc, &r, 1));
        }
        i += 4;
    } while (i < nargs);
}

FUNC(DrawRectangle)
{
    UNUSED;
    WIN(wb);
    rects(wb, nargs, argv, warg, 0);
    wflush(wb);
    RETWIN();
}
FUNC(FillRectangle)
{
    UNUSED;
    WIN(wb);
    rects(wb, nargs, argv, warg, 1);
    wflush(wb);
    RETWIN();
}

FUNC(EraseArea)
{
    UNUSED;
    WIN(wb);
    int i = warg;
    do {
        int x, y, w, h;
        rectargs(wb, nargs, argv, i, &x, &y, &w, &h);
        erase(wb, x, y, w, h);
        i += 4;
    } while (i < nargs);
    wflush(wb);
    RETWIN();
}

/* x, y, r, theta, alpha groups (circles) or x, y, w, h, theta, alpha (arcs) */
static void
arcs(WBinding *wb, int nargs, Desc *argv, int warg, int fill, int circle)
{
    int per = circle ? 5 : 6;
    for (int i = warg; i < nargs; i += per) {
        XArc a;
        double theta, alpha;
        if (circle) {
            if (i + 2 >= nargs) {
                rt_error(146, NULL);
            }
            double x = getreal(&argv[i]), y = getreal(&argv[i + 1]), r = getreal(&argv[i + 2]);
            theta = i + 3 < nargs && !IsNull(argv[i + 3]) ? getreal(&argv[i + 3]) : 0.0;
            alpha = i + 4 < nargs && !IsNull(argv[i + 4]) ? getreal(&argv[i + 4]) : 2 * M_PI;
            if (r < 0) {
                r = -r;
                theta += M_PI;
            }
            a.x = (short)(x + wb->wc->dx - r);
            a.y = (short)(y + wb->wc->dy - r);
            a.width = a.height = (unsigned short)(2 * r);
        } else {
            int x, y, w, h;
            rectargs(wb, nargs, argv, i, &x, &y, &w, &h);
            theta = i + 4 < nargs && !IsNull(argv[i + 4]) ? getreal(&argv[i + 4]) : 0.0;
            alpha = i + 5 < nargs && !IsNull(argv[i + 5]) ? getreal(&argv[i + 5]) : 2 * M_PI;
            a.x = (short)x;
            a.y = (short)y;
            a.width = (unsigned short)w;
            a.height = (unsigned short)h;
        }
        if (alpha < 0) {
            theta += alpha;
            alpha = -alpha;
        }
        theta = fmod(theta, 2 * M_PI);
        if (theta > 0) {
            theta -= 2 * M_PI;
        }
        /* Icon's angles are clockwise from 3 o'clock; X's are counterclockwise in 64ths */
        a.angle1 = (short)(-theta * 180 / M_PI * 64);
        a.angle2 = (short)(-(alpha >= 2 * M_PI ? 2 * M_PI : alpha) * 180 / M_PI * 64);
        if (fill) {
            DRAW(wb, X.XFillArcs(display, d_, wc_->gc, &a, 1));
        } else {
            DRAW(wb, X.XDrawArcs(display, d_, wc_->gc, &a, 1));
        }
        if (!circle && i + per >= nargs) {
            break;
        }
    }
}

FUNC(DrawCircle)
{
    UNUSED;
    WIN(wb);
    arcs(wb, nargs, argv, warg, 0, 1);
    wflush(wb);
    RETWIN();
}
FUNC(FillCircle)
{
    UNUSED;
    WIN(wb);
    arcs(wb, nargs, argv, warg, 1, 1);
    wflush(wb);
    RETWIN();
}
FUNC(DrawArc)
{
    UNUSED;
    WIN(wb);
    arcs(wb, nargs, argv, warg, 0, 0);
    wflush(wb);
    RETWIN();
}
FUNC(FillArc)
{
    UNUSED;
    WIN(wb);
    arcs(wb, nargs, argv, warg, 1, 0);
    wflush(wb);
    RETWIN();
}

FUNC(DrawString)
{
    UNUSED;
    WIN(wb);
    if ((nargs - warg) % 3) {
        rt_error(146, NULL);
    }
    for (int i = warg; i < nargs; i += 3) {
        int x = (int)getint(&argv[i]) + wb->wc->dx, y = (int)getint(&argv[i + 1]) + wb->wc->dy;
        Desc s;
        if (!cnv_str(&argv[i + 2], &s)) {
            rt_error(103, &argv[i + 2]);
        }
        DRAW(wb, X.XDrawString(display, d_, wc_->gc, x, y, StrLoc(s), (int)StrLen(s)));
    }
    wflush(wb);
    RETWIN();
}

FUNC(GotoXY)
{
    UNUSED;
    WIN(wb);
    wb->ws->x = (int)defint(nargs, argv, warg, 0) + wb->wc->dx;
    wb->ws->y = (int)defint(nargs, argv, warg + 1, 0) + wb->wc->dy;
    RETWIN();
}

FUNC(GotoRC)
{
    UNUSED;
    WIN(wb);
    int r = (int)defint(nargs, argv, warg, 1), c = (int)defint(nargs, argv, warg + 1, 1);
    wb->ws->x = COLTOX(wb->wc, c) + wb->wc->dx;
    wb->ws->y = ROWTOY(wb->wc, r) + wb->wc->dy;
    RETWIN();
}

FUNC(CopyArea)
{
    UNUSED;
    int a = 0;
    WBinding *src, *dst;
    if (nargs > 0 && isWindow(&argv[0])) {
        src = getwb(&argv[0]);
        a = 1;
        if (nargs > 1 && isWindow(&argv[1])) {
            dst = getwb(&argv[1]);
            a = 2;
        } else {
            dst = src;
        }
    } else {
        if (!isWindow(&kw_window)) {
            rt_error(140, &kw_window);
        }
        src = dst = getwb(&kw_window);
    }
    int x, y, w, h;
    rectargs(src, nargs, argv, a, &x, &y, &w, &h);
    int x2 = (int)defint(nargs, argv, a + 4, -dst->wc->dx) + dst->wc->dx;
    int y2 = (int)defint(nargs, argv, a + 5, -dst->wc->dy) + dst->wc->dy;
    DRAW(dst, X.XCopyArea(display, src->ws->pix, d_, wc_->gc, x, y, (unsigned)w, (unsigned)h, x2, y2));
    wflush(dst);
    *res = a ? argv[0] : kw_window;
    return S_Ret;
}

/* Pixel(w, x, y, wd, ht): the colors "r,g,b", row by row */
FUNC(Pixel)
{
    UNUSED;
    WIN(wb);
    int x, y, w, h;
    rectargs(wb, nargs, argv, warg, &x, &y, &w, &h);
    X.XSync(display, False);
    List *l = list_new(0, NULL);
    Desc ld = mkptr(D_List, l);
    rt_pushroot(&ld);
    WState *ws = wb->ws;
    XImage *im = NULL;
    int ix = x < 0 ? 0 : x, iy = y < 0 ? 0 : y;
    int iw = (x + w > ws->width ? ws->width : x + w) - ix, ih = (y + h > ws->height ? ws->height : y + h) - iy;
    if (iw > 0 && ih > 0) {
        im = X.XGetImage(display, ws->pix, ix, iy, (unsigned)iw, (unsigned)ih, AllPlanes, ZPixmap);
    }
    for (int j = y; j < y + h; j++) {
        for (int i = x; i < x + w; i++) {
            unsigned long p = wb->wc->bg;
            if (im && i >= ix && i < ix + iw && j >= iy && j < iy + ih) {
                p = GETPIXEL(im, i - ix, j - iy);
            }
            long r, g, b;
            pixelrgb(p, &r, &g, &b);
            char buf[64];
            snprintf(buf, sizeof buf, "%ld,%ld,%ld", r, g, b);
            Desc d = cstrdesc(buf);
            list_put(l, &d);
        }
    }
    if (im) {
        DESTROYIMAGE(im);
    }
    rt_poproots(1);
    return rt_list_gen(res, site, l);
}

FUNC(Clip)
{
    UNUSED;
    WIN(wb);
    WContext *wc = wb->wc;
    if (nargs - warg == 0) {
        wc->clipx = wc->clipy = 0;
        wc->clipw = wc->cliph = -1;
    } else {
        int x, y, w, h;
        rectargs(wb, nargs, argv, warg, &x, &y, &w, &h);
        wc->clipx = x - wc->dx;
        wc->clipy = y - wc->dy;
        wc->clipw = w;
        wc->cliph = h;
    }
    gcsync(wc);
    RETWIN();
}

FUNC(Pattern)
{
    UNUSED;
    WIN(wb);
    char s[512];
    if (!setpattern(wb, cstr(ARG(warg), s, sizeof s))) {
        return S_Fail;
    }
    RETWIN();
}

FUNC(Event)
{
    UNUSED;
    WIN(wb);
    int ms = (int)defint(nargs, argv, warg, -1);
    if (!getevent(wb, res, ms)) {
        return S_Fail;
    }
    return S_Ret;
}

FUNC(Pending)
{
    UNUSED;
    WIN(wb);
    pollevents();
    List *l = wb->ws->evq.v.p;
    for (int i = warg; i < nargs; i++) {
        list_put(l, &argv[i]);
    }
    *res = wb->ws->evq;
    return S_Ret;
}

FUNC(Active)
{
    UNUSED;
    (void)nargs;
    (void)argv;
    if (!display) {
        return S_Fail;
    }
    for (;;) {
        pollevents();
        for (WState *ws = wstates; ws; ws = ws->next) {
            if (!ws->closed && ((List *)ws->evq.v.p)->size > 0) {
                /* a window value for it */
                WBinding *wb = malloc(sizeof *wb);
                wb->ws = ws;
                ws->refcount++;
                WContext *wc = NULL;
                /* reuse the context of &window if it shows this canvas */
                if (isWindow(&kw_window) && ((WBinding *)((File *)kw_window.v.p)->aux)->ws == ws) {
                    *res = kw_window;
                    free(wb);
                    ws->refcount--;
                    return S_Ret;
                }
                (void)wc;
                free(wb);
                ws->refcount--;
                break;
            }
        }
        /* without a window value at hand, Active waits for &window */
        if (isWindow(&kw_window)) {
            WState *ws = ((WBinding *)((File *)kw_window.v.p)->aux)->ws;
            if (((List *)ws->evq.v.p)->size > 0) {
                *res = kw_window;
                return S_Ret;
            }
        }
        waitevents(-1);
    }
}

FUNC(WFlush)
{
    UNUSED;
    WIN(wb);
    wflush(wb);
    RETWIN();
}
FUNC(WSync)
{
    UNUSED;
    WIN(wb);
    (void)wb;
    X.XSync(display, False);
    pollevents();
    RETWIN();
}
FUNC(Raise)
{
    UNUSED;
    WIN(wb);
    if (wb->ws->win) {
        X.XRaiseWindow(display, wb->ws->win);
    }
    wflush(wb);
    RETWIN();
}
FUNC(Lower)
{
    UNUSED;
    WIN(wb);
    if (wb->ws->win) {
        X.XLowerWindow(display, wb->ws->win);
    }
    wflush(wb);
    RETWIN();
}

FUNC(Alert)
{
    UNUSED;
    WIN(wb);
    X.XBell(display, (int)defint(nargs, argv, warg, 0));
    wflush(wb);
    RETWIN();
}

FUNC(QueryPointer)
{
    UNUSED;
    int warg = (nargs > 0 && isWindow(&argv[0])) ? 1 : 0;
    WBinding *wb = warg ? getwb(&argv[0]) : isWindow(&kw_window) ? getwb(&kw_window)
                                                                 : NULL;
    if (!display) {
        return S_Fail;
    }
    Window root = RootWindow(display, DefaultScreen(display)), rw, cw;
    int rx, ry, px, py;
    unsigned m;
    X.XQueryPointer(display, wb && wb->ws->win ? wb->ws->win : root, &rw, &cw, &rx, &ry, &px, &py, &m);
    if (!wb) {
        px = rx;
        py = ry;
    } else {
        px -= wb->wc->dx;
        py -= wb->wc->dy;
    }
    List *l = list_new(0, NULL);
    Desc ld = mkptr(D_List, l), d;
    rt_pushroot(&ld);
    d = mkint(px);
    list_put(l, &d);
    d = mkint(py);
    list_put(l, &d);
    rt_poproots(1);
    return rt_list_gen(res, site, l);
}

FUNC(WDefault)
{
    UNUSED;
    WIN(wb);
    (void)wb;
    char prog[256], opt[256];
    cstr(ARG(warg), prog, sizeof prog);
    cstr(ARG(warg + 1), opt, sizeof opt);
    char *v = X.XGetDefault(display, prog, opt);
    if (!v) {
        return S_Fail;
    }
    *res = cstrdesc(v);
    return S_Ret;
}

/* Clone(w, attribs...): a new context on the same canvas */
FUNC(Clone)
{
    UNUSED;
    int warg = 0;
    WBinding *w0;
    if (nargs > 0 && isWindow(&argv[0])) {
        w0 = getwb(&argv[0]);
        warg = 1;
    } else {
        if (!isWindow(&kw_window)) {
            rt_error(140, &kw_window);
        }
        w0 = getwb(&kw_window);
    }
    WBinding *wb = malloc(sizeof *wb);
    wb->ws = w0->ws;
    wb->ws->refcount++;
    WContext *wc = newcontext(wb->ws);
    int serial = wc->serial;
    GC gc = wc->gc;
    *wc = *w0->wc;
    wc->serial = serial;
    wc->gc = gc;
    wc->refcount = 1;
    wc->patternname = w0->wc->patternname ? strdup(w0->wc->patternname) : NULL;
    wc->stipple = 0;
    if (wc->patternname) {
        wb->wc = wc;
        setpattern(wb, wc->patternname);
    }
    wb->wc = wc;
    gcsync(wc);
    File *f0 = (warg ? argv[0] : kw_window).v.p;
    Desc d = mkwindow(wb, f0->name);
    rt_pushroot(&d);
    int ok = attributes(wb, nargs, argv, warg);
    rt_poproots(1);
    if (!ok) {
        return S_Fail;
    }
    *res = d;
    return S_Ret;
}

/* Couple(w1, w2): w1's canvas with w2's context */
FUNC(Couple)
{
    UNUSED;
    if (nargs < 2 || !isWindow(&argv[0])) {
        rt_error(140, ARG(0));
    }
    if (!isWindow(&argv[1])) {
        rt_error(140, ARG(1));
    }
    WBinding *a = getwb(&argv[0]), *b = getwb(&argv[1]);
    WBinding *wb = malloc(sizeof *wb);
    wb->ws = a->ws;
    wb->ws->refcount++;
    wb->wc = b->wc;
    b->wc->refcount++;
    *res = mkwindow(wb, ((File *)argv[0].v.p)->name);
    return S_Ret;
}

FUNC(Uncouple)
{
    UNUSED;
    WIN(wb);
    (void)wb;
    Desc w = warg ? argv[0] : kw_window;
    rt_window_close(w.v.p);
    ((File *)w.v.p)->status = 0;
    *res = w;
    return S_Ret;
}

/* mutable colors need a colormap the display rarely has now */
FUNC(NewColor)
{
    UNUSED;
    (void)nargs;
    (void)argv;
    (void)res;
    return S_Fail;
}
FUNC(FreeColor)
{
    UNUSED;
    WIN(wb);
    (void)wb;
    RETWIN();
}
FUNC(Color)
{
    UNUSED;
    (void)nargs;
    (void)argv;
    (void)res;
    return S_Fail;
}

/* ---------------------------------------------------------------------
 * Palettes (rt_color.ticn).
 */
static int
palarg(int nargs, Desc *argv, int i)
{
    int p = rt_palnum(ARG(i));
    if (p == -1) {
        rt_error(103, ARG(i));
    }
    if (p == 0) {
        return 0;
    }
    return p;
}

/* the characters of palette p: c1-c4 have their lists; c5 and c6 use
 * the first p^3 + (p-1)^2 characters (the color cube, then extra grays);
 * gN the first N of c4's list (N <= 64) or of all characters */
static const char *
palchars(int p, int *n)
{
    if (p == 1) {
        *n = (int)strlen(c1list);
        return c1list;
    }
    if (p >= 2 && p <= 4) {
        const char *l = p == 2 ? c2list : p == 3 ? c3list
                                                 : c4list;
        *n = (int)strlen(l);
        return l;
    }
    if (p > 4) {
        *n = p * p * p + (p - 1) * (p - 1);
        return (const char *)rt_allchars;
    }
    *n = -p;
    return -p <= 64 ? c4list : (const char *)rt_allchars;
}

FUNC(PaletteChars)
{
    UNUSED;
    int warg = (nargs > 0 && isWindow(&argv[0])) ? 1 : 0;
    int p = palarg(nargs, argv, warg);
    if (!p) {
        return S_Fail;
    }
    int n;
    const char *s = palchars(p, &n);
    *res = rt_strdup(s, n);
    return S_Ret;
}

FUNC(PaletteColor)
{
    UNUSED;
    int warg = (nargs > 0 && isWindow(&argv[0])) ? 1 : 0;
    int p = palarg(nargs, argv, warg);
    if (!p) {
        return S_Fail;
    }
    Desc s;
    if (!cnv_str(ARG(warg + 1), &s)) {
        rt_error(103, ARG(warg + 1));
    }
    if (StrLen(s) != 1) {
        rt_error(205, ARG(warg + 1));
    }
    struct palentry *e = palsetup(p);
    if (!e) {
        rt_error(305, NULL);
    }
    e += (unsigned char)StrLoc(s)[0];
    if (!e->valid) {
        return S_Fail;
    }
    char buf[64];
    snprintf(buf, sizeof buf, "%ld,%ld,%ld", e->clr.red, e->clr.green, e->clr.blue);
    *res = cstrdesc(buf);
    return S_Ret;
}

FUNC(PaletteKey)
{
    UNUSED;
    int warg = (nargs > 0 && isWindow(&argv[0])) ? 1 : 0;
    int p = palarg(nargs, argv, warg);
    if (!p) {
        return S_Fail;
    }
    char s[256];
    long r, g, b;
    if (!getcolor(cstr(ARG(warg + 1), s, sizeof s), &r, &g, &b)) {
        return S_Fail;
    }
    char *k = rgbkey(p, r / 65535.0, g / 65535.0, b / 65535.0);
    *res = rt_strdup(k, 1);
    return S_Ret;
}

/* DrawImage(w, x, y, s): an image string, "width,palette,pixels" or
 * "width,#hex" (bilevel; "~" for transparent 0 bits) */
FUNC(DrawImage)
{
    UNUSED;
    WIN(wb);
    int x = defx(wb, nargs, argv, warg), y = defy(wb, nargs, argv, warg + 1);
    Desc sd;
    if (warg + 2 >= nargs) {
        rt_error(103, NULL);
    }
    if (!cnv_str(&argv[warg + 2], &sd)) {
        rt_error(103, &argv[warg + 2]);
    }
    const unsigned char *s = (unsigned char *)StrLoc(sd), *z = s + StrLen(sd);
    int width = 0;
    while (s < z && *s == ' ') {
        s++;
    }
    while (s < z && isdigit(*s)) {
        width = width * 10 + *s++ - '0';
    }
    while (s < z && *s == ' ') {
        s++;
    }
    if (width == 0 || s >= z || *s++ != ',') {
        return S_Fail;
    }
    while (s < z && *s == ' ') {
        s++;
    }
    if (s >= z) {
        return S_Fail;
    }
    WContext *wc = wb->wc;
    X.XSync(display, False);
    if (*s == '#' || *s == '~') {
        int trans = *s++ == '~';
        int per = (width + 3) / 4, nd = 0;
        for (const unsigned char *t = s; t < z; t++) {
            if (isxdigit(*t)) {
                nd++;
            } else if (*t != ' ' && *t != ',') {
                return S_Fail;
            }
        }
        if (nd == 0 || nd % per) {
            return S_Fail;
        }
        int height = nd / per;
        XImage *im = X.XGetImage(display, wb->ws->pix, 0, 0, (unsigned)wb->ws->width, (unsigned)wb->ws->height, AllPlanes, ZPixmap);
        int row = 0, col = 0;
        for (const unsigned char *t = s; t < z; t++) {
            if (!isxdigit(*t)) {
                continue;
            }
            int v = isdigit(*t) ? *t - '0' : tolower(*t) - 'a' + 10;
            for (int bit = 0; bit < 4 && col < width; bit++, col++) {
                int px = x + col, py = y + row;
                if (px < 0 || py < 0 || px >= wb->ws->width || py >= wb->ws->height) {
                    continue;
                }
                if (v & (1 << bit)) {
                    PUTPIXEL(im, px, py, wc->fg);
                } else if (!trans) {
                    PUTPIXEL(im, px, py, wc->bg);
                }
            }
            if (col >= width) {
                col = 0;
                row++;
            }
        }
        (void)height;
        XGCValues v;
        v.function = GXcopy;
        X.XChangeGC(display, wc->gc, GCFunction, &v);
        GC gc = wc->gc;
        X.XSetClipMask(display, gc, None);
        X.XPutImage(display, wb->ws->pix, gc, im, 0, 0, 0, 0, (unsigned)wb->ws->width, (unsigned)wb->ws->height);
        if (wb->ws->win && wb->ws->mapped) {
            X.XCopyArea(display, wb->ws->pix, wb->ws->win, gc, 0, 0, (unsigned)wb->ws->width, (unsigned)wb->ws->height, 0, 0);
        }
        DESTROYIMAGE(im);
        gcsync(wc);
        wflush(wb);
        *res = nulldesc;
        return S_Ret;
    }
    /* palette images */
    int c = *s++, p = 0;
    while (s < z && isdigit(*s)) {
        p = p * 10 + *s++ - '0';
    }
    while (s < z && *s == ' ') {
        s++;
    }
    if (s >= z || p == 0 || *s++ != ',') {
        return S_Fail;
    }
    if (c == 'g' && p >= 2 && p <= 256) {
        p = -p;
    } else if (c != 'c' || p < 1 || p > 6) {
        return S_Fail;
    }
    struct palentry *e = palsetup(p);
    if (!e) {
        rt_error(305, NULL);
    }
    unsigned long pix[256];
    for (int i = 0; i < 256; i++) {
        if (e[i].valid) {
            pix[i] = rgbpixel(e[i].clr.red, e[i].clr.green, e[i].clr.blue);
        }
    }
    XImage *im = X.XGetImage(display, wb->ws->pix, 0, 0, (unsigned)wb->ws->width, (unsigned)wb->ws->height, AllPlanes, ZPixmap);
    int col = 0, row = 0;
    word bad = 0;
    for (; s < z; s++) {
        int ch = *s;
        int px = x + col, py = y + row;
        if (e[ch].valid) {
            if (px >= 0 && py >= 0 && px < wb->ws->width && py < wb->ws->height) {
                PUTPIXEL(im, px, py, pix[ch]);
            }
        } else if (!e[ch].transpt) {
            if (ch == ' ' || ch == ',') {
                continue; /* punctuation */
            }
            bad++;
        }
        if (++col >= width) {
            col = 0;
            row++;
        }
    }
    XGCValues v;
    v.function = GXcopy;
    X.XChangeGC(display, wc->gc, GCFunction, &v);
    X.XSetClipMask(display, wc->gc, None);
    X.XPutImage(display, wb->ws->pix, wc->gc, im, 0, 0, 0, 0, (unsigned)wb->ws->width, (unsigned)wb->ws->height);
    if (wb->ws->win && wb->ws->mapped) {
        X.XCopyArea(display, wb->ws->pix, wb->ws->win, wc->gc, 0, 0, (unsigned)wb->ws->width, (unsigned)wb->ws->height, 0, 0);
    }
    DESTROYIMAGE(im);
    gcsync(wc);
    wflush(wb);
    *res = bad ? mkint(bad) : nulldesc;
    return S_Ret;
}

/* ---------------------------------------------------------------------
 * Images: GIF files (ReadImage, WriteImage), written from the GIF89a
 * specification.
 */
typedef struct {
    int w, h;
    unsigned char *pix;
    unsigned char cmap[256][3];
    int ncolors, transparent;
} Gif;

/* LZW decoding of one image's data sub-blocks */
static int
lzw_decode(const unsigned char *d, size_t n, int mincode, unsigned char *out, size_t outn)
{
    int clear = 1 << mincode, eoi = clear + 1, size = mincode + 1, next = clear + 2;
    static short prefix[4096];
    static unsigned char suffix[4096], stack[4097];
    int old = -1, first = 0;
    size_t o = 0;
    unsigned long acc = 0;
    int bits = 0;
    for (int i = 0; i < clear; i++) {
        prefix[i] = -1;
        suffix[i] = (unsigned char)i;
    }
    for (size_t i = 0; i < n; i++) {
        acc |= (unsigned long)d[i] << bits;
        bits += 8;
        while (bits >= size) {
            int code = (int)(acc & ((1UL << size) - 1));
            acc >>= size;
            bits -= size;
            if (code == clear) {
                size = mincode + 1;
                next = clear + 2;
                old = -1;
                continue;
            }
            if (code == eoi) {
                return 1;
            }
            int sp = 0, c = code;
            if (old < 0) {
                if (o < outn) {
                    out[o++] = (unsigned char)code;
                }
                old = first = code;
                continue;
            }
            if (code >= next) {
                stack[sp++] = (unsigned char)first;
                c = old;
            }
            while (c >= clear && sp < 4096) {
                stack[sp++] = suffix[c];
                c = prefix[c];
            }
            stack[sp++] = (unsigned char)c;
            first = c;
            while (sp > 0 && o < outn) {
                out[o++] = stack[--sp];
            }
            if (next < 4096) {
                prefix[next] = (short)old;
                suffix[next] = (unsigned char)first;
                next++;
            }
            if (next == (1 << size) && size < 12) {
                size++;
            }
            old = code;
        }
    }
    return 1;
}

static int
gif_read(const char *file, Gif *g)
{
    FILE *f = fopen(file, "rb");
    if (!f) {
        return 0;
    }
    unsigned char h[13];
    int ok = 0;
    memset(g, 0, sizeof *g);
    g->transparent = -1;
    if (fread(h, 1, 13, f) != 13 || memcmp(h, "GIF", 3)) {
        goto done;
    }
    int gct = h[10] & 0x80, gsize = 2 << (h[10] & 7);
    if (gct) {
        if (fread(g->cmap, 3, (size_t)gsize, f) != (size_t)gsize) {
            goto done;
        }
        g->ncolors = gsize;
    }
    for (;;) {
        int c = fgetc(f);
        if (c == ';' || c == EOF) {
            break;
        }
        if (c == '!') { /* an extension */
            int label = fgetc(f), len;
            while ((len = fgetc(f)) > 0) {
                unsigned char b[256];
                if (fread(b, 1, (size_t)len, f) != (size_t)len) {
                    goto done;
                }
                if (label == 0xF9 && len >= 4 && (b[0] & 1)) {
                    g->transparent = b[3];
                }
            }
            continue;
        }
        if (c != ',') {
            goto done;
        }
        unsigned char d[9];
        if (fread(d, 1, 9, f) != 9) {
            goto done;
        }
        g->w = d[4] | d[5] << 8;
        g->h = d[6] | d[7] << 8;
        int interlaced = d[8] & 0x40;
        if (d[8] & 0x80) {
            int lsize = 2 << (d[8] & 7);
            if (fread(g->cmap, 3, (size_t)lsize, f) != (size_t)lsize) {
                goto done;
            }
            g->ncolors = lsize;
        }
        int mincode = fgetc(f);
        if (mincode < 2 || mincode > 11) {
            goto done;
        }
        size_t cap = 4096, n = 0;
        unsigned char *data = malloc(cap);
        int len;
        while ((len = fgetc(f)) > 0) {
            if (n + (size_t)len > cap) {
                cap = 2 * cap + (size_t)len;
                data = realloc(data, cap);
            }
            if (fread(data + n, 1, (size_t)len, f) != (size_t)len) {
                free(data);
                goto done;
            }
            n += (size_t)len;
        }
        unsigned char *px = calloc((size_t)g->w * (size_t)g->h + 1, 1);
        lzw_decode(data, n, mincode, px, (size_t)g->w * (size_t)g->h);
        free(data);
        if (interlaced) {
            unsigned char *o = malloc((size_t)g->w * (size_t)g->h + 1);
            static const int start[] = {0, 4, 2, 1}, step[] = {8, 8, 4, 2};
            int r = 0;
            for (int pass = 0; pass < 4; pass++) {
                for (int y = start[pass]; y < g->h; y += step[pass]) {
                    memcpy(o + (size_t)y * (size_t)g->w, px + (size_t)(r++) * (size_t)g->w, (size_t)g->w);
                }
            }
            free(px);
            px = o;
        }
        g->pix = px;
        ok = 1;
        break; /* the first image only */
    }
done:
    fclose(f);
    return ok;
}

/* LZW encoding with variable code size and clear codes */
typedef struct {
    FILE *f;
    unsigned char blk[256];
    int nblk;
    unsigned long acc;
    int bits;
} GifOut;

static void
gif_byte(GifOut *o, int c)
{
    o->blk[o->nblk++] = (unsigned char)c;
    if (o->nblk == 255) {
        fputc(255, o->f);
        fwrite(o->blk, 1, 255, o->f);
        o->nblk = 0;
    }
}

static void
gif_code(GifOut *o, int code, int size)
{
    o->acc |= (unsigned long)code << o->bits;
    o->bits += size;
    while (o->bits >= 8) {
        gif_byte(o, (int)(o->acc & 0xFF));
        o->acc >>= 8;
        o->bits -= 8;
    }
}

static void
lzw_encode(FILE *f, const unsigned char *px, size_t n, int mincode)
{
    GifOut o = {f, {0}, 0, 0, 0};
    int clear = 1 << mincode, eoi = clear + 1, size = mincode + 1, next = clear + 2;
    /* the dictionary: (prefix code, byte) -> code, as an open hash */
    enum { HSIZE = 5003 };
    static int hkey[HSIZE], hcode[HSIZE];
    for (int i = 0; i < HSIZE; i++) {
        hkey[i] = -1;
    }
    gif_code(&o, clear, size);
    if (n == 0) {
        gif_code(&o, eoi, size);
        goto flush;
    }
    int cur = px[0];
    for (size_t i = 1; i < n; i++) {
        int c = px[i], key = (cur << 8) | c, h = (int)((unsigned)key % HSIZE);
        while (hkey[h] >= 0 && hkey[h] != key) {
            h = (h + 1) % HSIZE;
        }
        if (hkey[h] == key) {
            cur = hcode[h];
            continue;
        }
        gif_code(&o, cur, size);
        if (next < 4096) {
            hkey[h] = key;
            hcode[h] = next++;
            if (next > (1 << size) && size < 12) {
                size++;
            }
        } else {
            gif_code(&o, clear, size);
            for (int j = 0; j < HSIZE; j++) {
                hkey[j] = -1;
            }
            size = mincode + 1;
            next = clear + 2;
        }
        cur = c;
    }
    gif_code(&o, cur, size);
    gif_code(&o, eoi, size);
flush:
    if (o.bits > 0) {
        gif_byte(&o, (int)(o.acc & 0xFF));
    }
    if (o.nblk > 0) {
        fputc(o.nblk, f);
        fwrite(o.blk, 1, (size_t)o.nblk, f);
    }
    fputc(0, f);
}

/* ReadImage(w, file, x, y): a GIF image into the window */
FUNC(ReadImage)
{
    UNUSED;
    WIN(wb);
    char file[1024];
    cstr(ARG(warg), file, sizeof file);
    int x = defx(wb, nargs, argv, warg + 1), y = defy(wb, nargs, argv, warg + 2);
    Gif g;
    if (!gif_read(file, &g)) {
        return S_Fail;
    }
    unsigned long pix[256];
    for (int i = 0; i < 256; i++) {
        pix[i] = rgbpixel(g.cmap[i][0] * 257L, g.cmap[i][1] * 257L, g.cmap[i][2] * 257L);
    }
    WState *ws = wb->ws;
    X.XSync(display, False);
    XImage *im = X.XGetImage(display, ws->pix, 0, 0, (unsigned)ws->width, (unsigned)ws->height, AllPlanes, ZPixmap);
    for (int j = 0; j < g.h; j++) {
        for (int i = 0; i < g.w; i++) {
            int c = g.pix[(size_t)j * (size_t)g.w + (size_t)i];
            int px = x + i, py = y + j;
            if (c == g.transparent || px < 0 || py < 0 || px >= ws->width || py >= ws->height) {
                continue;
            }
            PUTPIXEL(im, px, py, pix[c]);
        }
    }
    WContext *wc = wb->wc;
    XGCValues v;
    v.function = GXcopy;
    X.XChangeGC(display, wc->gc, GCFunction, &v);
    X.XSetClipMask(display, wc->gc, None);
    X.XPutImage(display, ws->pix, wc->gc, im, 0, 0, 0, 0, (unsigned)ws->width, (unsigned)ws->height);
    if (ws->win && ws->mapped) {
        X.XCopyArea(display, ws->pix, ws->win, wc->gc, 0, 0, (unsigned)ws->width, (unsigned)ws->height, 0, 0);
    }
    DESTROYIMAGE(im);
    free(g.pix);
    gcsync(wc);
    wflush(wb);
    *res = nulldesc;
    return S_Ret;
}

/* WriteImage(w, file, x, y, wd, ht): a GIF file; with more than 256
 * colors, they are mapped to the c6 palette */
FUNC(WriteImage)
{
    UNUSED;
    WIN(wb);
    char file[1024];
    cstr(ARG(warg), file, sizeof file);
    int x, y, w, h;
    rectargs(wb, nargs, argv, warg + 1, &x, &y, &w, &h);
    WState *ws = wb->ws;
    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (x + w > ws->width) {
        w = ws->width - x;
    }
    if (y + h > ws->height) {
        h = ws->height - y;
    }
    if (w <= 0 || h <= 0) {
        return S_Fail;
    }
    X.XSync(display, False);
    XImage *im = X.XGetImage(display, ws->pix, x, y, (unsigned)w, (unsigned)h, AllPlanes, ZPixmap);
    if (!im) {
        return S_Fail;
    }
    unsigned char *px = malloc((size_t)w * (size_t)h);
    unsigned long colors[256];
    int nc = 0, over = 0;
    for (int j = 0; j < h && !over; j++) {
        for (int i = 0; i < w; i++) {
            unsigned long p = GETPIXEL(im, i, j);
            int k;
            for (k = 0; k < nc && colors[k] != p; k++)
                ;
            if (k == nc) {
                if (nc == 256) {
                    over = 1;
                    break;
                }
                colors[nc++] = p;
            }
            px[(size_t)j * (size_t)w + (size_t)i] = (unsigned char)k;
        }
    }
    unsigned char cmap[256][3];
    memset(cmap, 0, sizeof cmap);
    if (over) {
        /* the 6x6x6 color cube */
        nc = 216;
        for (int k = 0; k < 216; k++) {
            cmap[k][0] = (unsigned char)(k / 36 * 51);
            cmap[k][1] = (unsigned char)(k / 6 % 6 * 51);
            cmap[k][2] = (unsigned char)(k % 6 * 51);
        }
        for (int j = 0; j < h; j++) {
            for (int i = 0; i < w; i++) {
                long r, g, b;
                pixelrgb(GETPIXEL(im, i, j), &r, &g, &b);
                int k = (int)((r * 5 + 32767) / 65535 * 36 + (g * 5 + 32767) / 65535 * 6 + (b * 5 + 32767) / 65535);
                px[(size_t)j * (size_t)w + (size_t)i] = (unsigned char)k;
            }
        }
    } else {
        for (int k = 0; k < nc; k++) {
            long r, g, b;
            pixelrgb(colors[k], &r, &g, &b);
            cmap[k][0] = (unsigned char)(r >> 8);
            cmap[k][1] = (unsigned char)(g >> 8);
            cmap[k][2] = (unsigned char)(b >> 8);
        }
    }
    DESTROYIMAGE(im);
    int bits = 1;
    while ((1 << bits) < nc) {
        bits++;
    }
    FILE *f = fopen(file, "wb");
    if (!f) {
        free(px);
        return S_Fail;
    }
    unsigned char hdr[13] = {'G', 'I', 'F', '8', '9', 'a', (unsigned char)(w & 0xFF), (unsigned char)(w >> 8),
                             (unsigned char)(h & 0xFF), (unsigned char)(h >> 8), (unsigned char)(0x80 | ((bits - 1) << 4) | (bits - 1)), 0, 0};
    fwrite(hdr, 1, 13, f);
    fwrite(cmap, 3, (size_t)(1 << bits), f);
    unsigned char desc[10] = {',', 0, 0, 0, 0, (unsigned char)(w & 0xFF), (unsigned char)(w >> 8),
                              (unsigned char)(h & 0xFF), (unsigned char)(h >> 8), 0};
    fwrite(desc, 1, 10, f);
    int mincode = bits < 2 ? 2 : bits;
    fputc(mincode, f);
    lzw_encode(f, px, (size_t)w * (size_t)h, mincode);
    fputc(';', f);
    int ok = fclose(f) == 0;
    free(px);
    if (!ok) {
        return S_Fail;
    }
    RETWIN();
}
