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
//   test "<from>\n<library path>\n<function>\n<times>\n<copies>"
//                                               ->  ok "<load ms> <min ms> <median ms> <max ms> <result>",
//                                                   back "<how>" or error "<message>"
//   keep "<name>"                               ->  ok "" or error "<message>"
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
// test runs a cell in a copy of the host that ends with it, times times, each in a new copy: the copy loads
// the library and applies copies (none: the cell sees its globals as initialized, as a test cell does), and
// nothing it does reaches the host, whether it returns, crashes or calls exit(). Only the first run shows
// output: the others write to /dev/null, with HJ_QUIET set so that include/hj.h drops their items and
// checks. back "<how>" says how a run that did not return ended. With <from> a name given to keep, the
// copies are of the state keep saved under it instead (copies then refer to that state's library).
//
// keep saves the host's state under a name: the host forks, and the child sleeps until a test from that
// name arrives on its own pipe, which it then runs as above. A name kept again ends the older copy. The
// copies end when no host process is left to send them anything.
//
// stdout is line-buffered, so the notebook sees each line while the cell is still running. Interrupts
// (SIGINT) are ignored except while a cell runs.
#define _GNU_SOURCE // dladdr
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#ifdef __linux__
#  include <sys/uio.h>
#endif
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
// The states keep saved: the write end of each one's pipe, and its process.
#define KEPT 64
static struct { char name[64]; int fd; pid_t pid; } kept[KEPT];
static int kept_count;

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

