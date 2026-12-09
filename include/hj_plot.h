// hj_plot.h: plots for HJKernel notebooks, drawn as SVG and shown with hj_svg().
//
//     hj_axes *ax = hj_axes_new();               // a figure with one axes
//     hj_fplot(ax, sin, 0, 10, "sin x");         // a function, sampled where it bends
//     hj_line(ax, n, x, y, "data");              // points joined by lines (x NULL: 0, 1, 2, ...)
//     hj_scatter(ax, n, x, y, "measured");       // points as dots
//     hj_style(ax, "stroke-dasharray: 6 3");     // SVG style for the series just added
//     hj_title(ax, "Title"); hj_xlabel(ax, "x"); hj_ylabel(ax, "y");
//     hj_ylog(ax);                               // log axes; hj_xlog() before hj_fplot()
//     hj_show(ax);                               // one item under the cell; frees the figure
//
// hj_figure_new(rows, cols) makes a grid of axes, reached with hj_figure_axes(). A figure goes through
// hj_svg(), so hj_display_update() before hj_show() redraws an area. hj_figure_svg() gives the SVG text.
// Limits follow the data unless hj_xlim() or hj_ylim() set them; ticks fall on 1, 2 and 5 times a power
// of ten, and numbers too large or small for that share a factor ×10ⁿ at the end of the axis.
//
// The implementation is in libhj.so with hj.h's (applications: hj.c, or HJ_IMPLEMENTATION).
#ifndef HJ_PLOT_H
#define HJ_PLOT_H

#include "hj.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct hj_figure hj_figure;
typedef struct hj_axes hj_axes;

hj_axes *hj_axes_new(void);                   // a new figure with one axes; 640 x 400 pixels
hj_figure *hj_figure_new(int rows, int cols); // a new figure with a grid of axes
hj_axes *hj_figure_axes(hj_figure *figure, int row, int col);
hj_figure *hj_axes_figure(hj_axes *axes);     // the figure the axes are in
void hj_figure_size(hj_figure *figure, double width, double height); // in CSS pixels
void hj_size(hj_axes *axes, double width, double height);            // the size of its figure

void hj_line(hj_axes *axes, int n, const double *x, const double *y, const char *label);
void hj_scatter(hj_axes *axes, int n, const double *x, const double *y, const char *label);
void hj_fplot(hj_axes *axes, double (*f)(double x), double x0, double x1, const char *label);
void hj_fplot_with(hj_axes *axes, double (*f)(double x, void *data), void *data, double x0, double x1, const char *label);
void hj_style(hj_axes *axes, const char *css); // e.g. "stroke: #c33; stroke-width: 1; stroke-dasharray: 6 3"

void hj_title(hj_axes *axes, const char *title);
void hj_xlabel(hj_axes *axes, const char *label);
void hj_ylabel(hj_axes *axes, const char *label);
void hj_xlim(hj_axes *axes, double lo, double hi);
void hj_ylim(hj_axes *axes, double lo, double hi);
void hj_xlog(hj_axes *axes);
void hj_ylog(hj_axes *axes);
void hj_legend(hj_axes *axes, const char *where); // "best" (the default), "upper right", "upper left",
                                                  // "lower right", "lower left" or "none"

void hj_show(hj_axes *axes);              // shows the figure of the axes, then frees it
void hj_figure_show(hj_figure *figure);   // the same for a figure
char *hj_figure_svg(const hj_figure *figure); // its SVG text, to free()
void hj_figure_free(hj_figure *figure);

#ifdef __cplusplus
}
#endif

#endif // HJ_PLOT_H

#if defined(HJ_IMPLEMENTATION) && !defined(HJ_PLOT_IMPLEMENTED)
#define HJ_PLOT_IMPLEMENTED

#include <math.h>
#include <stdarg.h>

enum { HJ__LINE, HJ__SCATTER };

typedef struct {
    int kind, color;
    size_t n;
    double *x, *y;
    char *label, *style;
    int sampled;       // from hj_fplot: its y limits leave out the spikes of a pole
    double ylo, yhi;
} hj__series;

struct hj_axes {
    hj_figure *figure;
    hj__series *series;
    size_t count, capacity;
    char *title, *xlabel, *ylabel, *legend;
    double xlim[2], ylim[2];
    int xset, yset, xlog, ylog, colors;
};

struct hj_figure {
    int rows, cols;
    double width, height;
    hj_axes *axes;
};

// The colour cycle: Paul Tol's "vibrant", which colour-blind readers can tell apart.
static const char *const hj__colors[] = { "#0077bb", "#ee7733", "#009988", "#cc3311", "#33bbee", "#ee3377", "#bbbbbb" };
#define HJ__COLORS 7

#define HJ__FONT 12.0       // tick labels and legend
#define HJ__LABEL_FONT 13.0 // axis labels
#define HJ__TITLE_FONT 14.0
#define HJ__WIDTH 1.75      // lines
#define HJ__RADIUS 3.0      // dots
#define HJ__INK "#222"      // frame, ticks and text

static char *hj__strdup(const char *s)
{
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (!d) abort();
    memcpy(d, s, n);
    return d;
}

static void hj__set(char **slot, const char *s)
{
    free(*slot);
    *slot = hj__strdup(s);
}

static void *hj__alloc(size_t size)
{
    void *p = calloc(1, size ? size : 1);
    if (!p) abort();
    return p;
}

hj_figure *hj_figure_new(int rows, int cols)
{
    if (rows < 1) rows = 1;
    if (cols < 1) cols = 1;
    hj_figure *f = (hj_figure *)hj__alloc(sizeof *f);
    f->rows = rows;
    f->cols = cols;
    f->width = cols == 1 ? 640 : 960;
    f->height = rows == 1 ? 400 : 320.0 * rows;
    f->axes = (hj_axes *)hj__alloc((size_t)rows * (size_t)cols * sizeof *f->axes);
    for (int i = 0; i < rows * cols; i++) f->axes[i].figure = f;
    return f;
}

