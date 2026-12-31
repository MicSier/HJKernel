// hj.h: rich output from C for HJKernel notebooks: Markdown, LaTeX, HTML, SVG, PNG, or any MIME type.
//
//     hj_markdown("# Results\n*italic* and **bold**");
//     hj_latex("$$\\int_0^1 x^2\\,dx = \\frac{1}{3}$$");
//     hj_svg("<svg ...>...</svg>");
//     hj_png(rgba, width, height);
//     hj_display("application/json", "{\"a\": 1}", 8);
//
// In a notebook each call shows one item under the cell, in order with printf() output. Cells only include
// hj.h: its implementation is built once, into libhj.so next to the kernel, which every cell links.
//
// Elsewhere, in an application, each item goes to a new file hj_out/<n>.<ext> and its path is printed;
// hj_text() prints its text instead. Build hj.c (next to hj.h) with the application, or define
// HJ_IMPLEMENTATION in one of its files before including hj.h. hj_png() uses hj_stb_image_write.h, a copy
// of stb_image_write.h, next to hj.h too.
//
// An area is a place under the cell that redraws in place, for output that changes while the cell runs:
//
//     hj_area plot = hj_display_open();
//     for (int step = 0; step < 50; step++) {
//         ...
//         hj_display_update(&plot); // the next item replaces what plot shows
//         hj_svg(svg);
//     }
//
// The first item put into an area appears where it is shown, as any item does; later ones replace it. An
// area kept in a global can be updated from a later cell too. In an application, an area is one file.
//
// Checks record a result each; a failed one does not stop the cell, but the cell fails, and a table of the
// cell's checks with their values shows under it. Each check returns 1 if it passed. They belong in test
// cells, "//%test <name> of <cell>", which test the definition cell with the line "//%name: <cell>": a
// test starts from the definitions, with their globals as initialized, so it sets up all it needs; nothing
// it does is kept; and it runs again, redrawing its table, whenever the cell it tests runs.
//
//     //%test x_plus_x of simplify
//     expr_arena_init(&a);
//     ...
//     HJ_CHECK(n > 0);                                 // passes when the condition is true
//     HJ_CHECK_EQ(expr_to_string(&a, e), "(2 * x)");   // numbers by value, strings (char *) by content,
//                                                      // other pointers by address
//     HJ_CHECK_NEAR(sum, 1.0 / 3, 1e-12);              // |a - b| <= tol
//
// HJ_CHECK_EQ needs C11's _Generic (TinyCC has it); C++ has the other two. In an application, a failed
// check prints its file, line and values to stderr.
//
// A result table: columns named once, rows added printf-style, cells split at tabs. It shows as an HTML
// table, with numbers aligned right, and as aligned text (printed, in an application):
//
//     hj_table *t = hj_table_new("T\tC (RG)\tC (exact)");
//     for (int i = 0; i < 10; i++) hj_table_add(t, "%.2f\t%.6f\t%.6f", T[i], rg[i], exact[i]);
//     hj_table_show(t); // and frees it
//
// Contracts state what a function needs and what it gives back. They are checked in notebook builds (the
// kernel defines HJ_CONTRACTS) and compile to nothing elsewhere, unless the application defines it too:
//
//     int isqrt(int n)
//     {
//         HJ_REQUIRES(n >= 0);                              // what the caller must give
//         int r = 0;
//         while ((r + 1) * (r + 1) <= n) r++;
//         HJ_ENSURES(r * r <= n && (r + 1) * (r + 1) > n);  // what the function gives back
//         return r;
//     }
//
// A violated contract shows in the cell's table as a failed check naming the condition, file and line.
// HJ_ENSURES lets the cell go on; HJ_REQUIRES ends it with SIGABRT, since the function must not run on
// such input (in a notebook, the state goes back to before the cell). A sweep tries inputs one after the
// other: an input whose precondition fails is skipped (the rest of its HJ_SWEEP statement does not run),
// one whose postcondition fails counts as failed, and hj_sweep_end() shows how many passed, were skipped
// and failed, with the failed inputs, and fails the cell if any did:
//
//     hj_sweep_begin();
//     for (int n = -10; n <= 1000; n++)
//         HJ_SWEEP("n = %d", n) isqrt(n);                 // printf-style: how the table names the input
//     hj_sweep_end();
//
// Inside the kernel, the host passes two file descriptors in HJ_DISPLAY="<display> <ack>". An item goes
// to the first as a frame "display <length> <token>\n<JSON>", the JSON being the content of Jupyter's
// display_data message; the kernel answers "<token>\n" on the second once the notebook has it, and only
// then does the cell go on. A check goes there as "check <length> -\n<1|0>\0<file>\0<line>\0<check>\0<values>\0",
// with no answer. Programs a cell starts inherit both, so their items and checks show under the cell too.
// Show items and make checks from one thread at a time.
#ifndef HJ_H
#define HJ_H

