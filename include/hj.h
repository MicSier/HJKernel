// hj.h: rich output from C for HJKernel notebooks: Markdown, LaTeX, HTML, SVG, or any MIME type.
// A single header whose functions are all static, so any cell may include it; HJKernel's cell builds
// find it without a -I flag.
//
//     hj_markdown("# Results\n*italic* and **bold**");
//     hj_latex("$$\\int_0^1 x^2\\,dx = \\frac{1}{3}$$");
//     hj_svg("<svg ...>...</svg>");
//     hj_display("application/json", "{\"a\": 1}", 8);
//
// In a notebook each call shows one item under the cell, in order with printf() output. Elsewhere, in an
// application build or a program cell, each item goes to a new file hj_out/<n>.<ext> and its path is printed;
// hj_text() prints its text instead.
//
// Inside the kernel, the host passes two file descriptors in HJ_DISPLAY="<display> <ack>". An item goes
// to the first as a frame "display <length> <token>\n<JSON>", the JSON being the content of Jupyter's
// display_data message; the kernel answers "<token>\n" on the second once the notebook has it, and only
// then does the cell go on. Programs a cell starts inherit both, so their items show under the cell too.
// Show items from one thread at a time.
#ifndef HJ_H
#define HJ_H

#include <stddef.h>

static inline void hj_display(const char *mime, const void *data, size_t size); // the data of one MIME type
static inline void hj_text(const char *text);         // text/plain
static inline void hj_markdown(const char *markdown); // text/markdown
static inline void hj_latex(const char *latex);       // text/latex, typeset by MathJax: "$...$" or "$$...$$"
static inline void hj_html(const char *html);         // text/html
static inline void hj_svg(const char *svg);           // image/svg+xml

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#  include <direct.h>
#  define hj__mkdir(path) _mkdir(path)
#else
#  include <sys/stat.h>
#  include <unistd.h>
#  define hj__mkdir(path) mkdir(path, 0777)
#endif

typedef struct { char *data; size_t size, capacity; } hj__buf;

static inline void hj__put(hj__buf *b, const void *data, size_t size)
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

static inline void hj__puts(hj__buf *b, const char *s) { hj__put(b, s, strlen(s)); }

// A JSON string with the bytes as they are, only quotes, backslashes and control characters escaped.
static inline void hj__string(hj__buf *b, const char *s, size_t size)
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

static inline void hj__base64(hj__buf *b, const unsigned char *p, size_t size)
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
static inline int hj__is_json(const char *mime)
{
    size_t n = strlen(mime);
    return strcmp(mime, "application/json") == 0 || (n > 5 && strcmp(mime + n - 5, "+json") == 0);
}

static inline int hj__is_text(const char *mime)
{
    size_t n = strlen(mime);
    return strncmp(mime, "text/", 5) == 0 || strcmp(mime, "application/javascript") == 0 || (n > 4 && strcmp(mime + n - 4, "+xml") == 0);
}

static inline void hj__write_all(int fd, const char *data, size_t size)
{
#ifndef _WIN32
    while (size > 0) {
        ssize_t n = write(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        data += n;
        size -= (size_t)n;
    }
#else
    (void)fd; (void)data; (void)size;
#endif
}

// Sends the display_data content to the notebook and waits until it is shown; 0 outside the kernel.
static inline int hj__send(const char *json, size_t size)
{
#ifndef _WIN32
    int display = -1, ack = -1;
    const char *fds = getenv("HJ_DISPLAY");
    if (!fds || sscanf(fds, "%d %d", &display, &ack) != 2) return 0;
    // Each cell runs in a new process, and each cell's library has its own count: a token names all three.
    static unsigned long count = 0;
    char header[128], token[80], line[80];
    count++;
    snprintf(token, sizeof token, "%ld.%p.%lu", (long)getpid(), (void *)&count, count);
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

// Outside the kernel: the item as a new file hj_out/<n>.<ext>, the first number not yet used.
static inline void hj__to_file(const char *mime, const void *data, size_t size)
{
    const char *ext = strcmp(mime, "text/markdown") == 0 ? ".md" : strcmp(mime, "text/latex") == 0 ? ".tex"
                    : strcmp(mime, "text/html") == 0 ? ".html" : strcmp(mime, "image/svg+xml") == 0 ? ".svg"
                    : strcmp(mime, "image/png") == 0 ? ".png" : hj__is_json(mime) ? ".json"
                    : hj__is_text(mime) ? ".txt" : ".bin";
    char path[64];
    hj__mkdir("hj_out");
    for (unsigned n = 1;; n++) {
        snprintf(path, sizeof path, "hj_out/%u%s", n, ext);
        FILE *f = fopen(path, "rb");
        if (!f) break;
        fclose(f);
    }
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "hj.h: cannot write %s\n", path); return; }
    fwrite(data, 1, size, f);
    fclose(f);
    printf("%s\n", path);
}

// One item: data of one MIME type, and text/plain beside it when plain is not NULL.
static inline void hj__show(const char *mime, const void *data, size_t size, const char *plain)
{
    hj__buf b = { NULL, 0, 0 };
    hj__puts(&b, "{\"data\": {");
    hj__string(&b, mime, strlen(mime));
    hj__puts(&b, ": ");
    if (hj__is_json(mime)) hj__put(&b, data, size);
    else if (hj__is_text(mime)) hj__string(&b, (const char *)data, size);
    else hj__base64(&b, (const unsigned char *)data, size);
    if (plain) {
        hj__puts(&b, ", \"text/plain\": ");
        hj__string(&b, plain, strlen(plain));
    }
    hj__puts(&b, "}, \"metadata\": {}}");
    if (!hj__send(b.data, b.size)) hj__to_file(mime, data, size);
    free(b.data);
}

static inline void hj_display(const char *mime, const void *data, size_t size) { hj__show(mime, data, size, NULL); }
static inline void hj_markdown(const char *markdown) { hj__show("text/markdown", markdown, strlen(markdown), markdown); }
static inline void hj_latex(const char *latex) { hj__show("text/latex", latex, strlen(latex), latex); }
static inline void hj_html(const char *html) { hj__show("text/html", html, strlen(html), NULL); }
static inline void hj_svg(const char *svg) { hj__show("image/svg+xml", svg, strlen(svg), NULL); }

static inline void hj_text(const char *text)
{
    hj__buf b = { NULL, 0, 0 };
    hj__puts(&b, "{\"data\": {\"text/plain\": ");
    hj__string(&b, text, strlen(text));
    hj__puts(&b, "}, \"metadata\": {}}");
    if (!hj__send(b.data, b.size)) printf("%s\n", text);
    free(b.data);
}

#endif // HJ_H
