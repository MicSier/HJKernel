// C kernel for HJNKernel. Speaks the frame protocol from the README on stdin/stdout.
//
// A cell that compiles at file scope (includes, types, functions, globals) is kept as a definition;
// running the same notebook cell again replaces it. A cell that defines main() is a whole program and
// is just run. Any other cell is a statement cell: it becomes the body of a function, compiled together
// with all definitions into a shared library that the host process (hjhost.c) loads and calls, so its
// output reaches the notebook while it runs. Each statement cell gets a new library; on Linux the
// host copies every global whose name and size are unchanged from the previous library into it, so
// globals keep their values from cell to cell. Re-running a definition cell resets the globals it
// defines to their initializers. The host keeps checkpoints of the state before each of the last
// three statement cells: a crash or an interrupt rolls back to before the cell, and a cell "//%undo"
// goes back to before the last one. (On Windows there is no host yet: the function is main() and the
// cell runs as a program, so globals start fresh every time.)
//
// Cells build with TinyCC when it is on the PATH (or with $CC, or cc); a line "//%cc: <compiler>"
// chooses another for the session. When TinyCC rejects a cell that cc accepts, cc builds it, and while a
// definition needs cc, every cell builds with cc.
//
// Lines "//%cflags: ..." and "//%ldflags: ..." in a definition or in the cell add compiler and
// linker flags, e.g. "//%cflags: -I." for headers next to the notebook, "//%ldflags: -lgmp". A magic
// line may end with a comment, from whitespace and "//" on (next_line()).
// A line "//%time" in a cell prints how long it took to build, load, fork and run. Lines "//%use: ..." in
// a definition name libraries built once, which every later build links and the host loads (see Dependencies).
// A line "//%plot: interactive" in a definition or the cell builds with HJ_PLOT_INTERACTIVE, so that the
// figures include/hj_plot.h shows carry Vega-Lite as well as SVG.
//
// A line "//%name: <name>" names a definition or statement cell. A cell whose first line is
// "//%test <name> of <cell>" tests the cell so named: it builds as a statement cell, and runs in a copy of
// the host that loads its library, so it starts from the definitions with their globals as initialized and
// nothing it does is kept. A test of a statement cell runs that cell's code where its line "//%run" stands
// (first, without one): the lines before set up the state, the lines after check it and see the cell's
// local variables. Running the named cell runs its tests again. The checks a statement cell makes (HJ_CHECK... in
// include/hj.h) arrive on the display pipe; when it ends, a table of them shows under it, and a failed one
// fails it. A test's table has a display id, so that its next run redraws it; it carries the test's name,
// shows even without checks, and says why the test did not finish, a crash for one.
#define _GNU_SOURCE // realpath() and process_vm_readv(), which nob.h's _POSIX_C_SOURCE alone leaves out
#define NOB_IMPLEMENTATION
#include "nob.h"

#include <ctype.h>
#include <signal.h>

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
#    include <sys/prctl.h>
#    include <sys/uio.h>
#    include "dwarf.c" // globals and their types from the cells' debug information
#  endif
#  define NULL_DEVICE "/dev/null"
#  define EXE ""
#endif

// A //%use: line, its library, its headers' flags, and for a library built from a header the files it came from (see stamp_of()).
typedef struct { char *spec, *path, *cflags, *files; bool system, built; } Use;
typedef struct { Use *items; size_t count, capacity; } Uses;
typedef struct { char *id, *code, *name; bool needs_cc; Uses uses; char *file; } Def;
// needs_cc: TinyCC rejected it, cc did not; name: of its //%name: line, or NULL; file: its name in #line, which
// compilers' messages and debug information give: "In[3]" after Jupyter's execution count, new at every run
typedef struct { Def *items; size_t count, capacity; } Defs;
typedef struct { char *file, *id; } FileOwner; // a #line file a definition was compiled under, and the definition
typedef struct { FileOwner *items; size_t count, capacity; } FileOwners;
typedef struct {
    char *name;        // "count", or "f::count" for a static in function f
    char *type, *file; // from debug information (NULL without): its type in words (see type_words()), and the
                       // #line file it is defined in, the defining cell's
    size_t addr, size; // addr: where it is in its library
    bool twice;        // another global has the name (TinyCC writes a function's statics at file scope)
    int line;          // where it is defined in file
    struct DwarfType *dtype; // its type, in the Globals' dwarf (NULL in a copy)
    char *initial;     // its first bytes as its library holds them before it runs (see known_globals()), or NULL
    size_t initial_size;
} Global;
typedef struct {
    Global *items;
    size_t count, capacity;
    struct Dwarf *dwarf; // owned: the globals' types
    bool named;          // name_typedefs() was here
    char *defs;          // the #line files of the definitions its library was built from (see defs_files())
} Globals;
typedef struct { Globals workspace, resets; char *label; } Saved; // the state a host checkpoint holds
typedef struct { Saved *items; size_t count, capacity; } History;
typedef enum { CHECK, OBJECT, LIBRARY, PROGRAM } Build;
typedef enum { CELL_FAILED, CELL_DEFINITION, CELL_STATEMENT, CELL_PROGRAM } Built;

static Defs defs = {0};
static FileOwners file_owners = {0};  // every Def.file there was: a checkpoint may hold globals from any of them
typedef struct { char *id, *decls, *names, *file; } CellGlobals; // a statement cell's declarations at file scope (see
                                                                // globalize()), their names, a line each, and its #line file
static struct { CellGlobals *items; size_t count, capacity; } cell_globals = {0};
// Notebook functions that show the values of a type (hj_viewer()): new_viewers are those the cell in progress names,
// which count once it ends well. address: the function in the library loaded last, 0 when only its name is known.
typedef struct { char *type, *function; size_t address; } Viewer;
typedef struct { Viewer *items; size_t count, capacity; } Viewers;
static Viewers viewers = {0}, new_viewers = {0};
static char *cell_decls, *cell_names; // those of the statement cell being built, kept once it has run (NULL: none)
static bool cell_keeps;               // the cell being built is a statement cell whose state stays (no test, no //%from:)
static String_Builder source = {0};   // the program last written by write_source()
static char dir[1024];               // scratch directory for the generated source, binary and captured output
static String_Builder failures = {0}; // what nob reports about failed commands ("exited with exit code 3", ...)
static Globals workspace = {0};       // globals of the library loaded last in the host: where the values are
static Globals resets = {0};          // names whose values the next library does not take over
static char cell_count[32];           // Jupyter's execution count of the cell in progress ("": none came)
static int cells_run;                 // cells run in this session: names a definition without a count
static History saved = {0};           // one per host checkpoint, the newest last: the workspace before a cell
static char session_cc[256];          // the compiler chosen for the session (see main())
static const char *build_cc;          // the compiler of the build in progress
static String_Builder scope_log = {0}; // what it said when the cell did not compile at file scope
static volatile sig_atomic_t interrupted; // an interrupt came during the cell (POSIX)
static Uses build_uses = {0};         // the libraries the build in progress uses: the definitions' and the cell's
static char include_dir[1024];        // include/ next to us, with hj.h, which every build finds
static char hj_library[4096];         // libhj.so next to us, hj.h's implementation, which every cell links ("": none)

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

static void free_uses(Uses *uses)
{
    for (size_t i = 0; i < uses->count; i++) {
        free(uses->items[i].spec);
        free(uses->items[i].path);
        free(uses->items[i].cflags);
        free(uses->items[i].files);
    }
    free(uses->items);
    *uses = (Uses){0};
}

// Appends the uses in from to to, sharing their strings. (da_append_many would hand memcpy a null pointer for none.)
static void add_uses(Uses *to, const Uses *from)
{
    if (from->count > 0) da_append_many(to, from->items, from->count);
}

// The definition with this //%name:, or NULL.
static Def *find_named(const char *name)
{
    for (size_t i = 0; i < defs.count; i++)
        if (defs.items[i].name && strcmp(defs.items[i].name, name) == 0) return &defs.items[i];
    return NULL;
}

// Statement cells with a //%name: line, as last built, so that tests can run their code.
typedef struct { char *id, *name, *code; } NamedCell;
typedef struct { NamedCell *items; size_t count, capacity; } NamedCells;
static NamedCells named_cells = {0};

static NamedCell *find_named_cell(const char *name)
{
    for (size_t i = 0; i < named_cells.count; i++)
        if (strcmp(named_cells.items[i].name, name) == 0) return &named_cells.items[i];
    return NULL;
}

static void remove_named_cell(NamedCell *c)
{
    if (!c) return;
    free(c->id); free(c->name); free(c->code);
    memmove(c, c + 1, (size_t)(named_cells.items + named_cells.count - (c + 1)) * sizeof(NamedCell));
    named_cells.count--;
}

static NamedCell *named_cell_of(const char *id)
{
    for (size_t i = 0; i < named_cells.count; i++)
        if (strcmp(named_cells.items[i].id, id) == 0) return &named_cells.items[i];
    return NULL;
}

static void remove_kept(const char *name);

// The cell with this id takes the name: a definition or statement cell that had it loses it, and says so.
static void take_name(const char *id, const char *name)
{
    remove_kept(name); // the state kept under the name was another cell's
    Def *d = find_named(name);
    NamedCell *c = find_named_cell(name);
    if (d && strcmp(d->id, id) != 0) {
        free(d->name);
        d->name = NULL;
    } else if (c && strcmp(c->id, id) != 0) {
        remove_named_cell(c);
    } else {
        return;
    }
    send_text("stderr", temp_sprintf("note: //%%name: %s names this cell now, no longer the one it named\n", name));
}

// Stores a named statement cell's code under its name.
static void set_named_cell(const char *id, const char *name, const char *code)
{
    take_name(id, name);
    remove_named_cell(named_cell_of(id));
    NamedCell c = { copy(id), copy(name), copy(code) };
    da_append(&named_cells, c);
}

// The cell in progress as a #line file: "In[3]" after Jupyter's execution count.
static char *cell_file(void)
{
    return copy(cell_count[0] ? temp_sprintf("In[%s]", cell_count) : temp_sprintf("cell %d", cells_run));
}

// Stores the definition, which takes over uses. A name another cell had is this one's now.
static void set_def(const char *id, const char *code, bool needs_cc, Uses uses, const char *name)
{
    remove_named_cell(named_cell_of(id));
    if (name) take_name(id, name);
    Def *d = find_def(id);
    if (d) {
        free(d->code);
        free(d->name);
        free_uses(&d->uses);
        d->code = copy(code);
        d->needs_cc = needs_cc;
        d->uses = uses;
    } else {
        Def new_def = { copy(id), copy(code), NULL, needs_cc, uses, NULL };
        da_append(&defs, new_def);
        d = &defs.items[defs.count - 1];
    }
    d->name = name ? copy(name) : NULL;
    free(d->file);
    d->file = cell_file();
    FileOwner owner = { copy(d->file), copy(id) };
    da_append(&file_owners, owner);
}

static void remove_def(const char *id)
{
    Def *d = find_def(id);
    if (!d) return;
    free(d->id);
    free(d->code);
    free(d->name);
    free(d->file);
    free_uses(&d->uses);
    memmove(d, d + 1, (size_t)(defs.items + defs.count - (d + 1)) * sizeof(Def));
    defs.count--;
}

// True if the code defines main(), i.e. the cell is a whole program: the name main followed by "(", outside
// comments, strings and character constants.
static bool has_main(const char *code)
{
    const char *p = code;
    while (*p) {
        if (p[0] == '/' && p[1] == '/') {
            while (*p && *p != '\n') p++;
        } else if (p[0] == '/' && p[1] == '*') {
            const char *end = strstr(p + 2, "*/");
            p = end ? end + 2 : p + strlen(p);
        } else if (*p == '"' || *p == '\'') {
            char quote = *p++;
            while (*p && *p != quote) p += p[0] == '\\' && p[1] ? 2 : 1;
            if (*p) p++;
        } else if (strncmp(p, "main", 4) == 0 && (p == code || !(isalnum((unsigned char)p[-1]) || p[-1] == '_'))) {
            const char *q = p + 4;
            while (isspace((unsigned char)*q)) q++;
            if (*q == '(') return true;
            p += 4;
        } else {
            p++;
        }
    }
    return false;
}

static double now_ms(void) { return nob_nanos_since_unspecified_epoch() / 1e6; }

// Deletes what the last cell left in the scratch directory (sources, logs, binaries), and with also_dir
// the directory itself.
static void clean_scratch(bool also_dir)
{
    File_Paths names = {0};
    read_entire_dir(dir, &names);
    for (size_t i = 0; i < names.count; i++)
        if (strcmp(names.items[i], ".") != 0 && strcmp(names.items[i], "..") != 0)
            delete_file(temp_sprintf("%s/%s", dir, names.items[i]));
    da_free(names);
    if (also_dir) delete_file(dir);
}

// The globals that statement cells declared, but the one with this id's: they follow the definitions.
static void append_cell_globals(String_Builder *sb, const char *id)
{
    for (size_t i = 0; i < cell_globals.count; i++)
        if (strcmp(cell_globals.items[i].id, id) != 0) sb_append_cstr(sb, cell_globals.items[i].decls);
}

// The first of names (a line each) that the compiler's log says is defined twice, or NULL. TinyCC only warns.
static const char *clash_in(const String_Builder *log, const char *names)
{
    static char name[256];
    const char *forms[] = { "redefinition of '%s'", "redefinition of \u2018%s\u2019", "declaration of '%s' follows",
                            "declaration of \u2018%s\u2019 follows", "redeclaration of enumerator '%s'",
                            "redeclaration of enumerator \u2018%s\u2019", "redeclaration of '%s'", "redefinition of enumerator '%s'" };
    char *text = malloc(log->count + 1); // the log, which is not a C string
    if (log->count) memcpy(text, log->items, log->count);
    text[log->count] = '\0';
    const char *found = NULL;
    for (const char *p = names; p && *p && !found;) {
        const char *end = strchr(p, '\n');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        snprintf(name, sizeof name, "%.*s", (int)n, p);
        for (size_t f = 0; f < sizeof forms / sizeof *forms && !found; f++)
            if (strstr(text, temp_sprintf(forms[f], name))) found = name;
        p += n + (end != NULL);
    }
    free(text);
    return found;
}

// The names of all statement cells' globals but the one with this id's, a line each.
static char *cell_global_names(const char *id)
{
    String_Builder sb = {0};
    for (size_t i = 0; i < cell_globals.count; i++)
        if (strcmp(cell_globals.items[i].id, id) != 0) sb_append_cstr(&sb, cell_globals.items[i].names);
    sb_append_null(&sb);
    return sb.items;
}

// Keeps (decls non-NULL) or forgets the globals a statement cell declares.
static void set_cell_globals(const char *id, const char *decls, const char *names)
{
    size_t i = 0;
    while (i < cell_globals.count && strcmp(cell_globals.items[i].id, id) != 0) i++;
    if (i < cell_globals.count) {
        free(cell_globals.items[i].id);
        free(cell_globals.items[i].decls);
        free(cell_globals.items[i].names);
        free(cell_globals.items[i].file);
        cell_globals.items[i] = cell_globals.items[--cell_globals.count];
    }
    if (decls) {
        CellGlobals g = { copy(id), copy(decls), copy(names), cell_file() };
        da_append(&cell_globals, g);
    }
}

// All definitions in notebook order. The cell either takes the place of its previous definition
// (or goes last), or, as a statement cell, drops it and becomes the body of int function(void).
static void append_viewers(String_Builder *sb);
static bool write_source(const char *path, const char *id, const char *code, const char *function)
{
    String_Builder *sb = &source;
    sb->count = 0;
    bool placed = false;
    for (size_t i = 0; i < defs.count; i++) {
        if (strcmp(defs.items[i].id, id) != 0) {
            sb_appendf(sb, "#line 1 \"%s\"\n%s\n", defs.items[i].file, defs.items[i].code);
        } else if (!function) {
            sb_appendf(sb, "#line 1 \"cell\"\n%s\n", code);
            placed = true;
        }
    }
    if (function) append_cell_globals(sb, id);
    if (function && cell_decls) {
        sb_append_cstr(sb, cell_decls);
        sb_append_cstr(sb, "static void hj__set(void *hj__to, const void *hj__from, unsigned long hj__n)\n" // names no global has
                           "{ char *hj__t = hj__to; const char *hj__f = hj__from; while (hj__n--) *hj__t++ = *hj__f++; }\n");
    }
    if (function) sb_appendf(sb, "int %s(void) {\n#line 1 \"cell\"\n%s\n;return 0;\n}\n", function, code);
    if (function && strcmp(function, "hj_cell") == 0) append_viewers(sb);
    if (!function && !placed) sb_appendf(sb, "#line 1 \"cell\"\n%s\n", code);
    if (!function) append_cell_globals(sb, id); // a definition may not take their names

    return write_entire_file(path, sb->items, sb->count);
}

// The definitions before the one with this id, and that one too when with_it.
static bool write_prefix(const char *path, const char *id, bool with_it)
{
    source.count = 0;
    for (size_t i = 0; i < defs.count; i++) {
        bool it = strcmp(defs.items[i].id, id) == 0;
        if (it && !with_it) break;
        sb_appendf(&source, "#line 1 \"%s\"\n%s\n", defs.items[i].file, defs.items[i].code);
        if (it) break;
    }
    if (!find_def(id)) append_cell_globals(&source, ""); // all of them: the globals there are now
    return write_entire_file(path, source.items, source.count);
}

// The next line of rest, trimmed. A magic line ("//%...") ends before a comment after it, which begins at
// whitespace and "//": "//%cflags: -I.   // the headers next to the notebook".
static String_View next_line(String_View *rest)
{
    String_View line = sv_trim(sv_chop_by_delim(rest, '\n'));
    if (!sv_starts_with(line, sv_from_cstr("//%"))) return line;
    for (size_t i = 3; i + 1 < line.count; i++)
        if (line.data[i] == '/' && line.data[i + 1] == '/' && isspace((unsigned char)line.data[i - 1]))
            return sv_trim(sv_from_parts(line.data, i));
    return line;
}

// True if a line of code starts with magic, e.g. "//%time".
static bool has_magic(const char *code, const char *magic)
{
    String_View rest = sv_from_cstr(code);
    while (rest.count > 0)
        if (sv_starts_with(sv_trim(sv_chop_by_delim(&rest, '\n')), sv_from_cstr(magic))) return true;
    return false;
}

// The values of "//%plot:" lines in code: only "interactive" so far. False, with a message, for another.
static bool plot_lines(String_View code, bool *interactive, String_Builder *error)
{
    String_View magic = sv_from_cstr("//%plot:");
    *interactive = false;
    while (code.count > 0) {
        String_View line = next_line(&code);
        if (!sv_starts_with(line, magic)) continue;
        line = sv_trim(sv_from_parts(line.data + magic.count, line.count - magic.count));
        if (!sv_eq(line, sv_from_cstr("interactive"))) {
            if (error) sb_appendf(error, "//%%plot: " SV_Fmt ": the only option is interactive", SV_Arg(line));
            return false;
        }
        *interactive = true;
    }
    return true;
}

// Adds the flags from every "<magic> flag flag ..." line of the source, e.g. "//%ldflags: -lgmp".
static void append_flags(Cmd *cmd, const char *magic)
{
    String_View rest = sb_to_sv(source), prefix = sv_from_cstr(magic);
    while (rest.count > 0) {
        String_View line = next_line(&rest);
        if (!sv_starts_with(line, prefix)) continue;
        line.data += prefix.count;
        line.count -= prefix.count;
        while ((line = sv_trim(line)).count > 0) cmd_append(cmd, temp_sv_to_cstr(sv_chop_by_delim(&line, ' ')));
    }
}

#ifdef __linux__
static bool add_gnu_stack(const char *path);
#endif

// Adds the space-separated words of text to the command.
static void append_words(Cmd *cmd, const char *text)
{
    String_View rest = sv_from_cstr(text);
    while ((rest = sv_trim(rest)).count > 0) cmd_append(cmd, temp_sv_to_cstr(sv_chop_by_delim(&rest, ' ')));
}

static bool is_tcc(const char *cc)
{
    const char *slash = strrchr(cc, '/');
    return strcmp(slash ? slash + 1 : cc, "tcc") == 0;
}