#include <setjmp.h>
#include <stddef.h>
#include <stdio.h> // items come in order with printf() output, so cells that show items usually print too

#ifdef __cplusplus
extern "C" {
#endif

void hj_display(const char *mime, const void *data, size_t size); // the data of one MIME type
void hj_text(const char *text);         // text/plain
void hj_markdown(const char *markdown); // text/markdown
void hj_latex(const char *latex);       // text/latex, typeset by MathJax: "$...$" or "$$...$$"
void hj_html(const char *html);         // text/html
void hj_svg(const char *svg);           // image/svg+xml
void hj_png(const unsigned char *rgba, int width, int height); // image/png of 8-bit RGBA pixels, row by row from the top

typedef struct { char id[80], file[64]; } hj_area; // a place under the cell that redraws in place
hj_area hj_display_open(void);          // a new area; it shows nothing until an item goes into it
void hj_display_update(hj_area *area);  // the next item replaces what the area shows

#define HJ_CHECK(cond) hj__check(__FILE__, __LINE__, #cond, (cond) ? 1 : 0)
#define HJ_CHECK_NEAR(a, b, tol) hj__check_near(__FILE__, __LINE__, #a, #b, #tol, (a), (b), (tol))
#ifndef __cplusplus
#  define HJ_CHECK_EQ(a, b) hj__check_eq(__FILE__, __LINE__, #a, #b, HJ__VALUE(a), HJ__VALUE(b))
#  define HJ__VALUE(x) _Generic((x), _Bool: hj__v_int, char: hj__v_int, signed char: hj__v_int,          \
        short: hj__v_int, int: hj__v_int, long: hj__v_int, long long: hj__v_int, unsigned char: hj__v_uint, \
        unsigned short: hj__v_uint, unsigned: hj__v_uint, unsigned long: hj__v_uint,                        \
        unsigned long long: hj__v_uint, float: hj__v_double, double: hj__v_double, long double: hj__v_double, \
        char *: hj__v_string, const char *: hj__v_string, default: hj__v_pointer)(x)
#endif

#ifdef HJ_CONTRACTS
#  define HJ_REQUIRES(cond) ((cond) ? (void)0 : hj__violated(__FILE__, __LINE__, "requires " #cond, 1))
#  define HJ_ENSURES(cond) ((cond) ? (void)0 : hj__violated(__FILE__, __LINE__, "ensures " #cond, 0))
#else
#  define HJ_REQUIRES(cond) ((void)0)
#  define HJ_ENSURES(cond) ((void)0)
#endif
typedef struct hj_table hj_table;
hj_table *hj_table_new(const char *columns);              // column names, separated by tabs
void hj_table_add(hj_table *t, const char *format, ...);  // one row: printf-style, cells separated by tabs
void hj_table_show(hj_table *t);                          // shows the table and frees it

void hj_sweep_begin(void);
#define HJ_SWEEP(...) \
    for (int hj__once = hj__sweep_input(__VA_ARGS__); hj__once; hj__once = 0) if (setjmp(hj__sweep_jump) == 0)
#define hj_sweep_end() hj__sweep_end(__FILE__, __LINE__)

// //%whos, Shift+Tab and the Variables panel show each value of a type through fn: char *fn(const T *value), a
// function of the notebook that returns its text, typeset when it starts with "$". type is a typedef's name or
// "struct Name". They call it in a copy of the process, so nothing it does stays. NULL for fn: no viewer again.
#define hj_viewer(type, fn) hj__viewer(type, #fn, (const void *)(fn))
void hj__viewer(const char *type, const char *name, const void *fn);

// For the contracts' and sweeps' macros.
extern jmp_buf hj__sweep_jump;
void hj__violated(const char *file, int line, const char *contract, int precondition);
int hj__sweep_input(const char *format, ...);
void hj__sweep_end(const char *file, int line);

// For the checks' macros.
typedef struct { int kind; long long i; unsigned long long u; double d; const void *p; } hj__value;
hj__value hj__v_int(long long v);
hj__value hj__v_uint(unsigned long long v);
hj__value hj__v_double(double v);
hj__value hj__v_string(const char *v);
hj__value hj__v_pointer(const void *v);
int hj__check(const char *file, int line, const char *cond, int passed);
int hj__check_eq(const char *file, int line, const char *a_text, const char *b_text, hj__value a, hj__value b);
int hj__check_near(const char *file, int line, const char *a_text, const char *b_text, const char *tol_text,
                   double a, double b, double tol);

#ifdef __cplusplus
}
#endif

#endif // HJ_H

