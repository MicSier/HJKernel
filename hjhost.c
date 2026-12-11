// Runs statement cells for ckernel in one long-lived process: loads the cell's shared library, calls
// its function, and reports back. ckernel starts it with these file descriptors:
//
//   0  /dev/null              3  commands from ckernel
//   1  the cell's stdout      4  answers to ckernel
//   2  the cell's stderr      5, 6  for include/hj.h: display frames to ckernel, and their acknowledgements
//
// Commands and answers are frames as in the README, "<tag> <length>\n<payload>":
//
//   run "<library path>\n<function>\n<copies>"  ->  ok "<load ms> <fork ms> <run ms> <result> <checkpoints> <dropped>",
//                                                   error "<message>", back "<how>" or ended "<how>"
//   undo ""                                     ->  back "exit 0" or error "<message>"
//   use "<library>\n<library>\n..."             ->  ok "" or error "<message>"
//   test "<library path>\n<function>"           ->  ok "<load ms> <run ms> <result>", back "<how>" or error "<message>"
//
// The function has the type int f(void); ckernel reports a result other than 0 like a program's exit
// code. Each line of copies, "<from> <to> <size>" in hex, copies a global from the library loaded
// before (at offset from) into the new one (at offset to) before the function runs: that is how
// globals keep their values from cell to cell. Libraries are never unloaded, so pointers into an older
// one's code or data stay valid. "error" means the library did not load and the previous one stays.
//
// Checkpoints: before each cell the host forks. The child runs the cell and, if the cell returns,
// becomes the host; the parent sleeps as a checkpoint of the state before the cell. The last three are
// kept: the cell that makes a fourth ends the oldest, and <dropped> is its process id (else 0) for ckernel
// to reap. Its parent, an older checkpoint, ended before it, so by then it is ckernel's child. When a process
// running a cell ends (a crash, an interrupt, exit()), the checkpoint above it takes over and answers
// back "signal <n>" or "exit <n>": everything is as before the cell. undo ends the host,
// and the newest checkpoint takes over the same way. A host with more than one thread cannot fork safely
// (the child would have only the forking thread), so it drops its checkpoints and runs cells itself; if
// one of those ends it, its parent answers ended "<how>" and ckernel starts a new host.
//
// use comes first, before any cell: it loads the libraries of the notebook's //%use: lines for good, with
// their symbols visible to every library loaded after them.
//
// test runs a test cell in a copy of the host that ends with it: the copy loads the library, so the
// test sees its globals as initialized, and nothing it does reaches the host, whether it returns, crashes
// or calls exit(). back "<how>" says how a test that did not return ended.
//
// stdout is line-buffered, so the notebook sees each line while the cell is still running. Interrupts
// (SIGINT) are ignored except while a cell runs.
#define _GNU_SOURCE // dlinfo
#include <dlfcn.h>
#ifdef __linux__
#  include <link.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define COMMANDS 3
#define ANSWERS 4
#define KEEP 3 // checkpoints

// Shared by all host processes: the process that is the host, and the checkpoints, the newest last.
static struct { pid_t host, checkpoints[KEEP + 1]; int count; } *chain;
static char *current; // load address of the library loaded last, which holds the globals' values
static pid_t dropped; // the checkpoint commit() ended, 0 if none
// What the copy that ran a test tells the host (shared memory).
static struct { int returned, result; double load_ms, run_ms; char error[1024]; } *report;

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

// Reads a command; NULL when ckernel is gone. Unbuffered, so a checkpoint that takes over never holds
// input that was meant for its child.
static char *read_command(char tag[32])
{
    char header[64];
    size_t n = 0, length;
    while (n < sizeof header - 1 && read(COMMANDS, &header[n], 1) == 1 && header[n] != '\n') n++;
    header[n] = '\0';
    if (sscanf(header, "%31s %zu", tag, &length) != 2) return NULL;
    char *payload = malloc(length + 1);
    for (size_t done = 0; payload && done < length;) {
        ssize_t r = read(COMMANDS, payload + done, length - done);
        if (r <= 0) { free(payload); return NULL; }
        done += (size_t)r;
    }
    if (payload) payload[length] = '\0';
    return payload;
}

static int threads(void) // 1 where there is no /proc
{
    int n = 1;
    char line[256];
    FILE *f = fopen("/proc/self/status", "r");
    while (f && fgets(line, sizeof line, f) && sscanf(line, "Threads: %d", &n) != 1) {}
    if (f) fclose(f);
    return n;
}

// The parent's side of a fork: sleeps until the child ends. Returns as the host when this process is the
// checkpoint of the state the child started from; otherwise exits.
static void checkpoint(pid_t child)
{
    int status;
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR) _exit(1);
    pid_t me = getpid();
    if (chain->host != me && chain->host != child) _exit(0); // the child was a dropped checkpoint
    char how[32];
    if (WIFSIGNALED(status)) snprintf(how, sizeof how, "signal %d", WTERMSIG(status));
    else                     snprintf(how, sizeof how, "exit %d", WEXITSTATUS(status));
    if (chain->count > 0 && chain->checkpoints[chain->count - 1] == me) {
        chain->count--; // the child had finished its cell, and ended later (or undid it)
    } else if (chain->host == child) { // the child ran its cells without checkpoints (threads)
        answer("ended", "%s", how);
        _exit(0);
    }
    chain->host = me;
    answer("back", "%s", how);
}

