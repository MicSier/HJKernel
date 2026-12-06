// C kernel for HJNKernel. Speaks the frame protocol from the README on stdin/stdout.
//
// A cell that compiles at file scope (includes, types, functions, globals) is kept as a definition;
// running the same notebook cell again replaces it. A cell that defines main() is a whole program and
// is just run. Any other cell is a statement cell: it becomes the body of a function, compiled together
// with all definitions into a shared library that the host process (hjhost.c) loads and calls, so its
// output reaches the notebook while it runs. Each statement cell gets a new library, so only
// definitions persist between cells, not variable values. (On Windows there is no host yet: the
// function is main() and the cell runs as a program.)
//
// Lines "//%cflags: ..." and "//%ldflags: ..." in a definition or in the cell add compiler and
// linker flags, e.g. "//%cflags: -I." for headers next to the notebook, "//%ldflags: -lgmp".
// A line "//%time" in a cell prints how long it took to build, load and run.
#define NOB_IMPLEMENTATION
#include "nob.h"

#include <ctype.h>

#ifdef _WIN32
#  include <fcntl.h>
#  include <io.h>
#  include <process.h>
#  define NULL_DEVICE "NUL"
#  define EXE ".exe"
#else
#  include <errno.h>
#  include <fcntl.h>
#  include <poll.h>
#  include <signal.h>
#  include <sys/wait.h>
#  include <unistd.h>
#  define NULL_DEVICE "/dev/null"
#  define EXE ""
#endif

typedef struct { char *id, *code; } Def;
typedef struct { Def *items; size_t count, capacity; } Defs;

static Defs defs = {0};
static String_Builder source = {0};   // the program last written by write_source()
static char dir[1024];               // scratch directory for the generated source, binary and captured output
static String_Builder failures = {0}; // what nob reports about failed commands ("exited with exit code 3", ...)

static void log_failures(Nob_Log_Level level, const char *fmt, va_list args)
{
    if (level < NOB_ERROR) return;
    char line[512];
    vsnprintf(line, sizeof(line), fmt, args);
    sb_appendf(&failures, "%s\n", line);
}

static char *copy(const char *s)
{
    size_t n = strlen(s) + 1;
    return memcpy(malloc(n), s, n);
}

static void send_frame(const char *tag, const char *data, size_t size)
{
    printf("%s %zu\n", tag, size);
    fwrite(data, 1, size, stdout);
    fflush(stdout);
}

static void send_text(const char *tag, const char *text) { send_frame(tag, text, strlen(text)); }

// Returns the payload as a malloc'd C string, or NULL when the bridge is gone.
static char *recv_frame(char tag[32])
{
    size_t n;
    if (scanf("%31s %zu", tag, &n) != 2 || getchar() != '\n') return NULL;
    char *payload = malloc(n + 1);
    if (fread(payload, 1, n, stdin) != n) { free(payload); return NULL; }
    payload[n] = '\0';
    return payload;
}

static void send_file(const char *tag, const char *path)
{
    String_Builder sb = {0};
    if (read_entire_file(path, &sb) && sb.count > 0) send_frame(tag, sb.items, sb.count);
    sb_free(sb);
}

static Def *find_def(const char *id)
{
    for (size_t i = 0; i < defs.count; i++)
        if (strcmp(defs.items[i].id, id) == 0) return &defs.items[i];
    return NULL;
}

static void set_def(const char *id, const char *code)
{
    Def *d = find_def(id);
    if (d) {
        free(d->code);
        d->code = copy(code);
    } else {
        Def new_def = { copy(id), copy(code) };
        da_append(&defs, new_def);
    }
}

static void remove_def(const char *id)
{
    Def *d = find_def(id);
    if (!d) return;
    free(d->id);
    free(d->code);
    memmove(d, d + 1, (size_t)(defs.items + defs.count - (d + 1)) * sizeof(Def));
    defs.count--;
}

// True if the code defines main(), i.e. the cell is a whole program.
static bool has_main(const char *code)
{
    for (const char *p = strstr(code, "main"); p; p = strstr(p + 1, "main")) {
        if (p > code && (isalnum((unsigned char)p[-1]) || p[-1] == '_')) continue;
        const char *q = p + 4;
        while (isspace((unsigned char)*q)) q++;
        if (*q == '(') return true;
    }
    return false;
}

static double now_ms(void) { return nob_nanos_since_unspecified_epoch() / 1e6; }

