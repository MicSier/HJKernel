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
// Fields sampled on a grid, z[j * nx + i] at x0 + i (x1 - x0) / (nx - 1), y0 + j (y1 - y0) / (ny - 1): row 0
// at the bottom, as y grows upwards, and the first and last samples on the edges given.
//
//     hj_heatmap(ax, nx, ny, z, x0, x1, y0, y1);         // a cell of colour per sample, and a colour bar
//     hj_contour(ax, nx, ny, z, x0, x1, y0, y1, 8, NULL); // lines of constant z, labelled, about 8 levels
//     hj_quiver(ax, nx, ny, u, v, x0, x1, y0, y1, NULL);  // an arrow (u, v) at each sample
//     hj_aspect(ax, 1);                                  // a unit as long in y as in x
//
// A line "//%plot: interactive" in a cell (or hj_interactive()) makes its figures carry Vega-Lite as well,
// which JupyterLab shows with tooltips and zoom instead of the SVG; elsewhere the SVG shows.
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
void hj_aspect(hj_axes *axes, double ratio);      // a unit of y as long as ratio units of x (1: equal)

void hj_heatmap(hj_axes *axes, int nx, int ny, const double *z, double x0, double x1, double y0, double y1);
void hj_contour(hj_axes *axes, int nx, int ny, const double *z, double x0, double x1, double y0, double y1,
                int n, const double *levels);     // the n levels given, or about n (8 if 0) when levels is NULL
void hj_quiver(hj_axes *axes, int nx, int ny, const double *u, const double *v, double x0, double x1,
               double y0, double y1, const char *label); // the longest arrow 0.9 of the grid's step
void hj_colormap(hj_axes *axes, const char *name); // "viridis" (the default), "diverging" (blue, white, red,
                                                  // with 0 in the middle) or "gray"
void hj_zlim(hj_axes *axes, double lo, double hi); // the colours' range; the heat maps' by default
void hj_zlabel(hj_axes *axes, const char *label); // the colour bar's label
void hj_interactive(hj_axes *axes);               // the figure carries Vega-Lite as well

void hj_show(hj_axes *axes);              // shows the figure of the axes, then frees it
void hj_figure_show(hj_figure *figure);   // the same for a figure
char *hj_figure_svg(const hj_figure *figure); // its SVG text, to free()
char *hj_figure_vegalite(const hj_figure *figure); // its Vega-Lite specification (JSON), to free()
void hj_figure_free(hj_figure *figure);

#ifdef __cplusplus
}
#endif

// "//%plot: interactive" in a cell compiles it with HJ_PLOT_INTERACTIVE: the figures it shows are interactive.
#if defined(HJ_PLOT_INTERACTIVE) && !defined(HJ_IMPLEMENTATION)
#  define hj_show(axes) (hj_interactive(axes), hj_show(axes))
#  define hj_figure_show(figure) (hj_interactive(hj_figure_axes((figure), 0, 0)), hj_figure_show(figure))
#endif

#endif // HJ_PLOT_H

#if defined(HJ_IMPLEMENTATION) && !defined(HJ_PLOT_IMPLEMENTED)
#define HJ_PLOT_IMPLEMENTED

#include <math.h>
#include <stdarg.h>

enum { HJ__LINE, HJ__SCATTER, HJ__HEATMAP, HJ__CONTOUR, HJ__QUIVER };
enum { HJ__VIRIDIS, HJ__DIVERGING, HJ__GRAY };

typedef struct {
    int kind, color;
    size_t n;
    double *x, *y;     // points; a quiver's are its grid's, a contour's its lines' with NaN between lines
    char *label, *style;
    int sampled;       // from hj_fplot: its y limits leave out the spikes of a pole
    double ylo, yhi;
    // Fields: the grid, its values (z: a heat map's, a quiver's u; v: a quiver's v), a contour's levels
    int nx, ny;
    double gx0, gx1, gy0, gy1;
    double *z, *v;     // a contour's z: the level of each point
    int decimals;      // a contour's labels: digits after the point, or -1 for %g
} hj__series;

struct hj_axes {
    hj_figure *figure;
    hj__series *series;
    size_t count, capacity;
    char *title, *xlabel, *ylabel, *legend, *zlabel;
    double xlim[2], ylim[2], zlim[2], aspect;
    int xset, yset, zset, xlog, ylog, colors, colormap;
};

struct hj_figure {
    int rows, cols;
    double width, height;
    hj_axes *axes;
    int interactive;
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
            free(a->series[j].z);
            free(a->series[j].v);
            free(a->series[j].label);
            free(a->series[j].style);
        }
        free(a->series);
        free(a->title);
        free(a->xlabel);
        free(a->ylabel);
        free(a->zlabel);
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
void hj_zlabel(hj_axes *a, const char *label) { if (a) hj__set(&a->zlabel, label); }
void hj_aspect(hj_axes *a, double ratio) { if (a && ratio > 0 && isfinite(ratio)) a->aspect = ratio; }
void hj_interactive(hj_axes *a) { if (a) a->figure->interactive = 1; }

void hj_colormap(hj_axes *a, const char *name)
{
    if (!a || !name) return;
    if (strcmp(name, "viridis") == 0) a->colormap = HJ__VIRIDIS;
    else if (strcmp(name, "diverging") == 0) a->colormap = HJ__DIVERGING;
    else if (strcmp(name, "gray") == 0) a->colormap = HJ__GRAY;
    else fprintf(stderr, "hj_colormap: no colour map %s (viridis, diverging or gray)\n", name);
}

void hj_zlim(hj_axes *a, double lo, double hi)
{
    if (!a || !(lo < hi)) return;
    a->zlim[0] = lo;
    a->zlim[1] = hi;
    a->zset = 1;
}

// ---- Fields on a grid ----

static int hj__grid(const char *who, int nx, int ny, double x0, double x1, double y0, double y1)
{
    if (nx >= 2 && ny >= 2 && x0 < x1 && y0 < y1 && isfinite(x0) && isfinite(x1) && isfinite(y0) && isfinite(y1)) return 1;
    fprintf(stderr, "%s: a grid needs nx, ny >= 2 and x0 < x1, y0 < y1\n", who);
    return 0;
}

static hj__series *hj__add_grid(hj_axes *a, int kind, int nx, int ny, double x0, double x1, double y0, double y1, const char *label)
{
    hj__series *s = hj__add(a, kind, 0, label);
    if (kind != HJ__QUIVER) a->colors--; // heat maps and contours take no colour of the cycle
    s->nx = nx;
    s->ny = ny;
    s->gx0 = x0;
    s->gx1 = x1;
    s->gy0 = y0;
    s->gy1 = y1;
    return s;
}

static double *hj__copy(const double *values, size_t n)
{
    double *c = (double *)hj__alloc(n * sizeof(double));
    memcpy(c, values, n * sizeof(double));
    return c;
}

void hj_heatmap(hj_axes *a, int nx, int ny, const double *z, double x0, double x1, double y0, double y1)
{
    if (!a || !z || !hj__grid("hj_heatmap", nx, ny, x0, x1, y0, y1)) return;
    hj__series *s = hj__add_grid(a, HJ__HEATMAP, nx, ny, x0, x1, y0, y1, NULL);
    s->z = hj__copy(z, (size_t)nx * (size_t)ny);
}

void hj_quiver(hj_axes *a, int nx, int ny, const double *u, const double *v, double x0, double x1, double y0, double y1, const char *label)
{
    if (!a || !u || !v || !hj__grid("hj_quiver", nx, ny, x0, x1, y0, y1)) return;
    hj__series *s = hj__add_grid(a, HJ__QUIVER, nx, ny, x0, x1, y0, y1, label);
    size_t cells = (size_t)nx * (size_t)ny;
    s->z = hj__copy(u, cells);
    s->v = hj__copy(v, cells);
    s->n = cells;
    s->x = (double *)realloc(s->x, cells * sizeof(double));
    s->y = (double *)realloc(s->y, cells * sizeof(double));
    if (!s->x || !s->y) abort();
    for (int j = 0; j < ny; j++)
        for (int i = 0; i < nx; i++) {
            s->x[j * nx + i] = x0 + i * (x1 - x0) / (nx - 1);
            s->y[j * nx + i] = y0 + j * (y1 - y0) / (ny - 1);
        }
}

