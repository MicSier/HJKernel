// The figures tests/test_plot.py compares with the .svg files next to this one: each is written to
// <folder>/<name>.svg. Build with include/hj.c and -lm; run with the folder as the argument.
#include <hj_plot.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const char *folder;

static void save(hj_figure *f, const char *name)
{
    char *svg = hj_figure_svg(f), path[1024];
    snprintf(path, sizeof path, "%s/%s.svg", folder, name);
    FILE *out = fopen(path, "w");
    if (!out) { perror(path); exit(1); }
    fputs(svg, out);
    fclose(out);
    free(svg);
    hj_figure_free(f);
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
    return 0;
}