// All definitions in notebook order. The cell either takes the place of its previous definition
// (or goes last), or, as a statement cell, drops it and becomes the body of int function(void).
static bool write_source(const char *path, const char *id, const char *code, const char *function)
{
    String_Builder *sb = &source;
    sb->count = 0;
    bool placed = false;
    for (size_t i = 0; i < defs.count; i++) {
        if (strcmp(defs.items[i].id, id) != 0) {
            sb_appendf(sb, "#line 1 \"definitions\"\n%s\n", defs.items[i].code);
        } else if (!function) {
            sb_appendf(sb, "#line 1 \"cell\"\n%s\n", code);
            placed = true;
        }
    }
    if (function) sb_appendf(sb, "int %s(void) {\n#line 1 \"cell\"\n%s\n;return 0;\n}\n", function, code);
    else if (!placed) sb_appendf(sb, "#line 1 \"cell\"\n%s\n", code);

    return write_entire_file(path, sb->items, sb->count);
}

// True if a line of code starts with magic, e.g. "//%time".
static bool has_magic(const char *code, const char *magic)
{
    String_View rest = sv_from_cstr(code);
    while (rest.count > 0)
        if (sv_starts_with(sv_trim(sv_chop_by_delim(&rest, '\n')), sv_from_cstr(magic))) return true;
    return false;
}

// Adds the flags from every "<magic> flag flag ..." line of the source, e.g. "//%ldflags: -lgmp".
static void append_flags(Cmd *cmd, const char *magic)
{
    String_View rest = sb_to_sv(source), prefix = sv_from_cstr(magic);
    while (rest.count > 0) {
        String_View line = sv_trim(sv_chop_by_delim(&rest, '\n'));
        if (!sv_starts_with(line, prefix)) continue;
        line.data += prefix.count;
        line.count -= prefix.count;
        while ((line = sv_trim(line)).count > 0) cmd_append(cmd, temp_sv_to_cstr(sv_chop_by_delim(&line, ' ')));
    }
}

// Compiles src into exe (a shared library when shared), or only checks it when exe is NULL.
// Compiler messages end up in log.
static bool compile(const char *src, const char *exe, bool shared, String_Builder *log)
{
    Cmd cmd = {0};
#if defined(_MSC_VER) && !defined(__clang__)
    cmd_append(&cmd, "cl.exe", "/nologo", src);
    append_flags(&cmd, "//%cflags:");
    if (exe) cmd_append(&cmd, temp_sprintf("/Fe:%s", exe), temp_sprintf("/Fo:%s/", dir));
    else     cmd_append(&cmd, "/Zs");
#else
    const char *cc = getenv("CC");
    cmd_append(&cmd, cc ? cc : "cc", "-Werror=implicit-int", src);
    append_flags(&cmd, "//%cflags:");
    if (shared) cmd_append(&cmd, "-shared", "-fPIC");
#  ifdef __linux__
    if (shared) cmd_append(&cmd, "-Wl,--no-undefined"); // report a missing function now, not at load time
#  endif
    if (exe) cmd_append(&cmd, "-o", exe, "-lm");
    else     cmd_append(&cmd, "-fsyntax-only");
#endif
    if (exe) append_flags(&cmd, "//%ldflags:");
    const char *out = temp_sprintf("%s/cc.out", dir), *err = temp_sprintf("%s/cc.err", dir);
    failures.count = 0;
    bool ok = cmd_run(&cmd, .stdout_path = out, .stderr_path = err);
    cmd_free(cmd);
    log->count = 0;
    read_entire_file(out, log);
#if defined(_MSC_VER) && !defined(__clang__)
    char *first_newline = memchr(log->items, '\n', log->count); // cl.exe always prints the file name first
    if (first_newline) {
        size_t skip = (size_t)(first_newline - log->items) + 1;
        memmove(log->items, first_newline + 1, log->count - skip);
        log->count -= skip;
    }
#endif
    read_entire_file(err, log);
    return ok;
}

// Runs a compiled program and sends its output once it has finished. On failure, error says why.
static bool run_program(const char *exe, double *run_ms, String_Builder *error)
{
    Cmd cmd = {0};
    cmd_append(&cmd, exe);
    const char *out = temp_sprintf("%s/run.out", dir), *err = temp_sprintf("%s/run.err", dir);
    failures.count = 0;
    double start = now_ms();
    bool ok = cmd_run(&cmd, .stdin_path = NULL_DEVICE, .stdout_path = out, .stderr_path = err);
    *run_ms = now_ms() - start;
    cmd_free(cmd);
    send_file("stdout", out);
    send_file("stderr", err);
    if (!ok) sb_append_buf(error, failures.items, failures.count); // e.g. "command exited with exit code 3"
    return ok;
}

#ifndef _WIN32
// The host process (hjhost.c) that runs statement cells: started for the first one, and again after it dies.
static struct { pid_t pid; int commands, answers, out, err; } host = { .pid = -1 };
static char host_path[1024];