// The step of 1, 2 or 5 times a power of ten that divides lo..hi into the count of parts closest to target.
static double hj__nice_step(double lo, double hi, double target, int *mantissa, double *power)
{
    double base = floor(log10((hi - lo) / target)), step = 0, closest = INFINITY;
    static const int mantissas[3] = { 1, 2, 5 };
    *mantissa = 1;
    *power = base;
    for (int p = 0; p < 2; p++)
        for (int m = 0; m < 3; m++) {
            double candidate = mantissas[m] * pow(10, base + p);
            double count = floor(hi / candidate + 1e-6) - ceil(lo / candidate - 1e-6) + 1;
            double miss = fabs(count - target);
            if (count >= 2 && miss <= closest) {
                closest = miss;
                step = candidate;
                *mantissa = mantissas[m];
                *power = base + p;
            }
        }
    if (step == 0) step = pow(10, base);
    return step;
}

// Contours by marching squares. A crossing lies on one edge of the grid, so segments meeting at an edge
// join into lines. Edges are numbered: horizontal ones (i, j)-(i+1, j) first, then vertical ones.
typedef struct { size_t a, b; } hj__segment;

typedef struct {
    int nx, ny;
    const double *z;
    double level;
    hj__segment *segments;
    size_t count, capacity;
} hj__marching;

static size_t hj__h_edge(const hj__marching *m, int i, int j) { return (size_t)j * (m->nx - 1) + i; }
static size_t hj__v_edge(const hj__marching *m, int i, int j) { return (size_t)(m->nx - 1) * m->ny + (size_t)j * m->nx + i; }

static void hj__segment_add(hj__marching *m, size_t a, size_t b)
{
    if (m->count == m->capacity) {
        m->capacity = m->capacity ? 2 * m->capacity : 256;
        m->segments = (hj__segment *)realloc(m->segments, m->capacity * sizeof *m->segments);
        if (!m->segments) abort();
    }
    m->segments[m->count].a = a;
    m->segments[m->count].b = b;
    m->count++;
}

static void hj__march(hj__marching *m)
{
    int nx = m->nx;
    for (int j = 0; j + 1 < m->ny; j++)
        for (int i = 0; i + 1 < nx; i++) {
            double z00 = m->z[j * nx + i], z10 = m->z[j * nx + i + 1];
            double z01 = m->z[(j + 1) * nx + i], z11 = m->z[(j + 1) * nx + i + 1];
            if (!isfinite(z00) || !isfinite(z10) || !isfinite(z01) || !isfinite(z11)) continue;
            int c = (z00 > m->level) | (z10 > m->level) << 1 | (z11 > m->level) << 2 | (z01 > m->level) << 3;
            size_t bottom = hj__h_edge(m, i, j), top = hj__h_edge(m, i, j + 1);
            size_t left = hj__v_edge(m, i, j), right = hj__v_edge(m, i + 1, j);
            if (c == 0 || c == 15) continue;
            if (c == 5 || c == 10) { // a saddle: the mean of the corners says which way the lines go
                int high = (z00 + z10 + z01 + z11) / 4 > m->level;
                if ((c == 5) == high) { hj__segment_add(m, left, top); hj__segment_add(m, bottom, right); }
                else { hj__segment_add(m, left, bottom); hj__segment_add(m, top, right); }
                continue;
            }
            // The corners above the level form one block: the line separates it from the rest.
            int k = c > 7 ? 15 - c : c;
            switch (k) {
            case 1: hj__segment_add(m, left, bottom); break;
            case 2: hj__segment_add(m, bottom, right); break;
            case 3: hj__segment_add(m, left, right); break;
            case 4: hj__segment_add(m, right, top); break;
            case 6: hj__segment_add(m, bottom, top); break;
            case 7: hj__segment_add(m, left, top); break;
            }
        }
}

// Where the level crosses an edge, in grid units.
static void hj__crossing(const hj__marching *m, size_t edge, double *gi, double *gj)
{
    size_t horizontal = (size_t)(m->nx - 1) * m->ny;
    int i, j, di = 0, dj = 0;
    if (edge < horizontal) { j = (int)(edge / (m->nx - 1)); i = (int)(edge % (m->nx - 1)); di = 1; }
    else { edge -= horizontal; j = (int)(edge / m->nx); i = (int)(edge % m->nx); dj = 1; }
    double za = m->z[j * m->nx + i], zb = m->z[(j + dj) * m->nx + i + di];
    double t = za == zb ? 0.5 : (m->level - za) / (zb - za);
    *gi = i + t * di;
    *gj = j + t * dj;
}

static void hj__contour_point(hj__series *s, size_t *capacity, double x, double y, double level)
{
    if (s->n == *capacity) {
        *capacity *= 2;
        s->x = (double *)realloc(s->x, *capacity * sizeof(double));
        s->y = (double *)realloc(s->y, *capacity * sizeof(double));
        s->z = (double *)realloc(s->z, *capacity * sizeof(double));
        if (!s->x || !s->y || !s->z) abort();
    }
    s->x[s->n] = x;
    s->y[s->n] = y;
    s->z[s->n] = level;
    s->n++;
}

// Joins the segments into lines, each followed by a NaN point.
static void hj__join(hj__series *s, size_t *capacity, hj__marching *m)
{
    size_t edges = (size_t)(m->nx - 1) * m->ny + (size_t)m->nx * (m->ny - 1);
    long *at = (long *)hj__alloc(2 * edges * sizeof(long)); // the two segments at each edge
    char *used = (char *)hj__alloc(m->count ? m->count : 1);
    for (size_t e = 0; e < 2 * edges; e++) at[e] = -1;
    for (size_t k = 0; k < m->count; k++) {
        size_t ends[2] = { m->segments[k].a, m->segments[k].b };
        for (int e = 0; e < 2; e++) at[2 * ends[e] + (at[2 * ends[e]] >= 0)] = (long)k;
    }
    double dx = (s->gx1 - s->gx0) / (m->nx - 1), dy = (s->gy1 - s->gy0) / (m->ny - 1);
    for (size_t k = 0; k < m->count; k++) {
        if (used[k]) continue;
        // Walk back from segment k to where its line starts (or around a closed line), then forward.
        size_t first = k, edge = m->segments[k].a;
        for (;;) {
            long other = at[2 * edge] == (long)first ? at[2 * edge + 1] : at[2 * edge];
            if (other < 0 || (size_t)other == k) break;
            first = (size_t)other;
            edge = m->segments[first].a == edge ? m->segments[first].b : m->segments[first].a;
        }
        size_t segment = first;
        double gi, gj;
        hj__crossing(m, edge, &gi, &gj);
        hj__contour_point(s, capacity, s->gx0 + gi * dx, s->gy0 + gj * dy, m->level);
        while (!used[segment]) {
            used[segment] = 1;
            edge = m->segments[segment].a == edge ? m->segments[segment].b : m->segments[segment].a;
            hj__crossing(m, edge, &gi, &gj);
            hj__contour_point(s, capacity, s->gx0 + gi * dx, s->gy0 + gj * dy, m->level);
            long other = at[2 * edge] == (long)segment ? at[2 * edge + 1] : at[2 * edge];
            if (other < 0) break;
            segment = (size_t)other;
        }
        hj__contour_point(s, capacity, NAN, NAN, NAN);
    }
    free(at);
    free(used);
}