#if defined(HJ_IMPLEMENTATION) && !defined(HJ_IMPLEMENTED)
#define HJ_IMPLEMENTED

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#  include <direct.h>
#  define hj__mkdir(path) _mkdir(path)
#  define hj__pid() 0L
#else
#  include <sys/stat.h>
#  include <unistd.h>
#  define hj__mkdir(path) mkdir(path, 0777)
#  define hj__pid() (long)getpid()
#endif

// PNG encoding: stb_image_write's, all static, with no file functions of its own.
#if defined(__GNUC__) || defined(__clang__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wunused-function"
#endif
#define HJ__STB_IMAGE_WRITE_STATIC
#define HJ__STBIWDEF static inline
#define HJ__STBI_WRITE_NO_STDIO
#define HJ__STB_IMAGE_WRITE_IMPLEMENTATION
#include "hj_stb_image_write.h"
#if defined(__GNUC__) || defined(__clang__)
#  pragma GCC diagnostic pop
#endif

typedef struct { char *data; size_t size, capacity; } hj__buf;

static void hj__put(hj__buf *b, const void *data, size_t size)
{
    if (b->size + size + 1 > b->capacity) {
        b->capacity = (b->size + size + 1) * 2;
        b->data = (char *)realloc(b->data, b->capacity);
        if (!b->data) abort();
    }
    memcpy(b->data + b->size, data, size);
    b->size += size;
    b->data[b->size] = '\0';
}

static void hj__puts(hj__buf *b, const char *s) { hj__put(b, s, strlen(s)); }

// A JSON string with the bytes as they are, only quotes, backslashes and control characters escaped.
static void hj__string(hj__buf *b, const char *s, size_t size)
{
    hj__puts(b, "\"");
    for (size_t i = 0; i < size; i++) {
        unsigned char c = (unsigned char)s[i];
        char escaped[8];
        if (c == '"' || c == '\\') { escaped[0] = '\\'; escaped[1] = (char)c; hj__put(b, escaped, 2); }
        else if (c == '\n') hj__puts(b, "\\n");
        else if (c < 0x20) { snprintf(escaped, sizeof escaped, "\\u%04x", c); hj__puts(b, escaped); }
        else hj__put(b, &s[i], 1);
    }
    hj__puts(b, "\"");
}

static void hj__base64(hj__buf *b, const unsigned char *p, size_t size)
{
    static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    hj__puts(b, "\"");
    for (size_t i = 0; i < size; i += 3) {
        unsigned long v = (unsigned long)p[i] << 16 | (i + 1 < size ? (unsigned long)p[i + 1] << 8 : 0) | (i + 2 < size ? p[i + 2] : 0);
        char quad[4] = { digits[v >> 18 & 63], digits[v >> 12 & 63], i + 1 < size ? digits[v >> 6 & 63] : '=', i + 2 < size ? digits[v & 63] : '=' };
        hj__put(b, quad, 4);
    }
    hj__puts(b, "\"");
}

// How Jupyter carries a MIME type: JSON as it is, text as a string, anything else in base64.
static int hj__is_json(const char *mime)
{
    size_t n = strlen(mime);
    return strcmp(mime, "application/json") == 0 || (n > 5 && strcmp(mime + n - 5, "+json") == 0);
}

static int hj__is_text(const char *mime)
{
    size_t n = strlen(mime);
    return strncmp(mime, "text/", 5) == 0 || strcmp(mime, "application/javascript") == 0 || (n > 4 && strcmp(mime + n - 4, "+xml") == 0);
}

