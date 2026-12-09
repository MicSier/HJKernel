// The figures tests/test_plot.py compares with the .svg files next to this one: each is written to
// <folder>/<name>.svg. Build with include/hj.c and -lm; run with the folder as the argument.
#include <hj_plot.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const char *folder;

static void write(const char *name, const char *extension, char *text)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s%s", folder, name, extension);
    FILE *out = fopen(path, "w");
    if (!out) { perror(path); exit(1); }
    fputs(text, out);
    fclose(out);
    free(text);
}

static void save(hj_figure *f, const char *name)
{
    write(name, ".svg", hj_figure_svg(f));
    hj_figure_free(f);
}

// The SVG, and the Vega-Lite of an interactive figure.
static void save_both(hj_figure *f, const char *name)
{
    write(name, ".vl.json", hj_figure_vegalite(f));
    save(f, name);
}

static double damped(double x) { return exp(-x / 4) * cos(2 * x); }
static double bessel(double x, void *n) { return jn(*(int *)n, x); }
static double wiggle(double x) { return sin(1 / x); }
static double power(double x, void *p) { return pow(x, *(double *)p); }
static double step(double x) { return tanh(200 * (x - 0.3)); }
static double root(double x) { return sqrt(x); }

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: figures <folder>\n"); return 2; }
    folder = argv[1];

    hj_axes *a = hj_axes_new();
    hj_fplot(a, sin, 0, 10, "sin x");
    hj_fplot(a, damped, 0, 10, "e^{−x/4} cos 2x");
    hj_title(a, "Two functions");
    hj_xlabel(a, "x");
    hj_ylabel(a, "y");
    save(hj_axes_figure(a), "functions");

    a = hj_axes_new();
    hj_fplot(a, tan, -5, 5, "tan x");
    hj_title(a, "Poles");
    save(hj_axes_figure(a), "poles");

    a = hj_axes_new();
    hj_fplot(a, wiggle, 0.02, 1, "sin(1/x)");
    hj_fplot(a, step, 0, 1, "tanh 200(x − 0.3)");
    hj_fplot(a, root, -0.5, 1, "√x");
    save(hj_axes_figure(a), "adaptive");

    a = hj_axes_new();
    double xs[30], ys[30], fit[2] = { 2, 7 }, ends[2] = { 0, 10 };
    unsigned seed = 1;
    for (int i = 0; i < 30; i++) {
        seed = seed * 1103515245 + 12345;
        xs[i] = i / 3.0;
        ys[i] = 2 + 0.5 * xs[i] + ((seed >> 16) % 1000 / 1000.0 - 0.5);
    }
    hj_scatter(a, 30, xs, ys, "measured");
    hj_line(a, 2, ends, fit, "fit 2 + x/2");
    hj_style(a, "stroke-dasharray: 6 3");
    hj_xlabel(a, "time (s)");
    hj_ylabel(a, "distance (m)");
    save(hj_axes_figure(a), "scatter");

    a = hj_axes_new();
    hj_xlog(a);
    hj_ylog(a);
    double p2 = -2, p3 = -3;
    hj_fplot_with(a, power, &p2, 1, 1000, "x^{−2}");
    hj_fplot_with(a, power, &p3, 1, 1000, "x^{−3}");
    hj_title(a, "Power laws");
    hj_xlabel(a, "x");
    hj_ylabel(a, "y");
    save(hj_axes_figure(a), "loglog");

    a = hj_axes_new();
    hj_ylog(a);
    hj_fplot(a, exp, 0, 3, "e^{x}");
    hj_xlabel(a, "x");
    save(hj_axes_figure(a), "semilog");

    a = hj_axes_new();
    double big[50], small[50];
    for (int i = 0; i < 50; i++) {
        big[i] = 2e6 + 3e5 * sin(i / 5.0);
        small[i] = 3e-5 * cos(i / 7.0);
    }
    hj_line(a, 50, small, big, NULL);
    hj_xlabel(a, "small");
    hj_ylabel(a, "B_{λ} (W m^{−3}) & <escaped>");
    save(hj_axes_figure(a), "factors");

    hj_figure *g = hj_figure_new(2, 2);
    static int orders[4] = { 0, 1, 2, 3 };
    for (int n = 0; n < 4; n++) {
        hj_axes *b = hj_figure_axes(g, n / 2, n % 2);
        char title[32];
        snprintf(title, sizeof title, "J%d(x)", n);
        hj_fplot_with(b, bessel, &orders[n], 0, 20, NULL);
        hj_title(b, title);
    }
    save(g, "grid");

    // Limits set by hand, a line with gaps, x left out, a style, a legend placed by hand, a size.
    a = hj_axes_new();
    double y[12] = { 1, 4, 2, NAN, 5, 3, 6, INFINITY, 4, 7, 5, 8 };
    hj_line(a, 12, NULL, y, "with gaps");
    hj_style(a, "stroke: #444; stroke-width: 1");
    hj_scatter(a, 12, NULL, y, NULL);
    hj_xlim(a, -1, 12);
    hj_ylim(a, 0, 10);
    hj_legend(a, "lower right");
    hj_size(a, 400, 300);
    save(hj_axes_figure(a), "options");

    a = hj_axes_new();
    save(hj_axes_figure(a), "empty");

    // Fields. A heat map with contours: a bump off centre, levels chosen, the colour bar labelled.
    enum { NX = 61, NY = 41 };
    static double bump[NX * NY], lobes[NX * NY], rings[41 * 41], u[15 * 15], v[15 * 15];
    for (int j = 0; j < NY; j++)
        for (int i = 0; i < NX; i++) {
            double x = -3 + 6.0 * i / (NX - 1), y = -2 + 4.0 * j / (NY - 1);
            bump[j * NX + i] = exp(-((x - 0.5) * (x - 0.5) + y * y) / 2);
            lobes[j * NX + i] = x * y * exp(-(x * x + y * y) / 3);
        }
    bump[0] = NAN; // a missing value: a transparent cell, and no contour through it
    a = hj_axes_new();
    hj_heatmap(a, NX, NY, bump, -3, 3, -2, 2);
    hj_contour(a, NX, NY, bump, -3, 3, -2, 2, 8, NULL);
    hj_title(a, "e^{−((x − 1/2)^{2} + y^{2})/2}");
    hj_xlabel(a, "x");
    hj_ylabel(a, "y");
    hj_zlabel(a, "z");
    save_both(hj_axes_figure(a), "heatmap");

    // Signed: the diverging map around 0, equal scales
    a = hj_axes_new();
    hj_colormap(a, "diverging");
    hj_heatmap(a, NX, NY, lobes, -3, 3, -2, 2);
    hj_contour(a, NX, NY, lobes, -3, 3, -2, 2, 10, NULL);
    hj_aspect(a, 1);
    save(hj_axes_figure(a), "diverging");

    // Circles: x^2 + y^2 at the levels given, alone, in gray
    for (int j = 0; j < 41; j++)
        for (int i = 0; i < 41; i++) {
            double x = -2 + 0.1 * i, y = -2 + 0.1 * j;
            rings[j * 41 + i] = x * x + y * y;
        }
    a = hj_axes_new();
    const double levels[3] = { 0.25, 1, 2.25 };
    hj_contour(a, 41, 41, rings, -2, 2, -2, 2, 3, levels);
    hj_aspect(a, 1);
    save(hj_axes_figure(a), "rings");

    // The rotation field (-y, x): arrows along circles
    for (int j = 0; j < 15; j++)
        for (int i = 0; i < 15; i++) {
            u[j * 15 + i] = -(-1 + j / 7.0);
            v[j * 15 + i] = -1 + i / 7.0;
        }
    a = hj_axes_new();
    hj_quiver(a, 15, 15, u, v, -1, 1, -1, 1, "(−y, x)");
    hj_aspect(a, 1);
    hj_xlabel(a, "x");
    hj_ylabel(a, "y");
    save_both(hj_axes_figure(a), "quiver");

    // Which way is up: z = 10 j + i on a 3 x 2 grid, in gray from 0 to 12
    double steps[6] = { 0, 1, 2, 10, 11, 12 };
    a = hj_axes_new();
    hj_colormap(a, "gray");
    hj_heatmap(a, 3, 2, steps, 0, 2, 0, 1);
    hj_size(a, 300, 200);
    save(hj_axes_figure(a), "orientation");

    // Lines, dots and a legend as Vega-Lite
    a = hj_axes_new();
    hj_fplot(a, sin, 0, 10, "sin x");
    hj_scatter(a, 30, xs, ys, "measured");
    hj_style(a, "fill: none; stroke: #222");
    hj_title(a, "e^{−x/4} and x_{1}");
    save_both(hj_axes_figure(a), "lines");
    return 0;
}
