// hj: a notebook as a C program.
//
//     hj sync notebook.ipynb        writes notebook.c next to it, and says how to compile it
//
// The program does what the kernel does when it restarts and runs all cells: the definition cells stand at
// file scope in notebook order, and main() runs the statement cells one after the other, as they are written
// and without a scope of their own. That is the same program because a function in a definition cell never sees
// the globals of statement cells (see write_source() in ckernel.c). Three things are added, each marked, so that
// a cell can be taken back out of the file:
//
//     static/*hj*/ int n;              a declaration without an initializer: the kernel makes it a global, so 0
//     int a = 1, b = {0}/*hj*/;        the same where another one in the declaration has an initializer
//     { //hj   and   } //hj            around a cell with a name of its own (const, static, typedef, int a[] = ...)
//                                      that a later cell uses for something else
//
// Cells that are only for the kernel (//%whos, //%view, tests, runs in copies with //%from: or //%repeat:) and cells
// that do not build stand as comments. Where the program would do something else than the notebook, hj says
// which cell and why, and writes nothing.
//
// The rules for cells are the kernel's own: this file includes ckernel.c and builds each cell as the kernel
// does, with the same compiler ($CC, else tcc, else cc), but runs none.
#define main ckernel_main
#include "../ckernel.c"
#undef main

typedef enum { MARKDOWN, RAW, DEFINITION, STATEMENT, KERNEL_ONLY } Kind;
typedef struct {
    Kind kind;
    char *id, *text, *program; // program: a statement cell's text with the additions
    char *own;                 // its names that are not globals in the kernel, a line each, or NULL
    char *macros;              // its macros that the kernel keeps to the cell, a line each, or NULL
    const char *why;           // for KERNEL_ONLY, or NULL
    bool code, scope, globals, in_main;
} Cell;
typedef struct { Cell *items; size_t count, capacity; } Cells;

static FILE *say; // the terminal: stdout itself is closed to the kernel's frames

// ---- Notebook files: as much JSON as they need ----

typedef struct { const char *p, *end; bool ok; } Json;

static char json_next(Json *j)
{
    while (j->p < j->end && isspace((unsigned char)*j->p)) j->p++;
    return j->p < j->end ? *j->p : '\0';
}

static bool json_take(Json *j, char c)
{
    if (json_next(j) != c) return false;
    j->p++;
    return true;
}

static unsigned json_hex(Json *j)
{
    unsigned u = 0;
    for (int i = 0; i < 4; i++) {
        char c = j->p < j->end ? *j->p++ : '\0';
        if (!isxdigit((unsigned char)c)) { j->ok = false; return 0; }
        u = u * 16 + (unsigned)(isdigit((unsigned char)c) ? c - '0' : tolower((unsigned char)c) - 'a' + 10);
    }
    return u;
}

// Appends the string at j, as UTF-8, to out (NULL: skips it).
static void json_string(Json *j, String_Builder *out)
{
    if (!json_take(j, '"')) { j->ok = false; return; }
    while (j->ok && j->p < j->end && *j->p != '"') {
        char c = *j->p++;
        if (c == '\\' && j->p < j->end) {
            c = *j->p++;
            if (c == 'u') {
                unsigned u = json_hex(j);
                if (u >= 0xD800 && u < 0xDC00 && j->end - j->p > 6 && j->p[0] == '\\' && j->p[1] == 'u') {
                    j->p += 2;
                    u = 0x10000 + ((u - 0xD800) << 10) + ((json_hex(j) - 0xDC00) & 0x3FF);
                }
                if (!out) continue;
                if (u >= 0x10000) { da_append(out, (char)(0xF0 | u >> 18)); da_append(out, (char)(0x80 | (u >> 12 & 63))); }
                else if (u >= 0x800) da_append(out, (char)(0xE0 | u >> 12));
                if (u >= 0x800) da_append(out, (char)(0x80 | (u >> 6 & 63)));
                else if (u >= 0x80) da_append(out, (char)(0xC0 | u >> 6));
                da_append(out, (char)(u >= 0x80 ? 0x80 | (u & 63) : u));
                continue;
            }
            const char *from = "nrtbf", *to = "\n\r\t\b\f", *at = strchr(from, c);
            if (at) c = to[at - from];
        }
        if (out) da_append(out, c);
    }
    if (!json_take(j, '"')) j->ok = false;
}