#ifndef _WIN32
static void hj__write_all(int fd, const char *data, size_t size)
{
    while (size > 0) {
        ssize_t n = write(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        data += n;
        size -= (size_t)n;
    }
}
#endif

// Sends the display_data content to the notebook and waits until it is shown; 0 outside the kernel.
// With HJ_QUIET set (the repeated runs of //%repeat:), drops it.
static int hj__send(const char *json, size_t size)
{
#ifndef _WIN32
    int display = -1, ack = -1;
    if (getenv("HJ_QUIET")) return 1;
    const char *fds = getenv("HJ_DISPLAY");
    if (!fds || sscanf(fds, "%d %d", &display, &ack) != 2) return 0;
    static unsigned long count = 0; // each cell runs in a new process
    char header[128], token[64], line[64];
    snprintf(token, sizeof token, "%ld.%lu", hj__pid(), ++count);
    snprintf(header, sizeof header, "display %zu %s\n", size, token);
    fflush(stdout); // what the cell printed before comes before the item
    fflush(stderr);
    hj__write_all(display, header, strlen(header));
    hj__write_all(display, json, size);
    // Wait for this item's token; older ones are left from cells that ended while the kernel showed theirs.
    for (size_t n = 0;;) {
        char c;
        ssize_t r = read(ack, &c, 1);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        if (c != '\n') { if (n < sizeof line - 1) line[n++] = c; continue; }
        line[n] = '\0';
        if (strcmp(line, token) == 0) break;
        n = 0;
    }
    return 1;
#else
    (void)json; (void)size;
    return 0;
#endif
}

static hj_area *hj__next_area; // the area hj_display_update() named for the next item, or NULL

// Outside the kernel: the item as a new file hj_out/<n>.<ext>, the first number not yet used, and its path
// printed; an area's later items of the same type rewrite its file instead.
static void hj__to_file(const char *mime, const void *data, size_t size, hj_area *area)
{
    const char *ext = strcmp(mime, "text/markdown") == 0 ? ".md" : strcmp(mime, "text/latex") == 0 ? ".tex"
                    : strcmp(mime, "text/html") == 0 ? ".html" : strcmp(mime, "image/svg+xml") == 0 ? ".svg"
                    : strcmp(mime, "image/png") == 0 ? ".png" : hj__is_json(mime) ? ".json"
                    : hj__is_text(mime) ? ".txt" : ".bin";
    char path[64];
    size_t n = area ? strlen(area->file) : 0, e = strlen(ext);
    int again = n > e && strcmp(area->file + n - e, ext) == 0;
    if (again) {
        memcpy(path, area->file, n + 1);
    } else {
        hj__mkdir("hj_out");
        for (unsigned i = 1;; i++) {
            snprintf(path, sizeof path, "hj_out/%u%s", i, ext);
            FILE *f = fopen(path, "rb");
            if (!f) break;
            fclose(f);
        }
    }
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "hj.h: cannot write %s\n", path); return; }
    fwrite(data, 1, size, f);
    fclose(f);
    if (again) return;
    printf("%s\n", path);
    if (area) memcpy(area->file, path, strlen(path) + 1);
}

// One item: the same thing in count MIME types, the richest first; it goes into the area
// hj_display_update() named, if any. Outside the kernel, the first is written to a file, or printed if it
// is text/plain.
static void hj__show_all(int count, const char *const *mimes, const void *const *data, const size_t *sizes)
{
    hj_area *area = hj__next_area;
    hj__next_area = NULL;
    hj__buf b = { NULL, 0, 0 };
    hj__puts(&b, "{\"data\": {");
    for (int i = 0; i < count; i++) {
        if (i) hj__puts(&b, ", ");
        hj__string(&b, mimes[i], strlen(mimes[i]));
        hj__puts(&b, ": ");
        if (hj__is_json(mimes[i])) hj__put(&b, data[i], sizes[i]);
        else if (hj__is_text(mimes[i])) hj__string(&b, (const char *)data[i], sizes[i]);
        else hj__base64(&b, (const unsigned char *)data[i], sizes[i]);
    }
    hj__puts(&b, "}, \"metadata\": {}");
    if (area) {
        hj__puts(&b, ", \"transient\": {\"display_id\": ");
        hj__string(&b, area->id, strlen(area->id));
        hj__puts(&b, "}");
    }
    hj__puts(&b, "}");
    if (hj__send(b.data, b.size)) {
    } else if (strcmp(mimes[0], "text/plain") == 0) {
        fwrite(data[0], 1, sizes[0], stdout);
        putchar('\n');
    } else {
        hj__to_file(mimes[0], data[0], sizes[0], area);
    }
    free(b.data);
}

// One item of one MIME type, with text/plain beside it when plain is not NULL.
static void hj__show(const char *mime, const void *data, size_t size, const char *plain)
{
    const char *mimes[2] = { mime, "text/plain" };
    const void *items[2] = { data, plain };
    size_t sizes[2] = { size, plain ? strlen(plain) : 0 };
    hj__show_all(plain ? 2 : 1, mimes, items, sizes);
}

void hj_display(const char *mime, const void *data, size_t size) { hj__show(mime, data, size, NULL); }
void hj_text(const char *text) { hj__show("text/plain", text, strlen(text), NULL); }
void hj_markdown(const char *markdown) { hj__show("text/markdown", markdown, strlen(markdown), markdown); }
void hj_latex(const char *latex) { hj__show("text/latex", latex, strlen(latex), latex); }
void hj_html(const char *html) { hj__show("text/html", html, strlen(html), NULL); }
void hj_svg(const char *svg) { hj__show("image/svg+xml", svg, strlen(svg), NULL); }

static void hj__png_out(void *context, void *data, int size) { hj__put((hj__buf *)context, data, (size_t)size); }

void hj_png(const unsigned char *rgba, int width, int height)
{
    hj__buf png = { NULL, 0, 0 };
    if (width > 0 && height > 0 && hj__stbi_write_png_to_func(hj__png_out, &png, width, height, 4, rgba, width * 4)) {
        hj__show("image/png", png.data, png.size, NULL);
    } else {
        hj__next_area = NULL;
        fprintf(stderr, "hj_png: cannot encode a %dx%d image\n", width, height);
    }
    free(png.data);
}