// Reads a command from fd; NULL when the other end is gone. Unbuffered, so a checkpoint that takes over
// never holds input that was meant for its child.
static char *read_command(int fd, char tag[32])
{
    char header[64];
    size_t n = 0, length;
    while (n < sizeof header - 1 && read(fd, &header[n], 1) == 1 && header[n] != '\n') n++;
    header[n] = '\0';
    if (sscanf(header, "%31s %zu", tag, &length) != 2) return NULL;
    char *payload = malloc(length + 1);
    for (size_t done = 0; payload && done < length;) {
        ssize_t r = read(fd, payload + done, length - done);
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

// Where the library holding symbol is loaded, which the copied offsets are relative to. dladdr rather than
// dlinfo(RTLD_DI_LINKMAP), which glibc has and Android's bionic (Termux) does not; for a library built with
// -shared, whose first segment starts at address 0, dli_fbase equals the link map's l_addr.
static char *load_base(void *symbol)
{
#ifdef __linux__
    Dl_info info;
    if (dladdr(symbol, &info)) return (char *)info.dli_fbase;
#else
    (void)symbol;
#endif
    return NULL;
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
    char *base = load_base((void *)cell);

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

static int by_value(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

// "<library>\n<function>\n<times>\n<copies>": runs the cell in copies of this process (see test above).
static void run_copies(char *payload)
{
    char *function = strchr(payload, '\n'), *count = function ? strchr(function + 1, '\n') : NULL;
    char *copies = count ? strchr(count + 1, '\n') : NULL;
    int times = count ? atoi(count + 1) : 0, n = threads();
    if (!copies || times < 1) {
        answer("error", "hjhost: malformed test command");
        return;
    }
    *function++ = '\0';
    *count = '\0';
    *copies++ = '\0';
    if (n > 1) { // the copy would have only the forking thread, and maybe a lock another one held
        answer("error", "the host has %d threads, so a cell cannot run in a copy of it", n);
        return;
    }
    double *runs = malloc((size_t)times * sizeof *runs), load_ms = 0;
    for (int k = 0; k < times; k++) {
        memset(report, 0, sizeof *report);
        double start = now_ms();
        pid_t child = fork();
        if (child < 0) {
            answer("error", "fork failed (%s)", strerror(errno));
            free(runs);
            return;
        }
        if (child == 0) {
            if (k > 0) { // only the first run shows anything
                int null = open("/dev/null", O_WRONLY);
                dup2(null, 1);
                dup2(null, 2);
                setenv("HJ_QUIET", "1", 1);
            }
            void *lib = dlopen(payload, RTLD_NOW | RTLD_LOCAL);
            int (*cell)(void) = lib ? (int (*)(void))dlsym(lib, function) : NULL;
            if (!cell) {
                snprintf(report->error, sizeof report->error, "%s", dlerror());
                _exit(0);
            }
            char *base = load_base((void *)cell);
            size_t from, to, size;
            int used;
            while (current && base && sscanf(copies, "%zx %zx %zx%n", &from, &to, &size, &used) == 3) {
                memcpy(base + to, current + from, size);
                copies += used;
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
        if (report->error[0])               answer("error", "%s", report->error);
        else if (!report->returned && WIFSIGNALED(status)) answer("back", "signal %d", WTERMSIG(status));
        else if (!report->returned)         answer("back", "exit %d", WEXITSTATUS(status));
        if (report->error[0] || !report->returned) {
            free(runs);
            return;
        }
        if (k == 0) load_ms = report->load_ms;
        runs[k] = report->run_ms;
    }
    qsort(runs, (size_t)times, sizeof *runs, by_value);
    answer("ok", "%.3f %.3f %.3f %.3f %d", load_ms, runs[0], runs[times / 2], runs[times - 1], report->result);
    free(runs);
}

static int find_kept(const char *name)
{
    for (int i = 0; i < kept_count; i++)
        if (strcmp(kept[i].name, name) == 0) return i;
    return -1;
}

// "<from>\n<rest for run_copies>": in copies of the host, or of the state kept under from.
static void test(char *payload)
{
    char *rest = strchr(payload, '\n');
    if (!rest) {
        answer("error", "hjhost: malformed test command");
        return;
    }
    *rest++ = '\0';
    if (!*payload) {
        run_copies(rest);
        return;
    }
    int i = find_kept(payload);
    char header[64];
    int h = snprintf(header, sizeof header, "test %zu\n", strlen(rest));
    signal(SIGPIPE, SIG_IGN); // a kept state that has ended must not end the host too
    bool sent = i >= 0 && write(kept[i].fd, header, (size_t)h) == h && write(kept[i].fd, rest, strlen(rest)) == (ssize_t)strlen(rest);
    signal(SIGPIPE, SIG_DFL);
    if (!sent) answer("error", "no state is kept under %s", payload); // else the kept state answers
}

// A kept state: runs tests from its pipe until no host process is left to send any.
static void serve(int requests)
{
    char tag[32], *payload;
    kept_count = 0; // the pipes to other kept states are the host's, not ours
    while ((payload = read_command(requests, tag))) {
        if (strcmp(tag, "test") == 0) run_copies(payload);
        free(payload);
    }
    _exit(0);
}

static void keep(char *name)
{
    int fds[2], i = find_kept(name);
    if (strlen(name) >= sizeof kept[0].name || (i < 0 && kept_count == KEPT)) {
        answer("error", "cannot keep a state named %s", name);
        return;
    }
    if (pipe(fds) != 0) {
        answer("error", "pipe failed (%s)", strerror(errno));
        return;
    }
    fcntl(fds[0], F_SETFD, FD_CLOEXEC); // programs a cell starts must not keep them open
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    pid_t pid = fork();
    if (pid < 0) {
        answer("error", "fork failed (%s)", strerror(errno));
        close(fds[0]);
        close(fds[1]);
        return;
    }
    if (pid == 0) {
        close(fds[1]);
        for (int k = 0; k < kept_count; k++) close(kept[k].fd);
        serve(fds[0]);
    }
    close(fds[0]);
    if (i >= 0) {
        kill(kept[i].pid, SIGKILL);
        close(kept[i].fd);
    } else {
        i = kept_count++;
    }
    snprintf(kept[i].name, sizeof kept[i].name, "%s", name);
    kept[i].fd = fds[1];
    kept[i].pid = pid;
    answer("ok", "");
}

// "<r|a> <address> <size>" lines, addresses in hex: r relative to the library holding the globals, a absolute.
// Answers a line per request, the bytes in hex, or "-" where they cannot be read: nothing here can crash on a
// bad address, since the bytes come through the kernel (process_vm_readv) rather than a pointer.
static void read_memory(char *payload)
{
    char kind, *frame = NULL;
    size_t address, size, used = 0, capacity = 0;
    int k;
    for (char *p = payload; sscanf(p, " %c %zx %zu%n", &kind, &address, &size, &k) == 3; p += k) {
        if (size > 65536) size = 65536;
        unsigned char *bytes = malloc(size ? size : 1);
        bool ok = bytes && (kind == 'a' || current);
#ifdef __linux__
        struct iovec local = { bytes, size }, remote = { kind == 'r' ? current + address : (char *)address, size };
        ok = ok && process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)size;
#else
        ok = ok && kind == 'r';
        if (ok) memcpy(bytes, current + address, size);
#endif
        if (used + 2 * size + 3 > capacity) {
            capacity = 2 * (used + 2 * size + 3);
            frame = realloc(frame, capacity);
            if (!frame) exit(1);
        }
        if (ok) for (size_t i = 0; i < size; i++) used += (size_t)sprintf(frame + used, "%02x", bytes[i]);
        else frame[used++] = '-';
        frame[used++] = '\n';
        free(bytes);
    }
    char header[64];
    int h = snprintf(header, sizeof header, "ok %zu\n", used);
    if (write(ANSWERS, header, (size_t)h) != h || (used && write(ANSWERS, frame, used) != (ssize_t)used)) exit(1);
    free(frame);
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
    while ((payload = read_command(COMMANDS, tag))) {
        if (strcmp(tag, "run") == 0) run(payload);
        else if (strcmp(tag, "use") == 0) use(payload);
        else if (strcmp(tag, "test") == 0) test(payload);
        else if (strcmp(tag, "keep") == 0) keep(payload);
        else if (strcmp(tag, "read") == 0) read_memory(payload);
        else if (strcmp(tag, "undo") == 0 && chain->count == 0) answer("error", "nothing to undo");
        else if (strcmp(tag, "undo") == 0) _exit(0); // the newest checkpoint takes over and answers
        free(payload);
    }
    return 0; // ckernel closed the commands pipe
}