static bool start_host(void)
{
    int fds[4][2]; // commands, answers, stdout, stderr
    for (int i = 0; i < 4; i++) {
        if (pipe(fds[i]) != 0) return false;
        fcntl(fds[i][0], F_SETFD, FD_CLOEXEC);
        fcntl(fds[i][1], F_SETFD, FD_CLOEXEC);
    }
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        // Its fds 0 to 4 as listed in hjhost.c; copied above 10 first so that no dup2 overwrites another.
        int fd[5] = { open(NULL_DEVICE, O_RDONLY | O_CLOEXEC), fds[2][1], fds[3][1], fds[0][0], fds[1][1] };
        for (int i = 0; i < 5; i++) fd[i] = fcntl(fd[i], F_DUPFD_CLOEXEC, 10);
        for (int i = 0; i < 5; i++) dup2(fd[i], i);
        execl(host_path, host_path, (char *)NULL);
        dprintf(2, "could not start %s: %s\n", host_path, strerror(errno));
        _exit(127);
    }
    close(fds[0][0]); close(fds[1][1]); close(fds[2][1]); close(fds[3][1]);
    host.pid = pid;
    host.commands = fds[0][1];
    host.answers = fds[1][0];
    host.out = fds[2][0];
    host.err = fds[3][0];
    fcntl(host.answers, F_SETFL, O_NONBLOCK);
    fcntl(host.out, F_SETFL, O_NONBLOCK);
    fcntl(host.err, F_SETFL, O_NONBLOCK);
    return true;
}

static void close_host(void)
{
    close(host.commands); close(host.answers); close(host.out); close(host.err);
    host.pid = -1;
}

// Sends everything that can be read from fd now as tag frames; false at end of file.
static bool forward(int fd, const char *tag)
{
    char buf[65536];
    ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0) send_frame(tag, buf, (size_t)n);
    return n != 0;
}

// Runs function from library in the host, sending its output while it runs.
// On failure (an error, a crash, an interrupt, exit() with a code other than 0), error says why.
static bool host_run(const char *library, const char *function, double *load_ms, double *run_ms, String_Builder *error)
{
    int status;
    if (host.pid > 0 && waitpid(host.pid, &status, WNOHANG) == host.pid) close_host(); // died while idle
    if (host.pid < 0 && !start_host()) {
        sb_appendf(error, "could not start the host process: %s", strerror(errno));
        return false;
    }

    String_Builder command = {0};
    sb_appendf(&command, "%s\n%s", library, function);
    const char *header = temp_sprintf("run %zu\n", command.count);
    signal(SIGPIPE, SIG_IGN); // if the host has just died, writing must not kill us too; reading below notices
    (void)!write(host.commands, header, strlen(header));
    (void)!write(host.commands, command.items, command.count);
    signal(SIGPIPE, SIG_DFL);
    sb_free(command);

    // Forward stdout and stderr until a whole answer frame has arrived, or the host is gone.
    String_Builder answer = {0};
    struct pollfd fds[3] = { { host.out, POLLIN, 0 }, { host.err, POLLIN, 0 }, { host.answers, POLLIN, 0 } };
    size_t header_end = 0, length = 0;
    char tag[32] = "";
    bool alive = true, answered = false;
    while (alive && !answered) {
        if (poll(fds, 3, -1) < 0 && errno != EINTR) break;
        if (fds[0].revents && !forward(fds[0].fd, "stdout")) fds[0].fd = -1;
        if (fds[1].revents && !forward(fds[1].fd, "stderr")) fds[1].fd = -1;
        if (fds[2].revents) {
            char buf[4096];
            ssize_t n;
            while ((n = read(host.answers, buf, sizeof buf)) > 0) sb_append_buf(&answer, buf, (size_t)n);
            alive = n != 0;
            char *newline = memchr(answer.items, '\n', answer.count);
            if (newline && header_end == 0 && sscanf(answer.items, "%31s %zu", tag, &length) == 2)
                header_end = (size_t)(newline - answer.items) + 1;
            answered = header_end > 0 && answer.count >= header_end + length;
        }
    }
    // The host flushed its output before answering or dying, so the rest is waiting in the pipes.
    forward(host.out, "stdout");
    forward(host.err, "stderr");

    bool ok;
    if (answered) {
        ok = strcmp(tag, "ok") == 0;
        if (ok) sscanf(answer.items + header_end, "%lf %lf", load_ms, run_ms);
        else    sb_append_buf(error, answer.items + header_end, length);
    } else {
        waitpid(host.pid, &status, 0);
        close_host();
        ok = WIFEXITED(status) && WEXITSTATUS(status) == 0; // exit(0) in a cell
        if (WIFSIGNALED(status))
            sb_appendf(error, "cell was terminated by signal %d (%s)", WTERMSIG(status), strsignal(WTERMSIG(status)));
        else if (!ok)
            sb_appendf(error, "cell exited with exit code %d", WEXITSTATUS(status));
    }
    sb_free(answer);
    return ok;
}
#endif