// Checks src, or compiles it into target (an object file, a shared library or a program).
// Compiler messages end up in log.
static bool compile(const char *src, const char *target, Build kind, String_Builder *log)
{
    const char *exe = kind == CHECK ? NULL : target;
    Cmd cmd = {0};
#if defined(_MSC_VER) && !defined(__clang__)
    bool interactive;
    cmd_append(&cmd, "cl.exe", "/nologo", src, "/I", include_dir, "/DHJ_CONTRACTS"); // see include/hj.h
    append_flags(&cmd, "//%cflags:");
    if (plot_lines(sb_to_sv(source), &interactive, NULL) && interactive) cmd_append(&cmd, "/DHJ_PLOT_INTERACTIVE");
    if (exe) cmd_append(&cmd, "/DHJ_IMPLEMENTATION", temp_sprintf("/Fe:%s", exe), temp_sprintf("/Fo:%s/", dir)); // no libhj on Windows
    else     cmd_append(&cmd, "/Zs");
#else
    bool tcc = is_tcc(build_cc), interactive;
    cmd_append(&cmd, build_cc, "-Werror=implicit-int", src, temp_sprintf("-I%s", include_dir), "-DHJ_CONTRACTS"); // see include/hj.h
    append_flags(&cmd, "//%cflags:");
    if (plot_lines(sb_to_sv(source), &interactive, NULL) && interactive) cmd_append(&cmd, "-DHJ_PLOT_INTERACTIVE");
    for (size_t i = 0; i < build_uses.count; i++) append_words(&cmd, build_uses.items[i].cflags);
    if (kind == LIBRARY) cmd_append(&cmd, "-shared", "-fPIC");
    if (kind == LIBRARY) cmd_append(&cmd, tcc ? "-gdwarf" : "-g"); // for read_globals(); TinyCC 0.9.27: a symbol table
#  ifdef __linux__
    // The cell's calls go to the notebook's functions, not to the C library's of the same name, which the host
    // loaded first: glibc still exports step() and advance() from the old <regexp.h>.
    if (kind == LIBRARY) cmd_append(&cmd, "-Wl,-Bsymbolic");
    // Report a missing function now, not at load time (TinyCC has no such option).
    if (kind == LIBRARY && !tcc) cmd_append(&cmd, "-Wl,--no-undefined");
#  endif
    if (kind == CHECK && tcc) cmd_append(&cmd, "-c", "-o", NULL_DEVICE); // TinyCC has no -fsyntax-only
    else if (kind == CHECK)   cmd_append(&cmd, "-fsyntax-only");
    else if (kind == OBJECT)  cmd_append(&cmd, "-c", "-o", exe);
    else                     cmd_append(&cmd, "-o", exe, "-lm");
#endif
    for (size_t i = 0; (kind == LIBRARY || kind == PROGRAM) && i < build_uses.count; i++) {
        const char *path = build_uses.items[i].path, *slash = strrchr(path, '/');
        cmd_append(&cmd, path);
        if (!build_uses.items[i].system) cmd_append(&cmd, temp_sprintf("-Wl,-rpath=%.*s", (int)(slash - path), path));
    }
#ifdef _WIN32
    if (kind == PROGRAM) cmd_append(&cmd, "-DHJ_IMPLEMENTATION"); // no libhj on Windows: the program carries it
#else
    if ((kind == LIBRARY || kind == PROGRAM) && *hj_library) {
        const char *slash = strrchr(hj_library, '/');
        cmd_append(&cmd, hj_library, temp_sprintf("-Wl,-rpath=%.*s", (int)(slash - hj_library), hj_library));
    }
#endif
    if (kind == LIBRARY || kind == PROGRAM) append_flags(&cmd, "//%ldflags:");
    const char *out = temp_sprintf("%s/cc.out", dir), *err = temp_sprintf("%s/cc.err", dir);
    failures.count = 0;
    bool ok = cmd_run(&cmd, .stdout_path = out, .stderr_path = err);
    cmd_free(cmd);
#ifdef __linux__
    if (ok && kind == LIBRARY && tcc) ok = add_gnu_stack(target);
#endif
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

// Dependencies: a line "//%use: <what>" in a definition cell names a library that is built once and that
// every later build links and the host loads when it starts, so that cells compile only notebook code.
// <what> is one of
//   gmp                                 a library of the system: lib<name>.so, with pkg-config's flags
//   build/libfoo.so                     a library built elsewhere
//   cymcalc.h impl=CYMCALC_IMPLEMENTATION
//                                       a single-header library: its implementation, built once with cc -O2
//                                       into the cache (~/.cache/hjkernel), named after a hash of the header and
//                                       the files it includes, and again when one of them changes (refresh_uses())
// The paths are relative to the notebook's folder; a header is looked for in the -I folders of //%cflags: too.

// The uses of every definition except the one with this id (NULL: all), in notebook order. Shares their strings.
static void active_uses(const char *except_id, Uses *out)
{
    out->count = 0;
    for (size_t i = 0; i < defs.count; i++)
        if (!except_id || strcmp(defs.items[i].id, except_id) != 0) add_uses(out, &defs.items[i].uses);
}

// The libraries of uses, one per line: what the host loads.
static const char *paths_of(const Uses *uses)
{
    String_Builder sb = {0};
    for (size_t i = 0; i < uses->count; i++) sb_appendf(&sb, "%s\n", uses->items[i].path);
    const char *paths = temp_sprintf("%.*s", (int)sb.count, sb.items ? sb.items : "");
    sb_free(sb);
    return paths;
}

#ifdef __linux__
// Runs cmd and returns its stdout without surrounding blanks, or NULL when it fails.
static const char *output_of(Cmd *cmd)
{
    const char *out = temp_sprintf("%s/use.out", dir);
    failures.count = 0;
    String_Builder sb = {0};
    bool ok = cmd_run(cmd, .stdout_path = out, .stderr_path = NULL_DEVICE) && read_entire_file(out, &sb);
    const char *text = ok ? temp_sv_to_cstr(sv_trim(sb_to_sv(sb))) : NULL;
    sb_free(sb);
    return text;
}

static bool is_elf(const char *path)
{
    char magic[SELFMAG] = {0};
    FILE *f = fopen(path, "rb");
    bool elf = f && fread(magic, 1, SELFMAG, f) == SELFMAG && memcmp(magic, ELFMAG, SELFMAG) == 0;
    if (f) fclose(f);
    return elf;
}

// "gmp": lib<name>.so from pkg-config's -L folders or the compiler's library path, and pkg-config's other flags.
static bool use_system(const char *name, Use *use, String_Builder *error)
{
    Cmd cmd = {0};
    cmd_append(&cmd, "pkg-config", "--cflags", "--libs-only-L", name);
    const char *flags = output_of(&cmd); // NULL when pkg-config is missing or does not know the library
    String_View rest = sv_from_cstr(flags ? flags : "");
    String_Builder cflags = {0};
    const char *found = NULL;
    while ((rest = sv_trim(rest)).count > 0) {
        String_View word = sv_chop_by_delim(&rest, ' ');
        const char *candidate = temp_sprintf("%.*s/lib%s.so", (int)word.count - 2, word.data + 2, name);
        if (!sv_starts_with(word, sv_from_cstr("-L"))) sb_appendf(&cflags, SV_Fmt " ", SV_Arg(word));
        else if (!found && access(candidate, R_OK) == 0) found = candidate;
    }
    if (!found) {
        cmd_append(&cmd, "cc", temp_sprintf("-print-file-name=lib%s.so", name));
        found = output_of(&cmd);
        if (found && !strchr(found, '/')) found = NULL; // cc names the file without a folder when it has none
    }
    cmd_free(cmd);
    char *path = found ? realpath(found, NULL) : NULL;
    if (!path)
        sb_appendf(error, "//%%use: %s: no lib%s.so in the compiler's library path (is the library's development package installed?)", name, name);
    else if (!is_elf(path))
        sb_appendf(error, "//%%use: %s: %s is a linker script, not a library; //%%ldflags: -l%s links it instead", name, found, name);
    if (!path || !is_elf(path)) {
        free(path);
        sb_free(cflags);
        return false;
    }
    sb_append_null(&cflags);
    *use = (Use){ .path = path, .cflags = cflags.items, .system = true };
    return true;
}

// Files and when each last changed, a line "<size> <time> <path>" each, to see later whether one did.
static void stamp_of(const char *path, String_Builder *sb)
{
    struct stat st;
    bool there = stat(path, &st) == 0;
    sb_appendf(sb, "%lld %lld.%09ld %s\n", there ? (long long)st.st_size : -1LL, there ? (long long)st.st_mtim.tv_sec : 0LL,
               there ? (long)st.st_mtim.tv_nsec : 0L, path);
}

// The first of these files that changed since, or NULL.
static const char *changed_file(const char *files)
{
    String_View rest = sv_from_cstr(files ? files : "");
    while (rest.count > 0) {
        String_View line = sv_chop_by_delim(&rest, '\n'), path = line;
        sv_chop_by_delim(&path, ' ');
        sv_chop_by_delim(&path, ' ');
        const char *name = temp_sv_to_cstr(path);
        String_Builder now = {0};
        stamp_of(name, &now);
        bool same = now.count == line.count + 1 && memcmp(now.items, line.data, line.count) == 0;
        sb_free(now);
        if (!same) return name;
    }
    return NULL;
}

// "build/libfoo.so": a library built elsewhere.
static bool use_library(const char *file, Use *use, String_Builder *error)
{
    char *path = realpath(file, NULL);
    if (!path || !is_elf(path)) {
        sb_appendf(error, "//%%use: %s: %s", file, path ? "not a shared library" : "no such file");
        free(path);
        return false;
    }
    String_Builder files = {0};
    stamp_of(path, &files);
    sb_append_null(&files);
    *use = (Use){ .path = path, .cflags = copy(""), .files = files.items };
    return true;
}

// The header, from the notebook's folder or a -I folder of a //%cflags: line in a definition or in code.
static char *find_header(const char *file, const char *code)
{
    char *path = realpath(file, NULL);
    for (size_t i = 0; !path && i <= defs.count && file[0] != '/'; i++) {
        String_View rest = sv_from_cstr(i < defs.count ? defs.items[i].code : code), magic = sv_from_cstr("//%cflags:");
        while (!path && rest.count > 0) {
            String_View line = next_line(&rest);
            if (!sv_starts_with(line, magic)) continue;
            line = sv_from_parts(line.data + magic.count, line.count - magic.count);
            while (!path && (line = sv_trim(line)).count > 0) {
                String_View word = sv_chop_by_delim(&line, ' ');
                if (sv_starts_with(word, sv_from_cstr("-I")))
                    path = realpath(temp_sprintf("%.*s/%s", (int)word.count - 2, word.data + 2, file), NULL);
            }
        }
    }
    return path;
}

// The -I folders of the same lines, for what the header includes in turn.
static void append_include_folders(Cmd *cmd, const char *code)
{
    for (size_t i = 0; i <= defs.count; i++) {
        String_View rest = sv_from_cstr(i < defs.count ? defs.items[i].code : code), magic = sv_from_cstr("//%cflags:");
        while (rest.count > 0) {
            String_View line = next_line(&rest);
            if (!sv_starts_with(line, magic)) continue;
            line = sv_from_parts(line.data + magic.count, line.count - magic.count);
            while ((line = sv_trim(line)).count > 0) {
                String_View word = sv_chop_by_delim(&line, ' ');
                if (sv_starts_with(word, sv_from_cstr("-I")) && word.count > 2) cmd_append(cmd, temp_sv_to_cstr(word));
            }
        }
    }
}

static uint64_t fnv1a(uint64_t h, const void *data, size_t size)
{
    for (size_t i = 0; i < size; i++) h = (h ^ ((const unsigned char *)data)[i]) * 1099511628211u;
    return h;
}

// The files that cc reads for src but for the system's headers, from its answer to -MM: "use.o: use.c a.h \\\n b.h".
// Stamps them in files, and adds what is in them to the hash; src itself is left out.
static uint64_t hash_files(const String_Builder *rule, const char *src, uint64_t h, String_Builder *files)
{
    String_Builder name = {0}, text = {0};
    const char *colon = memchr(rule->items, ':', rule->count);
    for (size_t i = colon ? (size_t)(colon - rule->items) + 1 : rule->count; i <= rule->count; i++) {
        char c = i < rule->count ? rule->items[i] : ' ';
        if (c == '\\' && i + 1 < rule->count && strchr(" #\\", rule->items[i + 1])) { da_append(&name, rule->items[++i]); continue; }
        if (c == '$' && i + 1 < rule->count && rule->items[i + 1] == '$') { da_append(&name, rule->items[++i]); continue; }
        if (c != '\\' && !isspace((unsigned char)c)) { da_append(&name, c); continue; }
        if (name.count == 0) continue;
        sb_append_null(&name);
        if (strcmp(name.items, src) != 0) {
            stamp_of(name.items, files);
            text.count = 0;
            if (read_entire_file(name.items, &text) && text.count > 0) h = fnv1a(h, text.items, text.count);
            h = fnv1a(h, "", 1);
        }
        name.count = 0;
    }
    sb_free(name);
    sb_free(text);
    return h;
}

// "cymcalc.h impl=CYMCALC_IMPLEMENTATION": the header's implementation as a library in the cache, built with
// cc -O2 and linked with the libraries before it unless the cache has it already.
static bool use_header(const char *file, const char *impl, const Uses *before, const char *code, Use *use, String_Builder *error)
{
    char *header = find_header(file, code);
    if (!header) {
        sb_appendf(error, "//%%use: %s: no such file in the notebook's folder or the -I folders of //%%cflags: lines", file);
        free(header);
        return false;
    }
    const char *src = temp_sprintf("%s/use.c", dir), *out = temp_sprintf("%s/use.out", dir), *err = temp_sprintf("%s/cc.err", dir);
    const char *program = temp_sprintf("#define %s\n#include \"%s\"\n", impl, header);
    Cmd flags = {0}, cmd = {0};
    cmd_append(&flags, temp_sprintf("-I%.*s", (int)(strrchr(header, '/') - header), header), temp_sprintf("-I%s", include_dir)); // <hj.h>
    append_include_folders(&flags, code);
    for (size_t i = 0; i < before->count; i++) append_words(&flags, before->items[i].cflags);

    String_Builder log = {0}, rule = {0}, files = {0};
    cmd_append(&cmd, "cc", "-MM", src);
    da_append_many(&cmd, flags.items, flags.count);
    failures.count = 0;
    bool ok = write_entire_file(src, program, strlen(program)) && cmd_run(&cmd, .stdout_path = out, .stderr_path = err) && read_entire_file(out, &rule);
    if (!ok) {
        read_entire_file(err, &log);
        sb_appendf(error, "//%%use: %s: building its implementation with cc -O2 failed:\n%.*s", file, (int)log.count, log.items);
        cmd_free(cmd), cmd_free(flags);
        sb_free(log), sb_free(rule);
        free(header);
        return false;
    }
    uint64_t h = fnv1a(14695981039346656037u, "2", 2); // how it is built, for the cache: a number that goes up
    h = fnv1a(hash_files(&rule, src, h, &files), impl, strlen(impl) + 1);
    for (size_t i = 0; i < before->count; i++) h = fnv1a(h, before->items[i].path, strlen(before->items[i].path) + 1);
    sb_append_null(&files);
    sb_free(rule);

    const char *cache = getenv("XDG_CACHE_HOME") ? getenv("XDG_CACHE_HOME") : temp_sprintf("%s/.cache", getenv("HOME") ? getenv("HOME") : "/tmp");
    mkdir_if_not_exists(cache);
    cache = temp_sprintf("%s/hjkernel", cache);
    mkdir_if_not_exists(cache);
    const char *name = strrchr(header, '/') + 1;
    const char *lib = temp_sprintf("%s/%.*s-%016llx.so", cache, (int)(strcspn(name, ".")), name, (unsigned long long)h);
    *use = (Use){ .path = copy(lib), .cflags = copy(""), .files = files.items };
    free(header);
    if (access(lib, R_OK) == 0) {
        cmd_free(cmd), cmd_free(flags);
        return true;
    }

    const char *partial = temp_sprintf("%s.%d", lib, (int)getpid());
    // -g: its globals' types, for the next build to take them over. Its own calls go to its own functions, not to
    // a cell's of the same name.
    cmd.count = 0;
    cmd_append(&cmd, "cc", "-O2", "-g", "-shared", "-fPIC", "-Wl,-Bsymbolic-functions");
    da_append_many(&cmd, flags.items, flags.count);
    cmd_append(&cmd, "-o", partial, temp_sprintf("-Wl,-soname,%s", strrchr(lib, '/') + 1), src);
    for (size_t i = 0; i < before->count; i++) cmd_append(&cmd, before->items[i].path);
    cmd_append(&cmd, "-lm");
    failures.count = 0;
    ok = cmd_run(&cmd, .stdout_path = err, .stderr_path = err)
              && rename(partial, lib) == 0; // whole or not at all, also for another kernel building it too
    if (!ok) {
        read_entire_file(err, &log);
        sb_appendf(error, "//%%use: %s: building its implementation with cc -O2 failed:\n%.*s", file, (int)log.count, log.items);
        free(use->path);
        free(use->cflags);
        free(use->files);
        delete_file(partial);
    }
    use->built = ok;
    cmd_free(cmd), cmd_free(flags);
    sb_free(log);
    return ok;
}
#endif

// The //%use: lines of the cell's code, each found or built; before: the uses of the other definitions.
// For //%time: which header libraries were built and which came from the cache, e.g. " (built cymcalc.h)".
static const char *use_summary(const Uses *uses)
{
    String_Builder sb = {0};
    for (size_t i = 0; i < uses->count; i++)
        if (strstr(uses->items[i].spec, "impl="))
            sb_appendf(&sb, "%s%s %.*s", sb.count ? ", " : " (", uses->items[i].built ? "built" : "cached",
                       (int)strcspn(uses->items[i].spec, " "), uses->items[i].spec);
    const char *summary = sb.count ? temp_sprintf("%.*s)", (int)sb.count, sb.items) : "";
    sb_free(sb);
    return summary;
}

static bool resolve_uses(const char *code, const Uses *before, Uses *out, String_Builder *error)
{
    String_View rest = sv_from_cstr(code), magic = sv_from_cstr("//%use:");
    while (rest.count > 0) {
        String_View line = next_line(&rest);
        if (!sv_starts_with(line, magic)) continue;
        String_View args = sv_trim(sv_from_parts(line.data + magic.count, line.count - magic.count));
        const char *spec = temp_sv_to_cstr(args), *name = temp_sv_to_cstr(sv_chop_by_delim(&args, ' ')), *impl = NULL;
        args = sv_trim(args);
        if (sv_starts_with(args, sv_from_cstr("impl="))) impl = temp_sv_to_cstr(sv_trim(sv_from_parts(args.data + 5, args.count - 5)));
#ifdef __linux__
        Uses all = {0};
        add_uses(&all, before);
        add_uses(&all, out);
        Use use = {0};
        bool ok = false;
        size_t n = strlen(name);
        if (args.count > 0 && !impl)
            sb_appendf(error, "//%%use: %s: after the name, only impl=<macro> may follow", spec);
        else if (impl)
            ok = use_header(name, impl, &all, code, &use, error);
        else if (n > 2 && strcmp(name + n - 2, ".h") == 0)
            sb_appendf(error, "//%%use: %s: a header needs impl=<the macro that turns on its implementation>", spec);
        else if (strchr(name, '/') || (n > 3 && strcmp(name + n - 3, ".so") == 0))
            ok = use_library(name, &use, error);
        else
            ok = use_system(name, &use, error);
        free(all.items);
        if (!ok) return false;
        use.spec = copy(spec);
        da_append(out, use);
#else
        (void)before; (void)out; (void)impl; (void)name;
        sb_appendf(error, "//%%use: %s: //%%use: works only on Linux for now", spec);
        return false;
#endif
    }
    return true;
}

#ifndef _WIN32
// The host processes (hjhost.c) that run statement cells: the first is our child, the others descend from
// it. Started for the first statement cell, and again once all have ended.
static struct { int commands, answers, out, err, display, ack; } host = { -1, -1, -1, -1, -1, -1 };
static String_Builder answers = {0}; // bytes from the answers pipe not used yet, kept NUL-terminated
static String_Builder displays = {0}; // bytes from the display pipe not used yet, kept NUL-terminated
static char *host_uses;              // the libraries of //%use: lines that the host loaded, one per line
static char host_path[1024];
static char cell_end[256];           // why the last cell run in the host did not finish ("" if it did)
typedef enum { HOST_NONE, HOST_OK, HOST_ERROR, HOST_BACK, HOST_ENDED, HOST_GONE } Answer; // GONE: all have ended
typedef struct { bool passed; char *where, *check, *values; } Check; // made by HJ_CHECK... (include/hj.h)
typedef struct { Check *items; size_t count, capacity; } Checks;
static Checks checks = {0};          // those of the cell running

static void free_viewer(Viewer *v) { free(v->type), free(v->function); }

// "<type>\n<function>\n<address>" from hj_viewer().
static void add_viewer(const char *p, size_t n)
{
    char text[600], type[256], function[128];
    size_t address;
    snprintf(text, sizeof text, "%.*s", (int)n, p);
    if (sscanf(text, "%255[^\n]\n%127[^\n]\n%zx", type, function, &address) != 3) return;
    Viewer v = { copy(type), copy(function), address };
    da_append(&new_viewers, v);
}

// The cell ended: its viewers count if it ended well. A new library is loaded then, so addresses of older ones go.
static void settle_viewers(bool well)
{
    for (size_t i = 0; well && i < viewers.count; i++) viewers.items[i].address = 0;
    for (size_t k = 0; k < new_viewers.count; k++) {
        Viewer v = new_viewers.items[k];
        for (size_t i = 0; well && i < viewers.count; i++)
            if (strcmp(viewers.items[i].type, v.type) == 0) {
                free_viewer(&viewers.items[i]);
                viewers.items[i--] = viewers.items[--viewers.count];
            }
        if (well && v.address) da_append(&viewers, v); // NULL takes the type's viewer away
        else free_viewer(&v);
    }
    new_viewers.count = 0;
}

static void clear_checks(void)
{
    for (size_t i = 0; i < checks.count; i++) {
        free(checks.items[i].where);
        free(checks.items[i].check);
        free(checks.items[i].values);
    }
    checks.count = 0;
}

// A check frame's payload: "<1|0>\0<file>\0<line>\0<check>\0<values>\0".
static void add_check(const char *p, size_t n)
{
    const char *field[5];
    for (int k = 0; k < 5; k++) {
        const char *end = memchr(p, '\0', n);
        if (!end) return; // not a check
        field[k] = p;
        n -= (size_t)(end - p) + 1;
        p = end + 1;
    }
    const char *file = field[1];
    size_t d = strlen(dir);
    if (strncmp(file, dir, d) == 0 && file[d] == '/') file += d + 1; // TinyCC names the cell "<dir>/cell"
    String_Builder where = {0};                                        // no temp_sprintf: there may be millions
    sb_appendf(&where, "%s%s%s", strcmp(file, "cell") == 0 ? "" : file, strcmp(file, "cell") == 0 ? "" : ":", field[2]);
    sb_append_null(&where);
    Check c = { strcmp(field[0], "1") == 0, where.items, copy(field[3]), copy(field[4]) };
    da_append(&checks, c);
}

static bool start_host(void)
{
    int fds[6][2]; // commands, answers, stdout, stderr, display (see include/hj.h), its acknowledgements
    for (int i = 0; i < 6; i++) {
        if (pipe(fds[i]) != 0) return false;
        fcntl(fds[i][0], F_SETFD, FD_CLOEXEC);
        fcntl(fds[i][1], F_SETFD, FD_CLOEXEC);
    }
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        // Its fds 0 to 6 as listed in hjhost.c; copied above 10 first so that no dup2 overwrites another.
        int fd[7] = { open(NULL_DEVICE, O_RDONLY | O_CLOEXEC), fds[2][1], fds[3][1], fds[0][0], fds[1][1], fds[4][1], fds[5][0] };
        for (int i = 0; i < 7; i++) fd[i] = fcntl(fd[i], F_DUPFD_CLOEXEC, 10);
        for (int i = 0; i < 7; i++) dup2(fd[i], i);
        setenv("HJ_DISPLAY", "5 6", 1);
        execl(host_path, host_path, (char *)NULL);
        dprintf(2, "could not start %s: %s\n", host_path, strerror(errno));
        _exit(127);
    }
    close(fds[0][0]); close(fds[1][1]); close(fds[2][1]); close(fds[3][1]); close(fds[4][1]); close(fds[5][0]);
    host.commands = fds[0][1];
    host.answers = fds[1][0];
    host.out = fds[2][0];
    host.err = fds[3][0];
    host.display = fds[4][0];
    host.ack = fds[5][1];
    fcntl(host.answers, F_SETFL, O_NONBLOCK);
    fcntl(host.out, F_SETFL, O_NONBLOCK);
    fcntl(host.err, F_SETFL, O_NONBLOCK);
    fcntl(host.display, F_SETFL, O_NONBLOCK);
    fcntl(host.ack, F_SETFL, O_NONBLOCK); // a token nobody waits for any more must not block us
    answers.count = 0;
    displays.count = 0;
    return true;
}

static void close_host(void)
{
    close(host.commands); close(host.answers); close(host.out); close(host.err); close(host.display); close(host.ack);
    host.commands = host.answers = host.out = host.err = host.display = host.ack = -1;
}

// Sends everything that can be read from fd now as tag frames; false at end of file.
static bool forward(int fd, const char *tag)
{
    char buf[65536];
    ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0) send_frame(tag, buf, (size_t)n);
    return n != 0;
}

static void send_command(const char *tag, const char *payload)
{
    const char *header = temp_sprintf("%s %zu\n", tag, strlen(payload));
    signal(SIGPIPE, SIG_IGN); // if the host has just died, writing must not kill us too; reading notices
    (void)!write(host.commands, header, strlen(header));
    (void)!write(host.commands, payload, strlen(payload));
    signal(SIGPIPE, SIG_DFL);
}

// Reads what the display pipe has and sends on every whole item: first the output the cell wrote before
// it, which is all in the pipes because the cell waits for the item's token, then the item, then the token.
// Checks are kept for the table under the cell, and not answered.
static void forward_displays(void)
{
    char buf[65536];
    ssize_t n;
    while ((n = read(host.display, buf, sizeof buf)) > 0) sb_append_buf(&displays, buf, (size_t)n);
    sb_append_null(&displays);
    displays.count--;
    size_t at = 0; // where the next frame starts: what comes before is done (thousands of checks may be waiting)
    for (;;) {
        char header[160] = "", tag[32] = "", token[80] = "", *frame = displays.items + at;
        char *newline = memchr(frame, '\n', displays.count - at);
        size_t length = 0, start = newline ? (size_t)(newline - frame) + 1 : 0;
        if (newline) snprintf(header, sizeof header, "%.*s", (int)(start < sizeof header ? start : sizeof header - 1), frame);
        if (!newline || sscanf(header, "%31s %zu %79s", tag, &length, token) != 3 || displays.count - at < start + length) break;
        if (strcmp(tag, "check") == 0) {
            add_check(frame + start, length);
        } else if (strcmp(tag, "viewer") == 0) {
            add_viewer(frame + start, length);
        } else {
            forward(host.out, "stdout");
            forward(host.err, "stderr");
            send_frame("display", frame + start, length);
            (void)!write(host.ack, temp_sprintf("%s\n", token), strlen(token) + 1);
        }
        at += start + length;
    }
    displays.count -= at;
    memmove(displays.items, displays.items + at, displays.count + 1); // with the NUL
}

// The names of a cell's //%watch: line, while it runs: watched is the globals of its library.
#define WATCH_MS 250
static const char *watch_line;       // NULL: none
static Globals *watched;
static int running_pid;              // the process running the cell, once it says so, and where its library is
static size_t running_base;
static void show_watched(void);

// Forwards the host's output until its next answer, and returns that with its payload. Unless wait, it
// returns HOST_NONE when no answer is waiting.
static Answer host_answer(bool wait, String_Builder *payload)
{
    struct pollfd fds[4] = { { host.out, POLLIN, 0 }, { host.err, POLLIN, 0 }, { host.answers, POLLIN, 0 }, { host.display, POLLIN, 0 } };
    bool eof = false;
    double next_look = now_ms() + WATCH_MS;
    for (;;) {
        char tag[32] = "", *newline = answers.count > 0 ? memchr(answers.items, '\n', answers.count) : NULL;
        size_t length = 0, start = newline ? (size_t)(newline - answers.items) + 1 : 0;
        if (newline) sscanf(answers.items, "%31s %zu", tag, &length);
        if (newline && answers.count >= start + length) {
            payload->count = 0;
            if (length > 0) sb_append_buf(payload, answers.items + start, length);
            sb_append_null(payload);
            answers.count -= start + length;
            memmove(answers.items, answers.items + start + length, answers.count + 1); // with the NUL
            if (strcmp(tag, "running") == 0) { // the cell starts
                sscanf(payload->items, "%d %zx", &running_pid, &running_base);
                continue;
            }
            running_pid = 0;
            forward(host.out, "stdout"); // the host flushed its output before answering
            forward(host.err, "stderr");
            forward_displays();
            displays.count = 0; // what is left is part of an item that a crash cut short
            return strcmp(tag, "ok") == 0 ? HOST_OK : strcmp(tag, "back") == 0 ? HOST_BACK : strcmp(tag, "ended") == 0 ? HOST_ENDED : HOST_ERROR;
        }
        if (eof) {
            forward(host.out, "stdout");
            forward(host.err, "stderr");
            close_host();
            running_pid = 0;
            return HOST_GONE;
        }
        bool looks = wait && watch_line && running_pid;
        if (looks && now_ms() >= next_look) {
            show_watched();
            next_look = now_ms() + WATCH_MS;
        }
        int ready = poll(fds, 4, !wait ? 0 : looks ? WATCH_MS : -1);
        if (ready == 0 && looks) continue;
        if (ready == 0) return HOST_NONE;
        if (ready < 0) {
            eof = errno != EINTR;
            continue;
        }
        if (fds[0].revents && !forward(fds[0].fd, "stdout")) fds[0].fd = -1;
        if (fds[1].revents && !forward(fds[1].fd, "stderr")) fds[1].fd = -1;
        if (fds[3].revents & POLLIN) forward_displays();
        if (fds[3].revents & (POLLHUP | POLLERR)) fds[3].fd = -1;
        if (fds[2].revents) {
            char buf[4096];
            ssize_t n;
            while ((n = read(host.answers, buf, sizeof buf)) > 0) sb_append_buf(&answers, buf, (size_t)n);
            eof = n == 0;
            sb_append_null(&answers); // for sscanf
            answers.count--;
        }
    }
}
#endif

static Global *find_global(Globals *globals, const char *name)
{
    for (size_t i = 0; i < globals->count; i++)
        if (strcmp(globals->items[i].name, name) == 0) return &globals->items[i];
    return NULL;
}

// What the Variables panel may still expand points into the globals' types: gone with them (see variables()).
static size_t shown_count, shown_before; // rows that can expand, and how many there were in earlier listings
static void forget_shown(void) { shown_before += shown_count, shown_count = 0; }

static void clear_globals(Globals *globals)
{
    forget_shown();
    for (size_t i = 0; i < globals->count; i++) {
        free(globals->items[i].name);
        free(globals->items[i].type);
        free(globals->items[i].file);
        free(globals->items[i].initial);
    }
    globals->count = 0;
#ifdef __linux__
    if (globals->dwarf) dwarf_free(globals->dwarf);
#endif
    free(globals->dwarf);
    globals->dwarf = NULL;
    free(globals->defs);
    globals->defs = NULL;
    globals->named = false;
}

// The definitions as they are now, one #line file a line: a library built from other ones lacks some globals.
static char *defs_files(void)
{
    String_Builder sb = {0};
    for (size_t i = 0; i < defs.count; i++) sb_appendf(&sb, "%s\n", defs.items[i].file);
    append_cell_globals(&sb, "");
    sb_append_null(&sb);
    return sb.items;
}

