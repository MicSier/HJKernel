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
// Inside the kernel, the host passes two file descriptors in HJ_DISPLAY="<display> <ack>". An item goes
// to the first as a frame "display <length> <token>\n<JSON>", the JSON being the content of Jupyter's
// display_data message; the kernel answers "<token>\n" on the second once the notebook has it, and only
// then does the cell go on. Programs a cell starts inherit both, so their items show under the cell too.
// Show items from one thread at a time.
#ifndef HJ_H
#define HJ_H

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

#ifdef __cplusplus
}
#endif

#endif // HJ_H

#if defined(HJ_IMPLEMENTATION) && !defined(HJ_IMPLEMENTED)
#define HJ_IMPLEMENTED

#include <errno.h>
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
static int hj__send(const char *json, size_t size)
{
#ifndef _WIN32
    int display = -1, ack = -1;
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

#endif // HJ_IMPLEMENTATION