static void json_skip(Json *j, int depth)
{
    char c = json_next(j), close = c == '{' ? '}' : ']';
    if (depth > 200) { j->ok = false; return; }
    if (c == '"') {
        json_string(j, NULL);
    } else if (c == '{' || c == '[') {
        j->p++;
        if (json_take(j, close)) return;
        do {
            if (c == '{') {
                json_string(j, NULL);
                if (!json_take(j, ':')) j->ok = false;
            }
            json_skip(j, depth + 1);
        } while (j->ok && json_take(j, ','));
        if (!json_take(j, close)) j->ok = false;
    } else {
        const char *from = j->p;
        while (j->p < j->end && (isalnum((unsigned char)*j->p) || strchr("+-.", *j->p))) j->p++;
        if (j->p == from) j->ok = false;
    }
}

// The next key of the object at j into key; false at its end. first: nothing of it has been read yet.
static bool json_key(Json *j, bool *first, String_Builder *key)
{
    if (*first ? !json_take(j, '{') : !json_take(j, ',')) {
        if (*first || !json_take(j, '}')) j->ok = false;
        return false;
    }
    if (*first && json_take(j, '}')) return false;
    *first = false;
    key->count = 0;
    json_string(j, key);
    sb_append_null(key);
    if (!json_take(j, ':')) j->ok = false;
    return j->ok;
}

static void read_cell(Json *j, Cells *cells)
{
    String_Builder key = {0}, type = {0}, id = {0}, text = {0};
    for (bool first = true; json_key(j, &first, &key);) {
        if (strcmp(key.items, "cell_type") == 0) {
            json_string(j, &type);
        } else if (strcmp(key.items, "id") == 0) {
            json_string(j, &id);
        } else if (strcmp(key.items, "source") == 0 && json_take(j, '[')) { // lines
            if (json_take(j, ']')) continue;
            do json_string(j, &text); while (j->ok && json_take(j, ','));
            if (!json_take(j, ']')) j->ok = false;
        } else if (strcmp(key.items, "source") == 0) {
            json_string(j, &text);
        } else {
            json_skip(j, 0);
        }
    }
    if (memchr(text.items ? text.items : "", '\0', text.count)) j->ok = false;
    sb_append_null(&type);
    sb_append_null(&id);
    sb_append_null(&text);
    Cell c = { .id = id.items, .text = text.items, .code = strcmp(type.items, "code") == 0,
               .kind = strcmp(type.items, "markdown") == 0 ? MARKDOWN : RAW };
    da_append(cells, c);
    sb_free(key);
    sb_free(type);
}

static bool read_notebook(const char *path, Cells *cells)
{
    String_Builder file = {0}, key = {0};
    if (!read_entire_file(path, &file)) {
        fprintf(stderr, "hj: cannot read %s\n", path);
        return false;
    }
    Json j = { file.items, file.items + file.count, true };
    bool found = false;
    for (bool first = true; json_key(&j, &first, &key);) {
        if (strcmp(key.items, "cells") != 0) { json_skip(&j, 0); continue; }
        found = true;
        if (!json_take(&j, '[')) { j.ok = false; break; }
        if (json_take(&j, ']')) continue;
        do read_cell(&j, cells); while (j.ok && json_take(&j, ','));
        if (!json_take(&j, ']')) j.ok = false;
    }
    if (!j.ok || !found) fprintf(stderr, "hj: %s is not a notebook (nbformat 4)\n", path);
    sb_free(file);
    sb_free(key);
    return j.ok && found;
}

// ---- What each cell is, and what keeps it from running in main() as it does in the kernel ----

static bool listed(const char *names, const char *word, size_t n)
{
    for (const char *line = names; line && *line; line += strcspn(line, "\n"), line += *line == '\n')
        if (strcspn(line, "\n") == n && strncmp(line, word, n) == 0) return true;
    return false;
}

// True if text has the name as a word outside comments and strings, or in a preprocessor line.
static bool uses_name(const char *text, const char *name, size_t n)
{
    Token *t;
    size_t count;
    bool found = false;
    tokenize(text, strlen(text), &t, &count);
    for (size_t i = 0; i < count && !found; i++) {
        if (t[i].kind == 'w') found = t[i].end - t[i].start == n && strncmp(text + t[i].start, name, n) == 0;
        for (size_t k = t[i].start; t[i].kind == '#' && k + n <= t[i].end && !found; k++)
            found = strncmp(text + k, name, n) == 0 && !name_char(text[k + n]) && !name_char(text[k - 1]);
    }
    free(t);
    return found;
}

