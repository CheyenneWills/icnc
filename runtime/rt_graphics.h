/*
 * rt_graphics.h -- graphics structures shared by the color, image and
 * window modules (after Icon 9.5's h/graphics.h).
 */
#ifndef RT_GRAPHICS_H
#define RT_GRAPHICS_H

#ifndef MAXCOLORNAME
# define MAXCOLORNAME 40
#endif

typedef struct {
    long red, green, blue; /* color components, linear 0 - 65535 */
} LinearColor;

struct palentry {          /* entry for one palette member */
    LinearColor clr;       /* RGB value of color */
    char used;             /* nonzero if char is used */
    char valid;            /* nonzero if entry is valid & opaque */
    char transpt;          /* nonzero if char is transparent */
};

#define TCH1 '~'                       /* usual transparent character */
#define TCH2 0377                      /* alternate transparent character */
#define PCH1 ' '                       /* punctuation character */
#define PCH2 ','                       /* punctuation character */

int parsecolor(void *w, char *buf, long *r, long *g, long *b);
int rt_palnum(const Desc *d);
struct palentry *palsetup(int p);
char *rgbkey(int p, double r, double g, double b);
extern char c1list[], c2list[], c3list[], c4list[];

#endif
