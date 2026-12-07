// Runs statement cells for ckernel in one long-lived process: loads the cell's shared library, calls
// its function, and reports back. ckernel starts it with these file descriptors:
//
//   0  /dev/null              3  commands from ckernel
//   1  the cell's stdout      4  answers to ckernel
//   2  the cell's stderr
//
// Commands and answers are frames as in the README, "<tag> <length>\n<payload>":
//
//   run "<library path>\n<function>\n<copies>"   ->   ok "<load ms> <run ms> <result>"   or   error "<message>"
//
// The function has the type int f(void); ckernel reports a result other than 0 like a program's exit
// code. Each line of copies, "<from> <to> <size>" in hex, copies a global from the library loaded
// before (at offset from) into the new one (at offset to) before the function runs: that is how
// globals keep their values from cell to cell. Libraries are never unloaded, so pointers into an older
// one's code or data stay valid. "error" means the library did not load and the previous one stays.
//
// stdout is line-buffered, so the notebook sees each line while the cell is still running. When a cell
// crashes, is interrupted or calls exit(), the host dies with it and ckernel starts a new one.
#define _GNU_SOURCE // dlinfo
#include <dlfcn.h>
#ifdef __linux__
#  include <link.h>
#endif
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define COMMANDS 3
#define ANSWERS 4

static char *current; // load address of the library loaded last, which holds the globals' values

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void answer(const char *tag, const char *fmt, ...)
{
    char payload[4096], frame[4200];
    va_list args;
    va_start(args, fmt);
    vsnprintf(payload, sizeof payload, fmt, args);
    va_end(args);
    int n = snprintf(frame, sizeof frame, "%s %zu\n%s", tag, strlen(payload), payload);
    if (write(ANSWERS, frame, (size_t)n) != n) exit(1); // ckernel is gone
}

static void run(char *payload)
{
    char *function = strchr(payload, '\n'), *copies = function ? strchr(function + 1, '\n') : NULL;
    if (!copies) {
        answer("error", "hjhost: malformed run command");
        return;
    }
    *function++ = '\0';
    *copies++ = '\0';

    double start = now_ms();
    void *lib = dlopen(payload, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        answer("error", "%s", dlerror());
        return;
    }
    int (*cell)(void) = (int (*)(void))dlsym(lib, function);
    if (!cell) {
        answer("error", "%s", dlerror());
        dlclose(lib);
        return;
    }
    char *base = NULL;
#ifdef __linux__
    struct link_map *map;
    if (dlinfo(lib, RTLD_DI_LINKMAP, &map) == 0) base = (char *)map->l_addr;
#endif
    size_t from, to, size;
    int n;
    while (current && base && sscanf(copies, "%zx %zx %zx%n", &from, &to, &size, &n) == 3) {
        memcpy(base + to, current + from, size);
        copies += n;
    }
    current = base;

    double loaded = now_ms();
    int result = cell();
    double done = now_ms();
    fflush(stdout);
    fflush(stderr);
    answer("ok", "%.3f %.3f %d", loaded - start, done - loaded, result);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    FILE *commands = fdopen(COMMANDS, "r");
    if (!commands) return 1;

    char tag[32];
    size_t n;
    while (fscanf(commands, "%31s %zu", tag, &n) == 2 && fgetc(commands) == '\n') {
        char *payload = malloc(n + 1);
        if (!payload || fread(payload, 1, n, commands) != n) return 1;
        payload[n] = '\0';
        if (strcmp(tag, "run") == 0) run(payload);
        free(payload);
    }
    return 0; // ckernel closed the commands pipe
}
