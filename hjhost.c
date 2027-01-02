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
//   use "<library>\n=<spec>\t<library>\n..."    ->  ok "" or error "<message>"
//   reload "<spec>\n<library>\nfrom <library>\n<copies>from ..."
//                                               ->  ok "" or error "<message>"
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
// use comes first, before any cell: it loads the libraries of the notebook's //%use: lines for good. The symbols of
// plain ones are visible to every library loaded after them. Those after "=<spec>\t" are built from a header that
// may change: a cell finds them through its own list of libraries, so the one it was linked with counts.
//
// reload loads a newer build of such a library, and copies the globals over from the build this process used last, by
// the copies after that one's "from" line (from -1: a global to start again). A global that still has the value it was
// loaded with is not copied: the new build's initializer counts. A process that has the library already does nothing,
// so ckernel sends it before every cell: after an undo, the host is a process from before the change.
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
//
// read and view tell ckernel about the globals between cells: read copies bytes out (read_memory()), view calls a
// notebook function on a value in a copy of the host (view()), so that nothing it does stays.
#define _GNU_SOURCE // dladdr
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#ifdef __linux__
#  include <link.h>
#endif
#include <poll.h>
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
static void *current_lib; // its handle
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
    current_lib = lib;

    answer("running", "%d %zx", (int)getpid(), (size_t)base); // not the answer yet: for //%watch:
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

static void answer_ok(const char *payload, size_t size) // of any size, unlike answer()
{
    char header[64];
    int h = snprintf(header, sizeof header, "ok %zu\n", size);
    if (write(ANSWERS, header, (size_t)h) != h) exit(1);
    for (size_t done = 0; done < size;) {
        ssize_t n = write(ANSWERS, payload + done, size - done);
        if (n <= 0) exit(1);
        done += (size_t)n;
    }
}

// "<r|a|s> <address> <size>" lines, addresses in hex: r relative to the library holding the globals, a absolute,
// s absolute too, but for a string: as many of the bytes as there are to read.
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
        char *from = kind == 'r' ? current + address : (char *)address;
        size_t page = 4096 - (size_t)from % 4096, first = size < page ? size : page; // a string may end its last page
        struct iovec local = { bytes, size }, remote[2] = { { from, first }, { from + first, size - first } };
        ssize_t got = ok ? process_vm_readv(getpid(), &local, 1, remote, size > first ? 2 : 1, 0) : -1;
        if (kind == 's' && got > 0) size = (size_t)got;
        ok = got == (ssize_t)size;
#else
        ok = ok && kind == 'r'; // no safe way to read elsewhere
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
    answer_ok(frame, used);
    free(frame);
}

// The copy of the host that calls viewers: kept from one view to the next, until any command that is not a view
// or a read. ask: function and value addresses to it; tell: the texts back.
static struct { pid_t pid; int ask, tell; } viewer;

static void end_viewer(void)
{
    if (!viewer.pid) return;
    kill(viewer.pid, SIGKILL);
    close(viewer.ask);
    close(viewer.tell);
    while (waitpid(viewer.pid, NULL, 0) < 0 && errno == EINTR) {}
    viewer.pid = 0;
}

static bool start_viewer(void)
{
    int ask[2], tell[2];
    if (pipe2(ask, O_CLOEXEC) != 0) return false;
    if (pipe2(tell, O_CLOEXEC) != 0) {
        close(ask[0]), close(ask[1]);
        return false;
    }
    viewer.pid = fork();
    if (viewer.pid == 0) {
        void *call[2];
        int null = open("/dev/null", O_RDWR);
        dup2(null, 0), dup2(null, 1), dup2(null, 2);
        close(ask[1]), close(tell[0]);
        close(COMMANDS), close(ANSWERS);
        setenv("HJ_QUIET", "1", 1);
        signal(SIGINT, SIG_DFL);
        while (read(ask[0], call, sizeof call) == sizeof call) {
            const char *text = ((const char *(*)(const void *))call[0])(call[1]);
            size_t size = text ? strlen(text) : 0;
            if (write(tell[1], &size, sizeof size) != sizeof size) break;
            for (size_t done = 0; done < size;) {
                ssize_t n = write(tell[1], text + done, size - done);
                if (n <= 0) _exit(0);
                done += (size_t)n;
            }
        }
        _exit(0);
    }
    close(ask[0]), close(tell[1]);
    viewer.ask = ask[1], viewer.tell = tell[0];
    if (viewer.pid > 0) return true;
    close(ask[1]), close(tell[0]);
    viewer.pid = 0;
    return false;
}