// The names that "#define" lines give (with undef, "#undef" lines too), a line each.
static void macro_names(const char *text, bool undef, String_Builder *names)
{
    Token *t;
    size_t count;
    tokenize(text, strlen(text), &t, &count);
    for (size_t i = 0; i < count; i++) {
        char word[16] = "", name[128] = "";
        if (t[i].kind == '#' && sscanf(text + t[i].start, "# %15[a-z] %127[A-Za-z0-9_]", word, name) == 2
            && (strcmp(word, "define") == 0 || (undef && strcmp(word, "undef") == 0))) sb_appendf(names, "%s\n", name);
    }
    free(t);
}

// The names a statement cell declares at its top level that the kernel keeps to the cell: those of its static,
// const and typedef declarations, unsized arrays, types and the like, all but the globals. Names of other words
// may come with them, which only costs a scope.
static void own_names(const char *text, const char *globals, String_Builder *names)
{
    static const char *const starts[] = { "static", "extern", "typedef", "register", "auto", "const", "volatile", "struct",
        "union", "enum", "void", "char", "short", "int", "long", "float", "double", "signed", "unsigned", "_Bool", "bool", NULL };
    Token *t;
    size_t count;
    int depth = 0;
    bool value = false; // in an initializer
    tokenize(text, strlen(text), &t, &count);
    for (size_t i = 0, first = 0; i < count; i++) {
        if (i == first) value = false;
        if (t[i].kind == '#') { first = i + 1; continue; }
        if (depth == 0 && is_punct(text, &t[i], '=')) value = true;
        if (depth == 0 && is_punct(text, &t[i], ',')) value = false;
        if (is_punct(text, &t[i], '(') || is_punct(text, &t[i], '[') || is_punct(text, &t[i], '{')) depth++;
        if (is_punct(text, &t[i], ')') || is_punct(text, &t[i], ']') || is_punct(text, &t[i], '}')) depth--;
        if (depth == 0 && (is_punct(text, &t[i], ';') || is_punct(text, &t[i], '}'))) {
            bool type = i + 1 < count && is_punct(text, &t[i], '}') && word_in(text, &t[first], starts) && !is_punct(text, &t[i + 1], ';');
            if (!type) first = i + 1; // "struct { int a; } s;" goes on
            continue;
        }
        bool named = first + 2 < count && t[first].kind == 'w' && (t[first + 1].kind == 'w' // a typedef's name: "Node *const p"
                     || (is_punct(text, &t[first + 1], '*') && (t[first + 2].kind == 'w' || is_punct(text, &t[first + 2], '*'))));
        bool declares = first < count && (named || word_in(text, &t[first], starts));
        if (!declares || value || t[i].kind != 'w' || i + 1 >= count || i == first) continue;
        bool tag = i > 0 && (is_word(text, &t[i - 1], "struct") || is_word(text, &t[i - 1], "union") || is_word(text, &t[i - 1], "enum"));
        bool constant = depth == 1 && is_word(text, &t[first], "enum");
        bool pointer = depth == 1 && is_punct(text, &t[i - 1], '*') && is_punct(text, &t[i - 2], '(');
        bool ends = strchr("=[,;", text[t[i + 1].start]) != NULL;
        if (!(depth == 0 && (ends || (tag && is_punct(text, &t[i + 1], '{')))) && !constant && !pointer) continue;
        size_t n = t[i].end - t[i].start;
        if (!listed(globals, text + t[i].start, n)) sb_appendf(names, "%.*s\n", (int)n, text + t[i].start);
    }
    free(t);
}

// The cell's text with its declarations without an initializer set to 0, as the kernel's globals are.
static char *set_to_zero(const char *text)
{
    String_Builder sb = {0};
    size_t copied = 0;
    for (size_t i = 0; i < unset.count; i++) {
        Unset *u = &unset.items[i];
        if (!u->others && !u->starts) continue;
        size_t at = u->others ? u->after : u->statement;
        if (at > copied) sb_append_buf(&sb, text + copied, at - copied);
        sb_append_cstr(&sb, u->others ? " = {0}/*hj*/" : "static/*hj*/ ");
        copied = at;
    }
    sb_append_cstr(&sb, text + copied);
    sb_append_null(&sb);
    return sb.items;
}