hj_area hj_display_open(void)
{
    // Unique in the session and after a restart, since Jupyter redraws every output that has the id.
    static unsigned long count = 0;
    hj_area area;
    snprintf(area.id, sizeof area.id, "hj-%lx-%ld-%lu", (unsigned long)time(NULL), hj__pid(), ++count);
    area.file[0] = '\0';
    return area;
}

void hj_display_update(hj_area *area) { hj__next_area = area; }

enum { HJ__INT, HJ__UINT, HJ__DOUBLE, HJ__STRING, HJ__POINTER };

hj__value hj__v_int(long long v) { hj__value x = { HJ__INT, v, 0, 0, NULL }; return x; }
hj__value hj__v_uint(unsigned long long v) { hj__value x = { HJ__UINT, 0, v, 0, NULL }; return x; }
hj__value hj__v_double(double v) { hj__value x = { HJ__DOUBLE, 0, 0, v, NULL }; return x; }
hj__value hj__v_string(const char *v) { hj__value x = { HJ__STRING, 0, 0, 0, v }; return x; }
hj__value hj__v_pointer(const void *v) { hj__value x = { HJ__POINTER, 0, 0, 0, v }; return x; }

// The shortest of %.15g, %.16g and %.17g that reads back as the same number: 0.1, 0.30000000000000004.
// A NaN is "nan" whatever its sign bit (TinyCC's NAN has it set).
static void hj__double_text(char *s, size_t size, double v)
{
    if (v != v) { snprintf(s, size, "nan"); return; }
    for (int digits = 15; digits <= 17; digits++) {
        snprintf(s, size, "%.*g", digits, v);
        if (strtod(s, NULL) == v) return;
    }
}

// A value as a check's table shows it: strings quoted, with C's escapes, cut after 200 bytes; unsigned
// numbers from 0x10000 on in hex too.
static void hj__value_text(hj__buf *b, hj__value v)
{
    char s[64];
    if (v.kind == HJ__STRING && v.p) {
        const unsigned char *p = (const unsigned char *)v.p;
        size_t i = 0;
        hj__puts(b, "\"");
        for (; p[i] && i < 200; i++) {
            if (p[i] == '"' || p[i] == '\\') { s[0] = '\\'; s[1] = (char)p[i]; hj__put(b, s, 2); }
            else if (p[i] == '\n') hj__puts(b, "\\n");
            else if (p[i] == '\t') hj__puts(b, "\\t");
            else if (p[i] < 0x20 || p[i] == 0x7f) { snprintf(s, sizeof s, "\\x%02x", p[i]); hj__puts(b, s); }
            else hj__put(b, &p[i], 1);
        }
        hj__puts(b, p[i] ? "\"..." : "\"");
        return;
    }
    if (v.kind == HJ__INT) snprintf(s, sizeof s, "%lld", v.i);
    else if (v.kind == HJ__UINT && v.u >= 0x10000) snprintf(s, sizeof s, "%llu (0x%llx)", v.u, v.u);
    else if (v.kind == HJ__UINT) snprintf(s, sizeof s, "%llu", v.u);
    else if (v.kind == HJ__DOUBLE) hj__double_text(s, sizeof s, v.d);
    else if (v.p) snprintf(s, sizeof s, "%p", v.p);
    else snprintf(s, sizeof s, "NULL");
    hj__puts(b, s);
}

// Strings by content; a pointer against anything else by its address; numbers by value, so that -1 is not
// 0xffffffffu and 1 is 1.0.
static int hj__equal(hj__value a, hj__value b)
{
    if (a.kind == HJ__STRING && b.kind == HJ__STRING)
        return a.p && b.p ? strcmp((const char *)a.p, (const char *)b.p) == 0 : a.p == b.p;
    if (a.kind >= HJ__STRING) { a.kind = HJ__UINT; a.u = (unsigned long long)(size_t)a.p; }
    if (b.kind >= HJ__STRING) { b.kind = HJ__UINT; b.u = (unsigned long long)(size_t)b.p; }
    if (a.kind == HJ__DOUBLE || b.kind == HJ__DOUBLE) {
        double x = a.kind == HJ__DOUBLE ? a.d : a.kind == HJ__INT ? (double)a.i : (double)a.u;
        double y = b.kind == HJ__DOUBLE ? b.d : b.kind == HJ__INT ? (double)b.i : (double)b.u;
        return x == y;
    }
    if (a.kind == b.kind) return a.kind == HJ__INT ? a.i == b.i : a.u == b.u;
    long long i = a.kind == HJ__INT ? a.i : b.i;
    return i >= 0 && (unsigned long long)i == (a.kind == HJ__INT ? b.u : a.u);
}