// The cell returned in the child: the child is the host now, and parent its newest checkpoint.
static void commit(pid_t parent)
{
    chain->checkpoints[chain->count++] = parent;
    if (chain->count > KEEP) {
        dropped = chain->checkpoints[0];
        kill(dropped, SIGKILL);
        memmove(chain->checkpoints, chain->checkpoints + 1, KEEP * sizeof(pid_t));
        chain->count = KEEP;
    }
    chain->host = getpid();
}

// The cell runs without a checkpoint: the older ones no longer hold the state before the last cell, so
// they go, except the parent, which stays to report how this process ends.
static void drop_checkpoints(const char *why)
{
    static int told;
    if (chain->count > 0 || !told)
        fprintf(stderr, "note: %s, so this cell runs without a checkpoint: if it crashes, the globals start "
                        "again, and //%%undo cannot go back before it\n", why);
    told = 1;
    for (int i = 0; i < chain->count; i++)
        if (chain->checkpoints[i] != getppid()) kill(chain->checkpoints[i], SIGKILL);
    chain->count = 0;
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

    double loaded = now_ms();
    pid_t parent = getpid(), child = -1;
    int n = threads();
    char why[128];
    if (n == 1 && (child = fork()) > 0) {
        checkpoint(child);
        return;
    }
    double forked = now_ms();
    if (child < 0) {
        if (n > 1) snprintf(why, sizeof why, "the host has %d threads", n);
        else       snprintf(why, sizeof why, "fork failed (%s)", strerror(errno));
        drop_checkpoints(why);
    }

    size_t from, to, size;
    int k;
    while (current && base && sscanf(copies, "%zx %zx %zx%n", &from, &to, &size, &k) == 3) {
        memcpy(base + to, current + from, size);
        copies += k;
    }
    current = base;

    signal(SIGINT, SIG_DFL);
    int result = cell();
    signal(SIGINT, SIG_IGN);
    double done = now_ms();
    fflush(stdout);
    fflush(stderr);
    dropped = 0;
    if (child == 0) commit(parent);
    answer("ok", "%.3f %.3f %.3f %d %d %d", loaded - start, child == 0 ? forked - loaded : -1.0, done - forked, result,
           chain->count, (int)dropped);
}

static void test(char *payload)
{
    char *function = strchr(payload, '\n');
    int n = threads();
    if (!function) {
        answer("error", "hjhost: malformed test command");
        return;
    }
    *function++ = '\0';
    if (n > 1) { // the copy would have only the forking thread, and maybe a lock another one held
        answer("error", "the host has %d threads, so a test cannot run in a copy of it", n);
        return;
    }
    memset(report, 0, sizeof *report);
    double start = now_ms();
    pid_t child = fork();
    if (child < 0) {
        answer("error", "fork failed (%s)", strerror(errno));
        return;
    }
    if (child == 0) {
        void *lib = dlopen(payload, RTLD_NOW | RTLD_LOCAL);
        int (*cell)(void) = lib ? (int (*)(void))dlsym(lib, function) : NULL;
        if (!cell) {
            snprintf(report->error, sizeof report->error, "%s", dlerror());
            _exit(0);
        }
        double loaded = now_ms();
        signal(SIGINT, SIG_DFL);
        report->result = cell();
        report->run_ms = now_ms() - loaded;
        report->load_ms = loaded - start;
        fflush(stdout);
        fflush(stderr);
        report->returned = 1;
        _exit(0);
    }
    int status;
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR) _exit(1);
    if (report->error[0])          answer("error", "%s", report->error);
    else if (report->returned)     answer("ok", "%.3f %.3f %d", report->load_ms, report->run_ms, report->result);
    else if (WIFSIGNALED(status))  answer("back", "signal %d", WTERMSIG(status));
    else                           answer("back", "exit %d", WEXITSTATUS(status));
}

static void use(char *libraries)
{
    for (char *path = strtok(libraries, "\n"); path; path = strtok(NULL, "\n"))
        if (!dlopen(path, RTLD_NOW | RTLD_GLOBAL)) {
            answer("error", "%s", dlerror());
            return;
        }
    answer("ok", "");
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGINT, SIG_IGN); // see run()
    fcntl(COMMANDS, F_SETFD, FD_CLOEXEC); // programs a cell starts must not keep the pipes open
    fcntl(ANSWERS, F_SETFD, FD_CLOEXEC);
    chain = mmap(NULL, sizeof *chain, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    report = mmap(NULL, sizeof *report, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (chain == MAP_FAILED || report == MAP_FAILED) return 1;
    chain->host = getpid();

    char tag[32], *payload;
    while ((payload = read_command(tag))) {
        if (strcmp(tag, "run") == 0) run(payload);
        else if (strcmp(tag, "use") == 0) use(payload);
        else if (strcmp(tag, "test") == 0) test(payload);
        else if (strcmp(tag, "undo") == 0 && chain->count == 0) answer("error", "nothing to undo");
        else if (strcmp(tag, "undo") == 0) _exit(0); // the newest checkpoint takes over and answers
        free(payload);
    }
    return 0; // ckernel closed the commands pipe
}