static const char *kernel_only(const char *code)
{
    const char *test, *of;
    if (test_line(code, &test, &of)) return "a test";
    if (magic_word(code, "//%from:") || magic_word(code, "//%repeat:")) return "runs in copies of the state, which keep nothing";
    if (has_magic(code, "//%whos") || has_magic(code, "//%view") || has_magic(code, "//%version")) return "shows something of the kernel";
    return NULL;
}

// Builds the cells in order as the kernel does and says what each is. False with a message when a cell cannot be
// in the program.
static bool classify(Cells *cells, const char *path)
{
    size_t number = 0;
    for (size_t i = 0; i < cells->count; i++) {
        Cell *c = &cells->items[i];
        if (!c->code) continue;
        snprintf(cell_count, sizeof cell_count, "%zu", ++number);
        c->kind = KERNEL_ONLY;
        if (has_magic(c->text, "//%undo")) {
            fprintf(stderr, "hj: %s: cell %zu: //%%undo takes back what the cell before it did, which a program cannot\n", path, number);
            return false;
        }
        choose_compiler(c->text);
        c->why = kernel_only(c->text);
        if (c->why || sv_trim(sv_from_cstr(c->text)).count == 0) continue;

        const char *id = temp_sprintf("%zu", i), *lib = temp_sprintf("%s/cell.so", dir), *exe = temp_sprintf("%s/cell" EXE, dir);
        String_Builder log = {0}, error = {0};
        Uses others = {0}, uses = {0};
        active_uses(id, &others);
        if (!resolve_uses(c->text, &others, &uses, &error)) {
            fprintf(stderr, "hj: %s: cell %zu: %.*s\n", path, number, (int)error.count, error.items);
            return false;
        }
        build_uses.count = 0;
        add_uses(&build_uses, &others);
        add_uses(&build_uses, &uses);
        cell_keeps = true;
        bool fell_back = false;
        build_cc = is_tcc(session_cc) && defs_need_cc(id) ? "cc" : session_cc;
        Built built = build(id, c->text, false, lib, exe, &log);
        if (built == CELL_FAILED && is_tcc(build_cc)) {
            build_cc = "cc";
            built = build(id, c->text, false, lib, exe, &log);
            fell_back = true;
        }
        if (built == CELL_DEFINITION) {
            c->kind = DEFINITION;
            set_def(id, c->text, fell_back, uses, NULL);
        } else if (built == CELL_STATEMENT) {
            c->kind = STATEMENT;
            c->globals = cell_decls != NULL;
            c->program = cell_decls ? set_to_zero(c->text) : copy(c->text);
            String_Builder own = {0};
            own_names(c->text, cell_names, &own);
            sb_append_null(&own);
            c->own = own.items;
            String_Builder macros = {0}, moved = {0};
            if (cell_decls) macro_names(cell_decls, false, &moved); // those go to file scope with the globals
            sb_append_null(&moved);
            macro_names(c->text, false, &macros);
            sb_append_null(&macros);
            String_Builder kept = {0};
            for (const char *n = macros.items; *n; n += strcspn(n, "\n") + 1)
                if (!listed(moved.items, n, strcspn(n, "\n"))) sb_appendf(&kept, "%.*s\n", (int)strcspn(n, "\n"), n);
            sb_append_null(&kept);
            c->macros = kept.items;
            sb_free(macros);
            sb_free(moved);
            set_cell_globals(id, cell_decls, cell_names);
        } else {
            c->why = built == CELL_PROGRAM ? "a program of its own" : "does not build";
            if (built == CELL_FAILED) fprintf(say, "cell %zu does not build (%s): it is a comment in the program\n", number, first_error(&log));
        }
        sb_free(log);
        sb_free(error);
        free(others.items);
    }
    return true;
}