hj_axes *hj_axes_new(void) { return &hj_figure_new(1, 1)->axes[0]; }

hj_axes *hj_figure_axes(hj_figure *f, int row, int col)
{
    if (!f || row < 0 || row >= f->rows || col < 0 || col >= f->cols) return NULL;
    return &f->axes[row * f->cols + col];
}

hj_figure *hj_axes_figure(hj_axes *a) { return a ? a->figure : NULL; }

void hj_figure_size(hj_figure *f, double width, double height)
{
    if (!f || !(width > 0) || !(height > 0)) return;
    f->width = width;
    f->height = height;
}

void hj_size(hj_axes *a, double width, double height) { if (a) hj_figure_size(a->figure, width, height); }

void hj_figure_free(hj_figure *f)
{
    if (!f) return;
    for (int i = 0; i < f->rows * f->cols; i++) {
        hj_axes *a = &f->axes[i];
        for (size_t j = 0; j < a->count; j++) {
            free(a->series[j].x);
            free(a->series[j].y);
            free(a->series[j].label);
            free(a->series[j].style);
        }
        free(a->series);
        free(a->title);
        free(a->xlabel);
        free(a->ylabel);
        free(a->legend);
    }
    free(f->axes);
    free(f);
}

static hj__series *hj__add(hj_axes *a, int kind, size_t n, const char *label)
{
    if (a->count == a->capacity) {
        a->capacity = a->capacity ? 2 * a->capacity : 4;
        a->series = (hj__series *)realloc(a->series, a->capacity * sizeof *a->series);
        if (!a->series) abort();
    }
    hj__series *s = &a->series[a->count++];
    memset(s, 0, sizeof *s);
    s->kind = kind;
    s->color = a->colors++ % HJ__COLORS;
    s->label = hj__strdup(label);
    s->n = n;
    s->x = (double *)hj__alloc(n * sizeof(double));
    s->y = (double *)hj__alloc(n * sizeof(double));
    return s;
}

static void hj__points(hj_axes *a, int kind, int n, const double *x, const double *y, const char *label)
{
    if (!a || n < 0 || (n > 0 && !y)) return;
    hj__series *s = hj__add(a, kind, (size_t)n, label);
    for (int i = 0; i < n; i++) {
        s->x[i] = x ? x[i] : i;
        s->y[i] = y[i];
    }
}

void hj_line(hj_axes *a, int n, const double *x, const double *y, const char *label) { hj__points(a, HJ__LINE, n, x, y, label); }
void hj_scatter(hj_axes *a, int n, const double *x, const double *y, const char *label) { hj__points(a, HJ__SCATTER, n, x, y, label); }

void hj_style(hj_axes *a, const char *css) { if (a && a->count) hj__set(&a->series[a->count - 1].style, css); }
void hj_title(hj_axes *a, const char *title) { if (a) hj__set(&a->title, title); }
void hj_xlabel(hj_axes *a, const char *label) { if (a) hj__set(&a->xlabel, label); }
void hj_ylabel(hj_axes *a, const char *label) { if (a) hj__set(&a->ylabel, label); }
void hj_legend(hj_axes *a, const char *where) { if (a) hj__set(&a->legend, where); }
void hj_xlog(hj_axes *a) { if (a) a->xlog = 1; }
void hj_ylog(hj_axes *a) { if (a) a->ylog = 1; }

void hj_xlim(hj_axes *a, double lo, double hi)
{
    if (!a || !(lo < hi)) return;
    a->xlim[0] = lo;
    a->xlim[1] = hi;
    a->xset = 1;
}

void hj_ylim(hj_axes *a, double lo, double hi)
{
    if (!a || !(lo < hi)) return;
    a->ylim[0] = lo;
    a->ylim[1] = hi;
    a->yset = 1;
}

// ---- hj_fplot: adaptive sampling ----
//
// 128 equal steps first (equal in log x on a log axis), then each step is halved while its midpoint lies
// further than 0.15% of the curve's height from the chord, up to 10 times. Where the function stops
// being finite, halving finds the edge; a jump of 5% of the height across the smallest step is a
// discontinuity (a pole), and the line breaks there.

#define HJ__STEPS 128
#define HJ__DEPTH 10
#define HJ__BEND 0.0015
#define HJ__JUMP 0.05
#define HJ__MAX_POINTS 40000

typedef struct {
    double (*f)(double);
    double (*g)(double, void *);
    void *data;
    double x0, x1;
    int xlog, ylog;
    double height;  // the robust height of the curve, in the y axis's scale
    hj__series *out;
    size_t capacity;
} hj__sampler;

static double hj__x_at(const hj__sampler *s, double t)
{
    if (t <= 0) return s->x0;
    if (t >= 1) return s->x1;
    return s->xlog ? s->x0 * pow(s->x1 / s->x0, t) : s->x0 + t * (s->x1 - s->x0);
}

static double hj__scaled(int log, double v) { return log ? (v > 0 ? log10(v) : NAN) : v; }

static double hj__call(const hj__sampler *s, double x) { return s->f ? s->f(x) : s->g(x, s->data); }

static void hj__emit(hj__sampler *s, double x, double y)
{
    hj__series *o = s->out;
    if (o->n == s->capacity) {
        s->capacity *= 2;
        o->x = (double *)realloc(o->x, s->capacity * sizeof(double));
        o->y = (double *)realloc(o->y, s->capacity * sizeof(double));
        if (!o->x || !o->y) abort();
    }
    o->x[o->n] = x;
    o->y[o->n] = y;
    o->n++;
}