void hj_contour(hj_axes *a, int nx, int ny, const double *z, double x0, double x1, double y0, double y1, int n, const double *levels)
{
    if (!a || !z || !hj__grid("hj_contour", nx, ny, x0, x1, y0, y1)) return;
    hj__series *s = hj__add_grid(a, HJ__CONTOUR, nx, ny, x0, x1, y0, y1, NULL);
    size_t capacity = 1024;
    s->x = (double *)realloc(s->x, capacity * sizeof(double));
    s->y = (double *)realloc(s->y, capacity * sizeof(double));
    s->z = (double *)hj__alloc(capacity * sizeof(double));
    if (!s->x || !s->y) abort();
    double lo = INFINITY, hi = -INFINITY;
    for (size_t k = 0; k < (size_t)nx * (size_t)ny; k++)
        if (isfinite(z[k])) { lo = fmin(lo, z[k]); hi = fmax(hi, z[k]); }
    double chosen[256];
    s->decimals = -1;
    if (!levels) { // levels at a nice step strictly between the smallest and largest value
        if (!(lo < hi)) return;
        int mantissa;
        double power, step = hj__nice_step(lo, hi, n > 0 ? n : 8, &mantissa, &power);
        n = 0;
        for (double k = floor(lo / step) + 1; k * step < hi && n < 256; k++) chosen[n++] = k * step;
        levels = chosen;
        s->decimals = power < 0 ? (int)-power : 0;
    }
    hj__marching m;
    memset(&m, 0, sizeof m);
    m.nx = nx;
    m.ny = ny;
    m.z = z;
    for (int l = 0; l < n; l++) {
        if (!isfinite(levels[l])) continue;
        m.level = levels[l];
        m.count = 0;
        hj__march(&m);
        hj__join(s, &capacity, &m);
    }
    free(m.segments);
}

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

// Text may hold x^{2} and B_{λ}: superscripts and subscripts, three quarters the size. A script in a script
// (e^{−r^{2}}) stays at the outer one's height. Returns the brace that closes the script at s, if any.
static const char *hj__script(const char *s)
{
    if (!((s[0] == '^' || s[0] == '_') && s[1] == '{')) return NULL;
    int depth = 0;
    for (const char *c = s + 1; *c; c++) {
        depth += *c == '{';
        depth -= *c == '}';
        if (depth == 0) return c;
    }
    return NULL;
}

// Whether c, in a script's text, is a mark of a script inside it, not shown.
static int hj__inner_mark(const char *c) { return *c == '{' || *c == '}' || ((*c == '^' || *c == '_') && c[1] == '{'); }