// Finds what one main() after all the definitions would do differently from the cells run one by one.
static bool compare_scopes(Cells *cells, const char *path)
{
    bool ok = true;
    size_t number = 0, last = 0;
    for (size_t i = 0; i < cells->count; i++) if (cells->items[i].kind == STATEMENT) last = i;
    for (size_t i = 0; i < cells->count; i++) {
        Cell *c = &cells->items[i];
        number += c->code;
        if (c->kind != STATEMENT) continue;
        if (i != last && uses_name(c->text, "return", 6)) {
            fprintf(stderr, "hj: %s: cell %zu: its return ends the cell in the notebook, but would end the program: use if or break\n", path, number);
            ok = false;
        }
        for (size_t k = i + 1; k < cells->count; k++) {
            Cell *later = &cells->items[k];
            if (later->kind == DEFINITION) { // its macros stand before main()
                String_Builder names = {0};
                macro_names(later->text, true, &names);
                sb_append_null(&names);
                for (const char *n = names.items; *n; n += strcspn(n, "\n") + 1)
                    if (uses_name(c->text, n, strcspn(n, "\n"))) {
                        fprintf(stderr, "hj: %s: cell %zu uses %.*s, which a later cell defines as a macro: rename one of them\n",
                                path, number, (int)strcspn(n, "\n"), n);
                        ok = false;
                    }
                sb_free(names);
            }
            if (later->kind != STATEMENT) continue;
            for (const char *n = c->macros; *n; n += strcspn(n, "\n") + 1) {
                if (!uses_name(later->text, n, strcspn(n, "\n"))) continue;
                String_Builder theirs = {0};
                macro_names(later->text, false, &theirs);
                sb_append_null(&theirs);
                if (!listed(theirs.items, n, strcspn(n, "\n"))) {
                    fprintf(stderr, "hj: %s: cell %zu defines the macro %.*s for itself, and a later cell uses that name: rename one of them\n",
                            path, number, (int)strcspn(n, "\n"), n);
                    ok = false;
                }
                sb_free(theirs);
            }
            for (const char *n = c->own; *n; n += strcspn(n, "\n") + 1) {
                if (c->scope || !uses_name(later->text, n, strcspn(n, "\n"))) continue;
                if (!c->globals) { c->scope = true; continue; }
                fprintf(stderr, "hj: %s: cell %zu keeps %.*s to itself, and a later cell uses that name: rename one of them\n",
                        path, number, (int)strcspn(n, "\n"), n);
                ok = false;
                break;
            }
        }
    }
    return ok;
}

// ---- The program ----

// A cell under its marker, "//%% <place in the notebook> [kind] id=<id>": a code cell in the program as it is, others as comments.
static void append_cell(String_Builder *sb, const Cell *c, size_t place)
{
    sb_appendf(sb, "//%%%% %zu%s", place, c->kind == MARKDOWN ? " [markdown]" : c->kind == RAW ? " [raw]" : c->kind == KERNEL_ONLY ? " [kernel]" : "");
    if (*c->id) sb_appendf(sb, " id=%s", c->id);
    if (c->why) sb_appendf(sb, " (%s)", c->why);
    sb_append_cstr(sb, "\n");
    bool comment = c->kind != DEFINITION && c->kind != STATEMENT;
    if (c->scope) sb_append_cstr(sb, "{ //hj\n");
    String_View rest = sv_from_cstr(c->program ? c->program : c->text);
    for (bool more = true; more;) {
        more = memchr(rest.data, '\n', rest.count) != NULL;
        String_View line = sv_chop_by_delim(&rest, '\n');
        if (comment) sb_appendf(sb, "//%s" SV_Fmt "\n", line.count ? " " : "", SV_Arg(line));
        else if (sv_starts_with(line, sv_from_cstr("//%%"))) sb_appendf(sb, "//%%" SV_Fmt "\n", (int)line.count - 2, line.data + 2);
        else sb_appendf(sb, SV_Fmt "\n", SV_Arg(line));
    }
    if (c->scope) sb_append_cstr(sb, "} //hj\n");
    sb_append_cstr(sb, "\n");
}

// A word for the shell, quoted when it needs that; "$HJ/..." stays as it is.
static const char *shell_word(const char *word)
{
    if (word[strspn(word, "$/._-+abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")] == '\0') return word;
    String_Builder sb = {0};
    sb_append_cstr(&sb, "'");
    for (; *word; word++) if (*word == '\'') sb_append_cstr(&sb, "'\\''"); else da_append(&sb, *word);
    sb_append_cstr(&sb, "'");
    sb_append_null(&sb);
    const char *quoted = temp_sprintf("%s", sb.items);
    sb_free(sb);
    return quoted;
}