// Reads size bytes that the viewer sends within VIEW_MS; false when it ends or takes longer.
#define VIEW_MS 2000
static bool from_viewer(void *to, size_t size, double until)
{
    for (size_t done = 0; done < size;) {
        struct pollfd p = { viewer.tell, POLLIN, 0 };
        double left = until - now_ms();
        if (left <= 0 || poll(&p, 1, (int)left + 1) <= 0) return false;
        ssize_t n = read(viewer.tell, (char *)to + done, size - done);
        if (n <= 0) return false;
        done += (size_t)n;
    }
    return true;
}

// "<function address, or 0> <function> <r|a> <address>": the text the notebook function makes of the value there.
// By name it is the current library's, which ckernel exports as a pointer hj__viewer_<function>: a static function
// is not visible, and one in an older library would see that library's globals.
static void view(char *payload)
{
    char name[128], symbol[160], kind;
    size_t function, address, size;
    if (sscanf(payload, "%zx %127s %c %zx", &function, name, &kind, &address) != 4) {
        answer("error", "hjhost: malformed view command");
        return;
    }
    snprintf(symbol, sizeof symbol, "hj__viewer_%s", name);
    if (!function && current_lib) {
        void *const *pointer = (void *const *)dlsym(current_lib, symbol);
        function = (size_t)(pointer ? *pointer : dlsym(current_lib, name));
    }
    if (!function) {
        answer("error", "not in the library loaded last");
        return;
    }
    if (threads() > 1 && !viewer.pid) {
        answer("error", "the host has more than one thread");
        return;
    }
    if (!viewer.pid && !start_viewer()) {
        answer("error", "fork failed (%s)", strerror(errno));
        return;
    }
    void *call[2] = { (void *)function, kind == 'r' ? current + address : (char *)address };
    double until = now_ms() + VIEW_MS;
    signal(SIGPIPE, SIG_IGN);
    bool ok = write(viewer.ask, call, sizeof call) == sizeof call && from_viewer(&size, sizeof size, until);
    signal(SIGPIPE, SIG_DFL);
    char *text = ok && size <= 1 << 24 ? malloc(size + 1) : NULL;
    if (text && from_viewer(text, size, until)) {
        if (size) answer_ok(text, size);
        else answer("error", "returned no text");
    } else if (now_ms() >= until) {
        answer("error", "took more than %d s", VIEW_MS / 1000);
        end_viewer();
    } else {
        int status = 0;
        if (waitpid(viewer.pid, &status, WNOHANG) != viewer.pid) kill(viewer.pid, SIGKILL), waitpid(viewer.pid, &status, 0);
        close(viewer.ask), close(viewer.tell);
        viewer.pid = 0;
        if (WIFSIGNALED(status) && WTERMSIG(status) != SIGKILL) answer("error", "ended by signal %d (%s)", WTERMSIG(status), strsignal(WTERMSIG(status)));
        else answer("error", "ended without an answer");
    }
    free(text);
}

#ifdef __linux__
// The libraries built from headers: where each is, and its data as it was loaded (the rest of its globals were 0).
typedef struct { char *path, *base, *data, *loaded; size_t size; } Library;
static Library *libraries;
static int library_count;
static struct { char *spec; int library; } *newest; // the build of each //%use: line that holds its globals' values
static int newest_count;

static int find_segments(struct dl_phdr_info *info, size_t size, void *out)
{
    (void)size;
    Library *l = out;
    if (!info->dlpi_name || strcmp(info->dlpi_name, l->path) != 0) return 0;
    l->base = (char *)info->dlpi_addr;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[i];
        if (p->p_type == PT_LOAD && (p->p_flags & PF_W)) l->data = l->base + p->p_vaddr, l->size = p->p_filesz;
    }
    return 1;
}