static void run_cell(const char *id, const char *code)
{
    const char *src = temp_sprintf("%s/cell.c", dir);
    String_Builder log = {0}, error = {0};
    double start = now_ms(), build_ms = 0, load_ms = -1, run_ms = -1; // -1: did not happen
    bool ok;

    bool file_scope = write_source(src, id, code, NULL) && compile(src, NULL, false, &log);
    if (file_scope && !has_main(code)) { // a definition
        set_def(id, code);
        build_ms = now_ms() - start;
        if (log.count > 0) send_frame("stderr", log.items, log.count); // warnings
        ok = true;
    } else {                             // a whole program, or a statement cell
#ifdef _WIN32
        bool in_host = false;
        const char *function = "main", *out = temp_sprintf("%s/cell" EXE, dir);
#else
        bool in_host = !file_scope;
        // The function's name shows in compiler messages, so it is the same in every library; the file
        // names differ, so that loading one never finds an older library still in memory.
        static size_t libraries = 0;
        const char *function = in_host ? "hj_cell" : "main";
        const char *out = in_host ? temp_sprintf("%s/cell%zu.so", dir, ++libraries) : temp_sprintf("%s/cell" EXE, dir);
#endif
        if (!file_scope) write_source(src, id, code, function);
        ok = compile(src, out, in_host, &log);
        build_ms = now_ms() - start;
        if (ok) {
            if (log.count > 0) send_frame("stderr", log.items, log.count);
            remove_def(id);
#ifndef _WIN32
            if (in_host) {
                ok = host_run(out, function, &load_ms, &run_ms, &error);
                delete_file(out);
            } else
#endif
            ok = run_program(out, &run_ms, &error);
        } else {
            if (log.count == 0) sb_append_cstr(&log, "Could not run the C compiler. Is it on PATH? (set CC in kernel.json's env to pick one)");
            sb_append_buf(&error, log.items, log.count);
        }
    }

    if (has_magic(code, "//%time")) {
        String_Builder line = {0};
        sb_appendf(&line, "time: build %.1f ms", build_ms);
        if (load_ms >= 0) sb_appendf(&line, ", load %.1f ms", load_ms);
        if (run_ms >= 0) sb_appendf(&line, ", run %.1f ms", run_ms);
        sb_append_cstr(&line, "\n");
        send_frame("stdout", line.items, line.count);
        sb_free(line);
    }
    if (ok) send_text("ok", "");
    else    send_frame("error", error.items, error.count);
    sb_free(log);
    sb_free(error);
    temp_reset();
}

#ifndef _WIN32
// An interrupt sends SIGINT to the whole process group: only the running program should die.
// A handler (unlike SIG_IGN) is reset to the default in the programs we start.
static void on_interrupt(int sig) { (void)sig; }
#endif

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);  // frames are binary: no \r\n translation
    _setmode(_fileno(stdout), _O_BINARY);
    int pid = _getpid();
#else
    int pid = (int)getpid();
    const char *slash = strrchr(argv[0], '/'); // hjhost is next to us
    snprintf(host_path, sizeof(host_path), "%.*shjhost", slash ? (int)(slash - argv[0] + 1) : 0, argv[0]);
    struct sigaction sa = {0};
    sa.sa_handler = on_interrupt;
    sa.sa_flags = SA_RESTART;
    sigaction(SIGINT, &sa, NULL);
#endif
    nob_set_log_handler(log_failures); // collect errors for the notebook instead of printing every command

    const char *tmp = getenv("TMPDIR");
    if (!tmp) tmp = getenv("TEMP");
    if (!tmp) tmp = "/tmp";
    snprintf(dir, sizeof(dir), "%s/ckernel-%d", tmp, pid);
    if (!mkdir_if_not_exists(dir)) return 1;

    const char *info = "{\"name\":\"c\",\"mimetype\":\"text/x-csrc\",\"file_extension\":\".c\",\"pygments_lexer\":\"c\"}";
    send_text("info", info);

    char tag[32], *payload, *cell_id = NULL;
    while ((payload = recv_frame(tag))) {
        if (strcmp(tag, "cell") == 0) {
            free(cell_id);
            cell_id = payload;
            continue;
        }
        // Without a cell id (classic Notebook, nbclient) the code itself identifies the cell.
        if (strcmp(tag, "exec") == 0) run_cell(cell_id ? cell_id : payload, payload);
        free(payload);
        free(cell_id);
        cell_id = NULL;
    }
    return 0;
}