// What to compile the program with, after "cc", from the text in source: hj is where hj.h and hj.c are.
static void append_command(String_Builder *sb, const char *name, const char *hj, const char *program)
{
    bool interactive, rich = false, contracts = false;
    Cmd cmd = {0};
    append_flags(&cmd, "//%cflags:");
    if (plot_lines(sb_to_sv(source), &interactive, NULL) && interactive) cmd_append(&cmd, "-DHJ_PLOT_INTERACTIVE");
    Token *t;
    size_t count;
    sb_append_null(&source);
    source.count--;
    tokenize(source.items, source.count, &t, &count);
    for (size_t i = 0; i < count; i++) // #include <hj.h>, <hj_plot.h>
        rich |= t[i].kind == '#' && memmem(source.items + t[i].start, t[i].end - t[i].start, "include", 7)
             && memmem(source.items + t[i].start, t[i].end - t[i].start, "<hj", 3);
    free(t);
    static const char *const names[] = { "HJ_REQUIRES", "HJ_ENSURES", "HJ_SWEEP" };
    for (size_t i = 0; i < 3; i++) contracts |= rich && uses_name(source.items, names[i], strlen(names[i]));
    if (contracts) cmd_append(&cmd, "-DHJ_CONTRACTS"); // as in the kernel
    const char *plain = name;
    name = shell_word(name);
    hj = shell_word(hj);
    sb_append_cstr(sb, "cc");
    for (size_t i = 0; i < cmd.count; i++) sb_appendf(sb, " %s", cmd.items[i]);
    if (rich) sb_appendf(sb, " -I%s", hj);
    Uses uses = {0};
    active_uses(NULL, &uses);
    for (size_t i = 0; i < uses.count; i++) if (*uses.items[i].cflags) sb_appendf(sb, " %s", uses.items[i].cflags);
    sb_appendf(sb, " %s", shell_word(temp_sprintf("%s.c", plain)));
    if (rich) sb_appendf(sb, " %s/hj.c", hj);
    for (size_t i = 0; i < uses.count; i++) {
        const Use *u = &uses.items[i];
        if (u->system) sb_appendf(sb, " -l%s", u->spec);
        else if (!strstr(u->spec, "impl=")) sb_appendf(sb, " %s", shell_word(u->path));
    }
    cmd.count = 0;
    append_flags(&cmd, "//%ldflags:");
    for (size_t i = 0; i < cmd.count; i++) sb_appendf(sb, " %s", cmd.items[i]);
    sb_appendf(sb, " -lm -o %s", program ? shell_word(program) : name);
    cmd_free(cmd);
    free(uses.items);
}

static void write_program(Cells *cells, const char *name, String_Builder *out)
{
    // A markdown cell goes where the next cell of the program goes.
    bool in_main = true;
    for (size_t i = cells->count; i-- > 0;) {
        Cell *c = &cells->items[i];
        if (c->kind == DEFINITION || c->kind == STATEMENT) in_main = c->kind == STATEMENT;
        c->in_main = in_main;
    }
    String_Builder body = {0};
    Uses uses = {0};
    active_uses(NULL, &uses);
    for (size_t i = 0; i < uses.count; i++) { // the header's implementation, which the kernel builds as a library
        const char *impl = strstr(uses.items[i].spec, "impl=");
        if (impl) sb_appendf(&body, "#define %s // for //%%use: %s\n\n", impl + 5, uses.items[i].spec);
    }
    free(uses.items);
    for (size_t i = 0; i < cells->count; i++) if (!cells->items[i].in_main) append_cell(&body, &cells->items[i], i + 1);
    sb_append_cstr(&body, "#ifndef HJ_NO_MAIN\nint main(void)\n{\n");
    for (size_t i = 0; i < cells->count; i++) if (cells->items[i].in_main) append_cell(&body, &cells->items[i], i + 1);
    sb_append_cstr(&body, "return 0;\n}\n#endif\n");

    source.count = 0;
    sb_append_buf(&source, body.items, body.count);
    sb_appendf(out, "// %s.ipynb as a program, written by hj sync: the definition cells, then the statement cells in main().\n"
                    "// Build it (HJ is the folder of HJKernel, if it needs that):\n//     ", name);
    append_command(out, name, "$HJ/include", NULL);
    sb_append_cstr(out, "\n\n");
    sb_append_buf(out, body.items, body.count);
    sb_free(body);
}

