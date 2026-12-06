// Runs statement cells for ckernel in one long-lived process: loads the cell's shared library, calls
// its function, and reports back. ckernel starts it with these file descriptors:
//
//   0  /dev/null              3  commands from ckernel
//   1  the cell's stdout      4  answers to ckernel
//   2  the cell's stderr
//
// Commands and answers are frames as in the README, "<tag> <length>\n<payload>":
//
//   run "<library path>\n<function>"   ->   ok "<load ms> <run ms>"   or   error "<message>"
//
// The function has the type int f(void); a result other than 0 is reported like a program's exit code.
// stdout is line-buffered, so the notebook sees each line while the cell is still running. When a cell
// crashes, is interrupted or calls exit(), the host dies with it and ckernel starts a new one.
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define COMMANDS 3
#define ANSWERS 4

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
    char *function = strchr(payload, '\n');
    if (!function) {
        answer("error", "hjhost: malformed run command");
        return;
    }
    *function++ = '\0';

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
    double loaded = now_ms();
    int code = cell();
    double done = now_ms();
    fflush(stdout);
    fflush(stderr);
    dlclose(lib);
    if (code != 0) answer("error", "cell exited with exit code %d", code);
    else           answer("ok", "%.3f %.3f", loaded - start, done - loaded);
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