static Global copy_global(const Global *g)
{
    Global c = *g;
    c.name = copy(g->name);
    c.type = g->type ? copy(g->type) : NULL;
    c.file = g->file ? copy(g->file) : NULL;
    c.dtype = NULL;
    c.initial = NULL;
    c.initial_size = 0;
    return c;
}

static void free_globals(Globals *globals)
{
    clear_globals(globals);
    free(globals->items);
    *globals = (Globals){0};
}

// The host keeps count checkpoints: as many saved workspaces stay, the newest.
static void keep_saved(size_t count)
{
    while (saved.count > count) {
        free_globals(&saved.items[0].workspace);
        free_globals(&saved.items[0].resets);
        free(saved.items[0].label);
        memmove(saved.items, saved.items + 1, --saved.count * sizeof(Saved));
    }
}

// The states the host keeps (see keep in hjhost.c), one per named statement cell that ran there, with the
// globals of each: //%from: cells start from them.
typedef struct { char *name; Globals globals; } Kept;
typedef struct { Kept *items; size_t count, capacity; } KeptStates;
static KeptStates kept = {0};

static Kept *find_kept(const char *name)
{
    for (size_t i = 0; i < kept.count; i++)
        if (strcmp(kept.items[i].name, name) == 0) return &kept.items[i];
    return NULL;
}

static void remove_kept(const char *name)
{
    Kept *k = find_kept(name);
    if (!k) return;
    free(k->name);
    clear_globals(&k->globals);
    free(k->globals.items);
    memmove(k, k + 1, (size_t)(kept.items + kept.count - (k + 1)) * sizeof(Kept));
    kept.count--;
}

// The host died, and the values of the globals with it.
static void forget_workspace(void)
{
    while (kept.count > 0) remove_kept(kept.items[0].name);
    if (workspace.count > 0) send_text("stderr", "(the host process ended: globals start again from their initializers)\n");
    clear_globals(&workspace);
    clear_globals(&resets);
    keep_saved(0);
}

#ifdef __linux__
// A C identifier that is not reserved: leaves out a function's static "count.0" and "__dso_handle".
static bool is_c_name(const char *s)
{
    if (!(isalpha((unsigned char)s[0]) || s[0] == '_') || (s[0] == '_' && (s[1] == '_' || isupper((unsigned char)s[1]))))
        return false;
    if (strncmp(s, "hj__", 4) == 0) return false; // ours, such as append_viewers()'
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && *s != '_') return false;
    return true;
}

// Copies size bytes at offset off of the file into out; false when the file is too short. Structures in
// the file are copied out, never pointed at: TinyCC does not align its section headers.
static bool copy_out(const String_Builder *file, size_t off, void *out, size_t size)
{
    if (off > file->count || size > file->count - off) return false;
    memcpy(out, file->items + off, size);
    return true;
}

// The type in words that mean the same bytes for every compiler, to compare a global's type in two libraries:
// "struct P{a@0:int b@4:float}", "[3]*char". Typedef names and qualifiers are left out (TinyCC keeps neither),
// and a pointer to a struct names the struct without its fields, so that a list's type does not loop.
static void type_words(const DwarfType *t, String_Builder *sb, int depth)
{
    while (t && (t->kind == DW_TYPEDEF || t->kind == DW_CONST || t->kind == DW_VOLATILE || t->kind == DW_RESTRICT))
        t = t->target;
    if (!t || t->kind == DW_VOID || t->kind == DW_FUNCTION || depth > 16) { // TinyCC: a function pointer as void *
        sb_append_cstr(sb, "?");
        return;
    }
    const char *word = t->kind == DW_STRUCT ? "struct" : t->kind == DW_UNION ? "union" : t->kind == DW_ENUM ? "enum" : NULL;
    if (t->kind == DW_BASE) {
        sb_appendf(sb, "%s", t->name ? t->name : "?");
    } else if (t->kind == DW_POINTER) {
        sb_append_cstr(sb, "*");
        const DwarfType *to = t->target;
        while (to && (to->kind == DW_TYPEDEF || to->kind == DW_CONST || to->kind == DW_VOLATILE || to->kind == DW_RESTRICT))
            to = to->target;
        if (to && (to->kind == DW_STRUCT || to->kind == DW_UNION || to->kind == DW_ENUM))
            sb_appendf(sb, "%s %s", to->kind == DW_STRUCT ? "struct" : to->kind == DW_UNION ? "union" : "enum", to->name ? to->name : "");
        else
            type_words(to, sb, depth + 1);
    } else if (t->kind == DW_ARRAY) {
        for (size_t i = 0; i < t->dims; i++) sb_appendf(sb, "[%lld]", t->counts[i]);
        type_words(t->target, sb, depth + 1);
    } else if (word) {
        sb_appendf(sb, "%s %s{", word, t->name ? t->name : "");
        for (size_t i = 0; i < t->member_count; i++) {
            const DwarfMember *m = &t->members[i];
            sb_appendf(sb, "%s%s@%lld", i ? " " : "", m->name ? m->name : "", m->offset);
            if (m->bit_size) sb_appendf(sb, ".%d:%d", m->bit_offset, m->bit_size);
            if (t->kind != DW_ENUM) {
                sb_append_cstr(sb, ":");
                type_words(m->type, sb, depth + 1);
            }
        }
        sb_append_cstr(sb, "}");
    }
}

// Whether the address is in the part of the library that the loader makes read-only once the addresses in it are
// filled in: constants with addresses, in .data.rel.ro with gcc and clang. TinyCC newer than 0.9.27 puts all
// constants there, in .data.ro, when one of them has an address in it.
static bool read_only_after_loading(const String_Builder *file, const Elf64_Ehdr *eh, uint64_t address)
{
    Elf64_Phdr ph;
    for (size_t i = 0; i < eh->e_phnum && copy_out(file, eh->e_phoff + i * sizeof ph, &ph, sizeof ph); i++)
        if (ph.p_type == PT_GNU_RELRO && address >= ph.p_vaddr && address < ph.p_vaddr + ph.p_memsz) return true;
    return false;
}

// Whether the address is in a section of the library that stays writable: not constants, wherever they are.
static bool writable_at(const String_Builder *file, const Elf64_Ehdr *eh, const Elf64_Shdr *section_names, uint64_t address)
{
    if (read_only_after_loading(file, eh, address)) return false;
    Elf64_Shdr sh;
    for (size_t i = 0; i < eh->e_shnum && copy_out(file, eh->e_shoff + i * sizeof sh, &sh, sizeof sh); i++)
        if ((sh.sh_flags & SHF_ALLOC) && address >= sh.sh_addr && address < sh.sh_addr + sh.sh_size)
            return (sh.sh_flags & SHF_WRITE) && strncmp(file->items + section_names->sh_offset + sh.sh_name, ".data.rel.ro", 12) != 0;
    return false;
}

// The writable globals with C names in an ELF file (a shared library or an object file). From a library's
// DWARF debug information when it has some: with each one's type and defining cell, and the statics in
// functions too. Else (an object file; TinyCC 0.9.27 writes no DWARF) from the symbol table, by size alone.
// Constants, thread-locals and the statics of the cell itself (in "cell": a statement cell's) are left out.
static void read_globals(const char *path, Globals *out)
{
    clear_globals(out);
    String_Builder file = {0};
    Elf64_Ehdr eh;
    Elf64_Shdr sh, section_names, symbol_names, section;
    Elf64_Sym sym;
    Dwarf d;
    char error[256];
    bool ok = read_entire_file(path, &file) && copy_out(&file, 0, &eh, sizeof eh) && memcmp(eh.e_ident, ELFMAG, SELFMAG) == 0
              && eh.e_ident[EI_CLASS] == ELFCLASS64 && copy_out(&file, eh.e_shoff + eh.e_shstrndx * sizeof sh, &section_names, sizeof sh);
    bool dwarf = ok && eh.e_type == ET_DYN && dwarf_read(path, &d, error, sizeof error);
    for (size_t i = 0; dwarf && i < d.count; i++) {
        DwarfGlobal *g = &d.globals[i];
        size_t size = dwarf_size(g->type);
        if (!is_c_name(g->name) || (g->file && strcmp(g->file, "cell") == 0) || size == 0
            || !writable_at(&file, &eh, &section_names, g->address)) continue;
        String_Builder words = {0};
        type_words(g->type, &words, 0);
        sb_append_null(&words);
        Global x = { .name = copy(g->function ? temp_sprintf("%s::%s", g->function, g->name) : g->name), .type = words.items,
                     .file = copy(g->file ? g->file : ""), .addr = g->address, .size = size, .line = g->line, .dtype = g->type };
        Global *same = find_global(out, x.name);
        if (same) {
            same->twice = true;
            free(x.name);
            free(x.type);
            free(x.file);
        } else {
            da_append(out, x);
        }
    }
    if (dwarf) out->dwarf = malloc(sizeof d);
    if (dwarf) *out->dwarf = d; // the globals' types live in it
    for (size_t i = 0; ok && !dwarf && i < eh.e_shnum && copy_out(&file, eh.e_shoff + i * sizeof sh, &sh, sizeof sh); i++) {
        if (sh.sh_type != SHT_SYMTAB || !copy_out(&file, eh.e_shoff + sh.sh_link * sizeof sh, &symbol_names, sizeof sh)) continue;
        for (size_t k = 0; k < sh.sh_size / sizeof sym && copy_out(&file, sh.sh_offset + k * sizeof sym, &sym, sizeof sym); k++) {
            const char *name = file.items + symbol_names.sh_offset + sym.st_name;
            if (ELF64_ST_TYPE(sym.st_info) != STT_OBJECT || sym.st_size == 0 || !is_c_name(name)) continue;
            if (sym.st_shndx != SHN_COMMON) {
                if (sym.st_shndx == SHN_UNDEF || sym.st_shndx >= eh.e_shnum
                    || !copy_out(&file, eh.e_shoff + sym.st_shndx * sizeof sh, &section, sizeof sh)) continue;
                if (!(section.sh_flags & SHF_WRITE) || strncmp(file.items + section_names.sh_offset + section.sh_name, ".data.rel.ro", 12) == 0
                    || (eh.e_type == ET_DYN && read_only_after_loading(&file, &eh, sym.st_value))) continue;
            }
            Global g = { .name = copy(name), .addr = sym.st_value, .size = sym.st_size };
            da_append(out, g);
        }
    }
    sb_free(file);
}

// glibc 2.41 and later refuse to load a library without a GNU_STACK program header, which TinyCC does not
// write. Appends a copy of the program headers with one added (stack not executable) to the file, and points
// the ELF header at it: the loader reads program headers from anywhere in the file.
static bool add_gnu_stack(const char *path)
{
    String_Builder file = {0};
    Elf64_Ehdr eh;
    bool ok = read_entire_file(path, &file) && file.count >= sizeof eh && memcmp(file.items, ELFMAG, SELFMAG) == 0;
    if (ok) memcpy(&eh, file.items, sizeof eh);
    size_t size = ok ? eh.e_phnum * sizeof(Elf64_Phdr) : 0;
    ok = ok && file.items[EI_CLASS] == ELFCLASS64 && eh.e_phoff + size <= file.count;
    Elf64_Phdr *ph = ok ? malloc(size + sizeof(Elf64_Phdr)) : NULL;
    if (ph) memcpy(ph, file.items + eh.e_phoff, size);
    bool has = false;
    for (size_t i = 0; ph && i < eh.e_phnum; i++) has |= ph[i].p_type == PT_GNU_STACK;
    if (ph && !has) {
        ph[eh.e_phnum] = (Elf64_Phdr){ .p_type = PT_GNU_STACK, .p_flags = PF_R | PF_W, .p_align = 16 };
        while (file.count % 8 != 0) da_append(&file, '\0');
        eh.e_phoff = file.count;
        eh.e_phnum++;
        sb_append_buf(&file, (const char *)ph, size + sizeof(Elf64_Phdr));
        memcpy(file.items, &eh, sizeof eh);
        ok = write_entire_file(path, file.items, file.count);
    }
    free(ph);
    sb_free(file);
    return ok;
}

// The copies that carry the workspace over into the library about to be loaded: every global with the
// same name, size and type (when both libraries say) that is not reset. Prints a line for each one that is not
// carried for another reason.
static void plan_copies(Globals *from, Globals *next, String_Builder *copies)
{
    for (size_t i = 0; i < next->count; i++) {
        Global *g = &next->items[i], *old = find_global(from, g->name);
        const char *why = NULL;
        if (!old || find_global(&resets, g->name) || (old->twice && g->twice)) continue;
        if (old->size != g->size) why = "size changed";
        else if (old->type && g->type && strcmp(old->type, g->type) != 0) why = "type changed";
        else if (g->twice) why = "TinyCC names two statics so, and does not say whose";
        if (why) send_text("stderr", temp_sprintf("reset: %s (%s)\n", g->name, why));
        else sb_appendf(copies, "%zx %zx %zx\n", old->addr, g->addr, g->size);
    }
}

