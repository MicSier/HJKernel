// C kernel for HJNKernel. Speaks the frame protocol from the README on stdin/stdout.
//
// A cell that compiles at file scope (includes, types, functions, globals) is kept as a definition;
// running the same notebook cell again replaces it. A cell that defines main() is a whole program and
// is just run. Any other cell is a statement cell: it becomes the body of a function, compiled together
// with all definitions into a shared library that the host process (hjhost.c) loads and calls, so its
// output reaches the notebook while it runs. Each statement cell gets a new library; on Linux the
// host copies every global whose name and size are unchanged from the previous library into it, so
// globals keep their values from cell to cell. Re-running a definition cell resets the globals it
// defines to their initializers. (On Windows there is no host yet: the function is main() and the
// cell runs as a program, so globals start fresh every time.)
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
#  ifdef __linux__
#    include <elf.h>
#  endif
#  define NULL_DEVICE "/dev/null"
#  define EXE ""
#endif

typedef struct { char *id, *code; } Def;
typedef struct { Def *items; size_t count, capacity; } Defs;
typedef struct { char *name; size_t addr, size; } Global; // addr: where it is in its library
typedef struct { Global *items; size_t count, capacity; } Globals;
typedef enum { CHECK, OBJECT, LIBRARY, PROGRAM } Build;

static Defs defs = {0};
static String_Builder source = {0};   // the program last written by write_source()
static char dir[1024];               // scratch directory for the generated source, binary and captured output
static String_Builder failures = {0}; // what nob reports about failed commands ("exited with exit code 3", ...)
static Globals workspace = {0};       // globals of the library loaded last in the host: where the values are
static Globals resets = {0};          // names whose values the next library does not take over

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

// The definitions before the one with this id, and that one too when with_it.
static bool write_prefix(const char *path, const char *id, bool with_it)
{
    source.count = 0;
    for (size_t i = 0; i < defs.count; i++) {
        bool it = strcmp(defs.items[i].id, id) == 0;
        if (it && !with_it) break;
        sb_appendf(&source, "#line 1 \"definitions\"\n%s\n", defs.items[i].code);
        if (it) break;
    }
    return write_entire_file(path, source.items, source.count);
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

// Checks src, or compiles it into target (an object file, a shared library or a program).
// Compiler messages end up in log.
static bool compile(const char *src, const char *target, Build kind, String_Builder *log)
{
    const char *exe = kind == CHECK ? NULL : target;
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
    if (kind == LIBRARY) cmd_append(&cmd, "-shared", "-fPIC");
#  ifdef __linux__
    if (kind == LIBRARY) cmd_append(&cmd, "-Wl,--no-undefined"); // report a missing function now, not at load time
#  endif
    if (kind == CHECK)       cmd_append(&cmd, "-fsyntax-only");
    else if (kind == OBJECT) cmd_append(&cmd, "-c", "-o", exe);
    else                     cmd_append(&cmd, "-o", exe, "-lm");
#endif
    if (kind == LIBRARY || kind == PROGRAM) append_flags(&cmd, "//%ldflags:");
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

// False when there is no host, or it died while idle (an interrupt between cells).
static bool host_alive(void)
{
    int status;
    if (host.pid > 0 && waitpid(host.pid, &status, WNOHANG) == host.pid) close_host();
    return host.pid > 0;
}

// Sends everything that can be read from fd now as tag frames; false at end of file.
static bool forward(int fd, const char *tag)
{
    char buf[65536];
    ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0) send_frame(tag, buf, (size_t)n);
    return n != 0;
}

// Runs function from library in the host, sending its output while it runs; copies (lines "<from> <to>
// <size>", see hjhost.c) carry globals over from the library loaded before. loaded tells whether the
// library is now the host's current one. On failure (an error, a crash, an interrupt, exit() with a
// code other than 0), error says why.
static bool host_run(const char *library, const char *function, const char *copies, double *load_ms, double *run_ms,
                     bool *loaded, String_Builder *error)
{
    *loaded = false;
    int status;
    if (!host_alive() && !start_host()) {
        sb_appendf(error, "could not start the host process: %s", strerror(errno));
        return false;
    }

    String_Builder command = {0};
    sb_appendf(&command, "%s\n%s\n%s", library, function, copies);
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
            char *newline = answer.count > 0 ? memchr(answer.items, '\n', answer.count) : NULL;
            if (newline && header_end == 0 && sscanf(answer.items, "%31s %zu", tag, &length) == 2)
                header_end = (size_t)(newline - answer.items) + 1;
            answered = header_end > 0 && answer.count >= header_end + length;
        }
    }
    // The host flushed its output before answering or dying, so the rest is waiting in the pipes.
    forward(host.out, "stdout");
    forward(host.err, "stderr");
    sb_append_null(&answer); // for sscanf

    bool ok;
    int code = 0;
    if (answered) {
        *loaded = strcmp(tag, "ok") == 0; // "error": the library did not load, the previous one is still current
        if (*loaded) sscanf(answer.items + header_end, "%lf %lf %d", load_ms, run_ms, &code);
        else         sb_append_buf(error, answer.items + header_end, length);
        ok = *loaded && code == 0;
        if (*loaded && !ok) sb_appendf(error, "cell exited with exit code %d", code);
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

static Global *find_global(Globals *globals, const char *name)
{
    for (size_t i = 0; i < globals->count; i++)
        if (strcmp(globals->items[i].name, name) == 0) return &globals->items[i];
    return NULL;
}

static void clear_globals(Globals *globals)
{
    for (size_t i = 0; i < globals->count; i++) free(globals->items[i].name);
    globals->count = 0;
}

// The host died, and the values of the globals with it.
static void forget_workspace(void)
{
    if (workspace.count > 0) send_text("stderr", "(the host process ended: globals start again from their initializers)\n");
    clear_globals(&workspace);
    clear_globals(&resets);
}

#ifdef __linux__
// A C identifier that is not reserved: leaves out a function's static "count.0" and "__dso_handle".
static bool is_c_name(const char *s)
{
    if (!(isalpha((unsigned char)s[0]) || s[0] == '_') || (s[0] == '_' && (s[1] == '_' || isupper((unsigned char)s[1]))))
        return false;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && *s != '_') return false;
    return true;
}