// One check: to the kernel, which shows the cell's checks once it ends; elsewhere, if it failed, to stderr.
static int hj__record(const char *file, int line, const char *check, const char *values, int passed)
{
#ifndef _WIN32
    int display = -1, ack = -1;
    const char *fds = getenv("HJ_DISPLAY");
    if (getenv("HJ_QUIET")) return passed;
    if (fds && sscanf(fds, "%d %d", &display, &ack) == 2) {
        char number[32];
        hj__buf payload = { NULL, 0, 0 }, frame = { NULL, 0, 0 };
        snprintf(number, sizeof number, "%d", line);
        const char *fields[5] = { passed ? "1" : "0", file, number, check, values };
        for (int i = 0; i < 5; i++) hj__put(&payload, fields[i], strlen(fields[i]) + 1); // with its NUL
        snprintf(number, sizeof number, "%zu", payload.size);
        hj__puts(&frame, "check ");
        hj__puts(&frame, number);
        hj__puts(&frame, " -\n");
        hj__put(&frame, payload.data, payload.size);
        hj__write_all(display, frame.data, frame.size); // one write: checks from a program the cell started do not mix in
        free(payload.data);
        free(frame.data);
        return passed;
    }
#endif
    if (!passed) fprintf(stderr, "%s:%d: check failed: %s%s%s\n", file, line, check, *values ? ": " : "", values);
    return passed;
}

// To the kernel as "viewer <length> -\n<type>\n<name>\n<address>"; it does nothing elsewhere.
void hj__viewer(const char *type, const char *name, const void *fn)
{
#ifndef _WIN32
    int display = -1, ack = -1;
    char payload[512], frame[600];
    const char *fds = getenv("HJ_DISPLAY");
    if (getenv("HJ_QUIET") || !fds || sscanf(fds, "%d %d", &display, &ack) != 2) return;
    snprintf(payload, sizeof payload, "%s\n%s\n%zx", type, name, (size_t)fn);
    snprintf(frame, sizeof frame, "viewer %zu -\n%s", strlen(payload), payload);
    hj__write_all(display, frame, strlen(frame));
#else
    (void)type, (void)name, (void)fn;
#endif
}

int hj__check(const char *file, int line, const char *cond, int passed) { return hj__record(file, line, cond, "", passed); }

int hj__check_eq(const char *file, int line, const char *a_text, const char *b_text, hj__value a, hj__value b)
{
    int passed = hj__equal(a, b);
    hj__buf check = { NULL, 0, 0 }, values = { NULL, 0, 0 };
    hj__puts(&check, a_text);
    hj__puts(&check, " == ");
    hj__puts(&check, b_text);
    hj__value_text(&values, a);
    hj__puts(&values, passed ? " == " : " != ");
    hj__value_text(&values, b);
    hj__record(file, line, check.data, values.data, passed);
    free(check.data);
    free(values.data);
    return passed;
}

int hj__check_near(const char *file, int line, const char *a_text, const char *b_text, const char *tol_text,
                   double a, double b, double tol)
{
    double difference = a > b ? a - b : b - a; // NaN when either is
    int passed = difference <= tol;
    char x[32], y[32], d[32], t[32];
    hj__buf check = { NULL, 0, 0 }, values = { NULL, 0, 0 };
    hj__double_text(x, sizeof x, a);
    hj__double_text(y, sizeof y, b);
    if (difference != difference) snprintf(d, sizeof d, "nan");
    else snprintf(d, sizeof d, "%.3g", difference);
    snprintf(t, sizeof t, "%g", tol);
    hj__puts(&check, "|");
    hj__puts(&check, a_text);
    hj__puts(&check, " - ");
    hj__puts(&check, b_text);
    hj__puts(&check, "| <= ");
    hj__puts(&check, tol_text);
    const char *parts[8] = { x, " and ", y, ": difference ", d, passed ? " <= " : " > ", t, "" };
    for (int i = 0; i < 8; i++) hj__puts(&values, parts[i]);
    hj__record(file, line, check.data, values.data, passed);
    free(check.data);
    free(values.data);
    return passed;
}

// The sweep in progress: counts, and the first failed inputs.
jmp_buf hj__sweep_jump;
#define HJ__FAILED_SHOWN 20
static struct {
    int active, in_input, input_failed;
    long passed, skipped, failed;
    char input[256];
    struct { char input[256], contract[512], where[128]; } shown[HJ__FAILED_SHOWN];
} hj__sweep;

static void hj__sweep_finish_input(void)
{
    if (hj__sweep.in_input && !hj__sweep.input_failed) hj__sweep.passed++;
    hj__sweep.in_input = 0;
}