// A definition cell was run again: the globals it defines start again from their initializers. Prints a line
// for each one that had a value. They are the globals in a #line file it had, or without debug information,
// those the definitions before it gain from it, found by compiling them with and without it.
static void reset_globals_of(const char *id)
{
    for (size_t i = 0; workspace.items[0].file && i < workspace.count; i++) {
        const char *name = workspace.items[i].name, *owner = NULL;
        for (size_t k = 0; k < file_owners.count && !owner; k++)
            if (strcmp(file_owners.items[k].file, workspace.items[i].file) == 0) owner = file_owners.items[k].id;
        if (!owner || strcmp(owner, id) != 0 || find_global(&resets, name)) continue;
        Global reset = { .name = copy(name) };
        da_append(&resets, reset);
        send_text("stderr", temp_sprintf("reset: %s (definition re-run)\n", name));
    }
    if (workspace.items[0].file) return;
    Globals with = {0}, without = {0};
    String_Builder log = {0};
    const char *src = temp_sprintf("%s/prefix.c", dir), *obj = temp_sprintf("%s/prefix.o", dir);
    if (write_prefix(src, id, true) && compile(src, obj, OBJECT, &log)) read_globals(obj, &with);
    if (write_prefix(src, id, false) && compile(src, obj, OBJECT, &log)) read_globals(obj, &without);
    for (size_t i = 0; i < with.count; i++) {
        const char *name = with.items[i].name;
        if (find_global(&without, name) || !find_global(&workspace, name) || find_global(&resets, name)) continue;
        Global reset = { .name = copy(name) };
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

// Which HJKernel this is, from ./nob (see version_flags() in nob.c): "" when built some other way.
#ifndef HJ_COMMIT
#  define HJ_COMMIT ""
#  define HJ_CHANGED ""
#  define HJ_BRANCH ""
#  define HJ_SOURCE ""
#  define HJ_REMOTE "https://github.com/MicSier/HJKernel"
#endif

// This build as "1a2b3c4d5e6f (main)", with "+changes" when its files differed from that commit.
static const char *build_version(void)
{
    static char version[160];
    if (!HJ_COMMIT[0]) return "unknown (not built by ./nob in a git clone)";
    snprintf(version, sizeof version, "%.12s%s (%s)", HJ_COMMIT, HJ_CHANGED[0] ? "+changes" : "", HJ_BRANCH);
    return version;
}

#ifndef _WIN32
// Names a statement cell in messages: its first line of code, e.g. `counter++;`.
static char *cell_label(const char *code)
{
    String_View rest = sv_from_cstr(code), line = {0};
    while (rest.count > 0) { // the first line that is neither blank nor magic
        line = sv_trim(sv_chop_by_delim(&rest, '\n'));
        if (line.count > 0 && !sv_starts_with(line, sv_from_cstr("//%"))) break;
        line.count = 0;
    }
    String_Builder label = {0};
    sb_appendf(&label, "`%.*s%s`", line.count > 40 ? 40 : (int)line.count, line.data, line.count > 40 ? "..." : "");
    sb_append_null(&label);
    return label.items;
}

// The host's newest checkpoint took over: the workspace is again the one saved before the cell it ran.
// Returns that cell's label.
static char *restore_saved(void)
{
    free_globals(&workspace);
    free_globals(&resets);
    Saved s = saved.items[--saved.count];
    workspace = s.workspace;
    resets = s.resets;
    return s.label;
}

// True when a host is waiting for a command. Handles first what it said since the last one: its process
// ended between cells, and a checkpoint took over (or none could).
static bool host_ready(void)
{
    String_Builder payload = {0};
    Answer a;
    while (host.answers >= 0 && (a = host_answer(false, &payload)) != HOST_NONE) {
        if (a == HOST_BACK && saved.count > 0) {
            char *label = restore_saved();
            send_text("stderr", temp_sprintf("(the host process ended between cells: the workspace is back to before %s)\n", label));
            free(label);
        } else {
            forget_workspace();
        }
    }
    while (waitpid(-1, NULL, WNOHANG) > 0) {} // dropped checkpoints, which come to us (see main())
    sb_free(payload);
    return host.answers >= 0;
}

// "signal 11" -> "SIGSEGV (Segmentation fault)", "exit 3" -> "exit(3)"
static const char *end_of(const char *how)
{
    static const char *names[32] = { [SIGABRT] = "SIGABRT", [SIGBUS] = "SIGBUS", [SIGFPE] = "SIGFPE", [SIGILL] = "SIGILL",
                                     [SIGINT] = "SIGINT", [SIGKILL] = "SIGKILL", [SIGSEGV] = "SIGSEGV", [SIGTERM] = "SIGTERM" };
    int code;
    if (sscanf(how, "signal %d", &code) == 1)
        return temp_sprintf("%s (%s)", code > 0 && code < 32 && names[code] ? names[code] : temp_sprintf("signal %d", code), strsignal(code));
    if (sscanf(how, "exit %d", &code) == 1) return temp_sprintf("exit(%d)", code);
    return "the host process ended";
}

// "signal 11" -> "cell was terminated by SIGSEGV (Segmentation fault)", "exit 3" -> "cell called exit(3)"
static void describe_end(const char *how, String_Builder *error)
{
    const char *verb = strncmp(how, "signal", 6) == 0 ? "cell was terminated by " : strncmp(how, "exit", 4) == 0 ? "cell called " : "";
    sb_appendf(error, "%s%s", verb, end_of(how));
    snprintf(cell_end, sizeof cell_end, "%s", end_of(how));
}

// Runs function from library in the host, sending its output while it runs. Globals carry over from the
// workspace; once the cell has run, the workspace before it is saved for the host's new checkpoint. On
// failure (an error, a crash, an interrupt, exit()), error says why. ms: load, fork and run times.
// The host loaded the libraries of //%use: lines when it started; when the definitions name others, it ends,
// and the next statement cell starts a host that loads them.
static void end_host_if_uses_changed(void)
{
    Uses all = {0};
    active_uses(NULL, &all);
    bool changed = host.commands >= 0 && strcmp(host_uses ? host_uses : "", paths_of(&all)) != 0;
    free(all.items);
    if (!changed) return;
    close_host();
    if (workspace.count > 0)
        send_text("stderr", "(the libraries of //%use: lines changed: a new host process loads them, so globals start again from their initializers)\n");
    clear_globals(&workspace);
    clear_globals(&resets);
    keep_saved(0);
}

#ifdef __linux__
static bool file_bytes(const char *path, size_t address, size_t size, String_Builder *out);
#endif
static bool is_built(const Use *use) { return strstr(use->spec, "impl=") != NULL; }

#ifdef __linux__
// The builds of a //%use: line's header that the hosts of this session may have loaded, and what takes the
// library's globals from each to the newest (the host's reload command).
typedef struct { char *spec, *command; char **paths; size_t count; } Rebuilt;
static struct { Rebuilt *items; size_t count, capacity; } rebuilt = {0};

// Adds a build to the line's. starts: gets the globals of the last build that start again, and why.
static void add_build(const char *spec, const char *last, const char *path, String_Builder *starts)
{
    Rebuilt *r = NULL;
    for (size_t i = 0; i < rebuilt.count && !r; i++) if (strcmp(rebuilt.items[i].spec, spec) == 0) r = &rebuilt.items[i];
    if (!r) {
        da_append(&rebuilt, ((Rebuilt){ .spec = copy(spec) }));
        r = &rebuilt.items[rebuilt.count - 1];
    }
    bool known = false;
    for (size_t i = 0; i < r->count; i++) known |= strcmp(r->paths[i], last) == 0;
    if (!known) {
        r->paths = realloc(r->paths, (r->count + 1) * sizeof *r->paths);
        r->paths[r->count++] = copy(last);
    }
    Globals next = {0}, from = {0};
    String_Builder command = {0}, a = {0}, b = {0};
    read_globals(path, &next);
    sb_appendf(&command, "%s\n%s\n", spec, path);
    for (size_t i = 0; i < r->count; i++) {
        if (strcmp(r->paths[i], path) == 0) continue;
        read_globals(r->paths[i], &from);
        sb_appendf(&command, "from %s\n", r->paths[i]);
        for (size_t k = 0; k < next.count; k++) {
            const Global *g = &next.items[k], *old = find_global(&from, g->name);
            if (!old) continue;
            const char *why = old->size != g->size ? "its size changed" : old->type && g->type && strcmp(old->type, g->type) != 0 ? "its type changed"
                              : old->twice || g->twice ? "two have that name" : NULL;
            // Pointers are not in the file as they are loaded: the host sees whether one still has its first value.
            if (!why && g->type && !strchr(g->type, '*') && file_bytes(r->paths[i], old->addr, old->size, &a) && file_bytes(path, g->addr, g->size, &b)
                && memcmp(a.items, b.items, g->size) != 0) why = "its initializer changed";
            sb_appendf(&command, "%zx %zx %zx\n", why ? (size_t)-1 : old->addr, g->addr, g->size);
            if (why && strcmp(r->paths[i], last) == 0) sb_appendf(starts, "%s%s (%s)", starts->count ? ", " : "", g->name, why);
        }
    }
    sb_append_null(&command);
    free(r->command);
    r->command = command.items;
    known = false;
    for (size_t i = 0; i < r->count; i++) known |= strcmp(r->paths[i], path) == 0;
    if (!known) {
        r->paths = realloc(r->paths, (r->count + 1) * sizeof *r->paths);
        r->paths[r->count++] = copy(path);
    }
    free_globals(&next);
    free_globals(&from);
    sb_free(a);
    sb_free(b);
}

// Before a cell is built: builds the libraries again whose header, or a file it includes, changed on disk, and
// those that are linked with them. They go to the host with the next cell that runs, which keeps its state. built: gets
// the names of those headers, for //%time. False, with error, when one does not build; the next cell tries again.
static bool refresh_uses(String_Builder *built, String_Builder *error)
{
    bool moved = false;
    for (size_t i = 0; i < defs.count; i++) {
        Def *d = &defs.items[i];
        for (size_t k = 0; k < d->uses.count; k++) {
            Use *u = &d->uses.items[k], fresh = {0};
            const char *file = changed_file(u->files);
            if (file && !is_built(u)) { // the host cannot load a second one of the same name
                send_text("stderr", temp_sprintf("(%s changed on disk, and the host still has the one from before: restart the kernel to load it)\n", u->spec));
                String_Builder files = {0};
                stamp_of(u->path, &files);
                sb_append_null(&files);
                free(u->files);
                u->files = files.items;
            }
            if (!is_built(u) || (!file && !moved)) continue;
            Uses before = {0};
            active_uses(d->id, &before);
            if (k > 0) da_append_many(&before, d->uses.items, k);
            const char *name = temp_sprintf("%.*s", (int)strcspn(u->spec, " "), u->spec), *impl = strstr(u->spec, "impl=") + 5;
            double start = now_ms();
            bool ok = use_header(name, impl, &before, d->code, &fresh, error);
            free(before.items);
            if (!ok) return false; // u->files stays: still changed
            if (fresh.built) sb_appendf(built, "%s%s", built->count ? ", " : "", name);
            free(u->files);
            u->files = fresh.files;
            u->built = fresh.built;
            free(fresh.cflags);
            if (strcmp(u->path, fresh.path) == 0) { // saved without a change
                free(fresh.path);
                continue;
            }
            moved = true;
            String_Builder starts = {0};
            add_build(u->spec, u->path, fresh.path, &starts);
            const char *slash = file ? strrchr(file, '/') : NULL, *base = slash ? slash + 1 : file ? file : name;
            send_text("stderr", temp_sprintf("(%s changed on disk: %s%s%s%s%.*s)\n", base, strcmp(base, name) == 0 ? "it is" : name, strcmp(base, name) == 0 ? "" : " is",
                                             fresh.built ? temp_sprintf(now_ms() - start < 1000 ? " built again in %.0f ms" : " built again in %.1f s",
                                                                        now_ms() - start < 1000 ? now_ms() - start : (now_ms() - start) / 1e3) : " loaded again from the cache",
                                             starts.count ? "; in it start again: " : "", (int)starts.count, starts.items ? starts.items : ""));
            sb_free(starts);
            free(u->path);
            u->path = fresh.path;
        }
    }
    if (!moved) return true;
    while (kept.count > 0) remove_kept(kept.items[0].name); // they are processes with the old one
    Uses all = {0};
    active_uses(NULL, &all);
    free(host_uses);
    host_uses = copy(paths_of(&all));
    free(all.items);
    return true;
}

// Takes the host to the newest builds, if it is not there.
static bool send_rebuilt(String_Builder *error)
{
    for (size_t i = 0; i < rebuilt.count; i++) {
        bool used = false;
        for (size_t k = 0; k < defs.count; k++)
            for (size_t j = 0; j < defs.items[k].uses.count; j++) used |= strcmp(defs.items[k].uses.items[j].spec, rebuilt.items[i].spec) == 0;
        if (!used) continue;
        String_Builder payload = {0};
        send_command("reload", rebuilt.items[i].command);
        Answer a = host_answer(true, &payload);
        if (a != HOST_OK) sb_appendf(error, "the host could not load the new build of %s: %s", rebuilt.items[i].spec, a == HOST_ERROR ? payload.items : "it ended");
        if (a != HOST_OK && a != HOST_ERROR) close_host();
        sb_free(payload);
        if (a != HOST_OK) return false;
    }
    return true;
}
#endif

// A new host loads the definitions' libraries first, so that every cell library finds them.
static bool load_uses(String_Builder *error)
{
    Uses all = {0};
    active_uses(NULL, &all);
    free(host_uses);
    host_uses = copy(paths_of(&all));
    String_Builder payload = {0}, command = {0};
    sb_appendf(&command, "%s\n", hj_library); // hj.h's functions first: a library may display
    for (size_t i = 0; i < all.count; i++) {
        if (is_built(&all.items[i])) sb_appendf(&command, "=%s\t%s\n", all.items[i].spec, all.items[i].path);
        else                         sb_appendf(&command, "%s\n", all.items[i].path);
    }
    sb_append_null(&command);
    free(all.items);
    if (*host_uses) send_command("use", command.items);
    sb_free(command);
    if (!*host_uses) return true;
    Answer a = host_answer(true, &payload);
    if (a != HOST_OK) {
        sb_appendf(error, "the host could not load the libraries of //%%use: lines: %s", a == HOST_ERROR ? payload.items : "it ended");
        close_host();
    }
    sb_free(payload);
    return a == HOST_OK;
}

// A host waiting for a command, started (with the definitions' libraries) if none is.
static bool ensure_host(String_Builder *error)
{
    end_host_if_uses_changed();
#ifdef __linux__
    if (host_ready()) return send_rebuilt(error);
#else
    if (host_ready()) return true;
#endif
    forget_workspace();
    if (!start_host()) {
        sb_appendf(error, "could not start the host process: %s", strerror(errno));
        return false;
    }
    return load_uses(error);
}

// The next name of a //%watch: line into word, separated by blanks or commas; NULL when there is none.
static const char *watch_word(const char *p, char word[128])
{
    p += strspn(p, " \t,");
    size_t n = strcspn(p, " \t,\r\n");
    if (*p == '\0' || n == 0) return NULL;
    snprintf(word, 128, "%.*s", (int)n, p);
    return p + n;
}

// A printf format for the numbers of a value ("//%watch: xi:%.15g"): flags, width and precision, then the
// conversion. The length modifier is the kernel's to choose, from the number's type.
typedef struct { char flags[16], conversion; } Format;

static const Format *number_format; // of the preview being made; NULL: the usual one

static bool format_is_integer(const Format *f) { return strchr("diuxXo", f->conversion) != NULL; }

// Takes the ":%.15g" off a watched word. False when what follows the colon is not one conversion of a number.
static bool take_format(char *word, Format *f)
{
    *f = (Format){0};
    char *p = strchr(word, ':');
    if (!p) return true;
    *p++ = '\0';
    if (*p != '%') return false;
    const char *from = p++;
    p += strspn(p, "-+#0");
    for (int digits = 0; isdigit((unsigned char)*p); p++) if (++digits > 2) return false;
    if (*p == '.') {
        p++;
        for (int digits = 0; isdigit((unsigned char)*p); p++) if (++digits > 2) return false;
    }
    size_t n = (size_t)(p - from);
    if (n >= sizeof f->flags) return false;
    memcpy(f->flags, from, n);
    p += strspn(p, "hlLqjzt"); // as in "%lf" and "%zu"
    if (*p == '\0' || !strchr("aAeEfFgGdiuxXo", *p) || p[1] != '\0') return false;
    f->conversion = *p;
    return true;
}

static bool format_fits(const Format *f, const DwarfType *t, int depth);
static bool has_view(const Global *g);
static const DwarfType *bare(const DwarfType *t);

// Whether a watched global can be shown with the format after its name, if there is one.
static bool check_format(const Global *g, const char *name, const char *text, const Format *f, bool valid, String_Builder *error)
{
    const DwarfType *t = bare(g->dtype);
    if (t && t->kind == DW_POINTER && has_view(g)) t = t->target; // "//%view xs[n]": its elements
    if (!valid)
        sb_appendf(error, "//%%watch: %s: the format must be one printf conversion of a number, without spaces, like %%.15g, %%.3e or %%x", text);
    else if (f->conversion && !g->dtype)
        sb_appendf(error, "//%%watch: %s: the type of %s is not known, so it cannot have a format: %s writes no debug information", text, name, session_cc);
    else if (f->conversion && !format_fits(f, t, 0))
        sb_appendf(error, "//%%watch: %s: %%%c is for %s, and %s has none", text, f->conversion,
                   format_is_integer(f) ? "integers" : "floating-point numbers", name);
    return error->count == 0;
}

static bool host_run(const char *library, const char *function, const char *code, double ms[3], String_Builder *error)
{
    static Globals next = {0};
    if (!ensure_host(error)) return false;
    String_Builder command = {0}, payload = {0};
    sb_appendf(&command, "%s\n%s\n", library, function);
#ifdef __linux__
    read_globals(library, &next);
    char word[128], text[128];
    for (const char *p = watch_line; p && (p = watch_word(p, word));) {
        Format format;
        strcpy(text, word);
        bool valid = take_format(word, &format);
        const Global *g = find_global(&next, word);
        if (!g) sb_appendf(error, "//%%watch: no global is named %s (a variable in braces, a static or a const one of a cell is not a global)", word);
        if (!g || !check_format(g, word, text, &format, valid, error)) {
            sb_free(command);
            return false;
        }
    }
    watched = &next;
    plan_copies(&workspace, &next, &command);
#endif
    sb_append_null(&command);
    send_command("run", command.items);
    cell_end[0] = '\0';

    Answer a = host_answer(true, &payload);
    settle_viewers(a == HOST_OK);
    int result = 0, checkpoints = 0, dropped = 0;
    if (a == HOST_OK) {
        sscanf(payload.items, "%lf %lf %lf %d %d %d", &ms[0], &ms[1], &ms[2], &result, &checkpoints, &dropped);
        if (dropped > 0) waitpid(dropped, NULL, 0); // a checkpoint the host ended, which came to us (see main())
        Saved before = { workspace, resets, cell_label(code) };
        da_append(&saved, before);
        keep_saved((size_t)checkpoints);
        workspace = next;
        workspace.defs = defs_files();
        next = (Globals){0};
        resets = (Globals){0};
        if (result != 0) sb_appendf(error, "cell exited with exit code %d", result);
        if (result != 0) snprintf(cell_end, sizeof cell_end, "exit code %d", result);
    } else if (a == HOST_ERROR) {
        sb_append_cstr(error, payload.items); // the library did not load
        snprintf(cell_end, sizeof cell_end, "its library did not load");
    } else {
        describe_end(a == HOST_GONE ? "" : payload.items, error); // GONE: no process was left to say how
        if (a == HOST_BACK) {
            sb_append_cstr(error, "; the workspace is as it was before the cell");
        } else {
            while (host.answers >= 0) host_answer(true, &command); // after "ended", the end of the pipe
            forget_workspace();
        }
    }
    sb_free(command);
    sb_free(payload);
    return a == HOST_OK && result == 0;
}

// Runs a test cell's library in a copy of the host, on its globals as initialized; nothing it does stays.
// On failure (an error, a crash, an interrupt, exit()), error says why. ms: load and run times.
// Runs a statement cell in copies of the host (test in hjhost.c), times times, keeping nothing. from: NULL
// for the current state, "" for the definitions alone (globals as initialized, as for a test cell), or the
// name of a statement cell whose kept state the copies start from. With times > 1, prints the run times.
static bool host_copies(const char *library, const char *from, int times, double ms[3], String_Builder *error)
{
    static Globals next = {0};
    String_Builder payload = {0}, command = {0};
    int result = 0;
    double low = 0, high = 0;
    cell_end[0] = '\0';
    if (!ensure_host(error)) return false;
    Kept *k = from && *from ? find_kept(from) : NULL;
    if (from && *from && !k) {
        sb_appendf(error, "%s has not run since the host started (or a library changed, or an undo or a crash went back before it): run it, then this cell", from);
        return false;
    }
    sb_appendf(&command, "%s\n%s\nhj_cell\n%d\n", k ? from : "", library, times);
#ifdef __linux__
    if (!from || k) {
        read_globals(library, &next);
        plan_copies(k ? &k->globals : &workspace, &next, &command);
    }
#endif
    sb_append_null(&command);
    send_command("test", command.items);
    sb_free(command);
    Answer a = host_answer(true, &payload);
    settle_viewers(false); // a copy's
    if (a == HOST_OK) {
        sscanf(payload.items, "%lf %lf %lf %lf %d", &ms[0], &low, &ms[2], &high, &result);
        if (times > 1)
            send_text("stdout", temp_sprintf("repeat: %d runs from %s: min %.3f ms, median %.3f ms, max %.3f ms\n", times,
                                             !from ? "the current state" : *from ? from : "the definitions", low, ms[2], high));
        if (result != 0) sb_appendf(error, "cell exited with exit code %d", result);
        if (result != 0) snprintf(cell_end, sizeof cell_end, "exit code %d", result);
    } else if (a == HOST_ERROR) {
        sb_append_cstr(error, payload.items);
        snprintf(cell_end, sizeof cell_end, "its library did not load");
    } else {
        describe_end(a == HOST_BACK ? payload.items : "", error);
        while (a != HOST_BACK && host.answers >= 0) host_answer(true, &payload); // the host ended
        if (a != HOST_BACK) forget_workspace();
    }
    sb_free(payload);
    return a == HOST_OK && result == 0;
}

static bool host_test(const char *library, double ms[3], String_Builder *error)
{
    return host_copies(library, "", 1, ms, error);
}

// After a named statement cell ran, the host keeps the state under its name, for //%from: cells.
static void host_keep(const char *name)
{
    String_Builder payload = {0};
    remove_kept(name);
    send_command("keep", name);
    Answer a = host_answer(true, &payload);
    if (a == HOST_OK) {
        Kept k = { copy(name), {0} };
        for (size_t i = 0; i < workspace.count; i++) da_append(&k.globals, copy_global(&workspace.items[i]));
        da_append(&kept, k);
    } else {
        send_text("stderr", temp_sprintf("note: the state after this cell could not be kept for //%%from: %s: %s\n", name,
                                         a == HOST_ERROR ? payload.items : "the host ended"));
        if (a != HOST_ERROR) forget_workspace();
    }
    sb_free(payload);
}

#ifndef _WIN32
// The first line of a shell command's output, or "" (timeout: it gives up on a network that does not answer).
static const char *first_line(const char *command)
{
    static char line[4096];
    FILE *f = popen(temp_sprintf("GIT_TERMINAL_PROMPT=0 GIT_SSH_COMMAND='ssh -o BatchMode=yes' timeout 20 %s 2>/dev/null </dev/null",
                                 command), "r");
    line[0] = '\0';
    if (f && !fgets(line, sizeof line, f)) line[0] = '\0';
    if (f) pclose(f);
    line[strcspn(line, "\r\n")] = '\0';
    return line;
}

// s in single quotes for the shell.
static const char *quoted(const char *s)
{
    String_Builder sb = {0};
    da_append(&sb, '\'');
    for (; *s; s++) {
        if (*s == '\'') sb_append_cstr(&sb, "'\\''");
        else da_append(&sb, *s);
    }
    da_append(&sb, '\'');
    sb_append_null(&sb);
    const char *q = temp_sprintf("%s", sb.items);
    sb_free(sb);
    return q;
}

// The remote as shown: without a user name or token ("https://token@github.com/..." -> "https://github.com/...").
static const char *shown_remote(void)
{
    const char *scheme = strstr(HJ_REMOTE, "://"), *at = scheme ? strchr(scheme + 3, '@') : NULL;
    const char *slash = scheme ? strchr(scheme + 3, '/') : NULL;
    if (!at || (slash && slash < at)) return HJ_REMOTE;
    return temp_sprintf("%.*s%s", (int)(scheme + 3 - HJ_REMOTE), HJ_REMOTE, at + 1);
}

// "//%version": which HJKernel runs this notebook, and how it stands to main on GitHub (git ls-remote), so that
// a notebook from another project is not run by a development build without knowing it.
static bool version(const char *code, String_Builder *error)
{
    String_View rest = sv_from_cstr(code), line = {0};
    while (line.count == 0 && rest.count > 0) line = next_line(&rest);
    if (!sv_eq(line, sv_from_cstr("//%version")) || sv_trim(rest).count > 0) {
        sb_append_cstr(error, "//%version must be alone in its cell");
        return false;
    }
    String_Builder out = {0};
    sb_appendf(&out, "HJKernel %s%s%s\n", build_version(), HJ_SOURCE[0] ? ", built in " : "", HJ_SOURCE);
    if (HJ_COMMIT[0]) {
        char main_commit[64] = "";
        sscanf(first_line(temp_sprintf("git -c http.lowSpeedLimit=1 -c http.lowSpeedTime=10 ls-remote %s refs/heads/main",
                                       quoted(HJ_REMOTE))), "%63[0-9a-f]", main_commit);
        const char *git = temp_sprintf("git -C %s", quoted(HJ_SOURCE));
        bool known = strcmp(first_line(temp_sprintf("%s cat-file -t %s", git, main_commit)), "commit") == 0;
        long behind = known ? atol(first_line(temp_sprintf("%s rev-list --count %s..%s", git, HJ_COMMIT, main_commit))) : 0;
        long ahead = known ? atol(first_line(temp_sprintf("%s rev-list --count %s..%s", git, main_commit, HJ_COMMIT))) : 0;
        if (!main_commit[0]) {
            sb_appendf(&out, "Could not reach %s to compare this build with its main.\n", shown_remote());
        } else if (strcmp(main_commit, HJ_COMMIT) == 0) {
            sb_appendf(&out, "This is the latest main of %s.\n", shown_remote());
        } else if (!known) {
            sb_appendf(&out, "Main of %s is %.12s, which this clone has not fetched: this build is older than main.\n"
                             "Update with: git pull && ./nob\n", shown_remote(), main_commit);
        } else if (ahead == 0) {
            sb_appendf(&out, "This build is %ld commit%s behind main of %s (%.12s).\nUpdate with: git pull && ./nob\n",
                       behind, behind == 1 ? "" : "s", shown_remote(), main_commit);
        } else {
            sb_appendf(&out, "This is a development build: %ld commit%s that main of %s does not have", ahead,
                       ahead == 1 ? "" : "s", shown_remote());
            if (behind > 0) sb_appendf(&out, ", and %ld commit%s behind it", behind, behind == 1 ? "" : "s");
            sb_appendf(&out, " (main is %.12s).\n", main_commit);
        }
        if (HJ_CHANGED[0]) sb_append_cstr(&out, "Its files had changes not committed, so no commit describes it exactly.\n");
    }
    sb_append_null(&out);
    send_text("stdout", out.items);
    sb_free(out);
    return true;
}
#endif

// "//%undo": the host's newest checkpoint takes over, so the workspace is as before the last statement cell.
static bool undo(const char *code, String_Builder *error)
{
    String_Builder payload = {0};
    bool ok = false;
    String_View rest = sv_from_cstr(code), line = {0};
    while (line.count == 0 && rest.count > 0) line = next_line(&rest);
    if (!sv_eq(line, sv_from_cstr("//%undo")) || sv_trim(rest).count > 0) {
        sb_append_cstr(error, "//%undo must be alone in its cell");
    } else if (!host_ready() || saved.count == 0) {
        sb_append_cstr(error, "nothing to undo");
    } else {
        send_command("undo", "");
        Answer a = host_answer(true, &payload);
        for (size_t i = 0; i < viewers.count; i++) viewers.items[i].address = 0; // another library is the last one now
        if ((ok = a == HOST_BACK)) {
            char *label = restore_saved();
            send_text("stdout", temp_sprintf("undo: back to before %s (%zu more possible)\n", label, saved.count));
            free(label);
        } else {
            sb_append_cstr(error, a == HOST_ERROR ? payload.items : "the host process ended");
        }
    }
    sb_free(payload);
    return ok;
}

// s as the text of a JSON string (json) or of HTML.
static void append_escaped(String_Builder *sb, const char *s, bool json)
{
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (json && (c == '"' || c == '\\')) sb_appendf(sb, "\\%c", c);
        else if (json && c == '\n') sb_append_cstr(sb, "\\n");
        else if (json && c < 0x20) sb_appendf(sb, "\\u%04x", c);
        else if (!json && (c == '&' || c == '<' || c == '>')) sb_append_cstr(sb, c == '&' ? "&amp;" : c == '<' ? "&lt;" : "&gt;");
        else da_append(sb, *s);
    }
}

// The table of the cell's checks, under it: where each is, passed or failed, what it checks, and its values.
// test: "<name> of <cell>" for a test cell, else NULL; end: why the cell did not finish, or NULL; display:
// the table's display id, or NULL. A failed check fails the cell.
static void show_checks(const char *test, const char *end, const char *display, bool *ok, String_Builder *error)
{
    size_t n = checks.count, failed = 0;
    for (size_t i = 0; i < n; i++) failed += !checks.items[i].passed;
    String_Builder result = {0}, summary = {0}, html = {0}, plain = {0}, json = {0};
    const char *s = n == 1 ? "" : "s";
    if (end) {
        sb_appendf(&result, "failed: %s", end);
        if (n > 0) sb_appendf(&result, " after %zu check%s", n, s);
        if (failed > 0) sb_appendf(&result, " (%zu failed)", failed);
    } else if (failed) {
        sb_appendf(&result, "%zu of %zu check%s failed", failed, n, s);
    } else if (n > 0) {
        sb_appendf(&result, "%zu check%s passed", n, s);
    } else {
        sb_append_cstr(&result, "passed, with no checks");
    }
    sb_append_null(&result);
    sb_appendf(&summary, "%s%s%s%s", test ? "test " : "", test ? test : "", test ? ": " : "", result.items);
    sb_append_null(&summary);

    sb_appendf(&html, "<div style=\"color: %s; margin-bottom: 0.3em\">", end || failed ? "#c00" : "#080");
    if (test) {
        sb_append_cstr(&html, "<b>test ");
        append_escaped(&html, test, false);
        sb_append_cstr(&html, "</b>: ");
    }
    append_escaped(&html, result.items, false);
    sb_append_cstr(&html, "</div>\n<table>\n<tr><th>line</th><th></th><th style=\"text-align: left\">check</th>"
                          "<th style=\"text-align: left\">values</th></tr>\n");
    sb_appendf(&plain, "%s\n", summary.items);
    size_t rows = 0, left_out = 0, left_out_failed = 0; // the first 100 checks, and failed ones after them up to 1000
    for (size_t i = 0; i < n; i++) {
        Check *c = &checks.items[i];
        if (rows >= 1000 || (rows >= 100 && c->passed)) {
            left_out++;
            left_out_failed += !c->passed;
            continue;
        }
        rows++;
        sb_appendf(&html, "<tr><td style=\"white-space: nowrap\">%s</td><td style=\"color: %s; white-space: nowrap\">%s</td>"
                          "<td style=\"text-align: left\"><code>", c->where,
                   c->passed ? "#080" : "#c00", c->passed ? "✓ passed" : "✗ failed");
        append_escaped(&html, c->check, false);
        sb_append_cstr(&html, "</code></td><td style=\"text-align: left\"><code>");
        append_escaped(&html, c->values, false);
        sb_append_cstr(&html, "</code></td></tr>\n");
        sb_appendf(&plain, "%6s  %s  %s%s%s\n", c->where, c->passed ? "passed" : "FAILED", c->check, *c->values ? "    " : "", c->values);
    }
    if (left_out > 0) {
        const char *more = temp_sprintf("and %zu more check%s, %zu failed", left_out, left_out == 1 ? "" : "s", left_out_failed);
        sb_appendf(&html, "<tr><td></td><td></td><td colspan=\"2\" style=\"text-align: left\">%s</td></tr>\n", more);
        sb_appendf(&plain, "        %s\n", more);
    }
    sb_append_cstr(&html, "</table>");
    sb_append_null(&html);
    sb_append_null(&plain);
    sb_append_cstr(&json, "{\"data\": {\"text/html\": \"");
    append_escaped(&json, html.items, true);
    sb_append_cstr(&json, "\", \"text/plain\": \"");
    append_escaped(&json, plain.items, true);
    sb_append_cstr(&json, "\"}, \"metadata\": {}");
    if (display) sb_appendf(&json, ", \"transient\": {\"display_id\": \"%s\"}", display); // a later run redraws it
    sb_append_cstr(&json, "}");
    send_frame("display", json.items, json.count);
    if (!end && failed) {
        *ok = false;
        sb_append_cstr(error, summary.items);
    }
    sb_free(result);
    sb_free(summary);
    sb_free(html);
    sb_free(plain);
    sb_free(json);
    clear_checks();
}
#endif

#ifdef __linux__
static const DwarfType *bare(const DwarfType *t) // without typedefs and qualifiers
{
    while (t && (t->kind == DW_TYPEDEF || t->kind == DW_CONST || t->kind == DW_VOLATILE || t->kind == DW_RESTRICT))
        t = t->target;
    return t;
}

static uint64_t little_endian(const unsigned char *b, size_t n)
{
    uint64_t v = 0;
    for (size_t i = n > 8 ? 8 : n; i-- > 0;) v = v << 8 | b[i];
    return v;
}

// What a base type holds: 'f' a floating-point number, 'i' an integer, 0 neither (complex).
static char number_kind(const DwarfType *t)
{
    const char *name = t->name ? t->name : "";
    if (strstr(name, "complex")) return 0;
    if (strcmp(name, "float") == 0 || strcmp(name, "double") == 0 || strcmp(name, "long double") == 0) return 'f';
    return t->size <= 8 ? 'i' : 0;
}

// Whether a value of the type has a number in it that the format can show.
static bool format_fits(const Format *f, const DwarfType *t, int depth)
{
    t = bare(t);
    if (!t || depth > 8) return false; // damaged debug information may hold a struct inside itself
    if (t->kind == DW_BASE) return number_kind(t) == (format_is_integer(f) ? 'i' : 'f');
    if (t->kind == DW_ENUM) return format_is_integer(f);
    if (t->kind == DW_ARRAY) return format_fits(f, t->target, depth + 1);
    if (t->kind == DW_STRUCT || t->kind == DW_UNION)
        for (size_t i = 0; i < t->member_count; i++) if (format_fits(f, t->members[i].type, depth + 1)) return true;
    return false;
}

static void formatted_integer(uint64_t u, int64_t i, String_Builder *sb)
{
    char format[32];
    snprintf(format, sizeof format, "%sll%c", number_format->flags, number_format->conversion);
    if (strchr("di", number_format->conversion)) sb_appendf(sb, format, (long long)i);
    else                                         sb_appendf(sb, format, (unsigned long long)u);
}

static void formatted_float(const unsigned char *b, size_t size, String_Builder *sb)
{
    char format[32];
    float f;
    double d;
    long double l;
    snprintf(format, sizeof format, "%s%s%c", number_format->flags, size > sizeof d ? "L" : "", number_format->conversion);
    if (size == sizeof f)      memcpy(&f, b, sizeof f), sb_appendf(sb, format, f);
    else if (size == sizeof d) memcpy(&d, b, sizeof d), sb_appendf(sb, format, d);
    else if (size == sizeof l) memcpy(&l, b, sizeof l), sb_appendf(sb, format, l);
}

// A number of a base type, from its bytes: "3", "-1", "2.5", "true", "65 'A'".
static void base_value(const DwarfType *t, const unsigned char *b, String_Builder *sb)
{
    const char *name = t->name ? t->name : "";
    bool is_unsigned = strstr(name, "unsigned") != NULL;
    uint64_t u = little_endian(b, t->size);
    int64_t i = t->size < 8 && !is_unsigned && (u >> (8 * t->size - 1) & 1) ? (int64_t)(u | ~0ull << 8 * t->size) : (int64_t)u;
    char kind = number_format ? number_kind(t) : 0;
    if (kind == 'i' && format_is_integer(number_format)) {
        formatted_integer(u, i, sb);
    } else if (kind == 'f' && !format_is_integer(number_format)) {
        formatted_float(b, t->size, sb);
    } else if (strstr(name, "complex")) {
        sb_append_cstr(sb, "(complex)");
    } else if (strcmp(name, "float") == 0 && t->size == 4) {
        float f;
        memcpy(&f, b, 4);
        sb_appendf(sb, "%.6g", f);
    } else if (strcmp(name, "double") == 0 && t->size == 8) {
        double d;
        memcpy(&d, b, 8);
        sb_appendf(sb, "%.6g", d);
    } else if (strcmp(name, "long double") == 0 && t->size == sizeof(long double)) {
        long double d;
        memcpy(&d, b, sizeof d);
        sb_appendf(sb, "%.6Lg", d);
    } else if (strcmp(name, "_Bool") == 0 || strcmp(name, "bool") == 0) {
        sb_append_cstr(sb, u ? "true" : "false");
    } else if (strstr(name, "char") && t->size == 1) {
        if (is_unsigned) sb_appendf(sb, "%llu", (unsigned long long)u);
        else sb_appendf(sb, "%lld", (long long)i);
        if (u >= 32 && u < 127) sb_appendf(sb, u == '\'' || u == '\\' ? " '\\%c'" : " '%c'", (int)u);
    } else if (is_unsigned) {
        sb_appendf(sb, "%llu", (unsigned long long)u);
    } else {
        sb_appendf(sb, "%lld", (long long)i);
    }
}

static void bits_value(const DwarfMember *m, const unsigned char *b, size_t n, String_Builder *sb)
{
    uint64_t bits = little_endian(b, n) >> m->bit_offset;
    if (m->bit_size < 64) bits &= (1ull << m->bit_size) - 1;
    if (number_format && format_is_integer(number_format)) formatted_integer(bits, (int64_t)bits, sb);
    else sb_appendf(sb, "%llu", (unsigned long long)bits);
}

// Where the bytes of a value come from: 'r' and 'a' as the host's "read" takes them, or 0 (initial bytes, or a
// running host), and then neither a viewer nor a string behind a pointer can be asked for.
typedef struct { char kind; uint64_t address; } Place;

static Place place_at(Place p, size_t offset) { return p.kind ? (Place){ p.kind, p.address + offset } : p; }

static void from_hex(const char *hex, String_Builder *bytes);
static bool host_lost;       // the host ended while previews were made: whoever made them calls forget_lost()
static bool viewer_used;     // a viewer's text is in the preview
static size_t viewer_limit = 1; // times 300 bytes of a viewer's text, or 1000 of a formula and 10 of its rows, are shown

static bool ask_host(const char *tag, const char *payload, String_Builder *answer, bool *refused)
{
    if (refused) *refused = false;
    if (host_lost || !host_ready()) return false;
    send_command(tag, payload);
    Answer a = host_answer(true, answer);
    host_lost = a != HOST_OK && a != HOST_ERROR;
    if (refused) *refused = a == HOST_ERROR;
    return a == HOST_OK;
}

static void forget_lost(void)
{
    if (host_lost) forget_workspace();
    host_lost = false;
}

// Bytes of the host's memory; for kind 's', as many of size as there are to read.
static bool read_at(char kind, uint64_t address, size_t size, String_Builder *bytes)
{
    String_Builder answer = {0};
    char request[80];
    snprintf(request, sizeof request, "%c %zx %zu\n", kind, (size_t)address, size);
    bool ok = ask_host("read", request, &answer, NULL) && answer.items[0] != '-';
    if (ok) from_hex(answer.items, bytes);
    sb_free(answer);
    return ok;
}

// How many bytes the UTF-8 character at b takes, of at most n: 0 when it is none, or a control character.
static size_t character(const unsigned char *b, size_t n)
{
    size_t size = b[0] < 0x80 ? 1 : b[0] >= 0xC2 && b[0] < 0xE0 ? 2 : (b[0] & 0xF0) == 0xE0 ? 3 : b[0] >= 0xF0 && b[0] < 0xF5 ? 4 : 0;
    if (size == 0 || size > n || (size == 1 && (b[0] < 32 || b[0] == 127) && b[0] != '\n' && b[0] != '\t')) return 0;
    for (size_t i = 1; i < size; i++) if ((b[i] & 0xC0) != 0x80) return 0;
    return size;
}

// A string of n bytes at most as a C literal, cut at 40 bytes: "ball", "a \"q\"", "a long one"...
static void string_value(const unsigned char *b, size_t n, String_Builder *sb)
{
    sb_append_cstr(sb, "\"");
    size_t i = 0, size;
    for (; i < n && b[i]; i += size) {
        size = character(b + i, n - i);
        if (i + (size ? size : 1) > 40) break;
        if (b[i] == '"' || b[i] == '\\') sb_appendf(sb, "\\%c", b[i]);
        else if (b[i] == '\n' || b[i] == '\t') sb_append_cstr(sb, b[i] == '\n' ? "\\n" : "\\t");
        else if (size) sb_append_buf(sb, (const char *)b + i, size);
        else sb_appendf(sb, "\\x%02x", b[i]), size = 1;
    }
    sb_append_cstr(sb, i < n && b[i] ? "\"..." : "\"");
}

// Whether the first bytes behind a char * are text: one to freed or other memory seldom has any.
static bool is_text(const unsigned char *b, size_t n)
{
    for (size_t i = 0, size; i < n && b[i]; i += size)
        if ((size = character(b + i, n - i)) == 0) return n - i < 4 && n > 40; // cut within a character
    return true;
}

// The viewer for a type, by one of its typedefs' names or as "struct Name", or NULL.
static const Viewer *viewer_of(const DwarfType *t)
{
    for (; t && viewers.count > 0; t = t->target) {
        const char *tag = t->kind == DW_STRUCT ? "struct " : t->kind == DW_UNION ? "union " : t->kind == DW_ENUM ? "enum " : "";
        if (t->name && (t->kind == DW_TYPEDEF || *tag))
            for (size_t i = 0; i < viewers.count; i++)
                if (strncmp(viewers.items[i].type, tag, strlen(tag)) == 0 && strcmp(viewers.items[i].type + strlen(tag), t->name) == 0)
                    return &viewers.items[i];
        if (t->kind != DW_TYPEDEF && t->kind != DW_CONST && t->kind != DW_VOLATILE && t->kind != DW_RESTRICT) break;
    }
    return NULL;
}

// What the viewer says of the value at a place. When it says nothing, note says why, for after the plain preview.
static bool view_value(const Viewer *v, Place at, String_Builder *sb, char *note, size_t note_size)
{
    String_Builder text = {0};
    bool refused;
    bool ok = ask_host("view", temp_sprintf("%zx %s %c %zx", v->address, v->function, at.kind, (size_t)at.address), &text, &refused);
    note[0] = '\0';
    if (refused && strncmp(text.items, "not in", 6) != 0) snprintf(note, note_size, "  (%s %s)", v->function, text.items);
    if (ok) {
        size_t n = strlen(text.items);
        while (n > 0 && isspace((unsigned char)text.items[n - 1])) text.items[--n] = '\0';
        size_t rows = 1;
        for (const char *p = text.items; (p = strstr(p, "\\\\")); p += 2) rows++;
        bool formula = text.items[0] == '$', big = n > 1000 * viewer_limit || sb->count + n > 2000 * viewer_limit || rows > 10 * viewer_limit;
        if (formula && big) { // cut short it would not typeset, and whole it would fill the page
            snprintf(note, note_size, "  (a formula of %zu characters)", n);
            ok = false;
        } else {
            size_t cut = !formula && n > 300 * viewer_limit ? 300 * viewer_limit : n;
            while (cut < n && (text.items[cut] & 0xC0) == 0x80) cut--;
            sb_append_buf(sb, text.items, cut);
            if (cut < n) sb_append_cstr(sb, "...");
            viewer_used |= formula;
        }
    }
    sb_free(text);
    return ok;
}

// A short preview of a value from its first n bytes: a number, the first elements of an array, one level of a
// struct, a char array and what a char * points at as a string. A type's viewer comes first, wherever a value of
// that type is, unless a format was asked for: then that shows the numbers it fits. Without its type (TinyCC 0.9.27 writes none) the first bytes in hex.
static void preview(const DwarfType *t, Place at, const unsigned char *b, size_t n, String_Builder *sb, int depth)
{
    const Viewer *v = at.kind && !number_format ? viewer_of(t) : NULL;
    if (v) {
        char note[256];
        if (view_value(v, at, sb, note, sizeof note)) return;
        if (note[0]) {
            preview(t, (Place){0}, b, n, sb, depth);
            sb_append_cstr(sb, note);
            return;
        }
    }
    t = bare(t);
    size_t size = t ? dwarf_size(t) : n;
    if (!t || t->kind == DW_VOID || t->kind == DW_FUNCTION || (size > n && t->kind != DW_ARRAY && t->kind != DW_STRUCT)) {
        for (size_t i = 0; i < n && i < 16; i++) sb_appendf(sb, "%02x%s", b[i], i + 1 < n && i < 15 ? " " : n > 16 ? " ..." : "");
        return;
    }
    if (t->kind == DW_BASE) {
        base_value(t, b, sb);
    } else if (t->kind == DW_ENUM) {
        uint64_t u = little_endian(b, size);
        long long v = size < 8 && (u >> (8 * size - 1) & 1) ? (long long)(u | ~0ull << 8 * size) : (long long)u;
        const char *name = NULL;
        for (size_t i = 0; i < t->member_count && !name; i++)
            if (t->members[i].offset == v) name = t->members[i].name;
        if (number_format && format_is_integer(number_format)) formatted_integer(u, v, sb);
        else if (name) sb_appendf(sb, "%s", name);
        else sb_appendf(sb, "%lld", v);
    } else if (t->kind == DW_POINTER) {
        uint64_t p = little_endian(b, size);
        const DwarfType *to = bare(t->target);
        String_Builder text = {0};
        if (p && at.kind && to && to->kind == DW_BASE && to->name && strcmp(to->name, "char") == 0 && read_at('s', p, 44, &text)
            && is_text((const unsigned char *)text.items, text.count))
            string_value((const unsigned char *)text.items, text.count, sb);
        else if (p) sb_appendf(sb, "0x%llx", (unsigned long long)p);
        else sb_append_cstr(sb, "NULL");
        sb_free(text);
    } else if (t->kind == DW_ARRAY && t->dims > 1 && t->counts[0] > 0) { // int [3][2]: rows of int [2]
        DwarfType row = *t;
        row.counts++, row.dims--, row.size = size / (size_t)t->counts[0];
        sb_append_cstr(sb, "{");
        for (long long i = 0; i < t->counts[0] && i < 8 && (size_t)i * row.size < n; i++) {
            if (i) sb_append_cstr(sb, ", ");
            preview(&row, place_at(at, i * row.size), b + i * row.size, n - i * row.size, sb, depth);
        }
        sb_append_cstr(sb, t->counts[0] > 8 ? ", ...}" : "}");
    } else if (t->kind == DW_ARRAY) {
        const DwarfType *e = bare(t->target);
        size_t each = dwarf_size(e), count = each ? size / each : 0;
        if (count > n / (each ? each : 1)) count = n / (each ? each : 1);
        if (e && e->kind == DW_BASE && each == 1 && e->name && strstr(e->name, "char")
            && !(number_format && depth == 0 && format_is_integer(number_format))) { // a string
            string_value(b, count, sb);
            return;
        }
        sb_append_cstr(sb, "{");
        for (size_t i = 0; i < count && i < 8; i++) {
            if (i) sb_append_cstr(sb, ", ");
            if (depth > 0) { sb_append_cstr(sb, "..."); break; }
            preview(t->target, place_at(at, i * each), b + i * each, each, sb, depth + 1);
        }
        if (count > 8 && depth == 0) sb_append_cstr(sb, ", ...");
        sb_append_cstr(sb, "}");
    } else if (t->kind == DW_STRUCT || t->kind == DW_UNION) {
        if (depth > 0 || t->member_count == 0) { sb_append_cstr(sb, "{...}"); return; }
        sb_append_cstr(sb, "{");
        for (size_t i = 0; i < t->member_count && i < 8; i++) {
            const DwarfMember *m = &t->members[i];
            size_t in = m->offset > 0 ? (size_t)m->offset : 0;
            sb_appendf(sb, "%s%s = ", i ? ", " : "", m->name ? m->name : "?");
            if (in >= n) {
                sb_append_cstr(sb, "...");
            } else if (m->bit_size) {
                bits_value(m, b + in, n - in, sb);
            } else {
                preview(m->type, place_at(at, in), b + in, n - in, sb, depth + 1);
            }
        }
        if (t->member_count > 8) sb_append_cstr(sb, ", ...");
        sb_append_cstr(sb, "}");
    }
}

// The bytes at address in a library file as it would be loaded: its globals' initial values. Pointers in them
// are not relocated yet. False when the address is in no section.
static bool file_bytes(const char *path, size_t address, size_t size, String_Builder *out)
{
    String_Builder file = {0};
    Elf64_Ehdr eh;
    Elf64_Shdr sh;
    bool found = false;
    out->count = 0;
    if (read_entire_file(path, &file) && copy_out(&file, 0, &eh, sizeof eh))
        for (size_t i = 0; !found && i < eh.e_shnum && copy_out(&file, eh.e_shoff + i * sizeof sh, &sh, sizeof sh); i++) {
            if (!(sh.sh_flags & SHF_ALLOC) || address < sh.sh_addr || address + size > sh.sh_addr + sh.sh_size) continue;
            found = true;
            for (size_t k = 0; k < size; k++) {
                size_t at = sh.sh_offset + (address - sh.sh_addr) + k;
                da_append(out, sh.sh_type == SHT_NOBITS || at >= file.count ? '\0' : file.items[at]);
            }
        }
    sb_free(file);
    return found;
}

static bool defs_need_cc(const char *id);

// Where a global's definition stands in the notebook, for the order of //%whos: its cell's place, then its line.
static size_t def_place(const Global *g)
{
    for (size_t i = 0; g->file && i < defs.count; i++)
        if (strcmp(defs.items[i].file, g->file) == 0) return i;
    return defs.count;
}

static int by_place(const void *a, const void *b)
{
    const Global *x = *(Global *const *)a, *y = *(Global *const *)b;
    size_t px = def_place(x), py = def_place(y);
    if (px != py) return px < py ? -1 : 1;
    if (x->line != y->line) return x->line < y->line ? -1 : 1;
    return strcmp(x->name, y->name);
}

static Globals defined = {0}; // the globals of a library of the definitions, for known_globals(): defined.defs says which
static bool defined_built;    // whether those definitions built

// The globals of the definitions as they are now, with their types: the workspace's when its library is as new
// as the definitions, else those of a library of the definitions, built once for each state of them, whose
// globals carry their initial values. NULL when there are none.
static void name_typedefs(Globals *list);
static Globals *known_globals(void)
{
    bool live = host_ready() && workspace.count > 0;
    char *now = defs_files();
    if (live && workspace.defs && strcmp(workspace.defs, now) == 0) {
        free(now);
        name_typedefs(&workspace);
        return &workspace;
    }
    if (!defined.defs || strcmp(defined.defs, now) != 0) {
        const char *src = temp_sprintf("%s/defined.c", dir), *lib = temp_sprintf("%s/defined.so", dir);
        String_Builder log = {0}, bytes = {0};
        clear_globals(&defined);
        build_cc = is_tcc(session_cc) && defs_need_cc("") ? "cc" : session_cc;
        defined_built = (defs.count > 0 || cell_globals.count > 0) && write_prefix(src, "", true) && compile(src, lib, LIBRARY, &log);
        if (defined_built) read_globals(lib, &defined);
        for (size_t i = 0; i < defined.count; i++) {
            Global *g = &defined.items[i];
            if (!file_bytes(lib, g->addr, g->size < 4096 ? g->size : 4096, &bytes)) continue;
            g->initial = malloc(bytes.count ? bytes.count : 1);
            memcpy(g->initial, bytes.items, bytes.count);
            g->initial_size = bytes.count;
        }
        delete_file(src);
        delete_file(lib);
        sb_free(log);
        sb_free(bytes);
        defined.defs = now;
    } else {
        free(now);
    }
    name_typedefs(&defined);
    if (defined.count > 0 || !live) return defined.count > 0 ? &defined : NULL;
    return &workspace; // the definitions do not build: those loaded last
}

// The workspace's global that g of list is, as the next library would take it over, or NULL: g has its initial value.
static Global *held_global(const Globals *list, const Global *g)
{
    Global *old = host_ready() && workspace.count > 0 ? find_global(&workspace, g->name) : NULL;
    if (old && list != &workspace && (find_global(&resets, g->name) || old->size != g->size || g->twice
                                      || (old->type && g->type && strcmp(old->type, g->type) != 0))) return NULL;
    return old;
}

// The bytes of a line of the host's answer to "read".
static void from_hex(const char *hex, String_Builder *bytes)
{
    bytes->count = 0;
    for (unsigned byte; sscanf(hex, "%2x", &byte) == 1; hex += 2) da_append(bytes, (char)byte);
}

// The value of each global in list as a preview, in values (malloc'd, parallel to list): from the host when the
// workspace holds the global as the next library would take it over, else its initial value, marked so. typeset
// (malloc'd, or NULL for no interest): which hold a viewer's formula.
static bool as_array(const Global *g, const String_Builder *bytes, DwarfType *array, uint64_t *address);
static bool previews(Globals *list, char ***values, bool **typeset, String_Builder *error)
{
    bool ok = true;
    Global **held = calloc(list->count, sizeof *held);
    char **lines = calloc(list->count, sizeof *lines);
    String_Builder request = {0}, answer = {0}, value = {0}, bytes = {0};
    for (size_t i = 0; i < list->count; i++) {
        Global *old = held[i] = held_global(list, &list->items[i]);
        if (old) sb_appendf(&request, "r %zx %zu\n", old->addr, old->size < 4096 ? old->size : 4096);
    }
    if (request.count > 0) {
        sb_append_null(&request);
        send_command("read", request.items);
        Answer a = host_answer(true, &answer);
        ok = a == HOST_OK;
        if (!ok) sb_append_cstr(error, a == HOST_ERROR ? answer.items : "the host process ended");
        if (!ok && a != HOST_ERROR) forget_workspace();
        char *p = answer.items; // a line per request, in the order asked
        for (size_t i = 0; ok && i < list->count && p && *p; i++) {
            if (!held[i]) continue;
            lines[i] = p;
            p = strchr(p, '\n');
            if (p) *p++ = '\0';
        }
    }
    *values = calloc(list->count, sizeof **values);
    if (typeset) *typeset = calloc(list->count, sizeof **typeset);
    for (size_t i = 0; ok && i < list->count; i++) {
        Global *g = &list->items[i];
        const char *hex = lines[i];
        value.count = bytes.count = 0;
        viewer_used = false;
        DwarfType array;
        uint64_t address;
        if (held[i] && hex && *hex != '-') {
            from_hex(hex, &bytes);
            if (as_array(g, &bytes, &array, &address)) {
                if (read_at('a', address, array.size < 4096 ? array.size : 4096, &bytes))
                    preview(&array, (Place){ 'a', address }, (const unsigned char *)bytes.items, bytes.count, &value, 0);
                else
                    sb_append_cstr(&value, "(cannot be read)");
            } else {
                preview(g->dtype, (Place){ 'r', held[i]->addr }, (const unsigned char *)bytes.items, bytes.count, &value, 0);
            }
        } else if (held[i]) {
            sb_append_cstr(&value, "(cannot be read)");
        } else if (g->initial) {
            preview(g->dtype, (Place){0}, (const unsigned char *)g->initial, g->initial_size, &value, 0);
            sb_append_cstr(&value, "  (initial value)");
        } else {
            sb_append_cstr(&value, "(not loaded yet)");
        }
        sb_append_null(&value);
        (*values)[i] = copy(value.items);
        if (typeset) (*typeset)[i] = viewer_used;
    }
    free(held);
    free(lines);
    sb_free(request);
    sb_free(answer);
    sb_free(value);
    sb_free(bytes);
    return ok; // the caller ends with forget_lost(): list may be the workspace
}

// "//%view xs[n]": the pointer xs is shown as an array of n elements, n a number or an integer global.
typedef struct { char *name, *length; long long count; } View;
static struct { View **items; size_t count, capacity; } views = {0}; // pointers: a row's type points at count

static View *find_view(const char *name)
{
    for (size_t i = 0; i < views.count; i++) if (strcmp(views.items[i]->name, name) == 0) return views.items[i];
    return NULL;
}

static bool has_view(const Global *g) { return find_view(g->name) != NULL; }

// The value of an integer global now, for a view's length; false when there is none of that name.
static bool integer_global(const char *name, long long *value)
{
    Globals *list = known_globals();
    Global *g = list ? find_global(list, name) : NULL, *held = g ? held_global(list, g) : NULL;
    const DwarfType *t = g ? bare(g->dtype) : NULL;
    if (!t || t->size > 8 || (t->kind != DW_ENUM && (t->kind != DW_BASE || strcmp(t->name, "float") == 0 || strcmp(t->name, "double") == 0)))
        return false;
    String_Builder bytes = {0};
    if (held) read_at('r', held->addr, t->size, &bytes);
    else if (g->initial) sb_append_buf(&bytes, g->initial, g->initial_size);
    uint64_t u = bytes.count >= t->size ? little_endian((const unsigned char *)bytes.items, t->size) : 0;
    if (t->size < 8 && u >> (8 * t->size - 1) && !(t->name && strstr(t->name, "unsigned"))) u = 0; // negative
    *value = (long long)u;
    sb_free(bytes);
    return true;
}

// The array that a pointer global with a view stands for, given the pointer's bytes.
static bool as_array(const Global *g, const String_Builder *bytes, DwarfType *array, uint64_t *address)
{
    View *v = find_view(g->name);
    const DwarfType *t = v ? bare(g->dtype) : NULL;
    if (!t || t->kind != DW_POINTER || bytes->count != 8 || dwarf_size(t->target) == 0) return false;
    *address = little_endian((const unsigned char *)bytes->items, 8);
    if (isdigit((unsigned char)v->length[0])) v->count = atoll(v->length);
    else if (!integer_global(v->length, &v->count)) return false;
    if (v->count > 1000000000) v->count = 1000000000;
    if (*address == 0 || v->count <= 0) return false;
    *array = (DwarfType){ .kind = DW_ARRAY, .target = t->target, .counts = &v->count, .dims = 1,
                          .size = (size_t)v->count * dwarf_size(t->target), .complete = true };
    return true;
}

// A cell of "//%view xs[n]" lines ("//%view xs" ends it): sets them, and prints what they show.
static bool view_lines(const char *code, String_Builder *error)
{
    Globals *list = known_globals();
    String_View rest = sv_from_cstr(code);
    while (rest.count > 0) {
        String_View line = next_line(&rest);
        char name[128] = "", length[128] = "", end[4] = "";
        if (line.count == 0) continue;
        const char *text = temp_sprintf("%.*s", (int)line.count, line.data);
        int fields = sscanf(text, "//%%view %127[A-Za-z0-9_] [ %127[A-Za-z0-9_] %3s", name, length, end);
        if (!sv_starts_with(line, sv_from_cstr("//%view")) || fields == 2 || fields < 1 || (fields == 3 && strcmp(end, "]") != 0)) {
            sb_appendf(error, "a cell with //%%view holds only lines like //%%view xs[10], //%%view xs[n] or //%%view xs, not: %s", text);
            return false;
        }
        Global *g = list ? find_global(list, name) : NULL;
        const DwarfType *t = g ? bare(g->dtype) : NULL;
        long long count = 0;
        if (!g) sb_appendf(error, "no global is named %s", name);
        else if (!t) sb_appendf(error, "the type of %s is not known: %s writes no debug information", name, session_cc);
        else if (t->kind != DW_POINTER || dwarf_size(t->target) == 0) sb_appendf(error, "%s is not a pointer to elements", name);
        else if (fields == 3 && !isdigit((unsigned char)length[0]) && !integer_global(length, &count))
            sb_appendf(error, "%s is not a number or an integer global", length);
        if (error->count > 0) return false;
        View *v = find_view(name);
        if (fields == 1 && v) {
            size_t i = 0;
            while (views.items[i] != v) i++;
            views.items[i] = views.items[--views.count];
            forget_shown(); // rows may point at its count
            free(v->name), free(v->length), free(v);
        } else if (fields == 3) {
            if (!v) {
                v = calloc(1, sizeof *v);
                v->name = copy(name);
                da_append(&views, v);
            }
            free(v->length);
            v->length = copy(length);
        }
        char **values = NULL;
        if (previews(&(Globals){ .items = g, .count = 1 }, &values, NULL, error)) send_text("stdout", temp_sprintf("%s = %s\n", name, values[0]));
        if (values) free(values[0]);
        free(values);
        if (error->count > 0) return false;
    }
    return true;
}

static char watch_display[96]; // the display id of the watch under the cell in progress, "" before it shows
static String_Builder watch_shown = {0};

// Shows the watched names' values under the cell, in place of those before; nothing when none has changed.
static void show_watch(const char *const *names, char *const *values, const bool *typeset, size_t count)
{
    static size_t number = 0;
    String_Builder plain = {0}, html = {0}, json = {0};
    for (size_t i = 0; i < count; i++) {
        sb_appendf(&plain, "%s = %s\n", names[i], values[i]);
        sb_append_cstr(&html, "<div><code>");
        append_escaped(&html, names[i], false);
        sb_append_cstr(&html, typeset && typeset[i] ? "</code> = " : " = ");
        append_escaped(&html, values[i], false);
        sb_append_cstr(&html, typeset && typeset[i] ? "</div>" : "</code></div>");
    }
    sb_append_null(&plain);
    sb_append_null(&html);
    if (watch_shown.count != plain.count || memcmp(watch_shown.items, plain.items, plain.count) != 0) {
        if (!watch_display[0])
            snprintf(watch_display, sizeof watch_display, "hj-watch-%lx-%d-%zu", (unsigned long)time(NULL), (int)getpid(), ++number);
        sb_append_cstr(&json, "{\"data\": {\"text/html\": \"");
        append_escaped(&json, html.items, true);
        sb_append_cstr(&json, "\", \"text/plain\": \"");
        append_escaped(&json, plain.items, true);
        sb_appendf(&json, "\"}, \"metadata\": {}, \"transient\": {\"display_id\": \"%s\"}}", watch_display);
        send_frame("display", json.items, json.count);
        watch_shown.count = 0;
        sb_append_buf(&watch_shown, plain.items, plain.count);
    }
    sb_free(plain);
    sb_free(html);
    sb_free(json);
}

#define WATCHES 32
// While the cell runs: reads its process from outside, so values are plain (no viewers, no text of a char *).
static void show_watched(void)
{
    static char words[WATCHES][128];
    const char *names[WATCHES];
    char *values[WATCHES];
    size_t count = 0;
    bool ok = true;
    for (const char *p = watch_line; ok && count < WATCHES && (p = watch_word(p, words[count]));) {
        Format format;
        take_format(words[count], &format);
        Global *g = find_global(watched, words[count]);
        unsigned char bytes[4096];
        size_t size = g->size < sizeof bytes ? g->size : sizeof bytes;
        struct iovec local = { bytes, size }, remote = { (char *)running_base + g->addr, size };
        if (!(ok = process_vm_readv(running_pid, &local, 1, &remote, 1, 0) == (ssize_t)size)) break; // it ended, or may not be read
        String_Builder value = {0};
        number_format = format.conversion ? &format : NULL;
        preview(g->dtype, (Place){0}, bytes, size, &value, 0);
        number_format = NULL;
        sb_append_null(&value);
        names[count] = words[count];
        values[count++] = value.items;
    }
    if (ok) show_watch(names, values, NULL, count);
    for (size_t i = 0; i < count; i++) free(values[i]);
}

// After the cell ended well: the values it left, as //%whos shows them.
static void show_watch_end(void)
{
    static char words[WATCHES][128];
    const char *names[WATCHES];
    char *values[WATCHES] = {0};
    bool typeset[WATCHES] = {0};
    size_t count = 0;
    String_Builder ignored = {0};
    name_typedefs(&workspace);
    for (const char *p = watch_line; count < WATCHES && (p = watch_word(p, words[count]));) {
        Format format;
        take_format(words[count], &format);
        Global *g = find_global(&workspace, words[count]);
        char **value = NULL;
        bool *math = NULL;
        number_format = format.conversion ? &format : NULL;
        if (g && previews(&(Globals){ .items = g, .count = 1 }, &value, &math, &ignored) && value) {
            names[count] = words[count];
            typeset[count] = math[0];
            values[count++] = value[0];
        }
        number_format = NULL;
        free(value);
        free(math);
        if (host_lost) break;
    }
    show_watch(names, values, typeset, count);
    for (size_t i = 0; i < count; i++) free(values[i]);
    sb_free(ignored);
    forget_lost();
}

// "//%whos": a table of the globals of the definitions (known_globals()), in notebook order, with type, size,
// defining cell and a preview of the value.
static bool whos(const char *code, String_Builder *error)
{
    String_View rest = sv_from_cstr(code), line = {0};
    while (line.count == 0 && rest.count > 0) line = next_line(&rest);
    if (!sv_eq(line, sv_from_cstr("//%whos")) || sv_trim(rest).count > 0) {
        sb_append_cstr(error, "//%whos must be alone in its cell");
        return false;
    }
    Globals *list = known_globals();
    if (list == &workspace && defined.defs && !defined_built && strcmp(defined.defs, workspace.defs ? workspace.defs : "") != 0)
        send_text("stderr", "note: the definitions did not build, so the table has only the globals already loaded\n");
    if (!list || list->count == 0) {
        send_text("stdout", "no globals\n");
        return true;
    }
    char **values = NULL;
    bool *typeset = NULL;
    if (!previews(list, &values, &typeset, error)) {
        free(values);
        free(typeset);
        return false;
    }
    Global **order = malloc(list->count * sizeof *order);
    for (size_t i = 0; i < list->count; i++) order[i] = &list->items[i];
    qsort(order, list->count, sizeof *order, by_place);

    String_Builder html = {0}, plain = {0}, json = {0};
    sb_append_cstr(&html, "<table>\n<tr><th style=\"text-align: left\">name</th><th style=\"text-align: left\">type</th>"
                          "<th>size</th><th style=\"text-align: left\">cell</th><th style=\"text-align: left\">value</th></tr>\n");
    size_t width[4] = { 4, 4, 4, 4 };
    char type[256];
    for (size_t k = 0; k < list->count; k++) {
        Global *g = order[k];
        if (g->dtype) dwarf_type_name(g->dtype, type, sizeof type);
        else type[0] = '\0';
        size_t w[4] = { strlen(g->name), strlen(type), strlen(temp_sprintf("%zu", g->size)), strlen(g->file ? g->file : "") };
        for (int c = 0; c < 4; c++) if (w[c] > width[c]) width[c] = w[c];
    }
    sb_appendf(&plain, "%-*s  %-*s  %*s  %-*s  value\n", (int)width[0], "name", (int)width[1], "type", (int)width[2], "size",
               (int)width[3], "cell");
    for (size_t k = 0; k < list->count; k++) {
        Global *g = order[k];
        const char *value = values[g - list->items], *cell = g->file ? g->file : "";
        if (g->dtype) dwarf_type_name(g->dtype, type, sizeof type);
        else type[0] = '\0';
        sb_appendf(&plain, "%-*s  %-*s  %*zu  %-*s  %s\n", (int)width[0], g->name, (int)width[1], type, (int)width[2], g->size,
                   (int)width[3], cell, value);
        sb_append_cstr(&html, "<tr><td style=\"text-align: left\"><code>");
        append_escaped(&html, g->name, false);
        sb_append_cstr(&html, "</code></td><td style=\"text-align: left\"><code>");
        append_escaped(&html, type, false);
        sb_appendf(&html, "</code></td><td>%zu</td><td style=\"text-align: left\">", g->size);
        append_escaped(&html, cell, false);
        bool math = typeset[g - list->items]; // MathJax leaves <code> alone
        sb_append_cstr(&html, math ? "</td><td style=\"text-align: left\">" : "</td><td style=\"text-align: left\"><code>");
        append_escaped(&html, value, false);
        sb_append_cstr(&html, math ? "</td></tr>\n" : "</code></td></tr>\n");
    }
    sb_append_cstr(&html, "</table>");
    sb_append_null(&html);
    sb_append_null(&plain);
    sb_append_cstr(&json, "{\"data\": {\"text/html\": \"");
    append_escaped(&json, html.items, true);
    sb_append_cstr(&json, "\", \"text/plain\": \"");
    append_escaped(&json, plain.items, true);
    sb_append_cstr(&json, "\"}, \"metadata\": {}}");
    send_frame("display", json.items, json.count);
    for (size_t i = 0; i < list->count; i++) free(values[i]);
    free(values);
    free(order);
    sb_free(html);
    sb_free(plain);
    sb_free(json);
    return true;
}
#endif

// The value of a line "<magic> <word>" in code, e.g. "//%name: setup": a word of letters, digits, _ and -.
// NULL when there is no such line, "" when its value is not a word.
static const char *magic_word(const char *code, const char *magic_text)
{
    String_View rest = sv_from_cstr(code), magic = sv_from_cstr(magic_text);
    while (rest.count > 0) {
        String_View line = next_line(&rest);
        if (!sv_starts_with(line, magic)) continue;
        String_View name = sv_trim(sv_from_parts(line.data + magic.count, line.count - magic.count));
        for (size_t i = 0; i < name.count; i++)
            if (!isalnum((unsigned char)name.data[i]) && name.data[i] != '_' && name.data[i] != '-') return "";
        return temp_sprintf(SV_Fmt, SV_Arg(name));
    }
    return NULL;
}

// The names on the cell's //%watch: lines, or NULL when it has none. Good until the next call.
static const char *watch_names(const char *code)
{
    static String_Builder names = {0};
    String_View rest = sv_from_cstr(code), magic = sv_from_cstr("//%watch:");
    bool any = false;
    names.count = 0;
    while (rest.count > 0) {
        String_View line = next_line(&rest);
        if (!sv_starts_with(line, magic)) continue;
        any = true;
        sb_append_buf(&names, line.data + magic.count, line.count - magic.count);
        sb_append_cstr(&names, " ");
    }
    sb_append_null(&names);
    return any ? names.items : NULL;
}

static const char *cell_name(const char *code) { return magic_word(code, "//%name:"); }

// A test cell's first line (after blank ones) is "//%test <name> of <cell>": true, with name and of set
// ("" when missing); false for any other cell.
static bool test_line(const char *code, const char **name, const char **of)
{
    String_View rest = sv_from_cstr(code), line = {0}, magic = sv_from_cstr("//%test");
    while (line.count == 0 && rest.count > 0) line = next_line(&rest);
    if (!sv_starts_with(line, magic) || (line.count > magic.count && !isspace((unsigned char)line.data[magic.count]))) return false;
    String_View text = sv_trim(sv_from_parts(line.data + magic.count, line.count - magic.count)), before = {0};
    for (size_t i = 0; i + 4 <= text.count; i++) // the last " of "
        if (memcmp(text.data + i, " of ", 4) == 0) before = sv_from_parts(text.data, i);
    *name = before.data ? temp_sprintf(SV_Fmt, SV_Arg(sv_trim(before))) : "";
    *of = before.data ? temp_sprintf(SV_Fmt, SV_Arg(sv_trim(sv_from_parts(text.data + before.count + 4, text.count - before.count - 4)))) : "";
    return true;
}

// The code a test cell builds: for a test of a named statement cell, that cell's code goes where the test's
// line "//%run" stands, or first when there is none, under #line directives that name it in messages.
static const char *test_code(const char *code, const char *of)
{
    NamedCell *c = find_named_cell(of);
    if (!c) return code;
    String_View rest = sv_from_cstr(code);
    for (size_t number = 1; rest.count > 0; number++) {
        const char *start = rest.data;
        String_View line = sv_trim(sv_chop_by_delim(&rest, '\n'));
        if (sv_eq(line, sv_from_cstr("//%run")) || sv_starts_with(line, sv_from_cstr("//%run ")))
            return temp_sprintf("%.*s#line 1 \"%s\"\n%s\n#line %zu \"cell\"\n%.*s", (int)(start - code), code, of, c->code,
                                number + 1, (int)rest.count, rest.data);
    }
    return temp_sprintf("#line 1 \"%s\"\n%s\n#line 1 \"cell\"\n%s", of, c->code, code);
}

// Test cells as last run, so that running the cell they test runs them again.
typedef struct { char *id, *name, *of, *code, *display; } Test; // display: the display id of its table
typedef struct { Test *items; size_t count, capacity; } Tests;
static Tests tests = {0};

static void remove_test(const char *id)
{
    for (size_t i = 0; i < tests.count; i++) {
        Test *t = &tests.items[i];
        if (strcmp(t->id, id) != 0) continue;
        free(t->id); free(t->name); free(t->of); free(t->code); free(t->display);
        memmove(t, t + 1, (tests.count - i - 1) * sizeof(Test));
        tests.count--;
        return;
    }
}

// Stores a test cell in its place, or last, with a new display id for the table its run shows.
static Test *set_test(const char *id, const char *name, const char *of, const char *code)
{
    static size_t count = 0;
    char *display = copy(temp_sprintf("hj-test-%lx-%d-%zu", (unsigned long)time(NULL), (int)getpid(), ++count));
    for (size_t i = 0; i < tests.count; i++) {
        Test *t = &tests.items[i];
        if (strcmp(t->id, id) != 0) continue;
        free(t->name); free(t->of); free(t->code); free(t->display);
        *t = (Test){ t->id, copy(name), copy(of), copy(code), display };
        return t;
    }
    Test t = { copy(id), copy(name), copy(of), copy(code), display };
    da_append(&tests, t);
    return &tests.items[tests.count - 1];
}

// A line "//%cc: <compiler>" chooses the compiler for the rest of the session.
static void choose_compiler(const char *code)
{
    String_View rest = sv_from_cstr(code), magic = sv_from_cstr("//%cc:");
    while (rest.count > 0) {
        String_View line = next_line(&rest);
        if (!sv_starts_with(line, magic)) continue;
        String_View name = sv_trim(sv_from_parts(line.data + magic.count, line.count - magic.count));
        snprintf(session_cc, sizeof session_cc, SV_Fmt, SV_Arg(name));
    }
}

// True if a definition other than the one with this id needs cc.
static bool defs_need_cc(const char *id)
{
    for (size_t i = 0; i < defs.count; i++)
        if (defs.items[i].needs_cc && strcmp(defs.items[i].id, id) != 0) return true;
    return false;
}

// The first line of a compiler log that reports an error, without the directories of its file name.
static const char *first_error(const String_Builder *log)
{
    String_View rest = sb_to_sv(*log);
    while (rest.count > 0) {
        const char *line = temp_sv_to_cstr(sv_chop_by_delim(&rest, '\n')), *colon = strstr(line, ": "), *name = line;
        if (!strstr(line, "error")) continue;
        for (const char *p = line; colon && p < colon; p++)
            if (*p == '/') name = p + 1;
        return name;
    }
    return "an error";
}

// Keeps TinyCC's messages about the cell's own lines, which it names "<dir>/cell:<line>": the definitions'
// warnings would repeat in every cell.
static void keep_cell_messages(String_Builder *log)
{
    String_Builder kept = {0};
    String_View rest = sb_to_sv(*log), folder = sv_from_cstr(temp_sprintf("%s/", dir));
    while (rest.count > 0) {
        String_View line = sv_chop_by_delim(&rest, '\n');
        if (sv_starts_with(line, folder)) line = sv_from_parts(line.data + folder.count, line.count - folder.count);
        if (sv_starts_with(line, sv_from_cstr("cell:"))) sb_appendf(&kept, SV_Fmt "\n", SV_Arg(line));
    }
    sb_free(*log);
    *log = kept;
}

// Checks whether the cell is a definition; if not, builds it with build_cc into lib (a statement cell)
// or exe (a whole program). A test cell is a statement cell. Compiler messages end up in log.
// ---- A statement cell's declarations at its top level are globals (see globalize()) ----

typedef struct { size_t start, end; int line; char kind; } Token; // kind: 'w' word, 'p' punctuation, '"' literal, '#'

// The tokens of C code, enough of them to find declarations: comments and whitespace are skipped, a
// preprocessor line is one token.
static void tokenize(const char *c, size_t n, Token **out, size_t *count)
{
    size_t cap = 64, i = 0;
    int line = 1;
    bool line_start = true;
    *out = malloc(cap * sizeof **out);
    *count = 0;
    while (i < n) {
        char ch = c[i];
        if (ch == '\n') { line++, i++, line_start = true; continue; }
        if (isspace((unsigned char)ch)) { i++; continue; }
        if (ch == '/' && i + 1 < n && c[i + 1] == '/') { while (i < n && c[i] != '\n') i++; continue; }
        if (ch == '/' && i + 1 < n && c[i + 1] == '*') {
            for (i += 2; i < n && !(c[i] == '*' && i + 1 < n && c[i + 1] == '/'); i++) line += c[i] == '\n';
            i += 2;
            continue;
        }
        Token t = { i, i + 1, line, 'p' };
        if (ch == '#' && line_start) {
            while (i < n && c[i] != '\n') { if (c[i] == '\\' && i + 1 < n && c[i + 1] == '\n') i++, line++; i++; }
            t.end = i, t.kind = '#';
        } else if (isalpha((unsigned char)ch) || ch == '_') {
            while (i < n && (isalnum((unsigned char)c[i]) || c[i] == '_')) i++;
            t.end = i, t.kind = 'w';
        } else if (ch == '"' || ch == '\'') {
            for (i++; i < n && c[i] != ch && c[i] != '\n'; i++) if (c[i] == '\\') i++;
            t.end = ++i, t.kind = '"';
        } else if (isdigit((unsigned char)ch) || (ch == '.' && i + 1 < n && isdigit((unsigned char)c[i + 1]))) {
            while (i < n && (isalnum((unsigned char)c[i]) || c[i] == '.' || c[i] == '_')) i++;
            t.end = i, t.kind = '"';
        } else {
            i++;
        }
        line_start = false;
        if (*count == cap) *out = realloc(*out, (cap *= 2) * sizeof **out);
        (*out)[(*count)++] = t;
    }
}

static bool is_word(const char *c, const Token *t, const char *word)
{
    return t->kind == 'w' && t->end - t->start == strlen(word) && strncmp(c + t->start, word, t->end - t->start) == 0;
}

static bool is_punct(const char *c, const Token *t, char p) { return t->kind == 'p' && c[t->start] == p; }

static bool word_in(const char *c, const Token *t, const char *const *words)
{
    for (; *words; words++) if (is_word(c, t, *words)) return true;
    return false;
}

// Tokens a to b joined by spaces: "unsigned long".
static void append_tokens(String_Builder *sb, const char *c, const Token *t, size_t a, size_t b)
{
    for (size_t k = a; k < b; k++) sb_appendf(sb, "%s%.*s", k > a ? " " : "", (int)(t[k].end - t[k].start), c + t[k].start);
}

// A statement cell's declarations at its top level become globals, which later cells see and which keep their
// values: "int a = f(), b;" leaves "a = f();" in the cell (an array or a braced initializer is copied from a
// compound literal by hj__set), so that each run assigns the initializer again, and adds "static int a = {0};"
// and "static int b = {0};" at file scope (decls, with #line file), after the enums, types and preprocessor
// lines before them. A name that another cell's global has fails to compile there: two cells cannot both
// declare it. A block's declarations may shadow a global, as in C. Declarations that cannot move stay local:
// static, extern or typedef ones, const objects, struct definitions with declarators, function pointers and
// other declarators with parentheses, and unsized arrays. Returns the code to build, with decls NULL when
// nothing moved; names gets the names moved, a line each.
typedef struct { size_t statement, after; bool starts, others; } Unset; // a declarator moved that has no initializer: where
                                // its declaration starts, where it ends; the declaration's first; whether others there have one
typedef struct { Unset *items; size_t count, capacity; } Unsets;
static Unsets unset = {0}; // those of the last globalize(), for tools/hj.c
static char *globalize(const char *code, const char *file, char **decls, String_Builder *names)
{
    unset.count = 0;
    static const char *const stay[] = { "static", "extern", "typedef", "register", "auto", "_Thread_local", "thread_local",
        "return", "if", "else", "for", "while", "do", "switch", "case", "default", "goto", "break", "continue",
        "sizeof", "_Static_assert", "static_assert", "asm", "__asm__", NULL };
    static const char *const type_words[] = { "void", "char", "short", "int", "long", "float", "double", "signed",
        "unsigned", "_Bool", "bool", "_Complex", "complex", "const", "volatile", "_Atomic", NULL };
    static const char *const qualifiers[] = { "const", "volatile", "restrict", "_Atomic", NULL };
    size_t n = strlen(code), count;
    Token *t;
    tokenize(code, n, &t, &count);
    String_Builder out = {0}, globals = {0};
    size_t copied = 0; // code before this offset is in out
    // Preprocessor lines and type definitions ("enum { N = 40 };") since the last declaration moved: they go to
    // file scope with the next one, which may need them.
    typedef struct { size_t start, end; int line; char *names; } Item;
    Item items[64];
    size_t pending = 0;
    int depth = 0;
    bool block = false; // the brace open at the top level starts a block, not an initializer: its end ends a statement
    for (size_t first = 0, k = 0; k < count; k++) {
        if (t[k].kind == '#') {
            if (depth == 0 && pending < 64) items[pending++] = (Item){ t[k].start, t[k].end, t[k].line, NULL };
            first = k + 1;
            continue;
        }
        if (depth == 0 && is_punct(code, &t[k], '{'))
            block = k == first || (k > 0 && (is_word(code, &t[k - 1], "else") || is_word(code, &t[k - 1], "do")))
                    || (k > 0 && is_punct(code, &t[k - 1], ')') && (is_word(code, &t[first], "if") || is_word(code, &t[first], "for")
                        || is_word(code, &t[first], "while") || is_word(code, &t[first], "switch")));
        if (is_punct(code, &t[k], '(') || is_punct(code, &t[k], '[') || is_punct(code, &t[k], '{')) depth++;
        if (is_punct(code, &t[k], ')') || is_punct(code, &t[k], ']') || is_punct(code, &t[k], '}')) {
            if (--depth <= 0 && is_punct(code, &t[k], '}') && block) first = k + 1;
            if (depth < 0) depth = 0;
            continue;
        }
        if (depth > 0 || !is_punct(code, &t[k], ';')) continue;
        size_t a = first, end = k; // the statement: tokens a .. end-1, then ';'
        first = k + 1;
        if (a >= end || word_in(code, &t[a], stay)) continue;
        bool tag = is_word(code, &t[a], "struct") || is_word(code, &t[a], "union") || is_word(code, &t[a], "enum");
        size_t open = tag && a + 1 < end && t[a + 1].kind == 'w' ? a + 2 : a + 1;
        if (tag && open < end && is_punct(code, &t[open], '{') && is_punct(code, &t[end - 1], '}')) { // a type, and nothing else
            if (pending == 64) continue;
            String_Builder its = {0};
            if (open == a + 2) sb_appendf(&its, "%.*s %.*s\n", (int)(t[a].end - t[a].start), code + t[a].start,
                                          (int)(t[a + 1].end - t[a + 1].start), code + t[a + 1].start);
            if (is_word(code, &t[a], "enum")) // its constants
                for (size_t e = open + 1; e < end - 1; e++)
                    if (t[e].kind == 'w' && (is_punct(code, &t[e - 1], '{') || is_punct(code, &t[e - 1], ',')))
                        sb_appendf(&its, "%.*s\n", (int)(t[e].end - t[e].start), code + t[e].start);
            sb_append_null(&its);
            items[pending++] = (Item){ t[a].start, t[end].end, t[a].line, its.items };
            continue;
        }

        // The type: type words, struct/union/enum and a tag, typeof(...), or one name (a typedef's, we hope).
        size_t p = a;
        bool keyword = false, constant = false, ok = true;
        for (;;) {
            if (p < end && word_in(code, &t[p], type_words)) {
                constant |= is_word(code, &t[p], "const");
                keyword = true, p++;
            } else if (p + 1 < end && (is_word(code, &t[p], "struct") || is_word(code, &t[p], "union") || is_word(code, &t[p], "enum"))) {
                ok = t[p + 1].kind == 'w' && !(p + 2 < end && is_punct(code, &t[p + 2], '{')); // a definition stays
                keyword = true, p += 2;
            } else if (p + 1 < end && (is_word(code, &t[p], "typeof") || is_word(code, &t[p], "__typeof__")) && is_punct(code, &t[p + 1], '(')) {
                int d = 0;
                do { d += is_punct(code, &t[p], '(') - is_punct(code, &t[p], ')'); p++; } while (p < end && d > 0);
                keyword = true;
            } else if (!keyword && p == a && t[p].kind == 'w' && p + 1 < end && (t[p + 1].kind == 'w' || is_punct(code, &t[p + 1], '*'))) {
                p++; // a typedef name: "ExprIndex e = ...", "Node *head"
            } else {
                break;
            }
        }
        if (!ok || p == a || p >= end) continue;
        size_t type_end = p;

        // The declarators: [*|qualifier]... name [[size]]... [= initializer], separated by commas.
        typedef struct { size_t from, name, to, init; } Declarator; // init: first token of the initializer, or 0
        Declarator ds[32];
        size_t nd = 0;
        while (ok && p < end && nd < 32) {
            Declarator d = { p, 0, 0, 0 };
            bool pointer = false, const_pointer = false;
            while (p < end && (is_punct(code, &t[p], '*') || word_in(code, &t[p], qualifiers))) {
                if (is_punct(code, &t[p], '*')) pointer = true, const_pointer = false;
                else if (is_word(code, &t[p], "const")) const_pointer = pointer;
                p++;
            }
            ok = p < end && t[p].kind == 'w' && !word_in(code, &t[p], type_words) && !(constant && !pointer) && !const_pointer;
            d.name = p++;
            while (ok && p < end && is_punct(code, &t[p], '[')) {
                ok = p + 1 < end && !is_punct(code, &t[p + 1], ']'); // "int a[] = {...}" stays: its size is in the initializer
                int dd = 0;
                do { dd += is_punct(code, &t[p], '[') - is_punct(code, &t[p], ']'); p++; } while (p < end && dd > 0);
            }
            d.to = p;
            if (ok && p < end && is_punct(code, &t[p], '=')) {
                d.init = ++p;
                for (int dd = 0; p < end && (dd > 0 || !is_punct(code, &t[p], ',')); p++)
                    dd += (is_punct(code, &t[p], '(') || is_punct(code, &t[p], '[') || is_punct(code, &t[p], '{'))
                        - (is_punct(code, &t[p], ')') || is_punct(code, &t[p], ']') || is_punct(code, &t[p], '}'));
                ok = d.init < p;
            }
            ok = ok && (p == end || is_punct(code, &t[p], ','));
            if (p < end) p++;
            ds[nd++] = d;
        }
        if (!ok || nd == 0 || nd == 32) continue;

        // Moved: the declarations go to file scope, the initializers stay as assignments, and what came before
        // that they may need goes with them, leaving its lines empty.
        for (size_t i = 0; i < pending; i++) {
            if (items[i].start > copied) sb_append_buf(&out, code + copied, items[i].start - copied);
            for (size_t c = items[i].start; c < items[i].end; c++) if (code[c] == '\n') da_append(&out, '\n');
            sb_appendf(&globals, "#line %d \"%s\"\n%.*s\n", items[i].line, file, (int)(items[i].end - items[i].start), code + items[i].start);
            if (items[i].names) sb_append_cstr(names, items[i].names);
            free(items[i].names);
            copied = items[i].end;
        }
        pending = 0;
        bool any_init = false;
        for (size_t i = 0; i < nd; i++) any_init |= ds[i].init != 0;
        for (size_t i = 0; i < nd; i++)
            if (!ds[i].init) da_append(&unset, ((Unset){ t[a].start, t[ds[i].to - 1].end, i == 0, any_init }));
        if (t[a].start > copied) sb_append_buf(&out, code + copied, t[a].start - copied);
        for (size_t i = 0; i < nd; i++) {
            Declarator *d = &ds[i];
            const char *name = temp_sprintf("%.*s", (int)(t[d->name].end - t[d->name].start), code + t[d->name].start);
            sb_appendf(&globals, "#line %d \"%s\"\nstatic ", t[d->from].line, file);
            append_tokens(&globals, code, t, a, type_end);
            sb_append_cstr(&globals, " ");
            append_tokens(&globals, code, t, d->from, d->to);
            // used: in the library of a cell that does not use it, clang, and gcc with -O1 or more, would leave it out,
            // and its value would be lost. It also keeps -Wall quiet there.
            sb_append_cstr(&globals, " __attribute__((used)) = {0};\n");
            sb_appendf(names, "%s\n", name);
            if (!d->init) continue;
            size_t init_end = i + 1 < nd ? ds[i + 1].from - 1 : end; // the comma or the semicolon
            // A braced initializer, or a string for a char array, through a compound literal; else assigned:
            // "(struct S){ s }" would start the first member with s.
            bool braced = is_punct(code, &t[d->init], '{'), array = is_punct(code, &t[d->name + 1], '[') && d->name + 1 < d->to;
            if (braced || array) sb_appendf(&out, "hj__set(&%s, &(__typeof__(%s))%s", name, name, braced ? "" : "{ ");
            else sb_appendf(&out, "%s = ", name);
            sb_append_buf(&out, code + t[d->init].start, t[init_end - 1].end - t[d->init].start);
            if (braced || array) sb_appendf(&out, "%s, sizeof %s); ", braced ? "" : " }", name);
            else sb_append_cstr(&out, "; ");
        }
        for (size_t c = t[a].start; c < t[end].end; c++) // the lines the declaration took, so that later lines keep their numbers
            if (code[c] == '\n') {
                bool in_init = false;
                for (size_t i = 0; i < nd && !in_init; i++) {
                    size_t init_end = i + 1 < nd ? ds[i + 1].from - 1 : end;
                    in_init = ds[i].init && c >= t[ds[i].init].start && c < t[init_end - 1].end;
                }
                if (!in_init) da_append(&out, '\n');
            }
        copied = t[end].end;
    }
    free(t);
    for (size_t i = 0; i < pending; i++) free(items[i].names);
    if (globals.count == 0) {
        sb_free(out);
        *decls = NULL;
        return copy(code);
    }
    if (n > copied) sb_append_buf(&out, code + copied, n - copied);
    sb_append_null(&out);
    sb_append_null(&globals);
    *decls = globals.items;
    return out.items;
}

#ifdef __linux__
// ---- Shift+Tab and Tab: what a name is, and the names that start with what is typed ----

// The byte offset of Jupyter's cursor_pos, which counts Unicode code points.
static size_t byte_offset(const char *code, size_t points)
{
    size_t i = 0;
    for (; code[i] && points > 0; points--) do i++; while ((code[i] & 0xC0) == 0x80);
    return i;
}

static size_t code_points(const char *code, size_t bytes)
{
    size_t n = 0;
    for (size_t i = 0; i < bytes && code[i]; i++) n += (code[i] & 0xC0) != 0x80;
    return n;
}

static bool name_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

// What a piece of code declares at file scope, each as its name, its declaration and where it is: functions
// ("double step(double dt)", joined from tokens), macros (the #define) and types (the source of the struct, union,
// enum or typedef, for an enum's constants too).
typedef struct { char *name, *declaration, *file; int line; bool body; } Declared; // body: not only a prototype
typedef struct { Declared *items; size_t count, capacity; } Declareds;

static void free_declared_item(Declared *d) { free(d->name), free(d->declaration), free(d->file); }

// The first declaration of a name stays, but a function's definition takes the place of its prototype.
static void add_declared(Declareds *out, const char *name, size_t n, const char *declaration, const char *file, int line, bool body)
{
    Declared *old = NULL;
    for (size_t i = 0; i < out->count && !old; i++)
        if (strlen(out->items[i].name) == n && strncmp(out->items[i].name, name, n) == 0) old = &out->items[i];
    if (old && (old->body || !body)) return;
    Declared d = { copy(temp_sprintf("%.*s", (int)n, name)), copy(declaration), copy(file), line, body };
    if (old) free_declared_item(old), *old = d;
    else da_append(out, d);
}

// The line of a token in its cell: globalize() puts "#line 3 "In[5]"" before what it moves.
static int cell_line(const char *code, const Token *t, size_t k)
{
    int n;
    for (size_t i = k + 1; i-- > 0;)
        if (t[i].kind == '#' && i != k && sscanf(code + t[i].start, "#line %d", &n) == 1) return n + t[k].line - t[i].line - 1;
    return t[k].line;
}

static void types_in(const char *code, const Token *t, size_t count, const char *file, Declareds *out)
{
    for (size_t a = 0, end; a < count; a = end + 1) {
        end = a;
        if (t[a].kind == '#') continue;
        size_t open = 0, close = 0; // the first braces of the statement a .. end
        for (int depth = 0; end < count; end++) {
            if (is_punct(code, &t[end], '{') && depth == 0 && !open) open = end;
            if (is_punct(code, &t[end], '{') || is_punct(code, &t[end], '(') || is_punct(code, &t[end], '[')) depth++;
            if (is_punct(code, &t[end], '}') || is_punct(code, &t[end], ')') || is_punct(code, &t[end], ']')) depth--;
            if (depth < 0) depth = 0;
            if (depth == 0 && open && !close && is_punct(code, &t[end], '}')) {
                close = end;
                if (open > a && is_punct(code, &t[open - 1], ')')) break; // a function's body ends the statement
            }
            if (depth == 0 && is_punct(code, &t[end], ';')) break;
        }
        if (end == count) break;
        bool is_typedef = is_word(code, &t[a], "typedef");
        size_t p = a;
        while (p < end && (is_word(code, &t[p], "typedef") || is_word(code, &t[p], "static") || is_word(code, &t[p], "const"))) p++;
        bool is_enum = is_word(code, &t[p], "enum");
        if (close && (is_enum || is_word(code, &t[p], "struct") || is_word(code, &t[p], "union")) && open <= p + 2) {
            const char *source = temp_sprintf("%.*s", (int)(t[close].end - t[p].start), code + t[p].start);
            if (open == p + 2)
                add_declared(out, code + t[p + 1].start, t[p + 1].end - t[p + 1].start, source, file, cell_line(code, t, p + 1), true);
            for (size_t e = open + 1; is_enum && e < close; e++)
                if (t[e].kind == 'w' && (e == open + 1 || is_punct(code, &t[e - 1], ',')))
                    add_declared(out, code + t[e].start, t[e].end - t[e].start, source, file, cell_line(code, t, e), true);
        }
        if (!is_typedef) continue;
        const char *source = temp_sprintf("%.*s", (int)(t[end].start - t[a].start), code + t[a].start);
        int depth = 0;
        for (size_t k = p; k < end; k++) { // "typedef struct P P, *Q;", "typedef double V[3];", "typedef int (*F)(int);"
            if (depth == 0 && t[k].kind == 'w' && k > p
                && (is_punct(code, &t[k + 1], ',') || is_punct(code, &t[k + 1], ';') || is_punct(code, &t[k + 1], '[')))
                add_declared(out, code + t[k].start, t[k].end - t[k].start, source, file, cell_line(code, t, k), true);
            if (depth == 0 && k + 2 < end && is_punct(code, &t[k], '(') && is_punct(code, &t[k + 1], '*') && t[k + 2].kind == 'w')
                add_declared(out, code + t[k + 2].start, t[k + 2].end - t[k + 2].start, source, file, cell_line(code, t, k + 2), true);
            if (is_punct(code, &t[k], '{') || is_punct(code, &t[k], '(') || is_punct(code, &t[k], '[')) depth++;
            if (is_punct(code, &t[k], '}') || is_punct(code, &t[k], ')') || is_punct(code, &t[k], ']')) depth--;
        }
    }
}

static void declared_in(const char *code, const char *file, Declareds *out)
{
    size_t count;
    Token *t;
    tokenize(code, strlen(code), &t, &count);
    int depth = 0;
    bool assigned = false; // the statement so far has an '=': f( is a call in an initializer
    for (size_t first = 0, k = 0; k < count; k++) {
        if (t[k].kind == '#') {
            const char *d = code + t[k].start; // "#  define NAME ..."
            size_t n = t[k].end - t[k].start, w = 1;
            while (w < n && (d[w] == ' ' || d[w] == '\t')) w++;
            if (n - w > 6 && strncmp(d + w, "define", 6) == 0 && (d[w + 6] == ' ' || d[w + 6] == '\t')) {
                for (w += 6; w < n && (d[w] == ' ' || d[w] == '\t'); w++) {}
                size_t e = w;
                while (e < n && name_char(d[e])) e++;
                if (e > w) add_declared(out, d + w, e - w, temp_sprintf("%.*s", (int)n, d), file, cell_line(code, t, k), true);
            }
            first = k + 1;
            continue;
        }
        if (depth == 0 && is_punct(code, &t[k], '=')) assigned = true;
        if (depth == 0 && t[k].kind == 'w' && !assigned && k + 1 < count && is_punct(code, &t[k + 1], '(') && k > first) {
            size_t close = k + 1;
            for (int d = 0; close < count; close++) {
                d += is_punct(code, &t[close], '(') - is_punct(code, &t[close], ')');
                if (d == 0) break;
            }
            if (close < count && close + 1 < count && (is_punct(code, &t[close + 1], '{') || is_punct(code, &t[close + 1], ';'))) {
                String_Builder sig = {0};
                append_tokens(&sig, code, t, first, close + 1);
                sb_append_null(&sig);
                String_Builder tidy = {0}; // "double step ( double dt )" -> "double step(double dt)"
                for (char *c = sig.items; *c; c++) {
                    if (*c == ' ' && (c[1] == '(' || c[1] == ')' || c[1] == ',' || c[1] == '[' || c[1] == ']')) continue;
                    if (*c == ' ' && c > sig.items && (c[-1] == '(' || c[-1] == '[')) continue;
                    da_append(&tidy, *c);
                }
                sb_append_null(&tidy);
                add_declared(out, code + t[k].start, t[k].end - t[k].start, tidy.items, file, cell_line(code, t, k),
                             is_punct(code, &t[close + 1], '{'));
                sb_free(sig);
                sb_free(tidy);
            }
        }
        if (is_punct(code, &t[k], '(') || is_punct(code, &t[k], '[') || is_punct(code, &t[k], '{')) depth++;
        if (is_punct(code, &t[k], ')') || is_punct(code, &t[k], ']') || is_punct(code, &t[k], '}')) {
            if (--depth <= 0 && is_punct(code, &t[k], '}')) first = k + 1, assigned = false;
            if (depth < 0) depth = 0;
        }
        if (depth == 0 && is_punct(code, &t[k], ';')) first = k + 1, assigned = false;
    }
    types_in(code, t, count, file, out);
    free(t);
}

// What the definitions declare (declared_in() each), the types and macros that statement cells' globals took along,
// and hj.h's functions once a definition includes it.
static void all_declared(Declareds *out)
{
    bool hj = false;
    for (size_t i = 0; i < defs.count; i++) {
        declared_in(defs.items[i].code, defs.items[i].file, out);
        hj |= strstr(defs.items[i].code, "hj.h") != NULL;
    }
    for (size_t i = 0; i < cell_globals.count; i++) declared_in(cell_globals.items[i].decls, cell_globals.items[i].file, out);
    String_Builder header = {0};
    if (hj && read_entire_file(temp_sprintf("%s/hj.h", include_dir), &header)) {
        sb_append_null(&header);
        declared_in(header.items, "hj.h", out);
    }
    sb_free(header);
}

static void free_declared(Declareds *d)
{
    for (size_t i = 0; i < d->count; i++) free_declared_item(&d->items[i]);
    free(d->items);
}

// TinyCC's debug information has no typedef names. Gives the globals that code declares with one ("static ExprIndex P,
// h[3];") a type with that name, in place of what the typedef stands for.
static void name_typedefs_in(const char *code, const char *file, Globals *list)
{
    static const char *const before[] = { "static", "const", "extern", "volatile", NULL };
    static const char *const not_names[] = { "struct", "union", "enum", "typedef", "void", "char", "short", "int", "long",
        "float", "double", "signed", "unsigned", "_Bool", "bool", "typeof", "__typeof__", "_Atomic", "return", NULL };
    size_t count;
    Token *t;
    tokenize(code, strlen(code), &t, &count);
    for (size_t a = 0, end; a < count; a = end + 1) {
        end = a;
        if (t[a].kind == '#') continue;
        bool block = false;
        for (int depth = 0; end < count; end++) {
            if (depth == 0 && is_punct(code, &t[end], '{') && end > a && is_punct(code, &t[end - 1], ')')) block = true;
            if (is_punct(code, &t[end], '{') || is_punct(code, &t[end], '(') || is_punct(code, &t[end], '[')) depth++;
            if (is_punct(code, &t[end], '}') || is_punct(code, &t[end], ')') || is_punct(code, &t[end], ']')) depth--;
            if (depth <= 0 && (is_punct(code, &t[end], ';') || (block && is_punct(code, &t[end], '}')))) break;
        }
        size_t p = a;
        while (p < end && end < count && word_in(code, &t[p], before)) p++;
        if (block || p + 1 >= end || t[p].kind != 'w' || word_in(code, &t[p], not_names)) continue;
        const char *name = temp_sprintf("%.*s", (int)(t[p].end - t[p].start), code + t[p].start);
        for (p++; p < end; p++) { // a declarator: *... name [n]..., then all up to its comma
            size_t stars = 0, dims = 0;
            for (; p < end && (is_punct(code, &t[p], '*') || word_in(code, &t[p], before)); p++) stars += is_punct(code, &t[p], '*');
            if (p == end || t[p].kind != 'w') break;
            Global *g = find_global(list, temp_sprintf("%.*s", (int)(t[p].end - t[p].start), code + t[p].start));
            int depth = 0;
            for (bool initial = false; ++p < end && (depth > 0 || !is_punct(code, &t[p], ','));) {
                if (depth == 0 && is_punct(code, &t[p], '=')) initial = true;
                if (depth == 0 && !initial && is_punct(code, &t[p], '[')) dims++;
                if (is_punct(code, &t[p], '{') || is_punct(code, &t[p], '(') || is_punct(code, &t[p], '[')) depth++;
                if (is_punct(code, &t[p], '}') || is_punct(code, &t[p], ')') || is_punct(code, &t[p], ']')) depth--;
            }
            if (!g || !g->dtype || !g->file || strcmp(g->file, file) != 0) continue;
            bool known = false;
            for (const DwarfType *u = g->dtype; u && u->kind != DW_STRUCT && u->kind != DW_UNION && u->kind != DW_FUNCTION; u = u->target)
                known |= u->kind == DW_TYPEDEF;
            DwarfType **link = &g->dtype;
            if (dims > 0 && !known) {
                if ((*link)->kind != DW_ARRAY || (*link)->dims != dims) continue; // the typedef is an array too
                DwarfType *array = dwarf__alloc(&list->dwarf->arena, sizeof *array);
                *array = **link;
                *link = array;
                link = &array->target;
            }
            for (; stars > 0 && !known && *link && (*link)->kind == DW_POINTER; stars--) {
                DwarfType *pointer = dwarf__alloc(&list->dwarf->arena, sizeof *pointer);
                *pointer = **link;
                *link = pointer;
                link = &pointer->target;
            }
            if (known || stars > 0 || !*link) continue;
            DwarfType *named = dwarf__alloc(&list->dwarf->arena, sizeof *named);
            named->kind = DW_TYPEDEF;
            named->name = strcpy(dwarf__alloc(&list->dwarf->arena, strlen(name) + 1), name);
            named->size = dwarf_size(*link);
            named->complete = true;
            named->target = *link;
            *link = named;
        }
    }
    free(t);
}

static void name_typedefs(Globals *list)
{
    if (list->named || !list->dwarf) return;
    list->named = true;
    for (size_t i = 0; i < defs.count; i++) name_typedefs_in(defs.items[i].code, defs.items[i].file, list);
    for (size_t i = 0; i < cell_globals.count; i++) name_typedefs_in(cell_globals.items[i].decls, cell_globals.items[i].file, list);
}

// After a statement cell: a pointer to each viewer that the definitions define, for the host to find in this library.
static void append_viewers(String_Builder *sb)
{
    Declareds declared = {0};
    for (size_t i = 0; viewers.count > 0 && i < defs.count; i++) declared_in(defs.items[i].code, defs.items[i].file, &declared);
    for (size_t i = 0; i < viewers.count; i++)
        for (size_t k = 0, once = 0; k < declared.count && !once; k++) {
            const char *f = viewers.items[i].function;
            if (!declared.items[k].body || strcmp(declared.items[k].name, f) != 0) continue;
            for (size_t j = 0; j < i; j++) once |= strcmp(viewers.items[j].function, f) == 0; // for another type too
            if (!once) sb_appendf(sb, "const void *const hj__viewer_%s = (const void *)%s;\n", f, f);
            once = 1;
        }
    free_declared(&declared);
}

// "<cursor_pos>\n<code>" from the bridge: the code and the byte offset of the cursor in it.
static const char *split_request(const char *payload, size_t *cursor)
{
    const char *code = strchr(payload, '\n');
    code = code ? code + 1 : payload + strlen(payload);
    *cursor = byte_offset(code, (size_t)strtoull(payload, NULL, 10));
    return code;
}

// The notebook cell a #line file ("In[3]") is, as the id Jupyter gave it, or NULL: no cell's (hj.h), or a frontend
// that sends no ids, or none that a notebook file can hold.
static const char *cell_id_of(const char *file)
{
    const char *id = NULL;
    for (size_t i = 0; i < file_owners.count; i++) if (strcmp(file_owners.items[i].file, file) == 0) id = file_owners.items[i].id;
    for (size_t i = 0; i < cell_globals.count; i++) if (strcmp(cell_globals.items[i].file, file) == 0) id = cell_globals.items[i].id;
    size_t n = id ? strlen(id) : 0;
    for (size_t i = 0; i < n; i++) if (!name_char(id[i]) && id[i] != '-') return NULL;
    return n > 0 && n <= 64 ? id : NULL;
}

// Where something is defined, "In[3], line 2", as text and as HTML. In the HTML it is a link to the cell, which
// JupyterLab follows by selecting it: "notebook.ipynb#cell-id=...", with the name the notebook had when the kernel
// started (Jupyter Server says it in JPY_SESSION_NAME). "#cell-id=..." alone does nothing there.
static void append_place(String_Builder *text, String_Builder *html, const char *file, int line)
{
    const char *path = getenv("JPY_SESSION_NAME"), *id = cell_id_of(file);
    const char *notebook = path && strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    size_t n = notebook ? strlen(notebook) : 0;
    bool link = id && n > 6 && strcmp(notebook + n - 6, ".ipynb") == 0;
    const char *place = line > 0 ? temp_sprintf("%s, line %d", file, line) : file;
    sb_append_cstr(text, place);
    if (link) {
        sb_append_cstr(html, "<a href=\"");
        for (const char *c = notebook; *c; c++) {
            if (name_char(*c) || *c == '-' || *c == '.') da_append(html, *c);
            else sb_appendf(html, "%%%02X", (unsigned char)*c);
        }
        sb_appendf(html, "#cell-id=%s\" title=\"Go to the definition\">", id);
    }
    append_escaped(html, place, false);
    if (link) sb_append_cstr(html, "</a>");
}

// Shift+Tab: answers an "inspect" frame with a MIME bundle for the name at the cursor, or an empty frame. A global:
// its type, size, defining cell and value, read from the host as //%whos would; a function, type or macro: its
// declaration. The HTML has a link to the defining cell.
static void inspect(const char *payload)
{
    size_t cursor, start, end;
    const char *code = split_request(payload, &cursor);
    for (start = cursor; start > 0 && name_char(code[start - 1]); start--) {}
    for (end = cursor; name_char(code[end]); end++) {}
    const char *name = temp_sprintf("%.*s", (int)(end - start), code + start);
    String_Builder text = {0}, html = {0}, json = {0}, error = {0};
    Globals *list = end > start ? known_globals() : NULL;
    Global *g = list ? find_global(list, name) : NULL;
    char **values = NULL;
    bool *typeset = NULL;
    viewer_limit = 20; // there is room for one value
    sb_append_cstr(&html, "<pre>");
    if (g && previews(&(Globals){ .items = g, .count = 1 }, &values, &typeset, &error)) {
        char type[256] = "";
        if (g->dtype) dwarf_type_name(g->dtype, type, sizeof type);
        const char *what = temp_sprintf("%s%s%s, %zu bytes", name, type[0] ? ": " : "", type, g->size);
        sb_append_cstr(&text, what);
        append_escaped(&html, what, false);
        if (g->file && g->file[0]) {
            sb_append_cstr(&text, ", defined in ");
            sb_append_cstr(&html, ", defined in ");
            append_place(&text, &html, g->file, g->line);
        }
        sb_appendf(&text, "\n%s\n", values[0]);
        sb_append_cstr(&html, typeset[0] ? "</pre><div>" : "\n"); // MathJax leaves <pre> alone
        append_escaped(&html, values[0], false);
        if (typeset[0]) sb_append_cstr(&html, "</div><pre>");
    } else if (end > start) {
        Declareds declared = {0};
        all_declared(&declared);
        for (size_t i = 0; i < declared.count; i++) {
            Declared *d = &declared.items[i];
            if (strcmp(d->name, name) != 0) continue;
            sb_appendf(&text, "%s\n(", d->declaration);
            append_escaped(&html, d->declaration, false);
            sb_append_cstr(&html, "\n(");
            append_place(&text, &html, d->file, d->line);
            sb_append_cstr(&text, ")\n");
            sb_append_cstr(&html, ")");
        }
        free_declared(&declared);
    }
    viewer_limit = 1;
    if (values) free(values[0]);
    free(values);
    free(typeset);
    if (text.count > 0) {
        sb_append_cstr(&html, "</pre>");
        sb_append_null(&text);
        sb_append_null(&html);
        sb_append_cstr(&json, "{\"text/plain\": \"");
        append_escaped(&json, text.items, true);
        sb_append_cstr(&json, "\", \"text/html\": \"");
        append_escaped(&json, html.items, true);
        sb_append_cstr(&json, "\"}");
    }
    send_frame("inspect", json.items ? json.items : "", json.count);
    forget_lost();
    sb_free(text);
    sb_free(html);
    sb_free(json);
    sb_free(error);
}

// ---- JupyterLab's Variables panel: the globals, and what is inside one when its row is opened ----

// A row: a value of a type somewhere, or some elements of an array.
typedef struct {
    char *name;
    DwarfType type;      // a copy, so that a row of int [3][2] can be an int [2]; kind DW_VOID: not known
    const DwarfMember *bits; // the bit-field it is, or NULL
    char where;          // 'r', 'a': address in the host, as its "read" takes it; 'i': initial bytes, not loaded yet
    uint64_t address;
    const char *initial; // for 'i': its bytes, initial_size of them
    size_t initial_size;
    long long first, count; // of an array: only these elements, when count > 0
} Row;
typedef struct { Row *items; size_t count, capacity; } Rows;
static Rows shown = {0}; // the rows listed that can open: variable k is shown.items[k - 1 - shown_before]

static Row row_of(const DwarfType *type)
{
    Row r = {0};
    r.type.kind = DW_VOID;
    if (type) r.type = *type;
    return r;
}

static void add_row(Rows *rows, Row r, const char *name)
{
    r.name = copy(name);
    da_append(rows, r);
}

static Row row_inside(const Row *r, const DwarfType *type, size_t offset)
{
    Row in = row_of(type);
    in.where = r->where;
    in.address = r->address + offset;
    in.initial_size = offset < r->initial_size ? r->initial_size - offset : 0;
    in.initial = in.initial_size ? r->initial + offset : NULL;
    return in;
}

// What an element of an array type is: int [3][2] has rows of int [2].
static DwarfType element_of(const DwarfType *t)
{
    DwarfType e = t->dims > 1 ? *t : t->target ? *t->target : (DwarfType){ .kind = DW_VOID };
    if (t->dims > 1) e.counts++, e.dims--, e.size = dwarf_size(t) / (size_t)t->counts[0];
    return e;
}

static bool opens(const Row *r, const String_Builder *bytes)
{
    const DwarfType *t = bare(&r->type);
    if (!t) return false;
    if (t->kind == DW_STRUCT || t->kind == DW_UNION) return t->member_count > 0;
    if (t->kind == DW_ARRAY && t->dims > 0 && t->counts[0] > 0) {
        DwarfType e = element_of(t);
        return dwarf_size(&e) > 0;
    }
    if (t->kind != DW_POINTER || r->where == 'i' || r->bits) return false; // initial pointers are not relocated
    const DwarfType *to = bare(t->target);
    return to && to->kind != DW_VOID && to->kind != DW_FUNCTION && dwarf_size(to) > 0
        && bytes->count == 8 && little_endian((const unsigned char *)bytes->items, 8) != 0;
}

// Asks the host for the bytes of each row it holds: a line each in lines, pointing into answer. False: it ended.
static bool read_rows(const Rows *rows, String_Builder *answer, char **lines)
{
    String_Builder request = {0};
    for (size_t i = 0; i < rows->count; i++) {
        const Row *r = &rows->items[i];
        size_t size = r->bits ? dwarf_size(r->bits->type) : r->type.kind == DW_VOID ? r->initial_size : dwarf_size(&r->type);
        if (r->where != 'i' && !r->count)
            sb_appendf(&request, "%c %zx %zu\n", r->where, (size_t)r->address, size < 4096 ? size : 4096);
    }
    if (request.count == 0) return true;
    sb_append_null(&request);
    send_command("read", request.items);
    sb_free(request);
    Answer a = host_answer(true, answer);
    if (a != HOST_OK && a != HOST_ERROR) forget_workspace();
    if (a != HOST_OK) return false;
    char *p = answer->items;
    for (size_t i = 0; i < rows->count && p && *p; i++) {
        if (rows->items[i].where == 'i' || rows->items[i].count) continue;
        lines[i] = p;
        p = strchr(p, '\n');
        if (p) *p++ = '\0';
    }
    return true;
}

// The rows inside an open row: a struct's members, an array's elements (by the hundred when there are more), what
// a pointer points at (a struct's members at once).
static void rows_inside(Row r, Rows *out)
{
    const DwarfType *t = bare(&r.type);
    if (t && t->kind == DW_POINTER) {
        Rows pointer = { &r, 1, 1 };
        String_Builder answer = {0}, bytes = {0};
        char *line = NULL;
        bool ok = read_rows(&pointer, &answer, &line) && line;
        if (ok) from_hex(line, &bytes);
        uint64_t address = bytes.count == 8 ? little_endian((const unsigned char *)bytes.items, 8) : 0;
        sb_free(answer);
        sb_free(bytes);
        if (!address) return;
        const DwarfType *to = bare(t->target);
        Row target = row_of(t->target);
        target.where = 'a', target.address = address;
        if (to->kind != DW_STRUCT && to->kind != DW_UNION) {
            add_row(out, target, "*");
            return;
        }
        r = target;
        t = to;
    }
    if (t && (t->kind == DW_STRUCT || t->kind == DW_UNION)) {
        for (size_t i = 0; i < t->member_count; i++) {
            const DwarfMember *m = &t->members[i];
            Row in = row_inside(&r, m->type, m->offset > 0 ? (size_t)m->offset : 0);
            if (m->bit_size) in.bits = m;
            add_row(out, in, m->name ? m->name : "(unnamed)");
        }
    } else if (t && t->kind == DW_ARRAY) {
        DwarfType e = element_of(t);
        long long first = r.count ? r.first : 0, count = r.count ? r.count : t->counts[0], step = 100;
        if (count > step) {
            while ((count + step - 1) / step > 100) step *= 100;
            for (long long i = first; i < first + count; i += step) {
                Row some = r;
                some.first = i, some.count = first + count - i < step ? first + count - i : step;
                add_row(out, some, temp_sprintf("[%lld..%lld]", i, i + some.count - 1));
            }
            return;
        }
        for (long long i = first; i < first + count; i++)
            add_row(out, row_inside(&r, &e, (size_t)i * dwarf_size(&e)), temp_sprintf("[%lld]", i));
    }
}

// Answers a "variables" frame with a JSON array of the debugger protocol's variables: for "0" the globals in
// notebook order, else what is inside the variable of that number (nothing, once a cell has run since it was
// listed). A name's value is a preview, as in //%whos; variablesReference is its number when it opens, else 0.
static void variables(const char *payload)
{
    size_t number = (size_t)strtoull(payload, NULL, 10);
    Rows rows = {0};
    if (number == 0) {
        Globals *list = known_globals();
        Global **order = list ? malloc(list->count * sizeof *order) : NULL;
        for (size_t i = 0; list && i < list->count; i++) order[i] = &list->items[i];
        if (list) qsort(order, list->count, sizeof *order, by_place);
        for (size_t i = 0; list && i < list->count; i++) {
            Global *g = order[i], *held = held_global(list, g);
            Row r = row_of(g->dtype);
            r.where = held ? 'r' : 'i';
            r.address = held ? held->addr : 0;
            r.initial = g->initial;
            r.initial_size = held ? g->size : g->initial_size; // without a type, how much to read
            String_Builder pointer = {0};
            DwarfType array;
            uint64_t address;
            if (held && has_view(g) && read_at('r', held->addr, 8, &pointer) && as_array(g, &pointer, &array, &address))
                r.type = array, r.where = 'a', r.address = address;
            sb_free(pointer);
            add_row(&rows, r, g->name);
        }
        free(order);
    } else if (number > shown_before && number <= shown_before + shown_count) {
        rows_inside(shown.items[number - shown_before - 1], &rows);
    }

    String_Builder json = {0}, answer = {0}, value = {0}, bytes = {0};
    char **lines = calloc(rows.count + 1, sizeof *lines), type[256];
    bool ok = read_rows(&rows, &answer, lines);
    sb_append_cstr(&json, "[");
    for (size_t i = 0; ok && i < rows.count; i++) {
        Row *r = &rows.items[i];
        const DwarfType *t = r->type.kind == DW_VOID ? NULL : &r->type;
        value.count = bytes.count = 0;
        if (r->where == 'i' && r->initial) sb_append_buf(&bytes, r->initial, r->initial_size);
        if (lines[i] && *lines[i] != '-') from_hex(lines[i], &bytes);
        if (r->count) {} // a part of an array: only its name
        else if (bytes.count == 0) sb_append_cstr(&value, "(cannot be read)");
        else if (r->bits) bits_value(r->bits, (const unsigned char *)bytes.items, bytes.count, &value);
        else preview(t, (Place){ r->where == 'i' ? 0 : r->where, r->address }, (const unsigned char *)bytes.items, bytes.count, &value, 0);
        if (r->where == 'i' && number == 0) sb_append_cstr(&value, "  (initial value)");
        sb_append_null(&value);
        if (t && !r->count) dwarf_type_name(t, type, sizeof type);
        else type[0] = '\0';
        size_t reference = 0;
        if (r->count || opens(r, &bytes)) {
            shown.count = shown_count;
            Row kept_row = *r;
            kept_row.name = NULL;
            da_append(&shown, kept_row);
            reference = shown_before + ++shown_count;
        }
        sb_appendf(&json, "%s{\"name\": \"", i ? ", " : "");
        append_escaped(&json, r->name, true);
        sb_append_cstr(&json, "\", \"type\": \"");
        append_escaped(&json, type, true);
        sb_append_cstr(&json, "\", \"value\": \"");
        append_escaped(&json, value.items, true);
        sb_appendf(&json, "\", \"variablesReference\": %zu}", reference);
    }
    sb_append_cstr(&json, "]");
    send_frame("variables", json.items, json.count);
    forget_lost();
    for (size_t i = 0; i < rows.count; i++) free(rows.items[i].name);
    free(rows.items);
    free(lines);
    sb_free(json);
    sb_free(answer);
    sb_free(value);
    sb_free(bytes);
}

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

// Tab: answers a "complete" frame with "<start> <end>\n" (code points) and the names that start with the word
// before the cursor, a line each: the globals' members after "ball." or "p->", else the globals, the functions
// and macros of the definitions (hj.h's too when they include it), C's keywords and the words of the cell.
static void complete(const char *payload)
{
    static const char *const keywords[] = { "break", "case", "char", "const", "continue", "default", "double", "else",
        "enum", "extern", "float", "for", "goto", "if", "int", "long", "return", "short", "signed", "sizeof", "static",
        "struct", "switch", "typedef", "union", "unsigned", "void", "volatile", "while", "_Bool", NULL };
    size_t cursor, start;
    const char *code = split_request(payload, &cursor);
    for (start = cursor; start > 0 && name_char(code[start - 1]); start--) {}
    const char *prefix = temp_sprintf("%.*s", (int)(cursor - start), code + start);
    size_t n = strlen(prefix);
    struct { char **items; size_t count, capacity; } names = {0};
#define OFFER(s) do { const char *s_ = (s); if (strncmp(s_, prefix, n) == 0 && !strstr(s_, "::")) da_append(&names, copy(s_)); } while (0)
    Globals *list = known_globals();
    size_t before = start; // a member: "ball." or "p->" before the word
    bool arrow = before >= 2 && code[before - 1] == '>' && code[before - 2] == '-', dot = before >= 1 && code[before - 1] == '.';
    if (arrow || dot) {
        size_t end = before - (arrow ? 2 : 1), from = end;
        while (from > 0 && name_char(code[from - 1])) from--;
        Global *g = list ? find_global(list, temp_sprintf("%.*s", (int)(end - from), code + from)) : NULL;
        const DwarfType *t = g ? bare(g->dtype) : NULL;
        if (t && arrow) t = t->kind == DW_POINTER ? bare(t->target) : NULL;
        for (size_t i = 0; t && (t->kind == DW_STRUCT || t->kind == DW_UNION) && i < t->member_count; i++)
            if (t->members[i].name) OFFER(t->members[i].name);
    } else {
        for (size_t i = 0; list && i < list->count; i++) OFFER(list->items[i].name);
        Declareds declared = {0};
        all_declared(&declared);
        for (size_t i = 0; i < declared.count; i++) OFFER(declared.items[i].name);
        free_declared(&declared);
        for (size_t i = 0; keywords[i]; i++) OFFER(keywords[i]);
        size_t count;
        Token *t;
        tokenize(code, strlen(code), &t, &count);
        for (size_t i = 0; i < count; i++)
            if (t[i].kind == 'w' && t[i].start != start) OFFER(temp_sprintf("%.*s", (int)(t[i].end - t[i].start), code + t[i].start));
        free(t);
    }
#undef OFFER
    if (names.count > 0) qsort(names.items, names.count, sizeof *names.items, by_text);
    String_Builder answer = {0};
    sb_appendf(&answer, "%zu %zu\n", code_points(code, start), code_points(code, cursor));
    for (size_t i = 0; i < names.count; i++) // each once
        if (i == 0 || strcmp(names.items[i], names.items[i - 1]) != 0) sb_appendf(&answer, "%s\n", names.items[i]);
    for (size_t i = 0; i < names.count; i++) free(names.items[i]);
    free(names.items);
    send_frame("complete", answer.items, answer.count);
    sb_free(answer);
}
#endif

static Built build(const char *id, const char *code, bool test, const char *lib, const char *exe, String_Builder *log)
{
    const char *src = temp_sprintf("%s/cell.c", dir);
    bool file_scope = !test && write_source(src, id, code, NULL) && compile(src, NULL, CHECK, log);
    if (interrupted) return CELL_FAILED; // the compiler may have died of it: that says nothing about the cell
    if (!file_scope && !test) {
        scope_log.count = 0;
        sb_append_buf(&scope_log, log->items, log->count);
    }
    if (file_scope && is_tcc(build_cc)) { // TinyCC takes "f();" or "x = 1;" here too, as old-style declarations
        const char *tcc = build_cc;
        build_cc = "cc";
        file_scope = compile(src, NULL, CHECK, log);
        build_cc = tcc;
        if (interrupted) return CELL_FAILED;
    }
    if (file_scope && !has_main(code)) return CELL_DEFINITION;
#ifdef _WIN32
    bool in_host = false; // no host yet: statement cells are programs too
#else
    bool in_host = !file_scope;
#endif
    free(cell_decls);
    free(cell_names);
    cell_decls = cell_names = NULL;
    if (file_scope) { // a definition with a name a statement cell's global has
        char *taken = cell_global_names(id);
        const char *clash = clash_in(log, taken);
        if (clash) {
            String_Builder why = {0};
            sb_appendf(&why, "%s is a global of a statement cell already: a statement cell's declarations at its top level "
                             "are globals, and a name can be only one cell's\n", clash);
            sb_append_buf(&why, log->items, log->count);
            log->count = 0;
            sb_append_buf(log, why.items, why.count);
            sb_free(why);
        }
        free(taken);
        if (clash) return CELL_FAILED;
    }
    char *note = NULL; // why its declarations stay local, said if the cell builds with them local
    if (!file_scope && in_host && !test && cell_keeps) { // its declarations at the top level become globals
        String_Builder names = {0};
        char *file = cell_file(), *decls, *moved = globalize(code, file, &decls, &names);
        bool built = false;
        const char *clash = NULL;
        if (decls) {
            cell_decls = decls;
            built = write_source(src, id, moved, "hj_cell") && compile(src, lib, LIBRARY, log);
            sb_append_null(&names);
            clash = clash_in(log, names.items);
            if (clash) {
                String_Builder why = {0};
                sb_appendf(&why, "%s is a global of another cell already: a statement cell's declarations at its top level are "
                                 "globals, and a name can be only one cell's\n", clash);
                sb_append_buf(&why, log->items, log->count);
                log->count = 0;
                sb_append_buf(log, why.items, why.count);
                sb_free(why);
            } else if (!built) {
                note = copy(temp_sprintf("note: this cell's declarations stay local to it: as globals, \"%s\"\n", first_error(log)));
                free(cell_decls);
                cell_decls = NULL;
            }
        }
        if (cell_decls) cell_names = copy(names.items);
        free(file);
        free(moved);
        sb_free(names);
        if (clash) return CELL_FAILED;
        if (built) return CELL_STATEMENT;
    }
    if (!file_scope) write_source(src, id, code, in_host ? "hj_cell" : "main");
    bool built = compile(src, in_host ? lib : exe, in_host ? LIBRARY : PROGRAM, log);
    if (built && note) send_text("stderr", note);
    free(note);
    return !built ? CELL_FAILED : in_host ? CELL_STATEMENT : CELL_PROGRAM;
}

// Cell libraries built so far: each gets a new file name, so that loading one never finds an older library
// still in memory.
static size_t libraries = 0;

#ifndef _WIN32
// Runs the tests of the cell named name again, after it ran: each redraws the table under its own
// cell. That cell's run gave the table a display id; a test that no longer builds says so in it.
static void retest(const char *name)
{
    for (size_t i = 0; i < tests.count && !interrupted; i++) {
        Test *t = &tests.items[i];
        if (strcmp(t->of, name) != 0) continue;
        String_Builder log = {0}, error = {0};
        double ms[3];
        bool ok = false;
        const char *lib = temp_sprintf("%s/cell%zu.so", dir, ++libraries), *title = temp_sprintf("%s of %s", t->name, t->of);
        build_cc = is_tcc(session_cc) && defs_need_cc(t->id) ? "cc" : session_cc;
        const char *code = test_code(t->code, t->of);
        Built built = build(t->id, code, true, lib, NULL, &log);
        if (built == CELL_FAILED && is_tcc(build_cc) && !interrupted) {
            build_cc = "cc";
            built = build(t->id, code, true, lib, NULL, &log);
        }
        clear_checks();
        if (built == CELL_STATEMENT) {
            ok = host_test(lib, ms, &error);
            delete_file(lib);
            show_checks(title, ok ? NULL : cell_end, t->display, &ok, &error);
        } else if (!interrupted) {
            show_checks(title, temp_sprintf("it does not build (%s)", first_error(&log)), t->display, &ok, &error);
        }
        sb_free(log);
        sb_free(error);
    }
}
#endif

static void run_cell(const char *id, const char *code)
{
    interrupted = 0;
    String_Builder log = {0}, error = {0};
    double start = now_ms(), build_ms = 0, ms[3] = { -1, -1, -1 }; // load, fork, run; -1: did not happen
    double use_ms = -1; // resolving the cell's //%use: lines; -1: it has none
    bool ok, retried = false, fell_back = false;
    const char *built_with = NULL, *used = "", *test = NULL, *of = NULL, *name = cell_name(code);
    const char *from = magic_word(code, "//%from:"), *repeat = magic_word(code, "//%repeat:");
    char *repeat_end = NULL;
    long times = repeat ? strtol(repeat, &repeat_end, 10) : 1;
    bool is_test = test_line(code, &test, &of);
    Uses others = {0}, cell_uses = {0};
    choose_compiler(code);
    if (!is_test) remove_test(id);
#ifndef _WIN32
    clear_checks();
#endif

    // The libraries of the definitions' //%use: lines and of the cell's own, for every compiler call of the cell.
    bool uses_ok = true;
#ifdef __linux__
    String_Builder rebuilt_names = {0};
    if (!has_magic(code, "//%version") && !has_magic(code, "//%undo") && !has_magic(code, "//%view") && !has_magic(code, "//%whos"))
        uses_ok = refresh_uses(&rebuilt_names, &error);
    if (rebuilt_names.count > 0) use_ms = now_ms() - start, used = temp_sprintf(" (built %.*s)", (int)rebuilt_names.count, rebuilt_names.items);
    sb_free(rebuilt_names);
    start = use_ms >= 0 ? now_ms() : start;
#endif
    active_uses(id, &others);
    if (uses_ok && has_magic(code, "//%use:")) {
        uses_ok = resolve_uses(code, &others, &cell_uses, &error);
        use_ms = (use_ms > 0 ? use_ms : 0) + now_ms() - start;
        if (!*used) used = use_summary(&cell_uses);
        start = now_ms();
    }
    build_uses.count = 0;
    add_uses(&build_uses, &others);
    add_uses(&build_uses, &cell_uses);

    if (has_magic(code, "//%version")) {
#ifdef _WIN32
        send_text("stdout", temp_sprintf("HJKernel %s\n", build_version()));
        ok = !(void)code;
#else
        ok = version(code, &error);
#endif
    } else if (has_magic(code, "//%undo")) {
#ifdef _WIN32
        ok = false;
        sb_append_cstr(&error, "//%undo needs the host process, which Windows does not have yet");
#else
        ok = undo(code, &error);
#endif
    } else if (has_magic(code, "//%view")) {
#ifdef __linux__
        ok = view_lines(code, &error);
        forget_lost();
#else
        ok = false;
        sb_append_cstr(&error, "//%view reads the globals of the host process, which only Linux carries between cells");
#endif
    } else if (has_magic(code, "//%whos")) {
#ifdef __linux__
        ok = whos(code, &error);
        forget_lost();
#else
        ok = false;
        sb_append_cstr(&error, "//%whos reads the globals of the host process, which only Linux carries between cells");
#endif
    } else if (!uses_ok) {
        ok = false;
    } else if (is_test && (!*test || !*of)) {
        ok = false;
        sb_append_cstr(&error, "a test cell names itself and the cell it tests: //%test <name> of <cell>");
    } else if (is_test && !find_named(of) && !find_named_cell(of)) {
        ok = false;
        sb_appendf(&error, "no cell is named %s: a definition or statement cell takes that name with a line //%%name: %s", of, of);
#ifdef _WIN32
    } else if (is_test) {
        ok = false;
        sb_append_cstr(&error, "test cells need the host process, which Windows does not have yet");
#endif
    } else if (name && !*name) {
        ok = false;
        sb_append_cstr(&error, "a //%name: line needs a name of letters, digits, _ and -");
    } else if (from && (!*from || (!find_named(from) && !find_named_cell(from)))) {
        ok = false;
        sb_appendf(&error, "//%%from: names a cell with a line //%%name: <name>, and no cell is named %s", from);
    } else if (repeat && (!*repeat || *repeat_end || times < 1 || times > 100000)) {
        ok = false;
        sb_append_cstr(&error, "//%repeat: takes a count from 1 to 100000");
    } else if ((is_test || from || repeat) && has_magic(code, "//%watch:")) {
        ok = false;
        sb_append_cstr(&error, "//%watch: is for a statement cell that runs in the workspace, not for a test or a cell with //%from: or //%repeat:");
#ifdef _WIN32
    } else if (from || repeat) {
        ok = false;
        sb_append_cstr(&error, "//%from: and //%repeat: need the host process, which Windows does not have yet");
#endif
    } else if (!plot_lines(sv_from_cstr(code), &(bool){false}, &error)) {
        ok = false;
    } else {
        // The function's name shows in compiler messages, so it is the same in every library.
        const char *lib = temp_sprintf("%s/cell%zu.so", dir, ++libraries), *exe = temp_sprintf("%s/cell" EXE, dir);
        build_cc = is_tcc(session_cc) && defs_need_cc(id) ? "cc" : session_cc;
        cell_keeps = !is_test && !from && !repeat;
        const char *build_code = is_test ? test_code(code, of) : code;
        Built built = build(id, build_code, is_test, lib, exe, &log);
        if (built == CELL_FAILED && is_tcc(build_cc) && !interrupted) { // TinyCC lacks parts of C, complex numbers for one
            const char *as_statement = first_error(&log), *at_file_scope = first_error(&scope_log);
            retried = true;
            build_cc = "cc";
            built = build(id, build_code, is_test, lib, exe, &log);
            fell_back = built != CELL_FAILED;
            const char *reason = built == CELL_DEFINITION ? at_file_scope : as_statement;
            if (built == CELL_DEFINITION)
                send_text("stderr", temp_sprintf("note: cells build with cc while this definition is in use: tcc reported \"%s\"\n", reason));
            else if (fell_back)
                send_text("stderr", temp_sprintf("note: built with cc: tcc reported \"%s\"\n", reason));
        }
        built_with = build_cc;
        build_ms = now_ms() - start;
        if (built != CELL_FAILED && built != CELL_DEFINITION && is_tcc(build_cc)) keep_cell_messages(&log);
        ok = built != CELL_FAILED && !interrupted;
        if (interrupted) {
            sb_append_cstr(&error, "the build was interrupted");
        } else if (!ok) {
            if (log.count == 0) sb_appendf(&log, "Could not run the C compiler %s. Is it on PATH? (a line //%%cc: <compiler> picks another)", build_cc);
            sb_append_buf(&error, log.items, log.count);
        } else if (log.count > 0) {
            send_frame("stderr", log.items, log.count); // warnings
        }
        if (ok && built != CELL_DEFINITION && cell_uses.count > 0) {
            ok = false;
            sb_append_cstr(&error, "a //%use: line belongs in a definition cell, which keeps it for the cells after it");
        }
        if (ok && (built == CELL_PROGRAM || is_test) && name) {
            ok = false;
            sb_append_cstr(&error, "a //%name: line belongs in a definition or statement cell");
        }
        if (ok && !(built == CELL_STATEMENT && cell_keeps)) set_cell_globals(id, NULL, NULL); // it declares none now
        if (ok && built == CELL_DEFINITION) {
            bool again = find_def(id) != NULL;
            set_def(id, code, fell_back, cell_uses, name);
            cell_uses = (Uses){0};
#ifndef _WIN32
            end_host_if_uses_changed();
#endif
#ifdef __linux__
            if (again && workspace.count > 0) reset_globals_of(id);
#else
            (void)again;
#endif
#ifndef _WIN32
            if (name) retest(name);
#endif
        } else if (ok) {
            remove_def(id);
            if (built != CELL_STATEMENT || is_test) remove_named_cell(named_cell_of(id));
#ifndef _WIN32
            if (built == CELL_STATEMENT && is_test) {
                const char *display = set_test(id, test, of, code)->display;
                ok = host_test(lib, ms, &error);
                delete_file(lib);
                show_checks(temp_sprintf("%s of %s", test, of), ok ? NULL : cell_end, display, &ok, &error);
            } else if (built == CELL_STATEMENT && (from || repeat)) { // in copies: nothing is kept
                if (name) set_named_cell(id, name, code);
                else      remove_named_cell(named_cell_of(id));
                ok = host_copies(lib, from ? (find_named(from) ? "" : from) : NULL, (int)times, ms, &error);
                delete_file(lib);
                if (checks.count > 0) show_checks(NULL, ok ? NULL : cell_end, NULL, &ok, &error);
                if (name && !interrupted) retest(name);
            } else if (built == CELL_STATEMENT) {
                if (name) set_named_cell(id, name, code);
                else      remove_named_cell(named_cell_of(id));
#ifdef __linux__
                watch_line = watch_names(code);
                watch_display[0] = '\0';
                watch_shown.count = 0;
#endif
                ok = host_run(lib, "hj_cell", code, ms, &error);
                delete_file(lib);
                if (ok) set_cell_globals(id, cell_decls, cell_names); // after a crash the workspace is as before the cell
#ifdef __linux__
                if (ok && watch_line) show_watch_end();
                watch_line = NULL;
#endif
                if (checks.count > 0) show_checks(NULL, ok ? NULL : cell_end, NULL, &ok, &error);
                if (name && ok) host_keep(name);
                else if (name)  remove_kept(name);
                if (name && !interrupted) retest(name);
            } else
#endif
            ok = run_program(exe, &ms[2], &error);
        }
    }

    free(others.items);
    free_uses(&cell_uses);
    build_uses.count = 0;
    if (has_magic(code, "//%time")) {
        String_Builder line = {0};
        sb_append_cstr(&line, "time: ");
        if (use_ms >= 0) sb_appendf(&line, "use %.1f ms%s%s", use_ms, used, uses_ok ? ", " : "");
        if (uses_ok) sb_appendf(&line, "build %.1f ms", build_ms);
        if (built_with) sb_appendf(&line, " (%s%s)", retried ? "tcc, then " : "", built_with);
        const char *steps[3] = { "load", "fork", "run" };
        for (int i = 0; i < 3; i++)
            if (ms[i] >= 0) sb_appendf(&line, ", %s %.1f ms", steps[i], ms[i]);
        sb_append_cstr(&line, "\n");
        send_frame("stdout", line.items, line.count);
        sb_free(line);
    }
    clean_scratch(false); // before answering, so that nothing is left once the notebook sees the cell end
    if (ok) send_text("ok", "");
    else    send_frame("error", error.items, error.count);
    sb_free(log);
    sb_free(error);
    temp_reset();
}

#ifndef _WIN32
static bool on_path(const char *name)
{
    const char *path = getenv("PATH");
    String_View rest = sv_from_cstr(path ? path : "");
    while (rest.count > 0) {
        String_View folder = sv_chop_by_delim(&rest, ':');
        if (access(temp_sprintf(SV_Fmt "/%s", SV_Arg(folder), name), X_OK) == 0) return true;
    }
    return false;
}

// An interrupt sends SIGINT to the whole process group: only the running program should die.
// A handler (unlike SIG_IGN) is reset to the default in the programs we start.
static void on_interrupt(int sig) { (void)sig; interrupted = 1; }
#endif

int main(int argc, char **argv)
{
    (void)argc;
    const char *last = strrchr(argv[0], '/'); // ./nob copies hj.h to include/ next to us
    if (!last) last = strrchr(argv[0], '\\');
    snprintf(include_dir, sizeof(include_dir), "%.*sinclude", last ? (int)(last - argv[0] + 1) : 0, argv[0]);
#ifndef _WIN32
    if (!realpath(temp_sprintf("%.*slibhj.so", last ? (int)(last - argv[0] + 1) : 0, argv[0]), hj_library)) hj_library[0] = '\0';
#endif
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
#  ifdef __linux__
    prctl(PR_SET_CHILD_SUBREAPER, 1); // the host's dropped checkpoints come to us to be reaped, not to init
#  endif
#endif
    nob_set_log_handler(log_failures); // collect errors for the notebook instead of printing every command
    const char *cc = getenv("CC"); // the compiler until a "//%cc:" line chooses another
#ifdef _WIN32
    snprintf(session_cc, sizeof session_cc, "%s", cc ? cc : "cc");
#else
    snprintf(session_cc, sizeof session_cc, "%s", cc ? cc : on_path("tcc") ? "tcc" : "cc");
#endif

    const char *tmp = getenv("TMPDIR");
    if (!tmp) tmp = getenv("TEMP");
    if (!tmp) tmp = "/tmp";
    snprintf(dir, sizeof(dir), "%s/ckernel-%d", tmp, pid);
    if (!mkdir_if_not_exists(dir)) return 1;

    send_text("info", temp_sprintf("{\"language_info\": {\"name\":\"c\",\"mimetype\":\"text/x-csrc\",\"file_extension\":\".c\","
                                   "\"pygments_lexer\":\"c\"}, \"frames\": [\"display\"%s], \"implementation_version\": \"%s\"}",
#ifdef __linux__
                                   ", \"inspect\", \"complete\", \"variables\"", // Shift+Tab, Tab and the Variables panel, from the globals of the host
#else
                                   "",
#endif
                                   build_version()));

    char tag[32], *payload, *cell_id = NULL;
    while ((payload = recv_frame(tag))) {
        if (strcmp(tag, "cell") == 0) {
            free(cell_id);
            cell_id = payload;
            continue;
        }
#ifdef __linux__
        if (strcmp(tag, "inspect") == 0 || strcmp(tag, "complete") == 0 || strcmp(tag, "variables") == 0) {
            if (strcmp(tag, "inspect") == 0) inspect(payload);
            else if (strcmp(tag, "variables") == 0) variables(payload);
            else complete(payload);
            free(payload);
            continue;
        }
#endif
        if (strcmp(tag, "count") == 0) {
            snprintf(cell_count, sizeof cell_count, "%s", payload);
            free(payload);
            continue;
        }
        // Without a cell id (classic Notebook, nbclient) the code itself identifies the cell.
        if (strcmp(tag, "exec") == 0) forget_shown(), cells_run++, run_cell(cell_id ? cell_id : payload, payload);
        free(payload);
        free(cell_id);
        cell_id = NULL;
        cell_count[0] = '\0';
    }
    // The bridge closed our stdin: Jupyter shuts the kernel down. The host ends when its commands end.
#ifndef _WIN32
    if (host.commands >= 0) close_host();
#endif
    clean_scratch(true);
    return 0;
}