static void hj__refine(hj__sampler *s, double ta, double va, double tb, double vb, int depth)
{
    double tm = (ta + tb) / 2, xm = hj__x_at(s, tm), ym = hj__call(s, xm), vm = hj__scaled(s->ylog, ym);
    int fa = isfinite(va), fb = isfinite(vb), fm = isfinite(vm);
    int bends = fa && fb && fm ? fabs(vm - (va + vb) / 2) > HJ__BEND * s->height : !(fa == fb && fb == fm);
    if (bends && depth < HJ__DEPTH && s->out->n < HJ__MAX_POINTS) {
        hj__refine(s, ta, va, tm, vm, depth + 1);
        hj__emit(s, xm, ym);
        hj__refine(s, tm, vm, tb, vb, depth + 1);
        return;
    }
    double jump = HJ__JUMP * s->height;
    if (bends && fa && fm && fabs(vm - va) > jump) hj__emit(s, NAN, NAN);
    hj__emit(s, xm, ym);
    if (bends && fm && fb && fabs(vb - vm) > jump) hj__emit(s, NAN, NAN);
}

static int hj__compare(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void hj__fplot(hj_axes *a, hj__sampler *s, const char *label)
{
    if (!a) return;
    if (!(s->x0 < s->x1) || !isfinite(s->x0) || !isfinite(s->x1) || (a->xlog && s->x0 <= 0)) {
        fprintf(stderr, "hj_fplot: no interval from %g to %g%s\n", s->x0, s->x1, a->xlog ? " on a log axis" : "");
        return;
    }
    s->xlog = a->xlog;
    s->ylog = a->ylog;
    double t[HJ__STEPS + 1], y[HJ__STEPS + 1], v[HJ__STEPS + 1], sorted[HJ__STEPS + 1];
    int finite = 0;
    for (int i = 0; i <= HJ__STEPS; i++) {
        t[i] = (double)i / HJ__STEPS;
        y[i] = hj__call(s, hj__x_at(s, t[i]));
        v[i] = hj__scaled(s->ylog, y[i]);
        if (isfinite(v[i])) sorted[finite++] = v[i];
    }
    // The height between the 2nd and 98th percentiles, so that a pole does not flatten the rest.
    double lo = 0, hi = 1;
    if (finite > 0) {
        qsort(sorted, (size_t)finite, sizeof(double), hj__compare);
        lo = sorted[(int)(0.02 * (finite - 1))];
        hi = sorted[(int)(0.98 * (finite - 1) + 0.5)];
    }
    s->height = hi - lo > 0 ? hi - lo : fabs(hi) > 0 ? fabs(hi) : 1;
    s->out = hj__add(a, HJ__LINE, 0, label);
    s->capacity = 1024;
    s->out->x = (double *)realloc(s->out->x, s->capacity * sizeof(double));
    s->out->y = (double *)realloc(s->out->y, s->capacity * sizeof(double));
    if (!s->out->x || !s->out->y) abort();
    hj__emit(s, s->x0, y[0]);
    for (int i = 0; i < HJ__STEPS; i++) {
        hj__refine(s, t[i], v[i], t[i + 1], v[i + 1], 0);
        hj__emit(s, hj__x_at(s, t[i + 1]), y[i + 1]);
    }
    // Its y limits: the data's, but no further than one height beyond those percentiles.
    s->out->sampled = 1;
    s->out->ylo = lo - s->height;
    s->out->yhi = hi + s->height;
    if (s->ylog) {
        s->out->ylo = pow(10, s->out->ylo);
        s->out->yhi = pow(10, s->out->yhi);
    }
}

void hj_fplot(hj_axes *a, double (*f)(double), double x0, double x1, const char *label)
{
    if (!f) return;
    hj__sampler s;
    memset(&s, 0, sizeof s);
    s.f = f;
    s.x0 = x0;
    s.x1 = x1;
    hj__fplot(a, &s, label);
}

void hj_fplot_with(hj_axes *a, double (*f)(double, void *), void *data, double x0, double x1, const char *label)
{
    if (!f) return;
    hj__sampler s;
    memset(&s, 0, sizeof s);
    s.g = f;
    s.data = data;
    s.x0 = x0;
    s.x1 = x1;
    hj__fplot(a, &s, label);
}

// ---- Drawing ----

static void hj__printf(hj__buf *b, const char *format, ...)
{
    char small[256];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(small, sizeof small, format, args);
    va_end(args);
    if (n < 0) return;
    if ((size_t)n < sizeof small) { hj__put(b, small, (size_t)n); return; }
    char *big = (char *)hj__alloc((size_t)n + 1);
    va_start(args, format);
    vsnprintf(big, (size_t)n + 1, format, args);
    va_end(args);
    hj__put(b, big, (size_t)n);
    free(big);
}

// A coordinate with two decimals and no trailing zeros.
static void hj__num(hj__buf *b, double v)
{
    char s[64];
    snprintf(s, sizeof s, "%.2f", v);
    char *dot = strchr(s, '.');
    if (dot) {
        char *end = s + strlen(s) - 1;
        while (end > dot && *end == '0') *end-- = '\0';
        if (end == dot) *end = '\0';
    }
    hj__puts(b, strcmp(s, "-0") == 0 ? "0" : s);
}

static void hj__xml(hj__buf *b, const char *s)
{
    for (; *s; s++) {
        if (*s == '&') hj__puts(b, "&amp;");
        else if (*s == '<') hj__puts(b, "&lt;");
        else if (*s == '>') hj__puts(b, "&gt;");
        else if (*s == '"') hj__puts(b, "&quot;");
        else hj__put(b, s, 1);
    }
}

// Text may hold x^{2} and B_{λ}: superscripts and subscripts, three quarters the size.
static const char *hj__script(const char *s)
{
    return (s[0] == '^' || s[0] == '_') && s[1] == '{' ? strchr(s + 2, '}') : NULL;
}

// The width of text, from its characters: there are no font metrics here, so an average of 0.6 em.
static double hj__text_width(const char *s, double font)
{
    double chars = 0;
    for (; *s; s++) {
        const char *end = hj__script(s);
        if (end) {
            for (const char *c = s + 2; c < end; c++) chars += 0.75 * (((unsigned char)*c & 0xc0) != 0x80);
            s = end;
            continue;
        }
        chars += ((unsigned char)*s & 0xc0) != 0x80;
    }
    return 0.6 * font * chars;
}

// Text, escaped for XML, its scripts raised or lowered: after each, the rest goes back to the baseline.
static void hj__rich(hj__buf *b, const char *s, double font)
{
    int back = 0; // a tspan that went back to the baseline is open
    for (; *s; s++) {
        const char *end = hj__script(s);
        char one[2] = { *s, 0 };
        if (!end) {
            hj__xml(b, one);
            continue;
        }
        double shift = (*s == '^' ? -0.4 : 0.25) * font;
        if (back) hj__puts(b, "</tspan>");
        hj__printf(b, "<tspan dy=\"%g\" font-size=\"%g\">", shift, 0.75 * font);
        for (const char *c = s + 2; c < end; c++) {
            one[0] = *c;
            hj__xml(b, one);
        }
        hj__printf(b, "</tspan><tspan dy=\"%g\">", -shift);
        back = 1;
        s = end;
    }
    if (back) hj__puts(b, "</tspan>");
}

typedef struct {
    double value; // in the axis's scale (log10 of the value on a log axis)
    int major;
    char text[40]; // its label, a power of ten as "10^{n}"
} hj__tick;

typedef struct {
    double lo, hi;   // in the axis's scale
    int log;
    hj__tick ticks[128];
    int count;
    char factor[40]; // "×10^{n}" shared by the labels, or ""
} hj__scale;

static void hj__minus(char *text) // "-" to "−" (U+2212) in a label
{
    if (text[0] != '-') return;
    if (strcmp(text, "-0") == 0) { strcpy(text, "0"); return; }
    size_t n = strlen(text);
    memmove(text + 3, text + 1, n);
    memcpy(text, "\xe2\x88\x92", 3);
}

static void hj__add_tick(hj__scale *sc, double value, int major)
{
    if (sc->count == (int)(sizeof sc->ticks / sizeof sc->ticks[0])) return;
    hj__tick *t = &sc->ticks[sc->count++];
    memset(t, 0, sizeof *t);
    t->value = value;
    t->major = major;
}

// Ticks at 1, 2 or 5 times a power of ten, about one per spacing pixels of the axis's length.
static void hj__linear_ticks(hj__scale *sc, double length, double spacing)
{
    double span = sc->hi - sc->lo, target = floor(length / spacing) + 1;
    if (target < 3) target = 3;
    // Of 1, 2 and 5 times the two powers of ten near span / target, the step whose count of labels comes
    // closest to the target; the larger step on a tie.
    double base = floor(log10(span / target)), power = base, step = 0;
    int mantissa = 1;
    double closest = INFINITY;
    for (int p = 0; p < 2; p++) {
        static const int mantissas[3] = { 1, 2, 5 };
        for (int m = 0; m < 3; m++) {
            double candidate = mantissas[m] * pow(10, base + p);
            double count = floor(sc->hi / candidate + 1e-6) - ceil(sc->lo / candidate - 1e-6) + 1;
            double miss = fabs(count - target);
            if (count >= 2 && miss <= closest) {
                closest = miss;
                step = candidate;
                mantissa = mantissas[m];
                power = base + p;
            }
        }
    }
    if (step == 0) { step = pow(10, base); power = base; mantissa = 1; }
    double minor = step / (mantissa == 2 ? 4 : 5);
    double biggest = fmax(fabs(sc->lo), fabs(sc->hi));
    int shared = 0;
    if (biggest >= 1e5 || (biggest < 1e-3 && biggest > 0)) {
        shared = (int)floor(log10(biggest) + 1e-9);
        char exponent[16];
        snprintf(exponent, sizeof exponent, "%d", shared);
        hj__minus(exponent);
        snprintf(sc->factor, sizeof sc->factor, "\xc3\x97" "10^{%s}", exponent);
    }
    int decimals = (int)fmax(0, (double)shared - power);
    double first = ceil(sc->lo / minor - 1e-6), last = floor(sc->hi / minor + 1e-6);
    int per = mantissa == 2 ? 4 : 5;
    for (double k = first; k <= last; k++) {
        long kk = (long)k;
        int major = kk % per == 0;
        hj__add_tick(sc, k * minor, major);
        if (major) {
            hj__tick *t = &sc->ticks[sc->count - 1];
            snprintf(t->text, sizeof t->text, "%.*f", decimals, (double)(kk / per) * step / pow(10, shared));
            hj__minus(t->text);
        }
    }
}

// Ticks on a log axis: powers of ten, with 2 to 9 times them between; over less than two decades,
// labels at 1, 2 and 5 times a power of ten as plain numbers.
static void hj__log_ticks(hj__scale *sc, double length, double spacing)
{
    double decades = sc->hi - sc->lo;
    int first = (int)floor(sc->lo), last = (int)ceil(sc->hi);
    int every = (int)ceil(decades / fmax(2, floor(length / spacing)));
    if (every < 1) every = 1;
    for (int p = first; p <= last; p++) {
        for (int j = 1; j <= 9; j++) {
            double v = p + log10((double)j);
            if (v < sc->lo - 1e-9 || v > sc->hi + 1e-9) continue;
            if (j > 1 && decades > 8) continue;
            int major = decades < 2 ? (j == 1 || j == 2 || j == 5) : j == 1 && (p % every) == 0;
            hj__add_tick(sc, v, major);
            hj__tick *t = &sc->ticks[sc->count - 1];
            if (!major) continue;
            if (decades < 2) {
                snprintf(t->text, sizeof t->text, "%.10g", j * pow(10, p));
            } else {
                char exponent[16];
                snprintf(exponent, sizeof exponent, "%d", p);
                hj__minus(exponent);
                snprintf(t->text, sizeof t->text, "10^{%s}", exponent);
            }
        }
    }
}

// The limits of one axis (0: x, 1: y) in its scale: as set, or the data's with a margin.
static void hj__limits(const hj_axes *a, int axis, double *lo, double *hi)
{
    int log = axis ? a->ylog : a->xlog, set = axis ? a->yset : a->xset;
    const double *lim = axis ? a->ylim : a->xlim;
    if (set) {
        *lo = hj__scaled(log, lim[0]);
        *hi = hj__scaled(log, lim[1]);
        if (isfinite(*lo) && isfinite(*hi)) return;
    }
    double l = INFINITY, h = -INFINITY;
    int dots = 0;
    for (size_t i = 0; i < a->count; i++) {
        const hj__series *s = &a->series[i];
        dots |= s->kind == HJ__SCATTER;
        for (size_t j = 0; j < s->n; j++) {
            double v = axis ? s->y[j] : s->x[j];
            if (!isfinite(s->x[j]) || !isfinite(s->y[j])) continue;
            if (axis && s->sampled && (v < s->ylo || v > s->yhi)) continue;
            v = hj__scaled(log, v);
            if (!isfinite(v)) continue;
            if (v < l) l = v;
            if (v > h) h = v;
        }
    }
    if (l > h) { l = 0; h = 1; }
    if (l == h) {
        double d = log ? 1 : (l != 0 ? fabs(l) / 10 : 1);
        l -= d;
        h += d;
    }
    double margin = axis ? 0.05 : dots ? 0.04 : 0;
    double d = (h - l) * margin;
    *lo = l - d;
    *hi = h + d;
}

static double hj__label_width(const hj__tick *t) { return hj__text_width(t->text, HJ__FONT); }

typedef struct { double left, top, width, height, x0, x1, y0, y1; } hj__frame;

static double hj__px(const hj__frame *f, double x) { return f->left + (x - f->x0) / (f->x1 - f->x0) * f->width; }
static double hj__py(const hj__frame *f, double y) { return f->top + f->height - (y - f->y0) / (f->y1 - f->y0) * f->height; }

// Liang-Barsky: the part of the segment inside the rectangle, or 0 if none.
static int hj__clip(const double r[4], double *ax, double *ay, double *bx, double *by)
{
    double dx = *bx - *ax, dy = *by - *ay, t0 = 0, t1 = 1;
    double p[4] = { -dx, dx, -dy, dy }, q[4] = { *ax - r[0], r[2] - *ax, *ay - r[1], r[3] - *ay };
    for (int i = 0; i < 4; i++) {
        if (p[i] == 0) {
            if (q[i] < 0) return 0;
            continue;
        }
        double t = q[i] / p[i];
        if (p[i] < 0) { if (t > t1) return 0; if (t > t0) t0 = t; }
        else          { if (t < t0) return 0; if (t < t1) t1 = t; }
    }
    double x = *ax, y = *ay;
    *ax = x + t0 * dx;
    *ay = y + t0 * dy;
    *bx = x + t1 * dx;
    *by = y + t1 * dy;
    return 1;
}

// A point of a series in pixels; not finite where the value is missing or off a log axis.
static void hj__to_px(const hj_axes *a, const hj__frame *f, const hj__series *s, size_t i, double *x, double *y)
{
    *x = hj__px(f, hj__scaled(a->xlog, s->x[i]));
    *y = hj__py(f, hj__scaled(a->ylog, s->y[i]));
}

static void hj__series_style(hj__buf *b, const hj__series *s)
{
    if (s->style) { hj__puts(b, " style=\""); hj__xml(b, s->style); hj__puts(b, "\""); }
}

static void hj__draw_line(hj__buf *b, const hj_axes *a, const hj__frame *f, const hj__series *s)
{
    double r[4] = { f->left - 2, f->top - 2, f->left + f->width + 2, f->top + f->height + 2 };
    hj__printf(b, "<path class=\"line\" fill=\"none\" stroke=\"%s\" stroke-width=\"%g\" stroke-linejoin=\"round\" stroke-linecap=\"round\"",
               hj__colors[s->color], HJ__WIDTH);
    hj__series_style(b, s);
    hj__puts(b, " d=\"");
    int down = 0;          // the last segment ended at point i, inside the rectangle
    double lx = 0, ly = 0; // where the pen is
    for (size_t i = 0; i + 1 < s->n; i++) {
        double ax, ay, bx, by;
        hj__to_px(a, f, s, i, &ax, &ay);
        hj__to_px(a, f, s, i + 1, &bx, &by);
        if (!isfinite(ax) || !isfinite(ay) || !isfinite(bx) || !isfinite(by)) { down = 0; continue; }
        double sx = ax, sy = ay, ex = bx, ey = by;
        if (!hj__clip(r, &ax, &ay, &bx, &by)) { down = 0; continue; }
        if (!down || ax != sx || ay != sy) {
            hj__puts(b, "M");
            hj__num(b, ax);
            hj__puts(b, " ");
            hj__num(b, ay);
            lx = ax;
            ly = ay;
        }
        int cut = bx != ex || by != ey;
        down = !cut;
        // A point closer than a third of a pixel to the pen adds nothing to see.
        if (fabs(bx - lx) < 0.33 && fabs(by - ly) < 0.33 && !cut && i + 2 < s->n) continue;
        hj__puts(b, "L");
        hj__num(b, bx);
        hj__puts(b, " ");
        hj__num(b, by);
        lx = bx;
        ly = by;
    }
    hj__puts(b, "\"/>\n");
}

static void hj__draw_dots(hj__buf *b, const hj_axes *a, const hj__frame *f, const hj__series *s)
{
    hj__printf(b, "<g class=\"dots\" fill=\"%s\"", hj__colors[s->color]);
    hj__series_style(b, s);
    hj__puts(b, ">");
    for (size_t i = 0; i < s->n; i++) {
        double x, y;
        hj__to_px(a, f, s, i, &x, &y);
        if (!isfinite(x) || !isfinite(y)) continue;
        if (x < f->left - 0.01 || x > f->left + f->width + 0.01 || y < f->top - 0.01 || y > f->top + f->height + 0.01) continue;
        hj__puts(b, "<circle cx=\"");
        hj__num(b, x);
        hj__puts(b, "\" cy=\"");
        hj__num(b, y);
        hj__printf(b, "\" r=\"%g\"/>", HJ__RADIUS);
    }
    hj__puts(b, "</g>\n");
}

// How much of the series lies in the rectangle: points, and points every 8 pixels along lines.
static int hj__covered(const hj_axes *a, const hj__frame *f, const double r[4])
{
    int n = 0;
    for (size_t i = 0; i < a->count; i++) {
        const hj__series *s = &a->series[i];
        for (size_t j = 0; j < s->n; j++) {
            double x, y, nx = NAN, ny = NAN;
            hj__to_px(a, f, s, j, &x, &y);
            if (!isfinite(x) || !isfinite(y)) continue;
            if (s->kind == HJ__LINE && j + 1 < s->n) hj__to_px(a, f, s, j + 1, &nx, &ny);
            int steps = 1;
            if (isfinite(nx) && isfinite(ny)) steps = 1 + (int)fmin(64, hypot(nx - x, ny - y) / 8);
            else nx = x, ny = y;
            for (int k = 0; k < steps; k++) {
                double px = x + (nx - x) * k / steps, py = y + (ny - y) * k / steps;
                n += px >= r[0] && px <= r[2] && py >= r[1] && py <= r[3];
            }
        }
    }
    return n;
}

static void hj__draw_legend(hj__buf *b, const hj_axes *a, const hj__frame *f)
{
    const char *where = a->legend ? a->legend : "best";
    if (strcmp(where, "none") == 0) return;
    int entries = 0;
    double text = 0;
    for (size_t i = 0; i < a->count; i++) {
        if (!a->series[i].label || !a->series[i].label[0]) continue;
        entries++;
        text = fmax(text, hj__text_width(a->series[i].label, HJ__FONT));
    }
    if (!entries) return;
    double row = 18, w = 8 + 24 + 6 + text + 8, h = 6 + row * entries, inset = 8;
    const char *corners[] = { "upper right", "upper left", "lower right", "lower left" };
    int corner = -1;
    for (int c = 0; c < 4; c++) if (strcmp(where, corners[c]) == 0) corner = c;
    if (corner < 0) { // "best": the corner that hides the least of the data, in the order above
        int fewest = -1;
        for (int c = 0; c < 4 && fewest != 0; c++) {
            double x = c % 2 ? f->left + inset : f->left + f->width - inset - w;
            double y = c < 2 ? f->top + inset : f->top + f->height - inset - h;
            double r[4] = { x, y, x + w, y + h };
            int n = hj__covered(a, f, r);
            if (fewest < 0 || n < fewest) { fewest = n; corner = c; }
        }
    }
    double x = corner % 2 ? f->left + inset : f->left + f->width - inset - w;
    double y = corner < 2 ? f->top + inset : f->top + f->height - inset - h;
    hj__puts(b, "<g class=\"legend\">\n<rect x=\"");
    hj__num(b, x);
    hj__puts(b, "\" y=\"");
    hj__num(b, y);
    hj__puts(b, "\" width=\"");
    hj__num(b, w);
    hj__puts(b, "\" height=\"");
    hj__num(b, h);
    hj__puts(b, "\" fill=\"white\" fill-opacity=\"0.85\" stroke=\"#bbb\" stroke-width=\"0.75\"/>\n");
    int k = 0;
    for (size_t i = 0; i < a->count; i++) {
        const hj__series *s = &a->series[i];
        if (!s->label || !s->label[0]) continue;
        double cy = y + 3 + row * k + row / 2;
        if (s->kind == HJ__LINE) {
            hj__printf(b, "<path fill=\"none\" stroke=\"%s\" stroke-width=\"%g\" stroke-linecap=\"round\"", hj__colors[s->color], HJ__WIDTH);
            hj__series_style(b, s);
            hj__puts(b, " d=\"M");
            hj__num(b, x + 8);
            hj__puts(b, " ");
            hj__num(b, cy);
            hj__puts(b, "h24\"/>\n");
        } else {
            hj__printf(b, "<g fill=\"%s\"", hj__colors[s->color]);
            hj__series_style(b, s);
            hj__puts(b, "><circle cx=\"");
            hj__num(b, x + 20);
            hj__puts(b, "\" cy=\"");
            hj__num(b, cy);
            hj__printf(b, "\" r=\"%g\"/></g>\n", HJ__RADIUS);
        }
        hj__puts(b, "<text x=\"");
        hj__num(b, x + 38);
        hj__puts(b, "\" y=\"");
        hj__num(b, cy + HJ__FONT * 0.35);
        hj__puts(b, "\">");
        hj__rich(b, s->label, HJ__FONT);
        hj__puts(b, "</text>\n");
        k++;
    }
    hj__puts(b, "</g>\n");
}

static void hj__text(hj__buf *b, double x, double y, const char *anchor, double font, const char *attributes)
{
    hj__puts(b, "<text x=\"");
    hj__num(b, x);
    hj__puts(b, "\" y=\"");
    hj__num(b, y);
    hj__puts(b, "\"");
    if (anchor) hj__printf(b, " text-anchor=\"%s\"", anchor);
    if (font != HJ__FONT) hj__printf(b, " font-size=\"%g\"", font);
    if (attributes) hj__puts(b, attributes);
    hj__puts(b, ">");
}

typedef struct { double left, top, right, bottom; } hj__margins; // from the edges of the axes' cell

static double hj__largest_label(const hj__scale *sc)
{
    double w = 0;
    for (int i = 0; i < sc->count; i++) if (sc->ticks[i].major) w = fmax(w, hj__label_width(&sc->ticks[i]));
    return w;
}

static void hj__ticks(hj__scale *sc, double length, int vertical)
{
    sc->count = 0;
    sc->factor[0] = '\0';
    if (sc->log) hj__log_ticks(sc, length, vertical ? 40 : 70);
    else hj__linear_ticks(sc, length, vertical ? 55 : 90);
}

// The margins of the axes in a cell of cw x ch pixels, at least those given, and its ticks.
static void hj__plan(const hj_axes *a, double cw, double ch, const hj__margins *least, hj__margins *m, hj__scale *xs, hj__scale *ys)
{
    memset(xs, 0, sizeof *xs);
    memset(ys, 0, sizeof *ys);
    xs->log = a->xlog;
    ys->log = a->ylog;
    hj__limits(a, 0, &xs->lo, &xs->hi);
    hj__limits(a, 1, &ys->lo, &ys->hi);
    // Heights first: they do not depend on the labels' widths.
    m->top = 12 + (a->title ? HJ__TITLE_FONT + 10 : 0);
    m->bottom = 8 + 6 + HJ__FONT + (a->xlabel ? HJ__LABEL_FONT + 10 : 0);
    hj__ticks(ys, fmax(40, ch - fmax(m->top, least->top) - fmax(m->bottom, least->bottom)), 1);
    if (ys->factor[0]) m->top += HJ__FONT + 4;
    m->top = fmax(m->top, least->top);
    m->bottom = fmax(m->bottom, least->bottom);
    hj__ticks(ys, fmax(40, ch - m->top - m->bottom), 1);
    m->left = fmax(least->left, 10 + (a->ylabel ? HJ__LABEL_FONT + 10 : 0) + hj__largest_label(ys) + 6);
    m->right = fmax(least->right, 18);
    for (int pass = 0; pass < 2; pass++) { // again if the last label sticks out of the figure
        hj__ticks(xs, fmax(40, cw - m->left - m->right), 0);
        double overhang = 0;
        for (int i = 0; i < xs->count; i++)
            if (xs->ticks[i].major && fabs(xs->ticks[i].value - xs->hi) < 1e-9 * fmax(1, fabs(xs->hi)))
                overhang = hj__label_width(&xs->ticks[i]) / 2 + 6;
        if (overhang <= m->right || pass) break;
        m->right = overhang;
    }
}

static void hj__draw_axes(hj__buf *b, const hj_axes *a, double cx, double cy, double cw, double ch, const hj__margins *least)
{
    hj__scale xs, ys;
    hj__margins m;
    hj__plan(a, cw, ch, least, &m, &xs, &ys);
    double left = cx + m.left, top = cy + m.top;
    double right = fmax(left + 40, cx + cw - m.right), bottom = fmax(top + 40, cy + ch - m.bottom);

    hj__frame f = { left, top, right - left, bottom - top, xs.lo, xs.hi, ys.lo, ys.hi };
    for (size_t i = 0; i < a->count; i++) {
        if (a->series[i].kind == HJ__LINE) hj__draw_line(b, a, &f, &a->series[i]);
        else hj__draw_dots(b, a, &f, &a->series[i]);
    }

    // The frame, and ticks inside it on all four sides.
    hj__puts(b, "<rect x=\"");
    hj__num(b, f.left);
    hj__puts(b, "\" y=\"");
    hj__num(b, f.top);
    hj__puts(b, "\" width=\"");
    hj__num(b, f.width);
    hj__puts(b, "\" height=\"");
    hj__num(b, f.height);
    hj__puts(b, "\" fill=\"none\" stroke=\"" HJ__INK "\" class=\"frame\"/>\n<path stroke=\"" HJ__INK "\" stroke-width=\"0.8\" d=\"");
    for (int i = 0; i < xs.count; i++) {
        double x = hj__px(&f, xs.ticks[i].value), len = xs.ticks[i].major ? 6 : 3;
        if (x < f.left + 0.5 || x > f.left + f.width - 0.5) continue;
        hj__puts(b, "M");
        hj__num(b, x);
        hj__puts(b, " ");
        hj__num(b, f.top + f.height);
        hj__printf(b, "v-%gM", len);
        hj__num(b, x);
        hj__puts(b, " ");
        hj__num(b, f.top);
        hj__printf(b, "v%g", len);
    }
    for (int i = 0; i < ys.count; i++) {
        double y = hj__py(&f, ys.ticks[i].value), len = ys.ticks[i].major ? 6 : 3;
        if (y < f.top + 0.5 || y > f.top + f.height - 0.5) continue;
        hj__puts(b, "M");
        hj__num(b, f.left);
        hj__puts(b, " ");
        hj__num(b, y);
        hj__printf(b, "h%gM", len);
        hj__num(b, f.left + f.width);
        hj__puts(b, " ");
        hj__num(b, y);
        hj__printf(b, "h-%g", len);
    }
    hj__puts(b, "\"/>\n");

    // Labels: numbers under and left of the frame (with their shared factor), the axis labels, the title.
    hj__puts(b, "<g class=\"x-ticks\" text-anchor=\"middle\">\n");
    for (int i = 0; i < xs.count; i++) {
        if (!xs.ticks[i].major) continue;
        double x = hj__px(&f, xs.ticks[i].value);
        if (x < f.left - 0.5 || x > f.left + f.width + 0.5) continue;
        hj__text(b, x, f.top + f.height + 6 + HJ__FONT, NULL, HJ__FONT, NULL);
        hj__rich(b, xs.ticks[i].text, HJ__FONT);
        hj__puts(b, "</text>\n");
    }
    if (xs.factor[0]) {
        hj__text(b, f.left + f.width, f.top + f.height + 6 + 2 * HJ__FONT + 4, "end", HJ__FONT, " class=\"factor\"");
        hj__rich(b, xs.factor, HJ__FONT);
        hj__puts(b, "</text>\n");
    }
    hj__puts(b, "</g>\n<g class=\"y-ticks\" text-anchor=\"end\">\n");
    for (int i = 0; i < ys.count; i++) {
        if (!ys.ticks[i].major) continue;
        double y = hj__py(&f, ys.ticks[i].value);
        if (y < f.top - 0.5 || y > f.top + f.height + 0.5) continue;
        hj__text(b, f.left - 6, y + HJ__FONT * 0.35, NULL, HJ__FONT, NULL);
        hj__rich(b, ys.ticks[i].text, HJ__FONT);
        hj__puts(b, "</text>\n");
    }
    if (ys.factor[0]) {
        hj__text(b, f.left, f.top - 6, "start", HJ__FONT, " class=\"factor\"");
        hj__rich(b, ys.factor, HJ__FONT);
        hj__puts(b, "</text>\n");
    }
    hj__puts(b, "</g>\n");
    if (a->xlabel) {
        hj__text(b, f.left + f.width / 2, f.top + f.height + 6 + HJ__FONT + 8 + HJ__LABEL_FONT, "middle", HJ__LABEL_FONT, " class=\"xlabel\"");
        hj__rich(b, a->xlabel, HJ__LABEL_FONT);
        hj__puts(b, "</text>\n");
    }
    if (a->ylabel) {
        char rotate[96];
        double x = cx + 10 + HJ__LABEL_FONT * 0.8, y = f.top + f.height / 2;
        snprintf(rotate, sizeof rotate, " class=\"ylabel\" transform=\"rotate(-90 %.2f %.2f)\"", x, y);
        hj__text(b, x, y, "middle", HJ__LABEL_FONT, rotate);
        hj__rich(b, a->ylabel, HJ__LABEL_FONT);
        hj__puts(b, "</text>\n");
    }
    if (a->title) {
        hj__text(b, f.left + f.width / 2, f.top - 10 - (ys.factor[0] ? HJ__FONT + 4 : 0), "middle", HJ__TITLE_FONT, " class=\"title\"");
        hj__rich(b, a->title, HJ__TITLE_FONT);
        hj__puts(b, "</text>\n");
    }
    hj__draw_legend(b, a, &f);
}

char *hj_figure_svg(const hj_figure *fig)
{
    hj__buf b = { NULL, 0, 0 };
    if (!fig) { hj__puts(&b, ""); return b.data; }
    hj__puts(&b, "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"");
    hj__num(&b, fig->width);
    hj__puts(&b, "\" height=\"");
    hj__num(&b, fig->height);
    hj__puts(&b, "\" viewBox=\"0 0 ");
    hj__num(&b, fig->width);
    hj__puts(&b, " ");
    hj__num(&b, fig->height);
    hj__printf(&b, "\" font-family=\"sans-serif\" font-size=\"%g\" fill=\"" HJ__INK "\">\n", HJ__FONT);
    hj__puts(&b, "<rect width=\"100%\" height=\"100%\" fill=\"white\"/>\n");
    // Axes in a column share their left and right edges, and axes in a row their top and bottom.
    double cw = fig->width / fig->cols, ch = fig->height / fig->rows;
    int cells = fig->rows * fig->cols;
    hj__margins *wanted = (hj__margins *)hj__alloc((size_t)cells * sizeof *wanted), none = { 0, 0, 0, 0 };
    for (int i = 0; i < cells; i++) {
        hj__scale xs, ys;
        hj__plan(&fig->axes[i], cw, ch, &none, &wanted[i], &xs, &ys);
    }
    for (int r = 0; r < fig->rows; r++)
        for (int c = 0; c < fig->cols; c++) {
            hj__margins least = none;
            for (int k = 0; k < fig->rows; k++) {
                least.left = fmax(least.left, wanted[k * fig->cols + c].left);
                least.right = fmax(least.right, wanted[k * fig->cols + c].right);
            }
            for (int k = 0; k < fig->cols; k++) {
                least.top = fmax(least.top, wanted[r * fig->cols + k].top);
                least.bottom = fmax(least.bottom, wanted[r * fig->cols + k].bottom);
            }
            hj__draw_axes(&b, &fig->axes[r * fig->cols + c], c * cw, r * ch, cw, ch, &least);
        }
    free(wanted);
    hj__puts(&b, "</svg>\n");
    return b.data;
}

void hj_figure_show(hj_figure *f)
{
    if (!f) return;
    char *svg = hj_figure_svg(f);
    hj_svg(svg);
    free(svg);
    hj_figure_free(f);
}

void hj_show(hj_axes *a) { if (a) hj_figure_show(a->figure); }

#endif // HJ_IMPLEMENTATION