void hj_sweep_begin(void)
{
    memset(&hj__sweep, 0, sizeof hj__sweep);
    hj__sweep.active = 1;
}

int hj__sweep_input(const char *format, ...)
{
    if (!hj__sweep.active) hj_sweep_begin();
    hj__sweep_finish_input();
    va_list args;
    va_start(args, format);
    vsnprintf(hj__sweep.input, sizeof hj__sweep.input, format, args);
    va_end(args);
    hj__sweep.in_input = 1;
    hj__sweep.input_failed = 0;
    return 1;
}

void hj__violated(const char *file, int line, const char *contract, int precondition)
{
    if (hj__sweep.active && hj__sweep.in_input) {
        if (precondition) { // skip the input: back to its HJ_SWEEP
            hj__sweep.skipped++;
            hj__sweep.in_input = 0;
            longjmp(hj__sweep_jump, 1);
        }
        if (!hj__sweep.input_failed) {
            if (hj__sweep.failed < HJ__FAILED_SHOWN) {
                long i = hj__sweep.failed;
                snprintf(hj__sweep.shown[i].input, sizeof hj__sweep.shown[i].input, "%s", hj__sweep.input);
                snprintf(hj__sweep.shown[i].contract, sizeof hj__sweep.shown[i].contract, "%s", contract);
                const char *slash = strrchr(file, '/'); // TinyCC puts the build directory in front
                snprintf(hj__sweep.shown[i].where, sizeof hj__sweep.shown[i].where, "%s:%d", slash ? slash + 1 : file, line);
            }
            hj__sweep.failed++;
            hj__sweep.input_failed = 1;
        }
        return;
    }
    hj__record(file, line, contract, "", 0);
    if (precondition) {
        fflush(stdout);
        fflush(stderr);
        abort();
    }
}

static void hj__html_text(hj__buf *b, const char *s)
{
    for (; *s; s++) {
        if (*s == '<') hj__puts(b, "&lt;");
        else if (*s == '>') hj__puts(b, "&gt;");
        else if (*s == '&') hj__puts(b, "&amp;");
        else hj__put(b, s, 1);
    }
}

void hj__sweep_end(const char *file, int line)
{
    hj__sweep_finish_input();
    hj__sweep.active = 0;
    char counts[128], row[1024];
    snprintf(counts, sizeof counts, "%ld passed, %ld skipped, %ld failed", hj__sweep.passed, hj__sweep.skipped,
             hj__sweep.failed);
    hj__buf plain = { NULL, 0, 0 }, html = { NULL, 0, 0 };
    hj__puts(&plain, "sweep: ");
    hj__puts(&plain, counts);
    hj__puts(&html, "<p><b>sweep</b>: ");
    hj__puts(&html, counts);
    hj__puts(&html, "</p>");
    if (hj__sweep.failed > 0) hj__puts(&html, "<table><tr><th>input</th><th>failed</th><th>where</th></tr>");
    for (long i = 0; i < hj__sweep.failed && i < HJ__FAILED_SHOWN; i++) {
        snprintf(row, sizeof row, "\n  %s: %s (%s)", hj__sweep.shown[i].input, hj__sweep.shown[i].contract, hj__sweep.shown[i].where);
        hj__puts(&plain, row);
        const char *cells[3] = { hj__sweep.shown[i].input, hj__sweep.shown[i].contract, hj__sweep.shown[i].where };
        hj__puts(&html, "<tr>");
        for (int c = 0; c < 3; c++) {
            hj__puts(&html, "<td><code>");
            hj__html_text(&html, cells[c]);
            hj__puts(&html, "</code></td>");
        }
        hj__puts(&html, "</tr>");
    }
    if (hj__sweep.failed > HJ__FAILED_SHOWN) {
        snprintf(row, sizeof row, "\n  ... and %ld more", hj__sweep.failed - HJ__FAILED_SHOWN);
        hj__puts(&plain, row);
    }
    if (hj__sweep.failed > 0) hj__puts(&html, "</table>");
    const char *mimes[2] = { "text/plain", "text/html" };
    const void *items[2] = { plain.data, html.data };
    size_t sizes[2] = { plain.size, html.size };
    hj__show_all(2, mimes, items, sizes);
    hj__record(file, line, "sweep", counts, hj__sweep.failed == 0);
    free(plain.data);
    free(html.data);
}

struct hj_table { char **rows; size_t count, capacity; }; // rows[0]: the column names

hj_table *hj_table_new(const char *columns)
{
    hj_table *t = (hj_table *)calloc(1, sizeof *t);
    if (!t) abort();
    hj_table_add(t, "%s", columns);
    return t;
}