// The writable globals with C names in an ELF file (a shared library or an object file), from its symbol
// table. Constants, thread-locals and .data.rel.ro (made read-only after loading) are left out.
static void read_globals(const char *path, Globals *out)
{
    clear_globals(out);
    String_Builder file = {0};
    if (!read_entire_file(path, &file) || file.count < sizeof(Elf64_Ehdr) || memcmp(file.items, ELFMAG, SELFMAG) != 0
        || file.items[EI_CLASS] != ELFCLASS64) {
        sb_free(file);
        return;
    }
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)file.items;
    const Elf64_Shdr *sh = (const Elf64_Shdr *)(file.items + eh->e_shoff);
    const char *section_names = file.items + sh[eh->e_shstrndx].sh_offset;
    for (size_t i = 0; i < eh->e_shnum; i++) {
        if (sh[i].sh_type != SHT_SYMTAB) continue;
        const Elf64_Sym *sym = (const Elf64_Sym *)(file.items + sh[i].sh_offset);
        const char *names = file.items + sh[sh[i].sh_link].sh_offset;
        for (size_t k = 0; k < sh[i].sh_size / sizeof(Elf64_Sym); k++) {
            const char *name = names + sym[k].st_name;
            if (ELF64_ST_TYPE(sym[k].st_info) != STT_OBJECT || sym[k].st_size == 0 || !is_c_name(name)) continue;
            if (sym[k].st_shndx != SHN_COMMON) {
                if (sym[k].st_shndx == SHN_UNDEF || sym[k].st_shndx >= eh->e_shnum) continue;
                const Elf64_Shdr *section = &sh[sym[k].st_shndx];
                if (!(section->sh_flags & SHF_WRITE) || strncmp(section_names + section->sh_name, ".data.rel.ro", 12) == 0)
                    continue;
            }
            Global g = { copy(name), sym[k].st_value, sym[k].st_size };
            da_append(out, g);
        }
    }
    sb_free(file);
}

// The copies that carry the workspace over into the library about to be loaded: every global with the
// same name and size that is not reset. Prints a line for each global that changed size.
static void plan_copies(Globals *next, String_Builder *copies)
{
    for (size_t i = 0; i < next->count; i++) {
        Global *g = &next->items[i], *old = find_global(&workspace, g->name);
        if (!old || find_global(&resets, g->name)) continue;
        if (old->size == g->size) sb_appendf(copies, "%zx %zx %zx\n", old->addr, g->addr, g->size);
        else send_text("stderr", temp_sprintf("reset: %s (size changed)\n", g->name));
    }
}

// A definition cell was run again: the globals it defines, found by comparing the definitions before it
// with and without it, start again from their initializers. Prints a line for each one that had a value.
static void reset_globals_of(const char *id)
{
    Globals with = {0}, without = {0};
    String_Builder log = {0};
    const char *src = temp_sprintf("%s/prefix.c", dir), *obj = temp_sprintf("%s/prefix.o", dir);
    if (write_prefix(src, id, true) && compile(src, obj, OBJECT, &log)) read_globals(obj, &with);
    if (write_prefix(src, id, false) && compile(src, obj, OBJECT, &log)) read_globals(obj, &without);
    for (size_t i = 0; i < with.count; i++) {
        const char *name = with.items[i].name;
        if (find_global(&without, name) || !find_global(&workspace, name) || find_global(&resets, name)) continue;
        Global reset = { copy(name), 0, 0 };
        da_append(&resets, reset);
        send_text("stderr", temp_sprintf("reset: %s (definition re-run)\n", name));
    }
    clear_globals(&with);
    clear_globals(&without);
    free(with.items);
    free(without.items);
    sb_free(log);
}
#endif

static void run_cell(const char *id, const char *code)
{
    const char *src = temp_sprintf("%s/cell.c", dir);
    String_Builder log = {0}, error = {0};
    double start = now_ms(), build_ms = 0, load_ms = -1, run_ms = -1; // -1: did not happen
    bool ok;

    bool file_scope = write_source(src, id, code, NULL) && compile(src, NULL, CHECK, &log);
    if (file_scope && !has_main(code)) { // a definition
        bool again = find_def(id) != NULL;
        set_def(id, code);
#ifdef __linux__
        if (again && workspace.count > 0) reset_globals_of(id);
#else
        (void)again;
#endif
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
        ok = compile(src, out, in_host ? LIBRARY : PROGRAM, &log);
        build_ms = now_ms() - start;
        if (ok) {
            if (log.count > 0) send_frame("stderr", log.items, log.count);
            remove_def(id);
#ifndef _WIN32
            if (in_host) {
                static Globals next = {0};
                String_Builder copies = {0};
                if (!host_alive()) forget_workspace();
#  ifdef __linux__
                read_globals(out, &next);
                plan_copies(&next, &copies);
#  endif
                sb_append_null(&copies);
                bool loaded;
                ok = host_run(out, function, copies.items, &load_ms, &run_ms, &loaded, &error);
                if (loaded) { // the values now live in the new library
                    Globals swap = workspace;
                    workspace = next;
                    next = swap;
                    clear_globals(&resets);
                } else if (!host_alive()) {
                    forget_workspace();
                }
                sb_free(copies);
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