// The width of text, from its characters: there are no font metrics here, so an average of 0.6 em.
static double hj__text_width(const char *s, double font)
{
    double chars = 0;
    for (; *s; s++) {
        const char *end = hj__script(s);
        if (end) {
            for (const char *c = s + 2; c < end; c++) chars += 0.75 * (((unsigned char)*c & 0xc0) != 0x80 && !hj__inner_mark(c));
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
            if (!hj__inner_mark(c)) hj__xml(b, one);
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
    double target = floor(length / spacing) + 1, power;
    if (target < 3) target = 3;
    // Of 1, 2 and 5 times the two powers of ten near span / target, the step whose count of labels comes
    // closest to the target; the larger step on a tie.
    int mantissa;
    double step = hj__nice_step(sc->lo, sc->hi, target, &mantissa, &power);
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
    int dots = 0, fields = 0;
    for (size_t i = 0; i < a->count; i++) {
        const hj__series *s = &a->series[i];
        dots |= s->kind == HJ__SCATTER;
        if (s->kind == HJ__HEATMAP || s->kind == HJ__QUIVER || s->kind == HJ__CONTOUR) {
            // The grid; for cells (a heat map's, a quiver's arrows) half a step beyond its outer samples.
            double g0 = axis ? s->gy0 : s->gx0, g1 = axis ? s->gy1 : s->gx1;
            double half = s->kind == HJ__CONTOUR ? 0 : (g1 - g0) / ((axis ? s->ny : s->nx) - 1) / 2;
            double v0 = hj__scaled(log, g0 - half), v1 = hj__scaled(log, g1 + half);
            if (isfinite(v0)) l = fmin(l, v0), h = fmax(h, v0);
            if (isfinite(v1)) l = fmin(l, v1), h = fmax(h, v1);
            fields = 1;
            continue;
        }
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
    double margin = fields ? 0 : axis ? 0.05 : dots ? 0.04 : 0;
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
        if (s->kind == HJ__QUIVER) {
            hj__printf(b, "<path fill=\"%s\" stroke=\"%s\" stroke-width=\"1.2\"", hj__colors[s->color], hj__colors[s->color]);
            hj__series_style(b, s);
            hj__puts(b, " d=\"M");
            hj__num(b, x + 8);
            hj__puts(b, " ");
            hj__num(b, cy);
            hj__puts(b, "h17M");
            hj__num(b, x + 32);
            hj__puts(b, " ");
            hj__num(b, cy);
            hj__puts(b, "l-7 -3.15v6.3Z\"/>\n");
        } else if (s->kind == HJ__LINE) {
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

// ---- Fields: colours, heat maps, contours, arrows ----

// Colour maps as colours at equal steps, between which colours are interpolated: viridis (from matplotlib,
// as d3-scale-chromatic has it), ColorBrewer's RdBu from blue to red, and black to white.
static const unsigned long hj__viridis[17] = { 0x440154, 0x48186a, 0x472d7b, 0x424086, 0x3b528b, 0x33638d, 0x2c728e,
    0x26828e, 0x21918c, 0x1f9f88, 0x27ad81, 0x3dbc74, 0x5cc863, 0x81d34d, 0xaadc32, 0xd5e21a, 0xfde725 };
static const unsigned long hj__diverging[11] = { 0x053061, 0x2166ac, 0x4393c3, 0x92c5de, 0xd1e5f0, 0xf7f7f7,
    0xfddbc7, 0xf4a582, 0xd6604d, 0xb2182b, 0x67001f };
static const unsigned long hj__gray[2] = { 0x000000, 0xffffff };

static void hj__color(int map, double t, unsigned char rgb[3])
{
    const unsigned long *table = map == HJ__DIVERGING ? hj__diverging : map == HJ__GRAY ? hj__gray : hj__viridis;
    int n = map == HJ__DIVERGING ? 11 : map == HJ__GRAY ? 2 : 17;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    double p = t * (n - 1);
    int k = (int)p < n - 1 ? (int)p : n - 2;
    for (int c = 0; c < 3; c++) {
        double from = (double)(table[k] >> (16 - 8 * c) & 255), to = (double)(table[k + 1] >> (16 - 8 * c) & 255);
        rgb[c] = (unsigned char)(from + (to - from) * (p - k) + 0.5);
    }
}

static int hj__has(const hj_axes *a, int kind)
{
    for (size_t i = 0; i < a->count; i++) if (a->series[i].kind == kind) return 1;
    return 0;
}

// The colours' range: as set, or the heat maps'; around 0 for the diverging map.
static void hj__zrange(const hj_axes *a, double *lo, double *hi)
{
    if (a->zset) { *lo = a->zlim[0]; *hi = a->zlim[1]; return; }
    double l = INFINITY, h = -INFINITY;
    for (size_t i = 0; i < a->count; i++) {
        const hj__series *s = &a->series[i];
        if (s->kind != HJ__HEATMAP) continue;
        for (size_t k = 0; k < (size_t)s->nx * (size_t)s->ny; k++)
            if (isfinite(s->z[k])) { l = fmin(l, s->z[k]); h = fmax(h, s->z[k]); }
    }
    if (l > h) { l = 0; h = 1; }
    if (a->colormap == HJ__DIVERGING) { h = fmax(fabs(l), fabs(h)); l = -h; }
    if (l == h) { double d = l != 0 ? fabs(l) / 10 : 1; l -= d; h += d; }
    *lo = l;
    *hi = h;
}

// An image in the SVG: RGBA pixels as a PNG in a data URI, stretched over the rectangle.
static void hj__image(hj__buf *b, const unsigned char *rgba, int w, int h, double x, double y, double width, double height, const char *style)
{
    hj__buf png = { NULL, 0, 0 }, text = { NULL, 0, 0 };
    if (!hj__stbi_write_png_to_func(hj__png_out, &png, w, h, 4, rgba, w * 4)) { free(png.data); return; }
    hj__base64(&text, (const unsigned char *)png.data, png.size);
    hj__puts(b, "<image x=\"");
    hj__num(b, x);
    hj__puts(b, "\" y=\"");
    hj__num(b, y);
    hj__puts(b, "\" width=\"");
    hj__num(b, width);
    hj__puts(b, "\" height=\"");
    hj__num(b, height);
    hj__puts(b, "\" preserveAspectRatio=\"none\"");
    if (style) { hj__puts(b, " style=\""); hj__xml(b, style); hj__puts(b, "\""); }
    hj__puts(b, " href=\"data:image/png;base64,");
    hj__put(b, text.data + 1, text.size - 2); // without its quotes
    hj__puts(b, "\"/>\n");
    free(png.data);
    free(text.data);
}

// A heat map: one pixel per sample, drawn as a cell around it, sharp-edged unless its style says otherwise.
static void hj__draw_heatmap(hj__buf *b, const hj_axes *a, const hj__frame *f, const hj__series *s)
{
    int nx = s->nx, ny = s->ny;
    double lo, hi;
    hj__zrange(a, &lo, &hi);
    unsigned char *rgba = (unsigned char *)hj__alloc((size_t)nx * (size_t)ny * 4);
    for (int j = 0; j < ny; j++)
        for (int i = 0; i < nx; i++) {
            double z = s->z[j * nx + i];
            unsigned char *p = rgba + 4 * ((size_t)(ny - 1 - j) * nx + i); // the image's rows go down
            if (!isfinite(z)) continue;                                      // transparent
            hj__color(a->colormap, (z - lo) / (hi - lo), p);
            p[3] = 255;
        }
    double dx = (s->gx1 - s->gx0) / (nx - 1), dy = (s->gy1 - s->gy0) / (ny - 1);
    double left = hj__px(f, hj__scaled(a->xlog, s->gx0 - dx / 2)), right = hj__px(f, hj__scaled(a->xlog, s->gx1 + dx / 2));
    double top = hj__py(f, hj__scaled(a->ylog, s->gy1 + dy / 2)), bottom = hj__py(f, hj__scaled(a->ylog, s->gy0 - dy / 2));
    char style[512];
    snprintf(style, sizeof style, "image-rendering: pixelated%s%s", s->style ? "; " : "", s->style ? s->style : "");
    if (isfinite(left) && isfinite(right) && isfinite(top) && isfinite(bottom))
        hj__image(b, rgba, nx, ny, left, top, right - left, bottom - top, style);
    free(rgba);
}

// A contour level as a label: with the step's digits when the levels were chosen, else as %g.
static void hj__level_text(char *text, size_t size, const hj__series *s, double level)
{
    if (s->decimals >= 0) snprintf(text, size, "%.*f", s->decimals, level);
    else snprintf(text, size, "%g", level);
    hj__minus(text);
}

#define HJ__CONTOUR_FONT 10.0

// Contour lines, each long enough labelled once: in its middle, or else where the label meets no other.
static void hj__draw_contour(hj__buf *b, const hj_axes *a, const hj__frame *f, const hj__series *s)
{
    double *px = (double *)hj__alloc((s->n + 1) * sizeof(double)), *py = (double *)hj__alloc((s->n + 1) * sizeof(double));
    double *arc = (double *)hj__alloc((s->n + 1) * sizeof(double));
    double placed[64][3]; // labels: centre and half width
    int labels = 0;
    hj__buf text = { NULL, 0, 0 };
    hj__printf(b, "<path class=\"contour\" fill=\"none\" stroke=\"" HJ__INK "\" stroke-width=\"0.9\"");
    hj__series_style(b, s);
    hj__puts(b, " d=\"");
    for (size_t start = 0; start < s->n;) {
        size_t end = start;
        while (end < s->n && isfinite(s->x[end])) end++;
        size_t count = end - start;
        // The line in pixels, and its length up to each point
        int ok = count >= 2;
        for (size_t k = 0; ok && k < count; k++) {
            hj__to_px(a, f, s, start + k, &px[k], &py[k]);
            ok = isfinite(px[k]) && isfinite(py[k]);
            arc[k] = k ? arc[k - 1] + hypot(px[k] - px[k - 1], py[k] - py[k - 1]) : 0;
        }
        double gap0 = INFINITY, gap1 = INFINITY;
        if (ok) {
            // The label goes at the first of these places along the line where it meets no other label
            static const double places[7] = { 0.5, 0.25, 0.75, 0.125, 0.375, 0.625, 0.875 };
            char label[32];
            hj__level_text(label, sizeof label, s, s->z[start]);
            double w = hj__text_width(label, HJ__CONTOUR_FONT), total = arc[count - 1];
            for (int place = 0; place < 7 && total > 3 * w + 30 && labels < 64; place++) {
                double at = places[place] * total;
                size_t k = 1;
                while (k < count - 1 && arc[k] < at) k++;
                double t = arc[k] > arc[k - 1] ? (at - arc[k - 1]) / (arc[k] - arc[k - 1]) : 0;
                double cx = px[k - 1] + t * (px[k] - px[k - 1]), cy = py[k - 1] + t * (py[k] - py[k - 1]);
                int free_spot = cx > f->left + w / 2 && cx < f->left + f->width - w / 2 && cy > f->top + 6 && cy < f->top + f->height - 6;
                for (int l = 0; free_spot && l < labels; l++)
                    free_spot = hypot(cx - placed[l][0], cy - placed[l][1]) > w / 2 + placed[l][2] + 4;
                if (!free_spot) continue;
                double angle = atan2(py[k] - py[k - 1], px[k] - px[k - 1]) * 180 / 3.14159265358979323846;
                if (angle > 85) angle -= 180; // upright, and a near-vertical label reads upwards
                if (angle < -95) angle += 180;
                placed[labels][0] = cx;
                placed[labels][1] = cy;
                placed[labels][2] = w / 2;
                labels++;
                gap0 = at - w / 2 - 3;
                gap1 = at + w / 2 + 3;
                hj__printf(&text, "<text x=\"%.2f\" y=\"%.2f\" transform=\"rotate(%.1f %.2f %.2f)\">%s</text>\n",
                           cx, cy + 0.35 * HJ__CONTOUR_FONT, angle, cx, cy, label);
                break;
            }
        }
        // The line, but not under its label
        int down = 0;
        for (size_t k = 0; ok && k + 1 < count; k++) {
            double parts[2][2] = { { arc[k], fmin(arc[k + 1], gap0) }, { fmax(arc[k], gap1), arc[k + 1] } };
            int reached = 0;
            for (int q = 0; q < 2; q++) {
                double t0 = parts[q][0], t1 = parts[q][1], len = arc[k + 1] - arc[k];
                if (!(t1 > t0)) continue;
                double u0 = len > 0 ? (t0 - arc[k]) / len : 0, u1 = len > 0 ? (t1 - arc[k]) / len : 1;
                if (!down || t0 > arc[k]) {
                    hj__puts(b, "M");
                    hj__num(b, px[k] + u0 * (px[k + 1] - px[k]));
                    hj__puts(b, " ");
                    hj__num(b, py[k] + u0 * (py[k + 1] - py[k]));
                }
                hj__puts(b, "L");
                hj__num(b, px[k] + u1 * (px[k + 1] - px[k]));
                hj__puts(b, " ");
                hj__num(b, py[k] + u1 * (py[k + 1] - py[k]));
                down = 1;
                reached = t1 >= arc[k + 1];
            }
            down = reached;
        }
        start = end + 1;
    }
    hj__puts(b, "\"/>\n");
    if (text.size) {
        hj__printf(b, "<g class=\"contour-labels\" font-size=\"%g\" text-anchor=\"middle\">\n", HJ__CONTOUR_FONT);
        hj__put(b, text.data, text.size);
        hj__puts(b, "</g>\n");
    }
    free(text.data);
    free(px);
    free(py);
    free(arc);
}

// Arrows centred on the grid's points, the longest 0.9 of the grid's smaller step in pixels.
static void hj__draw_quiver(hj__buf *b, const hj_axes *a, const hj__frame *f, const hj__series *s)
{
    double kx = f->width / (f->x1 - f->x0), ky = f->height / (f->y1 - f->y0); // pixels per unit
    double step = fmin(fabs((s->gx1 - s->gx0) / (s->nx - 1)) * kx, fabs((s->gy1 - s->gy0) / (s->ny - 1)) * ky);
    double longest = 0;
    for (size_t k = 0; k < s->n; k++)
        if (isfinite(s->z[k]) && isfinite(s->v[k])) longest = fmax(longest, hypot(s->z[k] * kx, s->v[k] * ky));
    hj__printf(b, "<path class=\"quiver\" fill=\"%s\" stroke=\"%s\" stroke-width=\"1.2\"", hj__colors[s->color], hj__colors[s->color]);
    hj__series_style(b, s);
    hj__puts(b, " d=\"");
    for (size_t k = 0; longest > 0 && k < s->n; k++) {
        double x, y;
        hj__to_px(a, f, s, k, &x, &y);
        double vx = s->z[k] * kx * 0.9 * step / longest, vy = -s->v[k] * ky * 0.9 * step / longest, len = hypot(vx, vy);
        if (!isfinite(x) || !isfinite(y) || !(len >= 0.5)) continue;
        double ux = vx / len, uy = vy / len, head = fmin(0.4 * len, 7), half = 0.45 * head;
        double tipx = x + vx / 2, tipy = y + vy / 2, basex = tipx - ux * head, basey = tipy - uy * head;
        hj__puts(b, "M");
        hj__num(b, x - vx / 2);
        hj__puts(b, " ");
        hj__num(b, y - vy / 2);
        hj__puts(b, "L");
        hj__num(b, basex);
        hj__puts(b, " ");
        hj__num(b, basey);
        hj__puts(b, "M");
        hj__num(b, tipx);
        hj__puts(b, " ");
        hj__num(b, tipy);
        hj__puts(b, "L");
        hj__num(b, basex - uy * half);
        hj__puts(b, " ");
        hj__num(b, basey + ux * half);
        hj__puts(b, "L");
        hj__num(b, basex + uy * half);
        hj__puts(b, " ");
        hj__num(b, basey - ux * half);
        hj__puts(b, "Z");
    }
    hj__puts(b, "\"/>\n");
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

#define HJ__BAR_GAP 12.0   // from the frame to the colour bar
#define HJ__BAR_WIDTH 14.0

// The margins of the axes in a cell of cw x ch pixels, at least those given, and its ticks: x, y and the
// colour bar's (z, when there is a heat map).
static void hj__plan(const hj_axes *a, double cw, double ch, const hj__margins *least, hj__margins *m, hj__scale *xs, hj__scale *ys, hj__scale *zs)
{
    memset(xs, 0, sizeof *xs);
    memset(ys, 0, sizeof *ys);
    memset(zs, 0, sizeof *zs);
    xs->log = a->xlog;
    ys->log = a->ylog;
    hj__limits(a, 0, &xs->lo, &xs->hi);
    hj__limits(a, 1, &ys->lo, &ys->hi);
    int bar = hj__has(a, HJ__HEATMAP);
    if (bar) hj__zrange(a, &zs->lo, &zs->hi);
    // Heights first: they do not depend on the labels' widths.
    m->top = 12 + (a->title ? HJ__TITLE_FONT + 10 : 0);
    m->bottom = 8 + 6 + HJ__FONT + (a->xlabel ? HJ__LABEL_FONT + 10 : 0);
    double height = fmax(40, ch - fmax(m->top, least->top) - fmax(m->bottom, least->bottom));
    hj__ticks(ys, height, 1);
    if (bar) hj__ticks(zs, height, 1);
    if (ys->factor[0] || zs->factor[0]) m->top += HJ__FONT + 4;
    m->top = fmax(m->top, least->top);
    m->bottom = fmax(m->bottom, least->bottom);
    hj__ticks(ys, fmax(40, ch - m->top - m->bottom), 1);
    if (bar) hj__ticks(zs, fmax(40, ch - m->top - m->bottom), 1);
    m->left = fmax(least->left, 10 + (a->ylabel ? HJ__LABEL_FONT + 10 : 0) + hj__largest_label(ys) + 6);
    m->right = fmax(least->right, 18);
    if (bar) m->right = fmax(m->right, HJ__BAR_GAP + HJ__BAR_WIDTH + 6 + hj__largest_label(zs) + (a->zlabel ? HJ__LABEL_FONT + 10 : 0) + 10);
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

// The colour bar right of the frame: the colours from bottom to top, ticks and labels, its label.
static void hj__draw_colorbar(hj__buf *b, const hj_axes *a, const hj__frame *f, const hj__scale *zs)
{
    unsigned char rgba[256 * 4];
    for (int k = 0; k < 256; k++) {
        hj__color(a->colormap, (255 - k) / 255.0, rgba + 4 * k);
        rgba[4 * k + 3] = 255;
    }
    double x = f->left + f->width + HJ__BAR_GAP;
    hj__puts(b, "<g class=\"colorbar\">\n");
    hj__image(b, rgba, 1, 256, x, f->top, HJ__BAR_WIDTH, f->height, NULL);
    hj__puts(b, "<rect x=\"");
    hj__num(b, x);
    hj__puts(b, "\" y=\"");
    hj__num(b, f->top);
    hj__printf(b, "\" width=\"%g\" height=\"", HJ__BAR_WIDTH);
    hj__num(b, f->height);
    hj__puts(b, "\" fill=\"none\" stroke=\"" HJ__INK "\" stroke-width=\"0.8\"/>\n<path stroke=\"" HJ__INK "\" stroke-width=\"0.8\" d=\"");
    for (int i = 0; i < zs->count; i++) {
        double y = f->top + f->height - (zs->ticks[i].value - zs->lo) / (zs->hi - zs->lo) * f->height;
        if (!zs->ticks[i].major || y < f->top - 0.5 || y > f->top + f->height + 0.5) continue;
        hj__puts(b, "M");
        hj__num(b, x + HJ__BAR_WIDTH);
        hj__puts(b, " ");
        hj__num(b, y);
        hj__puts(b, "h4");
    }
    hj__puts(b, "\"/>\n");
    for (int i = 0; i < zs->count; i++) {
        double y = f->top + f->height - (zs->ticks[i].value - zs->lo) / (zs->hi - zs->lo) * f->height;
        if (!zs->ticks[i].major || y < f->top - 0.5 || y > f->top + f->height + 0.5) continue;
        hj__text(b, x + HJ__BAR_WIDTH + 6, y + HJ__FONT * 0.35, NULL, HJ__FONT, NULL);
        hj__rich(b, zs->ticks[i].text, HJ__FONT);
        hj__puts(b, "</text>\n");
    }
    if (zs->factor[0]) {
        hj__text(b, x, f->top - 6, NULL, HJ__FONT, " class=\"factor\"");
        hj__rich(b, zs->factor, HJ__FONT);
        hj__puts(b, "</text>\n");
    }
    if (a->zlabel) {
        char rotate[96];
        double lx = x + HJ__BAR_WIDTH + 6 + hj__largest_label(zs) + 8 + HJ__LABEL_FONT * 0.8, ly = f->top + f->height / 2;
        snprintf(rotate, sizeof rotate, " class=\"zlabel\" transform=\"rotate(-90 %.2f %.2f)\"", lx, ly);
        hj__text(b, lx, ly, "middle", HJ__LABEL_FONT, rotate);
        hj__rich(b, a->zlabel, HJ__LABEL_FONT);
        hj__puts(b, "</text>\n");
    }
    hj__puts(b, "</g>\n");
}

static void hj__draw_axes(hj__buf *b, const hj_axes *a, double cx, double cy, double cw, double ch, const hj__margins *least)
{
    hj__scale xs, ys, zs;
    hj__margins m;
    hj__plan(a, cw, ch, least, &m, &xs, &ys, &zs);
    double left = cx + m.left, top = cy + m.top;
    double right = fmax(left + 40, cx + cw - m.right), bottom = fmax(top + 40, cy + ch - m.bottom);
    if (a->aspect > 0) { // a smaller frame, centred, so that a unit of y is aspect units of x long
        double want = a->aspect * (ys.hi - ys.lo) / (xs.hi - xs.lo), w = right - left, h = bottom - top;
        if (h > w * want) { top += (h - w * want) / 2; bottom = top + w * want; }
        else { left += (w - h / want) / 2; right = left + h / want; }
        hj__ticks(&xs, right - left, 0);
        hj__ticks(&ys, bottom - top, 1);
    }

    hj__frame f = { left, top, right - left, bottom - top, xs.lo, xs.hi, ys.lo, ys.hi };
    // Fields first, in a viewport the size of the frame that cuts off what lies outside it; heat maps first.
    if (hj__has(a, HJ__HEATMAP) || hj__has(a, HJ__CONTOUR) || hj__has(a, HJ__QUIVER)) {
        hj__puts(b, "<svg x=\"");
        hj__num(b, f.left);
        hj__puts(b, "\" y=\"");
        hj__num(b, f.top);
        hj__puts(b, "\" width=\"");
        hj__num(b, f.width);
        hj__puts(b, "\" height=\"");
        hj__num(b, f.height);
        hj__puts(b, "\" overflow=\"hidden\">\n<g transform=\"translate(");
        hj__num(b, -f.left);
        hj__puts(b, " ");
        hj__num(b, -f.top);
        hj__puts(b, ")\">\n");
        for (size_t i = 0; i < a->count; i++)
            if (a->series[i].kind == HJ__HEATMAP) hj__draw_heatmap(b, a, &f, &a->series[i]);
        for (size_t i = 0; i < a->count; i++) {
            if (a->series[i].kind == HJ__CONTOUR) hj__draw_contour(b, a, &f, &a->series[i]);
            if (a->series[i].kind == HJ__QUIVER) hj__draw_quiver(b, a, &f, &a->series[i]);
        }
        hj__puts(b, "</g>\n</svg>\n");
    }
    for (size_t i = 0; i < a->count; i++) {
        if (a->series[i].kind == HJ__LINE) hj__draw_line(b, a, &f, &a->series[i]);
        if (a->series[i].kind == HJ__SCATTER) hj__draw_dots(b, a, &f, &a->series[i]);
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
        double x = f.left - 6 - hj__largest_label(&ys) - 10 - HJ__LABEL_FONT * 0.2, y = f.top + f.height / 2;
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
    if (hj__has(a, HJ__HEATMAP)) hj__draw_colorbar(b, a, &f, &zs);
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
        hj__scale xs, ys, zs;
        hj__plan(&fig->axes[i], cw, ch, &none, &wanted[i], &xs, &ys, &zs);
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

// ---- Vega-Lite, for interactive figures ----
//
// The same series, limits and titles as the SVG, as layers of one view per axes. Vega-Lite draws its own
// ticks and legend; series with labels share its colour scale, and heat maps use the fill channel. Lines break where a value is missing; a heat map larger than 100 x 100 is shown with
// every k-th cell; contours have no labels, but tooltips show their level.

static void hj__json_number(hj__buf *b, double v)
{
    if (isfinite(v)) hj__printf(b, "%.6g", v);
    else hj__puts(b, "null");
}

static void hj__json_text(hj__buf *b, const char *s) { hj__string(b, s, strlen(s)); }

// One character of a script as a Unicode superscript or subscript, or NULL if there is none; *len is the
// length of the character in the text.
static const char *hj__unicode_script(const char *c, int up, int *len)
{
    static const char *const sup[10] = { "\xe2\x81\xb0", "\xc2\xb9", "\xc2\xb2", "\xc2\xb3", "\xe2\x81\xb4",
                                         "\xe2\x81\xb5", "\xe2\x81\xb6", "\xe2\x81\xb7", "\xe2\x81\xb8", "\xe2\x81\xb9" };
    static const char *const sub[10] = { "\xe2\x82\x80", "\xe2\x82\x81", "\xe2\x82\x82", "\xe2\x82\x83", "\xe2\x82\x84",
                                         "\xe2\x82\x85", "\xe2\x82\x86", "\xe2\x82\x87", "\xe2\x82\x88", "\xe2\x82\x89" };
    *len = 1;
    if (*c >= '0' && *c <= '9') return (up ? sup : sub)[*c - '0'];
    if (*c == '+') return up ? "\xe2\x81\xba" : "\xe2\x82\x8a";
    if (*c == '-') return up ? "\xe2\x81\xbb" : "\xe2\x82\x8b";
    if (*c == '(') return up ? "\xe2\x81\xbd" : "\xe2\x82\x8d";
    if (*c == ')') return up ? "\xe2\x81\xbe" : "\xe2\x82\x8e";
    if (up && *c == 'n') return "\xe2\x81\xbf";
    if (strncmp(c, "\xe2\x88\x92", 3) == 0) { *len = 3; return up ? "\xe2\x81\xbb" : "\xe2\x82\x8b"; } // U+2212
    return NULL;
}

// Text from s to end without hj_plot.h's script marks, for Vega-Lite: a script as Unicode superscripts or
// subscripts when they all exist (x², j₁), else with ^ or _ and brackets (e^(−x/4)).
static void hj__plain_part(hj__buf *out, const char *s, const char *end)
{
    for (; s < end; s++) {
        const char *close = hj__script(s);
        if (!close || close >= end) { hj__put(out, s, 1); continue; }
        int up = *s == '^', all = 1, chars = 0, len;
        for (const char *c = s + 2; c < close; c += len) {
            len = 1;
            if (hj__inner_mark(c)) { all = 0; continue; } // a script in a script: brackets, then the inner one
            chars++;
            if (!hj__unicode_script(c, up, &len)) { all = 0; len = 1; }
        }
        if (all) {
            for (const char *c = s + 2; c < close; c += len) hj__puts(out, hj__unicode_script(c, up, &len));
        } else {
            hj__puts(out, up ? "^" : "_");
            if (chars > 1) hj__puts(out, "(");
            hj__plain_part(out, s + 2, close);
            if (chars > 1) hj__puts(out, ")");
        }
        s = close;
    }
}

static void hj__plain(hj__buf *b, const char *s)
{
    hj__buf out = { NULL, 0, 0 };
    hj__puts(&out, "");
    hj__plain_part(&out, s, s + strlen(s));
    hj__json_text(b, out.data);
    free(out.data);
}

// A series' colour: its style's stroke (or fill, for dots) if it names one, else the cycle's.
static void hj__series_color(const hj__series *s, char *color, size_t size)
{
    snprintf(color, size, "%s", hj__colors[s->color]);
    for (int k = s->kind == HJ__SCATTER ? 0 : 1; k < 2 && s->style; k++) { // dots: fill, then stroke
        const char *property = k ? "stroke:" : "fill:", *at = strstr(s->style, property);
        if (!at) continue;
        at += strlen(property);
        while (*at == ' ') at++;
        size_t n = strcspn(at, "; ");
        if (n == 0 || n >= size || strncmp(at, "none", 4) == 0) continue;
        memcpy(color, at, n);
        color[n] = '\0';
        return;
    }
}

static void hj__vega_scale(hj__buf *b, const char *channel, const char *title, double lo, double hi, int log)
{
    hj__printf(b, "\"%s\": {\"field\": \"%s\", \"type\": \"quantitative\", \"scale\": {\"type\": \"%s\", \"domain\": [",
               channel, channel, log ? "log" : "linear");
    hj__json_number(b, log ? pow(10, lo) : lo);
    hj__puts(b, ", ");
    hj__json_number(b, log ? pow(10, hi) : hi);
    hj__puts(b, "], \"nice\": false, \"zero\": false}, \"axis\": {\"title\": ");
    if (title) hj__plain(b, title);
    else hj__puts(b, "null");
    hj__puts(b, "}}");
}

typedef struct {
    const hj_axes *a;
    const hj__scale *xs, *ys;
    double width, height;
    hj__buf legend; // the shared colour scale of the series with labels, or empty
} hj__vega_view;

static void hj__vega_xy(hj__buf *b, const hj__vega_view *v)
{
    hj__vega_scale(b, "x", v->a->xlabel, v->xs->lo, v->xs->hi, v->a->xlog);
    hj__puts(b, ", ");
    hj__vega_scale(b, "y", v->a->ylabel, v->ys->lo, v->ys->hi, v->a->ylog);
}

// The colour of a mark: as a datum of the legend's scale for a series with a label, else fixed.
static void hj__vega_color(hj__buf *b, const hj__vega_view *v, const hj__series *s)
{
    if (s->label && s->label[0] && v->legend.size) {
        hj__puts(b, ", \"color\": {\"datum\": ");
        hj__plain(b, s->label);
        hj__puts(b, ", \"type\": \"nominal\", ");
        hj__put(b, v->legend.data, v->legend.size);
        hj__puts(b, "}");
    }
}

static const char *hj__tooltip_xy = "{\"field\": \"x\", \"type\": \"quantitative\", \"format\": \".4~g\"}, "
                                    "{\"field\": \"y\", \"type\": \"quantitative\", \"format\": \".4~g\"}";

// Points of a series as data, a part number counting the breaks before each.
static void hj__vega_points(hj__buf *b, const hj_axes *a, const hj__series *s, int with_level)
{
    hj__puts(b, "\"data\": {\"values\": [");
    int part = 0, first = 1, broken = 0;
    for (size_t k = 0; k < s->n; k++) {
        if (!isfinite(hj__scaled(a->xlog, s->x[k])) || !isfinite(hj__scaled(a->ylog, s->y[k]))) { broken = 1; continue; }
        part += broken;
        broken = 0;
        hj__puts(b, first ? "{\"x\": " : ", {\"x\": ");
        first = 0;
        hj__json_number(b, s->x[k]);
        hj__puts(b, ", \"y\": ");
        hj__json_number(b, s->y[k]);
        hj__printf(b, ", \"i\": %zu, \"part\": %d", k, part);
        if (with_level) { hj__puts(b, ", \"level\": "); hj__json_number(b, s->z[k]); }
        hj__puts(b, "}");
    }
    hj__puts(b, "]}");
}

static void hj__vega_line(hj__buf *b, const hj__vega_view *v, const hj__series *s)
{
    char color[64];
    hj__series_color(s, color, sizeof color);
    hj__puts(b, "{");
    hj__vega_points(b, v->a, s, 0);
    hj__printf(b, ", \"layer\": [{\"mark\": {\"type\": \"line\", \"clip\": true, \"strokeWidth\": %g, \"color\": \"%s\"}, \"encoding\": {", HJ__WIDTH, color);
    hj__vega_xy(b, v);
    hj__puts(b, ", \"detail\": {\"field\": \"part\"}, \"order\": {\"field\": \"i\"}");
    hj__vega_color(b, v, s);
    hj__puts(b, "}}, {\"mark\": {\"type\": \"point\", \"clip\": true, \"opacity\": 0, \"size\": 60}, \"encoding\": {");
    hj__vega_xy(b, v);
    hj__printf(b, ", \"tooltip\": [%s]}}]}", hj__tooltip_xy);
}

static void hj__vega_dots(hj__buf *b, const hj__vega_view *v, const hj__series *s)
{
    char color[64];
    hj__series_color(s, color, sizeof color);
    hj__puts(b, "{");
    hj__vega_points(b, v->a, s, 0);
    int hollow = s->style && strstr(s->style, "fill: none");
    hj__printf(b, ", \"mark\": {\"type\": \"point\", \"clip\": true, \"filled\": %s, \"size\": 30, \"color\": \"%s\"}, \"encoding\": {",
               hollow ? "false" : "true", color);
    hj__vega_xy(b, v);
    hj__vega_color(b, v, s);
    hj__printf(b, ", \"tooltip\": [%s]}}", hj__tooltip_xy);
}

static void hj__vega_contour(hj__buf *b, const hj__vega_view *v, const hj__series *s)
{
    char color[64];
    hj__series_color(s, color, sizeof color);
    if (s->kind == HJ__CONTOUR && !(s->style && strstr(s->style, "stroke:"))) snprintf(color, sizeof color, "%s", HJ__INK);
    hj__puts(b, "{");
    hj__vega_points(b, v->a, s, 1);
    hj__printf(b, ", \"mark\": {\"type\": \"line\", \"clip\": true, \"strokeWidth\": 0.9, \"color\": \"%s\"}, \"encoding\": {", color);
    hj__vega_xy(b, v);
    hj__puts(b, ", \"detail\": {\"field\": \"part\"}, \"order\": {\"field\": \"i\"}, "
                "\"tooltip\": [{\"field\": \"level\", \"type\": \"quantitative\", \"format\": \".4~g\"}]}}");
}

// A heat map as rectangles around its samples (every k-th one past 100 a side), their edges computed by Vega.
static void hj__vega_heatmap(hj__buf *b, const hj__vega_view *v, const hj__series *s)
{
    double lo, hi;
    hj__zrange(v->a, &lo, &hi);
    int nx = s->nx, ny = s->ny, every = (int)ceil(fmax(nx, ny) / 100.0);
    double dx = (s->gx1 - s->gx0) / (nx - 1), dy = (s->gy1 - s->gy0) / (ny - 1);
    hj__puts(b, "{\"data\": {\"values\": [");
    int first = 1;
    for (int j = 0; j < ny; j += every)
        for (int i = 0; i < nx; i += every) {
            if (!isfinite(s->z[j * nx + i])) continue;
            hj__puts(b, first ? "{\"at x\": " : ", {\"at x\": ");
            first = 0;
            hj__json_number(b, s->gx0 + i * dx);
            hj__puts(b, ", \"at y\": ");
            hj__json_number(b, s->gy0 + j * dy);
            hj__puts(b, ", \"z\": ");
            hj__json_number(b, s->z[j * nx + i]);
            hj__puts(b, "}");
        }
    hj__puts(b, "]}, \"transform\": [{\"calculate\": \"datum['at x'] - ");
    hj__json_number(b, dx / 2);
    hj__puts(b, "\", \"as\": \"x\"}, {\"calculate\": \"datum['at x'] + ");
    hj__json_number(b, (every - 0.3) * dx); // a fifth of a cell over the next one, so that no seams show
    hj__puts(b, "\", \"as\": \"x2\"}, {\"calculate\": \"datum['at y'] - ");
    hj__json_number(b, dy / 2);
    hj__puts(b, "\", \"as\": \"y\"}, {\"calculate\": \"datum['at y'] + ");
    hj__json_number(b, (every - 0.3) * dy);
    hj__puts(b, "\", \"as\": \"y2\"}]");
    const char *scheme = v->a->colormap == HJ__DIVERGING ? "redblue\", \"reverse\": true" : v->a->colormap == HJ__GRAY ? "greys\", \"reverse\": true" : "viridis\"";
    hj__puts(b, ", \"mark\": {\"type\": \"rect\", \"clip\": true}, \"encoding\": {");
    hj__vega_xy(b, v);
    hj__printf(b, ", \"x2\": {\"field\": \"x2\"}, \"y2\": {\"field\": \"y2\"}, \"fill\": {\"field\": \"z\", \"type\": \"quantitative\", "
                  "\"scale\": {\"scheme\": \"%s, \"domain\": [", scheme);
    hj__json_number(b, lo);
    hj__puts(b, ", ");
    hj__json_number(b, hi);
    hj__puts(b, "]}, \"legend\": {\"title\": ");
    if (v->a->zlabel) hj__plain(b, v->a->zlabel);
    else hj__puts(b, "null");
    hj__puts(b, "}}, \"tooltip\": [{\"field\": \"at x\", \"type\": \"quantitative\", \"format\": \".4~g\"}, "
                "{\"field\": \"at y\", \"type\": \"quantitative\", \"format\": \".4~g\"}, "
                "{\"field\": \"z\", \"type\": \"quantitative\", \"format\": \".4~g\"}]}}");
}

// Arrows as rules from tail to tip and a triangle at the tip, sized as in the SVG for this view's size.
static void hj__vega_quiver(hj__buf *b, const hj__vega_view *v, const hj__series *s)
{
    double kx = v->width / (v->xs->hi - v->xs->lo), ky = v->height / (v->ys->hi - v->ys->lo);
    double step = fmin(fabs((s->gx1 - s->gx0) / (s->nx - 1)) * kx, fabs((s->gy1 - s->gy0) / (s->ny - 1)) * ky);
    double longest = 0;
    for (size_t k = 0; k < s->n; k++)
        if (isfinite(s->z[k]) && isfinite(s->v[k])) longest = fmax(longest, hypot(s->z[k] * kx, s->v[k] * ky));
    char color[64];
    hj__series_color(s, color, sizeof color);
    hj__puts(b, "{\"data\": {\"values\": [");
    int first = 1;
    for (size_t k = 0; longest > 0 && k < s->n; k++) {
        double scale = 0.9 * step / longest, ux = s->z[k] * scale, uy = s->v[k] * scale; // in pixels
        if (!isfinite(ux) || !isfinite(uy) || hypot(ux * kx, uy * ky) < 0.5) continue;
        hj__puts(b, first ? "{\"x\": " : ", {\"x\": ");
        first = 0;
        hj__json_number(b, s->x[k] - ux / 2);
        hj__puts(b, ", \"y\": ");
        hj__json_number(b, s->y[k] - uy / 2);
        hj__puts(b, ", \"x2\": ");
        hj__json_number(b, s->x[k] + ux / 2);
        hj__puts(b, ", \"y2\": ");
        hj__json_number(b, s->y[k] + uy / 2);
        hj__puts(b, ", \"u\": ");
        hj__json_number(b, s->z[k]);
        hj__puts(b, ", \"v\": ");
        hj__json_number(b, s->v[k]);
        hj__printf(b, ", \"angle\": %.1f}", atan2(ux * kx, uy * ky) * 180 / 3.14159265358979323846);
    }
    hj__printf(b, "]}, \"layer\": [{\"mark\": {\"type\": \"rule\", \"clip\": true, \"strokeWidth\": 1.2, \"color\": \"%s\"}, \"encoding\": {", color);
    hj__vega_xy(b, v);
    hj__puts(b, ", \"x2\": {\"field\": \"x2\"}, \"y2\": {\"field\": \"y2\"}");
    hj__vega_color(b, v, s);
    hj__printf(b, "}}, {\"mark\": {\"type\": \"point\", \"clip\": true, \"shape\": \"triangle-up\", \"filled\": true, \"size\": 30, \"color\": \"%s\"}, \"encoding\": {"
                  "\"x\": {\"field\": \"x2\", \"type\": \"quantitative\"}, \"y\": {\"field\": \"y2\", \"type\": \"quantitative\"}, "
                  "\"angle\": {\"field\": \"angle\", \"type\": \"quantitative\", \"scale\": null}, "
                  "\"tooltip\": [{\"field\": \"u\", \"type\": \"quantitative\", \"format\": \".4~g\"}, "
                  "{\"field\": \"v\", \"type\": \"quantitative\", \"format\": \".4~g\"}]}}]}", color);
}

static void hj__vega_axes(hj__buf *b, const hj_axes *a, double width, double height)
{
    hj__scale xs, ys;
    memset(&xs, 0, sizeof xs);
    memset(&ys, 0, sizeof ys);
    hj__limits(a, 0, &xs.lo, &xs.hi);
    hj__limits(a, 1, &ys.lo, &ys.hi);
    if (a->aspect > 0) { // as in the SVG: the smaller of the two sizes that keep the aspect
        double want = a->aspect * (ys.hi - ys.lo) / (xs.hi - xs.lo);
        if (height > width * want) height = width * want;
        else width = height / want;
    }
    hj__vega_view v = { a, &xs, &ys, width, height, { NULL, 0, 0 } };
    // The legend: one colour scale for the series with labels
    hj__buf domain = { NULL, 0, 0 }, range = { NULL, 0, 0 };
    for (size_t i = 0; i < a->count; i++) {
        const hj__series *s = &a->series[i];
        if (!s->label || !s->label[0] || s->kind == HJ__HEATMAP || s->kind == HJ__CONTOUR) continue;
        char color[64];
        hj__series_color(s, color, sizeof color);
        hj__puts(&domain, domain.size ? ", " : "");
        hj__plain(&domain, s->label);
        hj__printf(&range, "%s\"%s\"", range.size ? ", " : "", color);
    }
    if (domain.size) {
        hj__puts(&v.legend, "\"scale\": {\"domain\": [");
        hj__put(&v.legend, domain.data, domain.size);
        hj__puts(&v.legend, "], \"range\": [");
        hj__put(&v.legend, range.data, range.size);
        hj__puts(&v.legend, "]}, \"legend\": {\"title\": null}");
    }
    free(domain.data);
    free(range.data);
    hj__printf(b, "{\"width\": %.0f, \"height\": %.0f", width, height);
    if (a->title) { hj__puts(b, ", \"title\": "); hj__plain(b, a->title); }
    hj__puts(b, ", \"layer\": [");
    int layers = 0;
    for (int pass = 0; pass < 2; pass++) // heat maps first, under the rest
        for (size_t i = 0; i < a->count; i++) {
            const hj__series *s = &a->series[i];
            if ((s->kind == HJ__HEATMAP) != (pass == 0)) continue;
            if (layers++) hj__puts(b, ", ");
            if (s->kind == HJ__HEATMAP) hj__vega_heatmap(b, &v, s);
            else if (s->kind == HJ__LINE) hj__vega_line(b, &v, s);
            else if (s->kind == HJ__SCATTER) hj__vega_dots(b, &v, s);
            else if (s->kind == HJ__CONTOUR) hj__vega_contour(b, &v, s);
            else hj__vega_quiver(b, &v, s);
        }
    if (!layers) { // an empty view still has its axes
        hj__puts(b, "{\"data\": {\"values\": []}, \"mark\": \"point\", \"encoding\": {");
        hj__vega_xy(b, &v);
        hj__puts(b, "}}");
    }
    hj__puts(b, "]}");
    free(v.legend.data);
}

char *hj_figure_vegalite(const hj_figure *fig)
{
    hj__buf b = { NULL, 0, 0 };
    hj__puts(&b, "{\"$schema\": \"https://vega.github.io/schema/vega-lite/v5.json\", "
                 "\"config\": {\"font\": \"sans-serif\", \"view\": {\"stroke\": \"" HJ__INK "\"}, "
                 "\"axis\": {\"grid\": false, \"domain\": false, \"tickColor\": \"" HJ__INK "\", \"labelColor\": \"" HJ__INK "\", "
                 "\"titleColor\": \"" HJ__INK "\", \"titleFontWeight\": \"normal\"}, \"title\": {\"fontWeight\": \"normal\"}}, ");
    double width = fmax(60, fig->width / fig->cols - 110), height = fmax(60, fig->height / fig->rows - 80);
    if (fig->rows * fig->cols == 1) {
        hj__buf one = { NULL, 0, 0 };
        hj__vega_axes(&one, &fig->axes[0], width, height);
        hj__put(&b, one.data + 1, one.size - 1); // its members, in the figure's object
        free(one.data);
        return b.data;
    }
    hj__puts(&b, "\"vconcat\": [");
    for (int r = 0; r < fig->rows; r++) {
        hj__puts(&b, r ? ", {\"hconcat\": [" : "{\"hconcat\": [");
        for (int c = 0; c < fig->cols; c++) {
            if (c) hj__puts(&b, ", ");
            hj__vega_axes(&b, &fig->axes[r * fig->cols + c], width, height);
        }
        hj__puts(&b, "]}");
    }
    hj__puts(&b, "]}");
    return b.data;
}

void hj_figure_show(hj_figure *f)
{
    if (!f) return;
    char *svg = hj_figure_svg(f);
    if (f->interactive) { // JupyterLab prefers Vega-Lite; GitHub and nbviewer show the SVG
        char *vega = hj_figure_vegalite(f);
        const char *mimes[2] = { "image/svg+xml", "application/vnd.vegalite.v5+json" };
        const void *data[2] = { svg, vega };
        size_t sizes[2] = { strlen(svg), strlen(vega) };
        hj__show_all(2, mimes, data, sizes);
        free(vega);
    } else {
        hj_svg(svg);
    }
    free(svg);
    hj_figure_free(f);
}

void hj_show(hj_axes *a) { if (a) hj_figure_show(a->figure); }

#endif // HJ_IMPLEMENTATION