static bool sync_notebook(const char *path)
{
    size_t n = strlen(path);
    if (n < 7 || strcmp(path + n - 6, ".ipynb") != 0) {
        fprintf(stderr, "hj: %s: only from .ipynb to .c so far\n", path);
        return false;
    }
    const char *slash = strrchr(path, '/'), *file = slash ? slash + 1 : path;
    if (slash && chdir(temp_sprintf("%.*s", (int)(slash - path + 1), path)) != 0) { // where the kernel runs
        fprintf(stderr, "hj: cannot go to the folder of %s\n", path);
        return false;
    }
    const char *name = copy(temp_sprintf("%.*s", (int)strlen(file) - 6, file)), *c_path = copy(temp_sprintf("%s.c", name));
    Cells cells = {0};
    if (!read_notebook(file, &cells) || !classify(&cells, file) || !compare_scopes(&cells, file)) return false;

    String_Builder text = {0}, program = {0}, old = {0}, command = {0}, log = {0};
    write_program(&cells, name, &text);
    sb_appendf(&program, "//%%hj: 1 %016llx\n", (unsigned long long)fnv1a(14695981039346656037u, text.items, text.count)); // tells an edit
    sb_append_buf(&program, text.items, text.count);
    append_command(&command, name, include_dir, NULL);
    bool same = false;
    if (file_exists(c_path) == 1) {
        if (!read_entire_file(c_path, &old)) return false;
        same = old.count == program.count && memcmp(old.items, program.items, old.count) == 0;
        unsigned long long sum = 0;
        int after = 0;
        sb_append_null(&old);
        old.count--;
        bool ours = sscanf(old.items, "//%%hj: 1 %16llx%n", &sum, &after) == 1 && old.items[after] == '\n';
        bool edited = ours && fnv1a(14695981039346656037u, old.items + after + 1, old.count - (size_t)after - 1) != sum;
        if (!same && (!ours || edited)) {
            fprintf(stderr, ours ? "hj: %s was edited since hj sync wrote it, and that would be lost: move it away first\n"
                                 : "hj: %s is not from hj sync, and would be overwritten: move it away first\n", c_path);
            return false;
        }
    }
    if (!same && !write_entire_file(c_path, program.items, program.count)) return false;
    size_t code = 0, left = 0;
    for (size_t i = 0; i < cells.count; i++) code += cells.items[i].code, left += cells.items[i].kind == KERNEL_ONLY && cells.items[i].why;
    fprintf(say, "%s: %zu code cells%s", c_path, code, same ? ", unchanged" : "");
    if (left) fprintf(say, ", %zu of them as comments, for the kernel only", left);
    fprintf(say, "\n%.*s\n", (int)command.count, command.items);

    // The cells built one by one; do they together?
    command.count = 0;
    append_command(&command, name, include_dir, temp_sprintf("%s/program", dir));
    sb_append_null(&command);
    Cmd cmd = {0};
    cmd_append(&cmd, "sh", "-c", command.items);
    const char *err = temp_sprintf("%s/cc.err", dir);
    bool ok = cmd_run(&cmd, .stderr_path = err);
    if (!ok && read_entire_file(err, &log))
        fprintf(stderr, "hj: %s does not compile, though its cells do one by one:\n%.*s", c_path, (int)log.count, log.items);
    cmd_free(cmd);
    return ok;
}

int main(int argc, char **argv)
{
    if (argc != 3 || strcmp(argv[1], "sync") != 0) {
        fprintf(stderr, "usage: hj sync <notebook>.ipynb\n\nWrites <notebook>.c, a program that does what the notebook does when all its cells run.\n");
        return 2;
    }
    char self[sizeof include_dir - 16];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1); // hj.h and libhj.so are next to us
    if (n < 0) return 1;
    self[n] = '\0';
    *strrchr(self, '/') = '\0';
    snprintf(include_dir, sizeof include_dir, "%s/include", self);
    if (!realpath(temp_sprintf("%s/libhj.so", self), hj_library)) hj_library[0] = '\0';
    say = fdopen(dup(1), "w");
    if (!say || !freopen(NULL_DEVICE, "w", stdout)) return 1;
    nob_set_log_handler(log_failures);
    const char *cc = getenv("CC"), *tmp = getenv("TMPDIR");
    snprintf(session_cc, sizeof session_cc, "%s", cc ? cc : on_path("tcc") ? "tcc" : "cc");
    snprintf(dir, sizeof dir, "%s/hj-%d", tmp ? tmp : "/tmp", (int)getpid());
    if (!mkdir_if_not_exists(dir)) return 1;
    bool ok = sync_notebook(argv[2]);
    clean_scratch(true);
    fclose(say);
    fflush(stderr);
    _exit(!ok); // it runs once: its memory goes with it, and the leak checker has nothing to say
}