// The library's place in libraries, loaded if it is not there; -1: dlerror() says why not.
static int load_library(const char *path)
{
    for (int i = 0; i < library_count; i++) if (strcmp(libraries[i].path, path) == 0) return i;
    if (!dlopen(path, RTLD_NOW | RTLD_LOCAL)) return -1;
    Library l = { .path = strdup(path) };
    dl_iterate_phdr(find_segments, &l);
    if (l.size > 0 && (l.loaded = malloc(l.size))) memcpy(l.loaded, l.data, l.size);
    libraries = realloc(libraries, (size_t)(library_count + 1) * sizeof *libraries);
    libraries[library_count] = l;
    return library_count++;
}

// The byte at address as the library was loaded.
static char loaded_byte(const Library *l, const char *address)
{
    return l->loaded && address >= l->data && address < l->data + l->size ? l->loaded[address - l->data] : 0;
}

static int *newest_of(const char *spec)
{
    for (int i = 0; i < newest_count; i++) if (strcmp(newest[i].spec, spec) == 0) return &newest[i].library;
    newest = realloc(newest, (size_t)(newest_count + 1) * sizeof *newest);
    newest[newest_count].spec = strdup(spec);
    newest[newest_count].library = -1;
    return &newest[newest_count++].library;
}

static void reload(char *payload)
{
    char *rest = payload, *spec = strsep(&rest, "\n"), *path = rest ? strsep(&rest, "\n") : NULL;
    int *now = spec && path ? newest_of(spec) : NULL;
    if (!now) {
        answer("error", "hjhost: malformed reload command");
        return;
    }
    int library = *now >= 0 && strcmp(libraries[*now].path, path) == 0 ? *now : load_library(path);
    if (library < 0) {
        answer("error", "%s", dlerror());
        return;
    }
    bool ours = false;
    for (char *line; library != *now && *now >= 0 && rest && (line = strsep(&rest, "\n"));) {
        const Library *old = &libraries[*now], *new = &libraries[library];
        size_t from, to, size;
        if (strncmp(line, "from ", 5) == 0) ours = strcmp(line + 5, old->path) == 0;
        if (!ours || !old->base || !new->base || sscanf(line, "%zx %zx %zx", &from, &to, &size) != 3) continue;
        bool changed = false;
        for (size_t i = 0; from != (size_t)-1 && i < size && !changed; i++) changed = old->base[from + i] != loaded_byte(old, old->base + from + i);
        if (changed) memcpy(new->base + to, old->base + from, size);
        else for (size_t i = 0; i < size; i++) new->base[to + i] = loaded_byte(new, new->base + to + i); // it may be an old build used again
    }
    *now = library;
    answer("ok", "");
}
#endif

static void use(char *paths)
{
    for (char *path = strtok(paths, "\n"); path; path = strtok(NULL, "\n")) {
#ifdef __linux__
        char *tab = *path == '=' ? strchr(path, '\t') : NULL;
        if (tab) {
            *tab = '\0';
            int library = load_library(tab + 1);
            if (library >= 0) {
                *newest_of(path + 1) = library;
                continue;
            }
        } else
#endif
        if (dlopen(path, RTLD_NOW | RTLD_GLOBAL)) continue;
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
        if (strcmp(tag, "view") != 0 && strcmp(tag, "read") != 0) end_viewer();
        if (strcmp(tag, "run") == 0) run(payload);
        else if (strcmp(tag, "use") == 0) use(payload);
#ifdef __linux__
        else if (strcmp(tag, "reload") == 0) reload(payload);
#endif
        else if (strcmp(tag, "test") == 0) test(payload);
        else if (strcmp(tag, "keep") == 0) keep(payload);
        else if (strcmp(tag, "read") == 0) read_memory(payload);
        else if (strcmp(tag, "view") == 0) view(payload);
        else if (strcmp(tag, "undo") == 0 && chain->count == 0) answer("error", "nothing to undo");
        else if (strcmp(tag, "undo") == 0) _exit(0); // the newest checkpoint takes over and answers
        free(payload);
    }
    end_viewer();
    return 0; // ckernel closed the commands pipe
}