void hj_table_add(hj_table *t, const char *format, ...)
{
    va_list args, again;
    va_start(args, format);
    va_copy(again, args);
    int n = vsnprintf(NULL, 0, format, args);
    char *row = (char *)malloc((size_t)(n < 0 ? 0 : n) + 1);
    if (!row) abort();
    vsnprintf(row, (size_t)(n < 0 ? 0 : n) + 1, format, again);
    va_end(again);
    va_end(args);
    if (t->count == t->capacity) {
        t->capacity = t->capacity ? 2 * t->capacity : 16;
        t->rows = (char **)realloc(t->rows, t->capacity * sizeof *t->rows);
        if (!t->rows) abort();
    }
    t->rows[t->count++] = row;
}

// The cell of row r in column c (a pointer into the row and its length); "" past the row's last tab.
static const char *hj__cell(const hj_table *t, size_t r, size_t c, size_t *length)
{
    const char *s = t->rows[r];
    for (size_t i = 0; i < c && s; i++) {
        s = strchr(s, '\t');
        if (s) s++;
    }
    if (!s) s = "";
    const char *end = strchr(s, '\t');
    *length = end ? (size_t)(end - s) : strlen(s);
    return s;
}

static size_t hj__width(const char *s, size_t length) // characters in UTF-8
{
    size_t w = 0;
    for (size_t i = 0; i < length; i++) w += ((unsigned char)s[i] & 0xC0) != 0x80;
    return w;
}

static int hj__is_number(const char *s, size_t length)
{
    char text[64], *end;
    if (length == 0 || length >= sizeof text) return 0;
    memcpy(text, s, length);
    text[length] = '\0';
    strtod(text, &end);
    return *end == '\0';
}

void hj_table_show(hj_table *t)
{
    size_t columns = 1, length;
    for (size_t r = 0; r < t->count; r++) {
        size_t tabs = 1;
        for (const char *s = t->rows[r]; *s; s++) tabs += *s == '\t';
        if (tabs > columns) columns = tabs;
    }
    size_t *width = (size_t *)calloc(columns, sizeof *width);
    int *right = (int *)calloc(columns, sizeof *right); // a column of numbers, aligned right
    if (!width || !right) abort();
    for (size_t c = 0; c < columns; c++) {
        right[c] = t->count > 1;
        for (size_t r = 0; r < t->count; r++) {
            const char *s = hj__cell(t, r, c, &length);
            if (hj__width(s, length) > width[c]) width[c] = hj__width(s, length);
            if (r > 0 && length > 0 && !hj__is_number(s, length)) right[c] = 0;
        }
    }
    hj__buf plain = { NULL, 0, 0 }, html = { NULL, 0, 0 };
    hj__puts(&html, "<table>");
    for (size_t r = 0; r < t->count; r++) {
        hj__puts(&html, "<tr>");
        for (size_t c = 0; c < columns; c++) {
            const char *s = hj__cell(t, r, c, &length);
            size_t pad = width[c] - hj__width(s, length);
            if (c > 0) hj__puts(&plain, "  ");
            for (size_t i = 0; right[c] && i < pad; i++) hj__puts(&plain, " ");
            hj__put(&plain, s, length);
            for (size_t i = 0; !right[c] && c + 1 < columns && i < pad; i++) hj__puts(&plain, " ");
            char *text = (char *)malloc(length + 1);
            if (!text) abort();
            memcpy(text, s, length);
            text[length] = '\0';
            hj__puts(&html, r == 0 ? "<th" : "<td");
            hj__puts(&html, right[c] ? " style=\"text-align: right\">" : " style=\"text-align: left\">");
            hj__html_text(&html, text);
            hj__puts(&html, r == 0 ? "</th>" : "</td>");
            free(text);
        }
        hj__puts(&html, "</tr>");
        while (plain.size > 0 && plain.data[plain.size - 1] == ' ') plain.size--; // a short row's empty cells
        hj__puts(&plain, "\n");
        if (r == 0) { // a rule under the column names
            for (size_t c = 0; c < columns; c++) {
                if (c > 0) hj__puts(&plain, "  ");
                for (size_t i = 0; i < width[c]; i++) hj__puts(&plain, "-");
            }
            hj__puts(&plain, "\n");
        }
    }
    hj__puts(&html, "</table>");
    if (plain.size > 0) plain.data[--plain.size] = '\0'; // hj__show_all adds the last newline in an application
    const char *mimes[2] = { "text/plain", "text/html" };
    const void *items[2] = { plain.data, html.data };
    size_t sizes[2] = { plain.size, html.size };
    hj__show_all(2, mimes, items, sizes);
    free(plain.data);
    free(html.data);
    free(width);
    free(right);
    for (size_t r = 0; r < t->count; r++) free(t->rows[r]);
    free(t->rows);
    free(t);
}

#endif // HJ_IMPLEMENTATION
