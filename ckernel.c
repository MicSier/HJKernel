// C kernel for HJNKernel. Speaks the frame protocol from the README on stdin/stdout.
//
// A cell that compiles at file scope (includes, types, functions, globals) is kept as a definition;
// running the same notebook cell again replaces it. A cell that defines main() is a whole program and
// is just run. Any other cell becomes the body of main(): it is compiled together with all definitions
// and run in a fresh process, so only definitions persist between cells, not variable values.
//
// Lines "//%cflags: ..." and "//%ldflags: ..." in a definition or in the cell add compiler and
// linker flags, e.g. "//%cflags: -I." for headers next to the notebook, "//%ldflags: -lgmp".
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
#  include <signal.h>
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

// All definitions in notebook order. The cell either takes the place of its previous
// definition (or goes last), or, as a statement cell, drops it and becomes the body of main().
static bool write_source(const char *path, const char *id, const char *code, bool as_main)
{
    String_Builder *sb = &source;
    sb->count = 0;
    bool placed = false;
    for (size_t i = 0; i < defs.count; i++) {
        if (strcmp(defs.items[i].id, id) != 0) {
            sb_appendf(sb, "#line 1 \"definitions\"\n%s\n", defs.items[i].code);
        } else if (!as_main) {
            sb_appendf(sb, "#line 1 \"cell\"\n%s\n", code);
            placed = true;
        }
    }
    if (as_main) sb_appendf(sb, "int main(void) {\n#line 1 \"cell\"\n%s\n;return 0;\n}\n", code);
    else if (!placed) sb_appendf(sb, "#line 1 \"cell\"\n%s\n", code);

    return write_entire_file(path, sb->items, sb->count);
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

// Compiles src into exe, or only checks it when exe is NULL. Compiler messages end up in log.
static bool compile(const char *src, const char *exe, String_Builder *log)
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

// Runs the compiled cell and sends its output and the final ok/error frame.
static void run_program(const char *exe)
{
    Cmd cmd = {0};
    cmd_append(&cmd, exe);
    const char *out = temp_sprintf("%s/run.out", dir), *err = temp_sprintf("%s/run.err", dir);
    failures.count = 0;
    bool ok = cmd_run(&cmd, .stdin_path = NULL_DEVICE, .stdout_path = out, .stderr_path = err);
    cmd_free(cmd);
    send_file("stdout", out);
    send_file("stderr", err);
    if (ok) send_text("ok", "");
    else    send_frame("error", failures.items, failures.count); // e.g. "command exited with exit code 3"
}

static void run_cell(const char *id, const char *code)
{
    const char *src = temp_sprintf("%s/cell.c", dir);
    const char *exe = temp_sprintf("%s/cell" EXE, dir);
    String_Builder log = {0};

    bool file_scope = write_source(src, id, code, false) && compile(src, NULL, &log);
    if (file_scope && !has_main(code)) { // a definition
        set_def(id, code);
        if (log.count > 0) send_frame("stderr", log.items, log.count); // warnings
        send_text("ok", "");
    } else {                             // a whole program, or the body of main()
        if (!file_scope) write_source(src, id, code, true);
        if (compile(src, exe, &log)) {
            if (log.count > 0) send_frame("stderr", log.items, log.count);
            remove_def(id);
            run_program(exe);
        } else {
            if (log.count == 0) sb_append_cstr(&log, "Could not run the C compiler. Is it on PATH? (set CC in kernel.json's env to pick one)");
            send_frame("error", log.items, log.count);
        }
    }
    sb_free(log);
    temp_reset();
}

#ifndef _WIN32
// An interrupt sends SIGINT to the whole process group: only the running program should die.
// A handler (unlike SIG_IGN) is reset to the default in the programs we start.
static void on_interrupt(int sig) { (void)sig; }
#endif

int main(void)
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);  // frames are binary: no \r\n translation
    _setmode(_fileno(stdout), _O_BINARY);
    int pid = _getpid();
#else
    int pid = (int)getpid();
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
