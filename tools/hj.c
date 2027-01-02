// hj: a notebook as a C program, and back.
//
//     hj sync notebook.ipynb        (or notebook.c: the two are a pair)
//
// writes notebook.c next to the notebook, and says how to compile it. Once there, it may be edited: hj sync then
// puts the edits into the notebook's cells, whose outputs stay, and writes the program anew. The first line of the
// program has a checksum of the rest, which tells whether it was edited, and of which notebook it is: when both
// have changed, hj says which cells differ and changes nothing, until told whose changes to take:
//
//     hj sync --take notebook.c     (or notebook.ipynb)
//
//     hj print notebook.ipynb       (--stdin: the notebook itself comes on stdin, the name says what and where it is)
//
// prints the program and writes no file, for JupyterLab's export (tools/nbconvert).
//
//     hj export notebook.ipynb      (or notebook.c)
//     hj import notebook.h
//
// export writes the definition cells as a single-header library, notebook.h: first the cells with a line //%header, then
// declarations of the functions in the others that are not static, and under #ifdef NOTEBOOK_IMPLEMENTATION those
// cells. Statement cells, tests and what is only for the kernel stay out of it. import puts edits made in
// the library back into the notebook's cells, as sync does for the program.
//
// Without the notebook, hj sync notebook.c makes one. In the program, a cell starts at its marker,
// "//%% <place in the notebook> id=<id>"; a line "//%%" or "//%% [markdown]" starts a new one, a marker taken away with what
// is under it takes the cell away, and cells that swap places do so in the notebook too.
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
    char *error;               // the compiler's, when it does not build
    bool code, scope, globals, in_main;
    size_t start, end, source, source_end; // in the notebook file: the cell, its source
    size_t place;              // the number in its marker, 0: none
    bool active;               // from a program: not a comment there
    int section;               // of a library: HEADER, IMPLEMENTATION, or OUTSIDE for a cell of the notebook that is in neither
} Cell;
typedef struct { Cell *items; size_t count, capacity; } Cells;
enum { NO_SECTION, HEADER, IMPLEMENTATION, OUTSIDE };

static FILE *say; // the terminal: stdout itself is closed to the kernel's frames
static String_Builder changes = {0}; // what becomes of the notebook's cells, to say once it is done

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

typedef struct {
    String_Builder file;
    size_t open, close; // the cells' brackets: after the first, at the last
    Cells cells;
} Notebook;

static void read_cell(Json *j, const char *file, Cells *cells)
{
    String_Builder key = {0}, type = {0}, id = {0}, text = {0};
    json_next(j);
    Cell c = { .start = (size_t)(j->p - file) };
    for (bool first = true; json_key(j, &first, &key);) {
        if (strcmp(key.items, "cell_type") == 0) {
            json_string(j, &type);
        } else if (strcmp(key.items, "id") == 0) {
            json_string(j, &id);
        } else if (strcmp(key.items, "source") == 0) { // a string, or an array of them
            json_next(j);
            c.source = (size_t)(j->p - file);
            if (!json_take(j, '[')) {
                json_string(j, &text);
            } else if (!json_take(j, ']')) {
                do json_string(j, &text); while (j->ok && json_take(j, ','));
                if (!json_take(j, ']')) j->ok = false;
            }
            c.source_end = (size_t)(j->p - file);
        } else {
            json_skip(j, 0);
        }
    }
    if (memchr(text.items ? text.items : "", '\0', text.count)) j->ok = false;
    sb_append_null(&type);
    sb_append_null(&id);
    sb_append_null(&text);
    c.end = (size_t)(j->p - file);
    c.id = id.items, c.text = text.items, c.code = strcmp(type.items, "code") == 0;
    c.kind = strcmp(type.items, "markdown") == 0 ? MARKDOWN : RAW;
    if (c.source == 0) j->ok = false;
    da_append(cells, c);
    sb_free(key);
    sb_free(type);
}

// The notebook in nb->file.
static bool parse_notebook(Notebook *nb)
{
    String_Builder key = {0};
    Json j = { nb->file.items, nb->file.items + nb->file.count, true };
    bool found = false;
    for (bool first = true; json_key(&j, &first, &key);) {
        if (strcmp(key.items, "cells") != 0 || found) { json_skip(&j, 0); continue; }
        found = true;
        if (!json_take(&j, '[')) { j.ok = false; break; }
        nb->open = (size_t)(j.p - nb->file.items);
        if (json_next(&j) != ']')
            do read_cell(&j, nb->file.items, &nb->cells); while (j.ok && json_take(&j, ','));
        if (json_next(&j) != ']') { j.ok = false; break; }
        nb->close = (size_t)(j.p++ - nb->file.items);
    }
    sb_free(key);
    return j.ok && found;
}

// from_stdin: the notebook comes on stdin, which may be a pipe; path is then only its name.
static bool read_notebook(const char *path, bool from_stdin, Notebook *nb)
{
    char part[4096];
    for (size_t n; from_stdin && (n = fread(part, 1, sizeof part, stdin)) > 0;) sb_append_buf(&nb->file, part, n);
    if (from_stdin ? ferror(stdin) != 0 : !read_entire_file(path, &nb->file)) {
        fprintf(stderr, "hj: cannot read %s\n", path);
        return false;
    }
    if (parse_notebook(nb)) return true;
    fprintf(stderr, "hj: %s is not a notebook (nbformat 4)\n", path);
    return false;
}

// A cell's text as Jupyter writes it: an array of lines, each with its newline.
static void append_source(String_Builder *sb, const char *text)
{
    sb_append_cstr(sb, "[");
    for (const char *line = text; *line;) {
        size_t n = strcspn(line, "\n");
        n += line[n] == '\n';
        sb_appendf(sb, "%s\n    \"", line > text ? "," : "");
        for (size_t i = 0; i < n; i++) {
            const char *from = "\n\r\t\b\f\"\\", *to = "nrtbf\"\\", *at = strchr(from, line[i]);
            if (at) sb_appendf(sb, "\\%c", to[at - from]);
            else if ((unsigned char)line[i] < 32) sb_appendf(sb, "\\u%04x", line[i]);
            else da_append(sb, line[i]);
        }
        sb_append_cstr(sb, "\"");
        line += n;
    }
    sb_append_cstr(sb, *text ? "\n   ]" : "]");
}

// ---- What each cell is, and what keeps it from running in main() as it does in the kernel ----

// A cell in a message: its place among all the notebook's cells, as in its marker, and its first line.
static const char *which(const Cells *cells, size_t i)
{
    const char *line = cells->items[i].text + strspn(cells->items[i].text, " \t\n");
    size_t n = strcspn(line, "\n"), shown = n;
    if (n > 50) for (shown = 50; ((unsigned char)line[shown] & 0xC0) == 0x80;) shown--;
    return temp_sprintf("cell %zu (%.*s%s)", i + 1, (int)shown, line, shown < n ? "..." : "");
}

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
    if (has_magic(code, "//%undo")) return "takes a cell back";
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
        choose_compiler(c->text);
        c->why = kernel_only(c->text);
        if (c->why || sv_trim(sv_from_cstr(c->text)).count == 0) continue;

        const char *id = temp_sprintf("%zu", i), *lib = temp_sprintf("%s/cell.so", dir), *exe = temp_sprintf("%s/cell" EXE, dir);
        String_Builder log = {0}, error = {0};
        Uses others = {0}, uses = {0};
        active_uses(id, &others);
        if (!resolve_uses(c->text, &others, &uses, &error)) {
            fprintf(stderr, "hj: %s: %s: %.*s\n", path, which(cells, i), (int)error.count, error.items);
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
            if (built == CELL_FAILED) c->error = copy(first_error(&log));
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
    size_t last = 0;
    for (size_t i = 0; i < cells->count; i++) if (cells->items[i].kind == STATEMENT) last = i;
    for (size_t i = 0; i < cells->count; i++) {
        Cell *c = &cells->items[i];
        if (c->code && has_magic(c->text, "//%undo")) {
            fprintf(stderr, "hj: %s: %s: //%%undo takes back what the cell before it did, which a program cannot\n", path, which(cells, i));
            ok = false;
        }
        if (c->kind != STATEMENT) continue;
        if (i != last && uses_name(c->text, "return", 6)) {
            fprintf(stderr, "hj: %s: %s: its return ends the cell in the notebook, but would end the program: use if or break\n", path, which(cells, i));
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
                        fprintf(stderr, "hj: %s: %s uses %.*s, which a later cell defines as a macro: rename one of them\n",
                                path, which(cells, i), (int)strcspn(n, "\n"), n);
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
                    fprintf(stderr, "hj: %s: %s defines the macro %.*s for itself, and a later cell uses that name: rename one of them\n",
                            path, which(cells, i), (int)strcspn(n, "\n"), n);
                    ok = false;
                }
                sb_free(theirs);
            }
            for (const char *n = c->own; *n; n += strcspn(n, "\n") + 1) {
                if (c->scope || !uses_name(later->text, n, strcspn(n, "\n"))) continue;
                if (!c->globals) { c->scope = true; continue; }
                fprintf(stderr, "hj: %s: %s keeps %.*s to itself, and a later cell uses that name: rename one of them\n",
                        path, which(cells, i), (int)strcspn(n, "\n"), n);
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

// "cc" and the flags to compile the text in source with; true when that needs hj.h. hj is where hj.h and hj.c are.
static bool append_compile(String_Builder *sb, const char *hj)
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
    sb_append_cstr(sb, "cc");
    for (size_t i = 0; i < cmd.count; i++) sb_appendf(sb, " %s", cmd.items[i]);
    if (rich) sb_appendf(sb, " -I%s", shell_word(hj));
    Uses uses = {0};
    active_uses(NULL, &uses);
    for (size_t i = 0; i < uses.count; i++) if (*uses.items[i].cflags) sb_appendf(sb, " %s", uses.items[i].cflags);
    cmd_free(cmd);
    free(uses.items);
    return rich;
}

// The libraries to link with the text in source.
static void append_libraries(String_Builder *sb)
{
    Uses uses = {0};
    Cmd cmd = {0};
    active_uses(NULL, &uses);
    for (size_t i = 0; i < uses.count; i++) {
        const Use *u = &uses.items[i];
        if (u->system) sb_appendf(sb, " -l%s", u->spec);
        else if (!strstr(u->spec, "impl=")) sb_appendf(sb, " %s", shell_word(u->path));
    }
    append_flags(&cmd, "//%ldflags:");
    for (size_t i = 0; i < cmd.count; i++) sb_appendf(sb, " %s", cmd.items[i]);
    sb_append_cstr(sb, " -lm");
    cmd_free(cmd);
    free(uses.items);
}

// What to compile the program with, from the text in source.
// program: where to put the program, NULL for its name; piped: its text comes on stdin, not from the file.
static void append_command(String_Builder *sb, const char *name, const char *hj, const char *program, bool piped)
{
    bool rich = append_compile(sb, hj);
    sb_appendf(sb, " %s", piped ? "-x c - -x none" : shell_word(temp_sprintf("%s.c", name)));
    if (rich) sb_appendf(sb, " %s/hj.c", shell_word(hj));
    append_libraries(sb);
    sb_appendf(sb, " -o %s", shell_word(program ? program : name));
}

// The implementations of the single headers in //%use: lines, each before all cells and once, as the kernel builds
// them: cells may include such a header again and get its declarations. unless: a prefix for a macro that leaves one out, or NULL.
static void append_implementations(String_Builder *sb, const Cells *cells, const char *unless)
{
    Uses uses = {0};
    active_uses(NULL, &uses);
    bool first = true;
    for (size_t i = 0; i < uses.count; i++) {
        const char *spec = uses.items[i].spec, *impl = strstr(spec, "impl=");
        if (!impl) continue;
        for (size_t k = 0; first && k < cells->count; k++) { // these count only before the first system header
            if (cells->items[k].kind != DEFINITION) continue;
            String_View rest = sv_from_cstr(cells->items[k].text);
            while (rest.count > 0) {
                String_View line = sv_trim(sv_chop_by_delim(&rest, '\n'));
                char name[64] = "";
                if (line.count < 200 && sscanf(temp_sv_to_cstr(line), "# define %63[A-Z0-9_]", name) == 1 && *name == '_'
                    && strlen(name) > 7 && strcmp(name + strlen(name) - 7, "_SOURCE") == 0)
                    sb_appendf(sb, SV_Fmt " // for //%%use:\n", SV_Arg(line));
            }
        }
        first = false;
        impl += 5;
        if (unless) sb_appendf(sb, "#ifndef %s_NO_%s // for //%%use: defined, this implementation must come from elsewhere\n", unless, impl);
        sb_appendf(sb, "#define %s // for //%%use: %s\n#include \"%.*s\" // for //%%use:\n#undef %s // for //%%use:\n", impl, spec, (int)strcspn(spec, " "), spec, impl);
        if (unless) sb_append_cstr(sb, "#endif // for //%use:\n");
    }
    if (!first) sb_append_cstr(sb, "\n");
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
    append_implementations(&body, cells, NULL);
    for (size_t i = 0; i < cells->count; i++) if (!cells->items[i].in_main) append_cell(&body, &cells->items[i], i + 1);
    sb_append_cstr(&body, "#ifndef HJ_NO_MAIN\nint main(void)\n{\n");
    for (size_t i = 0; i < cells->count; i++) if (cells->items[i].in_main) append_cell(&body, &cells->items[i], i + 1);
    sb_append_cstr(&body, "return 0;\n}\n#endif\n");

    source.count = 0;
    sb_append_buf(&source, body.items, body.count);
    sb_appendf(out, "// %s.ipynb as a program, written by hj sync: the definition cells, then the statement cells in main().\n"
                    "// Build it (HJ is the folder of HJKernel, if it needs that):\n//     ", name);
    append_command(out, name, "$HJ/include", NULL, false);
    sb_append_cstr(out, "\n\n");
    sb_append_buf(out, body.items, body.count);
    sb_free(body);
}

// Forgets the cells before, and classifies these.
static bool classify_anew(Cells *cells, const char *path)
{
    static char first_cc[sizeof session_cc];
    if (!*first_cc) strcpy(first_cc, session_cc);
    strcpy(session_cc, first_cc); // a notebook's //%cc: line may have changed it
    while (defs.count > 0) remove_def(temp_sprintf("%s", defs.items[0].id));
    while (cell_globals.count > 0) set_cell_globals(temp_sprintf("%s", cell_globals.items[0].id), NULL, NULL);
    return classify(cells, path);
}

// The program of the cells, as text; false with a message when there is none.
static bool make_program(Cells *cells, const char *path, const char *name, String_Builder *text)
{
    if (!classify_anew(cells, path) || !compare_scopes(cells, path)) return false;
    write_program(cells, name, text);
    return true;
}

// ---- The way back ----

// "//%% 7 [markdown] id=f3abb969 (why)", indented or not: a marker, into c.
static bool read_marker(String_View line, Cell *c)
{
    char text[256], id[80] = "";
    line = sv_trim(line);
    if (!sv_starts_with(line, sv_from_cstr("//%%")) || (line.count > 4 && !isspace((unsigned char)line.data[4]))) return false;
    snprintf(text, sizeof text, SV_Fmt, SV_Arg(line));
    *c = (Cell){ .kind = strstr(text, " [markdown]") ? MARKDOWN : strstr(text, " [raw]") ? RAW : KERNEL_ONLY };
    c->code = c->kind == KERNEL_ONLY;
    c->active = c->code && !strstr(text, " [kernel]");
    sscanf(text, "//%%%% %zu", &c->place);
    const char *at = strstr(text, " id=");
    if (at) sscanf(at, " id=%79[A-Za-z0-9_-]", id);
    c->id = copy(id);
    return true;
}

// A line of a cell in the program without what hj added: "static/*hj*/ " and " = {0}/*hj*/", with any spaces.
static void append_without_additions(String_Builder *sb, String_View line)
{
    size_t from = sb->count;
    if (line.count > 0) sb_append_buf(sb, line.data, line.count);
    for (size_t i = from; i + 6 <= sb->count; i++) {
        if (memcmp(sb->items + i, "/*hj*/", 6) != 0) continue;
        size_t a = i, b = i + 6;
        while (a > from && isspace((unsigned char)sb->items[a - 1])) a--;
        if (a >= from + 6 && memcmp(sb->items + a - 6, "static", 6) == 0) {
            a -= 6;
            if (b < sb->count && sb->items[b] == ' ') b++;
        } else {
            for (const char *p = "}0{="; *p; p++) {
                while (a > from && isspace((unsigned char)sb->items[a - 1])) a--;
                if (a > from && sb->items[a - 1] == *p) a--;
            }
            while (a > from && isspace((unsigned char)sb->items[a - 1])) a--;
        }
        memmove(sb->items + a, sb->items + b, sb->count - b);
        sb->count -= b - a;
        i = a > from ? a - 1 : a;
        if (i < from) i = from;
    }
}

// The text of a cell from its lines in the program.
static char *cell_text(const Cell *c, const String_View *lines, size_t count)
{
    String_Builder sb = {0};
    if (count > 0 && sv_trim(lines[count - 1]).count == 0) count--; // the empty line after each cell
    size_t first = 0;
    if (c->active && count >= 2 && sv_eq(sv_trim(lines[0]), sv_from_cstr("{ //hj")) && sv_eq(sv_trim(lines[count - 1]), sv_from_cstr("} //hj")))
        first++, count--;
    for (size_t i = first; i < count; i++) {
        String_View line = lines[i];
        if (i > first) sb_append_cstr(&sb, "\n");
        if (!c->active) {
            String_View trimmed = sv_trim_left(line);
            if (sv_starts_with(trimmed, sv_from_cstr("//"))) {
                line = sv_from_parts(trimmed.data + 2, trimmed.count - 2);
                if (line.count > 0 && line.data[0] == ' ') line.data++, line.count--;
            }
            if (line.count > 0) sb_append_buf(&sb, line.data, line.count);
        } else if (sv_starts_with(line, sv_from_cstr("//%%%"))) { // a line that looked like a marker
            sb_append_cstr(&sb, "//%");
            sb_append_buf(&sb, line.data + 4, line.count - 4);
        } else {
            append_without_additions(&sb, line);
        }
    }
    sb_append_null(&sb);
    return sb.items;
}

typedef struct { String_View *items; size_t count, capacity; } Lines;

// The cells of a program in the order of the file, text being all after its first line.
static bool read_program(String_View text, const char *path, Cells *cells)
{
    Lines lines = {0};
    while (text.count > 0) da_append(&lines, sv_chop_by_delim(&text, '\n'));
    size_t n = lines.count, begin = 0, body = 0, end = n;
    #define IS(i, what) ((i) < n && sv_starts_with(sv_trim(lines.items[i]), sv_from_cstr(what)))
    while (begin < n && !(IS(begin, "#ifndef HJ_NO_MAIN") && IS(begin + 1, "int main(void)"))) begin++;
    if (begin < n) body = begin + 2 + IS(begin + 2, "{");
    while (end > body && sv_trim(lines.items[end - 1]).count == 0) end--;
    bool ends = begin < n && end >= body + 3 && IS(end - 1, "#endif") && IS(end - 2, "}") && IS(end - 3, "return 0;");
    if (!ends) {
        fprintf(stderr, "hj: %s: the lines around main() are hj's own, from \"#ifndef HJ_NO_MAIN\" to \"{\" and from \"return 0;\" to \"#endif\": "
                        "put them back, and code only between markers\n", path);
        da_free(lines);
        return false;
    }
    end -= 3;
    #undef IS
    bool ok = true;
    Cell cell, next;
    bool in_cell = false;
    for (size_t i = 0, first = 0; i <= end && ok; i++) {
        bool marker = i < end && (i < begin || i >= body) && read_marker(lines.items[i], &next);
        if (marker || i == begin || i == end) { // a cell ends here
            if (in_cell) {
                cell.text = cell_text(&cell, lines.items + first, i - first);
                cell.in_main = i > begin;
                da_append(cells, cell);
            }
            in_cell = marker;
            if (marker) cell = next, first = i + 1;
            if (i == begin) i = body - 1;
            continue;
        }
        String_View line = sv_trim(lines.items[i]);
        if (in_cell || line.count == 0) continue;
        bool ours = i < begin && (sv_starts_with(line, sv_from_cstr("//")) || memmem(line.data, line.count, "// for //%use:", 14));
        if (ours) continue;
        fprintf(stderr, "hj: %s:%zu: this line is in no cell: put a line //%%%% before it, which starts one\n", path, i + 2);
        ok = false;
    }
    da_free(lines);
    return ok;
}

static Cell *find_cell(Cells *cells, const Cell *like)
{
    for (size_t i = 0; *like->id && i < cells->count; i++) if (strcmp(cells->items[i].id, like->id) == 0) return &cells->items[i];
    if (*like->id || like->place == 0 || like->place > cells->count || *cells->items[like->place - 1].id) return NULL;
    return &cells->items[like->place - 1]; // a notebook from before cells had ids
}

static int part_of(const Cell *c) { return c->section * 2 + c->in_main; }

// The cells in notebook order. The parts of the file, as definitions and main(), each stay in its order; the numbers of the markers say
// how the two go together. A cell without a number, or out of its order, follows the one before it in the file.
static void order_cells(Cells *cells)
{
    size_t n = cells->count;
    size_t *length = calloc(n + 1, sizeof *length), *before = calloc(n + 1, sizeof *before);
    bool *fixed = calloc(n + 1, sizeof *fixed);
    for (int part = 0; part < 2 * (OUTSIDE + 1); part++) { // the longest run of rising numbers keeps its places
        size_t best = n;
        for (size_t i = 0; i < n; i++) {
            Cell *c = &cells->items[i];
            if (part_of(c) != part || c->place == 0) continue;
            length[i] = 1, before[i] = n;
            for (size_t k = 0; k < i; k++)
                if (part_of(&cells->items[k]) == part && cells->items[k].place > 0 && cells->items[k].place < c->place && length[k] + 1 > length[i])
                    length[i] = length[k] + 1, before[i] = k;
            if (best == n || length[i] > length[best]) best = i;
        }
        for (; best < n; best = before[best]) fixed[best] = true;
    }
    Cells out = {0};
    size_t *groups = calloc(n + 1, sizeof *groups), count = 0; // where each fixed cell with its followers starts
    for (size_t i = 0; i < n; i++) if (fixed[i] || i == 0) groups[count++] = i;
    groups[count] = n;
    for (size_t taken = 0; taken < count; taken++) {
        size_t next = count;
        for (size_t g = 0; g < count; g++) {
            if (groups[g] == (size_t)-1) continue;
            size_t a = groups[g], b = next < count ? groups[next] : 0;
            size_t pa = fixed[a] ? cells->items[a].place : 0, pb = next < count && fixed[b] ? cells->items[b].place : 0;
            if (next == count || pa < pb) next = g;
        }
        size_t i = groups[next];
        do da_append(&out, cells->items[i]); while (++i < n && !fixed[i]);
        groups[next] = (size_t)-1;
    }
    free(length), free(before), free(fixed), free(groups);
    da_free(*cells);
    *cells = out;
}

// The notebook file with these cells in place of its own: those it has keep all but a changed source.
static void write_notebook(const Notebook *nb, Cells *cells, String_Builder *out)
{
    const Cells *old = &nb->cells;
    const char *file = nb->file.items;
    bool ids = old->count == 0;
    for (size_t i = 0; i < old->count; i++) ids |= *old->items[i].id != '\0';
    sb_append_buf(out, file, nb->open);
    if (cells->count > 0) sb_append_cstr(out, "\n  ");
    for (size_t i = 0; i < cells->count; i++) {
        Cell *c = &cells->items[i], *was = c->start ? c : NULL;
        if (i > 0) sb_append_cstr(out, ",\n  ");
        if (was && c->source_end) {
            sb_append_buf(out, file + c->start, c->source - c->start);
            append_source(out, c->text);
            sb_append_buf(out, file + c->source_end, c->end - c->source_end);
        } else if (was) {
            sb_append_buf(out, file + c->start, c->end - c->start);
        } else {
            sb_appendf(out, "{\n   \"cell_type\": \"%s\",\n", c->code ? "code" : c->kind == MARKDOWN ? "markdown" : "raw");
            if (c->code) sb_append_cstr(out, "   \"execution_count\": null,\n");
            if (ids) sb_appendf(out, "   \"id\": \"%s\",\n", c->id);
            sb_append_cstr(out, "   \"metadata\": {},\n");
            if (c->code) sb_append_cstr(out, "   \"outputs\": [],\n");
            sb_append_cstr(out, "   \"source\": ");
            append_source(out, c->text);
            sb_append_cstr(out, "\n  }");
        }
    }
    sb_append_cstr(out, cells->count > 0 ? "\n " : "");
    sb_append_buf(out, file + nb->close, nb->file.count - nb->close);
}

// Matches the program's cells with the notebook's, and notes what changes.
static void match_cells(Notebook *nb, Cells *cells)
{
    bool *taken = calloc(nb->cells.count + 1, sizeof *taken);
    size_t last = 0;
    bool moved = false;
    for (size_t i = 0; i < cells->count; i++) {
        Cell *c = &cells->items[i], *old = find_cell(&nb->cells, c);
        size_t at = old ? (size_t)(old - nb->cells.items) : 0;
        if (!old || taken[at] || old->code != c->code || (!c->code && old->kind != c->kind)) { // new, or a copy of another
            if (old || !*c->id) {
                uint64_t h = fnv1a(fnv1a(nanos_since_unspecified_epoch(), c->text, strlen(c->text)), &i, sizeof i);
                free(c->id);
                c->id = copy(temp_sprintf("%08x", (unsigned)(h ^ h >> 32)));
            }
            if (nb->cells.count > 0) sb_appendf(&changes, "  new: %s\n", which(cells, i));
            continue;
        }
        taken[at] = true;
        moved |= at < last;
        last = at;
        bool same = strcmp(old->text, c->text) == 0;
        c->start = old->start, c->end = old->end;
        if (!same) c->source = old->source, c->source_end = old->source_end, sb_appendf(&changes, "  changed: %s\n", which(cells, i));
    }
    for (size_t i = 0; i < nb->cells.count; i++) if (!taken[i]) sb_appendf(&changes, "  removed: what was %s\n", which(&nb->cells, i));
    if (moved) sb_appendf(&changes, "  cells changed places\n");
    free(taken);
}

static bool same_cells(const Cells *a, const Cells *b)
{
    bool same = a->count == b->count;
    for (size_t i = 0; same && i < a->count; i++)
        same = strcmp(a->items[i].text, b->items[i].text) == 0 && strcmp(a->items[i].id, b->items[i].id) == 0 && a->items[i].code == b->items[i].code;
    return same;
}

// Whole or not at all, and with the file's permissions.
static bool replace_file(const char *path, const String_Builder *text)
{
    const char *partial = temp_sprintf("%s.hj-%d", path, (int)getpid());
    struct stat st;
    bool there = stat(path, &st) == 0;
    bool ok = write_entire_file(partial, text->items, text->count) && (!there || chmod(partial, st.st_mode & 07777) == 0) && rename(partial, path) == 0;
    if (!ok) {
        fprintf(stderr, "hj: cannot write %s\n", path);
        unlink(partial);
    }
    return ok;
}

#define SEED 14695981039346656037u
static const char empty_notebook[] = "{\n \"cells\": [],\n \"metadata\": {\n  \"kernelspec\": {\n   \"display_name\": \"C\",\n   \"language\": \"c\",\n   \"name\": \"c\"\n  },\n"
    "  \"language_info\": {\n   \"file_extension\": \".c\",\n   \"mimetype\": \"text/x-csrc\",\n   \"name\": \"c\"\n  }\n },\n \"nbformat\": 4,\n \"nbformat_minor\": 5\n}\n";

// Goes to the folder of a notebook or program, where the kernel runs, and gives its name without the ending; NULL with a message.
static const char *enter_folder(const char *path)
{
    size_t n = strlen(path), dot = n > 6 && strcmp(path + n - 6, ".ipynb") == 0 ? n - 6 : n > 2 && (strcmp(path + n - 2, ".c") == 0 || strcmp(path + n - 2, ".h") == 0) ? n - 2 : 0;
    if (dot == 0) {
        fprintf(stderr, "hj: %s: a notebook's name ends in .ipynb, its program's in .c, its library's in .h\n", path);
        return NULL;
    }
    const char *slash = strrchr(path, '/'), *file = slash ? slash + 1 : path;
    if (slash && chdir(temp_sprintf("%.*s", (int)(slash - path + 1), path)) != 0) { // where the kernel runs
        fprintf(stderr, "hj: cannot go to the folder of %s\n", path);
        return NULL;
    }
    return copy(temp_sprintf("%.*s", (int)(dot - (size_t)(file - path)), file));
}

// Whether what is written reads back as the same cells.
static bool reads_back(const String_Builder *text, const Cells *cells, const char *path)
{
    Cells again = {0};
    if (!read_program(sb_to_sv(*text), path, &again)) return false;
    order_cells(&again);
    if (same_cells(cells, &again)) return true;
    fprintf(stderr, "hj: %s: its cells would not come back out of the program as they are. Nothing was changed; please report this\n", path);
    return false;
}

static void finish_program(const String_Builder *text, String_Builder *program)
{
    sb_appendf(program, "//%%hj: 1 %016llx\n", (unsigned long long)fnv1a(SEED, text->items, text->count));
    sb_append_buf(program, text->items, text->count);
}

static bool print_program(const char *path, bool from_stdin)
{
    const char *name = enter_folder(path);
    if (!name) return false;
    const char *nb_path = copy(temp_sprintf("%s.ipynb", name));
    Notebook nb = {0};
    String_Builder text = {0}, program = {0}, command = {0}, log = {0};
    if (!read_notebook(nb_path, from_stdin, &nb)) return false;
    if (!make_program(&nb.cells, nb_path, name, &text) || !reads_back(&text, &nb.cells, nb_path)) return false;
    finish_program(&text, &program);
    const char *c = temp_sprintf("%s/program.c", dir), *scratch = temp_sprintf("%s/program", dir), *err = temp_sprintf("%s/cc.err", dir);
    append_command(&command, name, include_dir, scratch, true);
    sb_append_null(&command);
    Cmd cmd = {0};
    cmd_append(&cmd, "sh", "-c", command.items);
    if (!write_entire_file(c, program.items, program.count)) return false;
    if (!cmd_run(&cmd, .stdin_path = c, .stderr_path = err)) {
        if (!read_entire_file(err, &log)) return false;
        fprintf(stderr, "hj: the program of %s does not compile, though its cells do one by one:\n%.*s", nb_path, (int)log.count, log.items);
        return false;
    }
    return fwrite(program.items, 1, program.count, say) == program.count && fflush(say) == 0;
}

// take: whose changes count when both files have some: 'c', 'n', or 0 for neither.
static bool sync_pair(const char *path, char take)
{
    const char *name = enter_folder(path);
    if (!name) return false;
    const char *c_path = copy(temp_sprintf("%s.c", name)), *nb_path = copy(temp_sprintf("%s.ipynb", name));
    bool have_c = file_exists(c_path) == 1, have_nb = file_exists(nb_path) == 1;

    Notebook nb = {0};
    String_Builder old = {0}, text = {0}, notebook = {0}, program = {0}, command = {0}, log = {0};
    if (have_nb || !have_c) {
        if (!read_notebook(nb_path, false, &nb)) return false;
    } else {
        sb_append_cstr(&nb.file, empty_notebook);
        if (!parse_notebook(&nb)) return false;
    }
    unsigned long long sum = 0;
    int after = 0;
    bool edited = false;
    if (have_c) {
        if (!read_entire_file(c_path, &old)) return false;
        sb_append_null(&old);
        old.count--;
        if (sscanf(old.items, "//%%hj: 1 %16llx%n", &sum, &after) != 1 || old.items[after] != '\n') {
            fprintf(stderr, have_nb ? "hj: %s is not from hj sync, and would be overwritten: move it away first\n"
                                    : "hj: %s is not from hj sync: its first line is not \"//%%hj: 1 <checksum>\"\n", c_path);
            return false;
        }
        after++;
        edited = fnv1a(SEED, old.items + after, old.count - (size_t)after) != sum;
    }

    bool back = have_c && (!have_nb || take == 'c');
    Cells from_c = {0};
    if (have_c && edited && have_nb && !take) {
        if (!make_program(&nb.cells, nb_path, name, &text)) return false;
        back = fnv1a(SEED, text.items, text.count) == sum;
        if (!back) {
            if (!read_program(sv_from_parts(old.items + after, old.count - (size_t)after), c_path, &from_c)) return false;
            fprintf(stderr, "hj: both %s and %s changed since the last hj sync. Cells that differ:", nb_path, c_path);
            size_t differ = 0;
            for (size_t i = 0; i < nb.cells.count; i++) {
                bool same = false;
                for (size_t k = 0; k < from_c.count && !same; k++)
                    same = find_cell(&nb.cells, &from_c.items[k]) == &nb.cells.items[i] && strcmp(from_c.items[k].text, nb.cells.items[i].text) == 0;
                if (!same) fprintf(stderr, "%s %zu", differ++ ? "," : "", i + 1);
            }
            fprintf(stderr, "%s\nNothing was changed. To keep one and lose the other's changes: hj sync --take %s, or --take %s\n",
                    differ ? "" : " none of the notebook's, but cells were added or moved", shell_word(c_path), shell_word(nb_path));
            return false;
        }
    }

    Cells *cells = &nb.cells;
    if (back) { // the program's edits, into the notebook
        if (!read_program(sv_from_parts(old.items + after, old.count - (size_t)after), c_path, &from_c)) return false;
        order_cells(&from_c);
        match_cells(&nb, &from_c);
        write_notebook(&nb, &from_c, &notebook);
        cells = &from_c;
    }
    text.count = 0;
    if (!make_program(cells, back ? c_path : nb_path, name, &text)) {
        if (back) fprintf(stderr, "hj: nothing was changed\n");
        return false;
    }
    for (size_t i = 0; back && i < cells->count; i++) { // a slip in the program must not turn its cell into a comment
        const Cell *c = &cells->items[i];
        if (!c->active || !c->error) continue;
        fprintf(stderr, "hj: %s: %s does not build: %s\nhj: nothing was changed\n", c_path, which(cells, i), c->error);
        return false;
    }
    if (!reads_back(&text, cells, nb_path)) return false;

    // The cells build one by one; do they together?
    finish_program(&text, &program);
    const char *scratch = temp_sprintf("%s/program", dir), *err = temp_sprintf("%s/cc.err", dir);
    append_command(&command, name, include_dir, scratch, false);
    sb_append_null(&command);
    bool same = have_c && old.count == program.count && memcmp(old.items, program.items, old.count) == 0;
    if (!same && !replace_file(c_path, &program)) return false;
    Cmd cmd = {0};
    cmd_append(&cmd, "sh", "-c", command.items);
    bool ok = cmd_run(&cmd, .stderr_path = err);
    cmd_free(cmd);
    if (!ok && read_entire_file(err, &log)) {
        fprintf(stderr, "hj: %s does not compile, though its cells do one by one:\n%.*s", c_path, (int)log.count, log.items);
        if (back) replace_file(c_path, &old); // the edits stay where they were
        if (back) fprintf(stderr, "hj: nothing was changed\n");
        return false;
    }
    bool same_nb = !back || (have_nb && notebook.count == nb.file.count && memcmp(notebook.items, nb.file.items, notebook.count) == 0);
    if (!same_nb && !replace_file(nb_path, &notebook)) {
        replace_file(c_path, &old);
        return false;
    }

    size_t code = 0, left = 0;
    for (size_t i = 0; i < cells->count; i++) code += cells->items[i].code, left += cells->items[i].kind == KERNEL_ONLY && cells->items[i].why;
    if (!same_nb) fprintf(say, "%s: %s from %s\n%.*s", nb_path, have_nb ? "updated" : "written", c_path, (int)changes.count, changes.items ? changes.items : "");
    fprintf(say, "%s: %zu code cells%s", c_path, code, same ? ", unchanged" : "");
    if (left) fprintf(say, ", %zu of them as comments, for the kernel only", left);
    for (size_t i = 0; i < cells->count; i++)
        if (cells->items[i].error) fprintf(say, "\n  %s does not build: %s", which(cells, i), cells->items[i].error);
    command.count = 0;
    append_command(&command, name, include_dir, NULL, false);
    fprintf(say, "\n%.*s\n", (int)command.count, command.items);
    return ok;
}

// ---- Libraries ----

// The words and signs of text from token a to b, on one line and without comments.
static char *one_line(const char *text, const Token *t, size_t a, size_t b)
{
    String_Builder sb = {0};
    for (size_t i = a; i < b; i++) {
        if (i > a && t[i].start > t[i - 1].end) sb_append_cstr(&sb, " ");
        sb_append_buf(&sb, text + t[i].start, t[i].end - t[i].start);
    }
    sb_append_null(&sb);
    return sb.items;
}

typedef struct { char **items; size_t count, capacity; } Names;

// Declarations of the functions that text defines and that others may call: not static, not inline. hidden: how many are static.
static void function_declarations(const char *text, Names *out, size_t *hidden)
{
    Token *t;
    size_t count;
    int depth = 0;
    tokenize(text, strlen(text), &t, &count);
    for (size_t i = 0, first = 0; i < count; i++) {
        if (t[i].kind == '#') { if (depth == 0) first = i + 1; continue; }
        bool opens = is_punct(text, &t[i], '{');
        if (opens && depth == 0 && i > first && is_punct(text, &t[i - 1], ')')) {
            bool inner = false, own = false;
            for (size_t k = first; k < i; k++) {
                inner |= is_word(text, &t[k], "static") || is_word(text, &t[k], "inline");
                own |= is_word(text, &t[k], "static");
            }
            if (!inner) da_append(out, one_line(text, t, first, i));
            *hidden += own;
        }
        if (opens || is_punct(text, &t[i], '(') || is_punct(text, &t[i], '[')) depth++;
        if (is_punct(text, &t[i], '}') || is_punct(text, &t[i], ')') || is_punct(text, &t[i], ']')) depth--;
        if (depth == 0 && (is_punct(text, &t[i], ';') || is_punct(text, &t[i], '}'))) first = i + 1;
    }
    free(t);
}

// Runs cc with these flags on text, in the notebook's folder; its messages go to log.
static bool compiles(const char *compile, const char *flags, const char *text, String_Builder *log)
{
    const char *c = temp_sprintf("%s/check.c", dir), *err = temp_sprintf("%s/cc.err", dir);
    Cmd cmd = {0};
    cmd_append(&cmd, "sh", "-c", temp_sprintf("%s %s -x c -", compile, flags));
    bool ok = write_entire_file(c, text, strlen(text)) && cmd_run(&cmd, .stdin_path = c, .stdout_path = NULL_DEVICE, .stderr_path = err);
    log->count = 0;
    read_entire_file(err, log);
    sb_append_null(log);
    cmd_free(cmd);
    return ok;
}

static const char *library_macro(const char *name)
{
    char *macro = temp_sprintf("%s%s", isdigit((unsigned char)*name) ? "_" : "", name);
    for (char *p = macro; *p; p++) *p = isalnum((unsigned char)*p) ? (char)toupper((unsigned char)*p) : '_';
    return macro;
}

static String_Builder undeclared = {0}; // functions left without a declaration, to say once the library is written

// The library of the cells, which classify() has seen. False with a message when it would offer nothing or does not compile.
static bool write_library(Cells *cells, const char *path, const char *name, String_Builder *out)
{
    const char *macro = copy(library_macro(name));
    int section = NO_SECTION;
    for (size_t i = cells->count; i-- > 0;) { // a markdown cell goes where the next cell goes
        Cell *c = &cells->items[i];
        if (c->kind == DEFINITION) section = has_magic(c->text, "//%header") ? HEADER : IMPLEMENTATION;
        else if (c->code) section = NO_SECTION;
        c->section = section;
        if (c->kind == STATEMENT && has_magic(c->text, "//%header")) {
            fprintf(stderr, "hj: %s: %s has a //%%header line, but runs statements: a library's header has only declarations\n", path, which(cells, i));
            return false;
        }
    }
    String_Builder uses = {0}, header = {0}, implementation = {0}, declarations = {0}, compile = {0}, log = {0}, test = {0};
    append_implementations(&uses, cells, macro);
    for (size_t i = 0; i < cells->count; i++)
        if (cells->items[i].section != NO_SECTION) append_cell(cells->items[i].section == HEADER ? &header : &implementation, &cells->items[i], i + 1);

    // A declaration may need a type that is in no header cell: those go without, the compiler tells which.
    source.count = 0;
    sb_append_buf(&source, header.items ? header.items : "", header.count);
    sb_append_buf(&source, implementation.items ? implementation.items : "", implementation.count);
    append_compile(&compile, include_dir);
    sb_append_null(&compile);
    sb_append_null(&header);
    header.count--;
    if (!compiles(compile.items, "-fsyntax-only", header.items, &log)) {
        fprintf(stderr, "hj: %s: the cells with a //%%header line do not compile without the cells between them:\n%s", path, log.items);
        return false;
    }
    bool strict = compiles(compile.items, "-fsyntax-only -Werror", header.items, &log);
    Names functions = {0};
    size_t hidden = 0;
    for (size_t i = 0; i < cells->count; i++)
        if (cells->items[i].section == IMPLEMENTATION && cells->items[i].code) function_declarations(cells->items[i].text, &functions, &hidden);
    undeclared.count = 0;
    for (size_t i = 0; i < functions.count; i++) {
        test.count = 0;
        sb_appendf(&test, "%s\n%s;\n", header.items, functions.items[i]);
        sb_append_null(&test);
        if (compiles(compile.items, strict ? "-fsyntax-only -Werror" : "-fsyntax-only", test.items, &log)) sb_appendf(&declarations, "%s;\n", functions.items[i]);
        else sb_appendf(&undeclared, "  not declared: %s\n", functions.items[i]);
    }
    if (declarations.count == 0 && header.count == 0) {
        fprintf(stderr, "hj: %s: a library of these cells would offer nothing: ", path);
        if (functions.count > 0) fprintf(stderr, "its functions need types that are in no cell with a //%%header line. Add that line to the cell with the types.\n");
        else if (hidden > 0) fprintf(stderr, "all %zu functions are static, which means for this file only. Take static off those to call from outside.\n", hidden);
        else fprintf(stderr, "no definition cell defines a function.\n");
        return false;
    }

    sb_appendf(out, "// %s.ipynb as a library in one header, written by hj export. In one C file of a program:\n"
                    "//     #define %s_IMPLEMENTATION\n//     #include \"%s.h\"\n// and in the others only the #include. Compile (HJ is the folder of HJKernel, if it needs that):\n//     ",
               name, macro, name);
    bool rich = append_compile(out, "$HJ/include");
    sb_append_cstr(out, " <your files>");
    if (rich) sb_append_cstr(out, " $HJ/include/hj.c");
    append_libraries(out);
    sb_append_cstr(out, "\n// In a notebook, one definition cell:\n");
    Uses used = {0};
    active_uses(NULL, &used);
    for (size_t i = 0; i < used.count; i++) if (!strstr(used.items[i].spec, "impl=")) sb_appendf(out, "//     //%%use: %s\n", used.items[i].spec);
    free(used.items);
    sb_appendf(out, "//     //%%use: %s.h impl=%s_IMPLEMENTATION\n//     #include \"%s.h\"\n\n", name, macro, name);
    if (uses.count > 0) sb_appendf(out, "#if defined(%s_IMPLEMENTATION) && !defined(%s_IMPLEMENTED)\n%.*s#endif\n\n", macro, macro, (int)uses.count, uses.items);
    sb_appendf(out, "#ifndef %s_H\n#define %s_H\n\n//%%hj: header\n%.*s//%%hj: declarations, from the functions below\n%.*s\n#endif // %s_H\n\n", macro, macro,
               (int)header.count, header.items, (int)declarations.count, declarations.items ? declarations.items : "", macro);
    sb_appendf(out, "#if defined(%s_IMPLEMENTATION) && !defined(%s_IMPLEMENTED)\n#define %s_IMPLEMENTED\n\n//%%hj: implementation\n%.*s//%%hj: end\n#endif // %s_IMPLEMENTATION\n",
               macro, macro, macro, (int)implementation.count, implementation.items ? implementation.items : "", macro);

    sb_append_null(out);
    out->count--;
    test.count = 0;
    sb_appendf(&test, "#define %s_IMPLEMENTATION\n%s\n%s", macro, out->items, out->items); // twice, as two files that include it
    sb_append_null(&test);
    bool ok = compiles(compile.items, "-fsyntax-only", out->items, &log) && compiles(compile.items, temp_sprintf("-c -o %s/library.o", dir), test.items, &log);
    if (!ok) fprintf(stderr, "hj: the library of %s does not compile, though its cells do one by one:\n%s", path, log.items);
    sb_free(uses), sb_free(header), sb_free(implementation), sb_free(declarations), sb_free(compile), sb_free(log), sb_free(test);
    da_free(functions);
    return ok;
}

// The cells of a library in the order of the file; text is all after its first line. The lines around the cells go to rest.
static bool read_library(String_View text, const char *path, Cells *cells, String_Builder *rest)
{
    static const char *const marks[] = { "//%hj: header", "//%hj: declarations", "//%hj: implementation", "//%hj: end" };
    Lines lines = {0};
    while (text.count > 0) da_append(&lines, sv_chop_by_delim(&text, '\n'));
    size_t mark = 0, first = 0;
    Cell cell = {0}, next;
    bool in_cell = false, ok = true;
    for (size_t i = 0; i < lines.count && ok; i++) {
        String_View line = sv_trim(lines.items[i]);
        bool section = mark < 4 && sv_starts_with(line, sv_from_cstr(marks[mark])), inside = mark == 1 || mark == 3;
        bool marker = !section && inside && read_marker(lines.items[i], &next);
        if (section || marker) {
            if (in_cell) {
                cell.text = cell_text(&cell, lines.items + first, i - first);
                cell.section = mark == 1 ? HEADER : IMPLEMENTATION;
                da_append(cells, cell);
            }
            in_cell = marker;
            if (marker) cell = next, first = i + 1;
            mark += section;
        } else if (!inside) {
            sb_appendf(rest, SV_Fmt "\n", SV_Arg(line));
        } else if (!in_cell && line.count > 0) {
            fprintf(stderr, "hj: %s:%zu: this line is in no cell: put a line //%%%% before it, which starts one\n", path, i + 2);
            ok = false;
        }
    }
    if (ok && mark < 4) {
        fprintf(stderr, "hj: %s: the line \"%s\" is missing or out of its place: hj needs it to find the cells\n", path, marks[mark]);
        ok = false;
    }
    sb_append_null(rest);
    da_free(lines);
    return ok;
}

// The cells of the notebook that are in its library.
static Cells library_cells(const Cells *cells)
{
    Cells in = {0};
    for (size_t i = 0; i < cells->count; i++) if (cells->items[i].section != NO_SECTION) da_append(&in, cells->items[i]);
    return in;
}

static bool library_reads_back(const String_Builder *text, const Cells *cells, const char *path)
{
    Cells again = {0}, in = library_cells(cells);
    String_Builder rest = {0};
    if (!read_library(sb_to_sv(*text), path, &again, &rest)) return false;
    order_cells(&again);
    bool same = same_cells(&in, &again);
    if (!same) fprintf(stderr, "hj: %s: its cells would not come back out of the library as they are. Nothing was changed; please report this\n", path);
    da_free(in);
    sb_free(rest);
    return same;
}

// A file of ours: its first line "//%<what>: 1 <checksum>", then the text that had that checksum when hj wrote it.
typedef struct { String_Builder file; String_View text; unsigned long long sum; bool there, ours, edited; } Written;

static bool read_written(const char *path, const char *what, Written *w)
{
    w->there = file_exists(path) == 1;
    if (!w->there) return true;
    if (!read_entire_file(path, &w->file)) return false;
    sb_append_null(&w->file);
    w->file.count--;
    int after = 0;
    w->ours = sscanf(w->file.items, temp_sprintf("//%%%%%s: 1 %%16llx%%n", what), &w->sum, &after) == 1 && w->file.items[after] == '\n';
    if (!w->ours) return true;
    w->text = sv_from_parts(w->file.items + after + 1, w->file.count - (size_t)after - 1);
    w->edited = fnv1a(SEED, w->text.data, w->text.count) != w->sum;
    return true;
}

static void finish_library(const String_Builder *text, String_Builder *library)
{
    sb_appendf(library, "//%%hj-library: 1 %016llx\n", (unsigned long long)fnv1a(SEED, text->items, text->count));
    sb_append_buf(library, text->items, text->count);
}

// The notebook's cells: from the notebook, or from its program when there is only that. False with a message, also when
// the program has edits that are not in the notebook yet.
static bool read_cells(const char *name, Notebook *nb, Written *c)
{
    const char *nb_path = temp_sprintf("%s.ipynb", name), *c_path = temp_sprintf("%s.c", name);
    if (!read_written(c_path, "hj", c)) return false;
    bool have_nb = file_exists(nb_path) == 1;
    if (c->ours && c->edited && have_nb) {
        fprintf(stderr, "hj: %s was edited since the last hj sync: run hj sync %s first\n", c_path, shell_word(c_path));
        return false;
    }
    if (have_nb || !c->ours) return read_notebook(nb_path, false, nb);
    if (!read_program(c->text, c_path, &nb->cells)) return false;
    order_cells(&nb->cells);
    return true;
}

static bool export_library(const char *path, bool take)
{
    const char *name = enter_folder(path);
    if (!name) return false;
    const char *nb_path = copy(temp_sprintf("%s.ipynb", name)), *h_path = copy(temp_sprintf("%s.h", name));
    Notebook nb = {0};
    Written c = {0}, h = {0};
    String_Builder text = {0}, library = {0};
    if (!read_written(h_path, "hj-library", &h)) return false;
    if (h.there && !h.ours) {
        fprintf(stderr, "hj: %s is not from hj export, and would be overwritten: move it away first\n", h_path);
        return false;
    }
    if (!read_cells(name, &nb, &c) || !classify_anew(&nb.cells, nb_path) || !write_library(&nb.cells, nb_path, name, &text)) return false;
    if (!library_reads_back(&text, &nb.cells, nb_path)) return false;
    finish_library(&text, &library);
    bool same = h.there && h.file.count == library.count && memcmp(h.file.items, library.items, library.count) == 0;
    if (!same && h.edited && !take) {
        fprintf(stderr, "hj: %s was edited since hj export wrote it, and that would be lost: hj import %s puts it into the notebook, "
                        "hj export --take %s drops it\n", h_path, shell_word(h_path), shell_word(nb_path));
        return false;
    }
    if (!same && !replace_file(h_path, &library)) return false;
    size_t in = 0, code = 0;
    for (size_t i = 0; i < nb.cells.count; i++) code += nb.cells.items[i].code, in += nb.cells.items[i].code && nb.cells.items[i].section != NO_SECTION;
    fprintf(say, "%s: %zu of %zu code cells%s\n%.*s", h_path, in, code, same ? ", unchanged" : "", (int)undeclared.count, undeclared.items ? undeclared.items : "");
    if (undeclared.count > 0) fprintf(say, "  (each needs a type that is in no cell with a //%%header line)\n");
    for (size_t i = 0; i < nb.cells.count; i++)
        if (nb.cells.items[i].error) fprintf(say, "  %s does not build: %s\n", which(&nb.cells, i), nb.cells.items[i].error);
    String_View rest = sb_to_sv(text); // how to use it, from its first lines
    while (sv_starts_with(rest, sv_from_cstr("//"))) {
        String_View line = sv_chop_by_delim(&rest, '\n');
        if (sv_starts_with(line, sv_from_cstr("//     //%use:"))) fprintf(say, SV_Fmt "\n", (int)line.count - 7, line.data + 7);
    }
    return true;
}

static bool import_library(const char *path, bool take)
{
    size_t n = strlen(path);
    if (n < 3 || strcmp(path + n - 2, ".h") != 0) {
        fprintf(stderr, "hj: %s: hj import takes a library that hj export wrote, which ends in .h\n", path);
        return false;
    }
    const char *name = enter_folder(path);
    if (!name) return false;
    const char *nb_path = copy(temp_sprintf("%s.ipynb", name)), *h_path = copy(temp_sprintf("%s.h", name)), *c_path = copy(temp_sprintf("%s.c", name));
    Notebook nb = {0};
    Written c = {0}, h = {0};
    if (!read_written(h_path, "hj-library", &h)) return false;
    if (!h.ours) {
        fprintf(stderr, h.there ? "hj: %s is not from hj export: its first line is not \"//%%hj-library: 1 <checksum>\"\n" : "hj: there is no %s here\n", h_path);
        return false;
    }
    bool have_nb = file_exists(nb_path) == 1;
    if (!have_nb && file_exists(c_path) == 1) {
        fprintf(stderr, "hj: there is %s but no notebook: run hj sync %s first\n", c_path, shell_word(c_path));
        return false;
    }
    if (have_nb) {
        if (!read_cells(name, &nb, &c)) return false;
    } else {
        sb_append_cstr(&nb.file, empty_notebook);
        if (!parse_notebook(&nb)) return false;
    }

    // Did the notebook change since the export? Its library then, and the lines hj wrote around the cells.
    Cells from_h = {0};
    String_Builder around = {0}, before = {0}, text = {0}, notebook = {0}, library = {0}, program = {0}, body = {0};
    if (!read_library(h.text, h_path, &from_h, &around)) return false;
    if (have_nb) {
        if (!classify_anew(&nb.cells, nb_path)) return false;
        bool made = write_library(&nb.cells, nb_path, name, &before);
        if (!made && !take) return false;
        bool changed = !made || fnv1a(SEED, before.items, before.count) != h.sum;
        if (changed && h.edited && !take) {
            fprintf(stderr, "hj: both %s and the library's cells in %s changed since the last hj export. Cells that differ:", h_path, nb_path);
            size_t differ = 0;
            for (size_t i = 0; i < nb.cells.count; i++) {
                bool same = nb.cells.items[i].section == NO_SECTION;
                for (size_t k = 0; k < from_h.count && !same; k++)
                    same = find_cell(&nb.cells, &from_h.items[k]) == &nb.cells.items[i] && strcmp(from_h.items[k].text, nb.cells.items[i].text) == 0;
                if (!same) fprintf(stderr, "%s %zu", differ++ ? "," : "", i + 1);
            }
            fprintf(stderr, "%s\nNothing was changed. To keep one and lose the other's changes: hj import --take %s, or hj export --take %s\n",
                    differ ? "" : " none of the notebook's, but cells were added or moved", shell_word(h_path), shell_word(nb_path));
            return false;
        }
        if (!h.edited && !take) {
            fprintf(say, changed ? "%s has no edits; the notebook has: hj export %s writes them there\n" : "%s: unchanged\n", h_path, shell_word(nb_path));
            return true;
        }
    }

    // The library's cells, and those of the notebook that are not in it.
    Cells cells = {0};
    for (size_t i = 0; i < from_h.count; i++) {
        Cell *f = &from_h.items[i];
        if (f->section == HEADER && f->active && !has_magic(f->text, "//%header")) f->text = copy(temp_sprintf("//%%header\n%s", f->text));
        da_append(&cells, *f);
    }
    for (size_t i = 0; i < nb.cells.count; i++) {
        Cell *old = &nb.cells.items[i];
        bool found = false;
        for (size_t k = 0; k < from_h.count && !found; k++) found = find_cell(&nb.cells, &from_h.items[k]) == old;
        if (found || old->section != NO_SECTION) continue;
        Cell kept = { .kind = old->kind, .id = copy(old->id), .text = copy(old->text), .code = old->code, .place = i + 1, .section = OUTSIDE };
        da_append(&cells, kept);
    }
    order_cells(&cells);
    match_cells(&nb, &cells);
    write_notebook(&nb, &cells, &notebook);
    if (!classify_anew(&cells, h_path)) return false;
    for (size_t i = 0; i < cells.count; i++) { // also a cell outside that used what changed
        const Cell *now = &cells.items[i], *old = have_nb ? find_cell(&nb.cells, now) : NULL;
        if (!now->error || (old && old->error)) continue;
        fprintf(stderr, "hj: %s: %s does not build: %s\nhj: nothing was changed\n", h_path, which(&cells, i), now->error);
        return false;
    }
    if (!write_library(&cells, h_path, name, &text) || !library_reads_back(&text, &cells, h_path)) {
        fprintf(stderr, "hj: nothing was changed\n");
        return false;
    }
    String_Builder now = {0}; // edits outside the cells would be lost
    Cells again = {0};
    if (!read_library(sb_to_sv(text), h_path, &again, &now)) return false;
    String_Builder then = {0};
    if (before.count > 0 && !read_library(sb_to_sv(before), h_path, &again, &then)) return false;
    sb_append_null(&then);
    for (const char *line = around.items; *line; line += strcspn(line, "\n") + 1) {
        size_t m = strcspn(line, "\n");
        if (m == 0 || !have_nb || take || listed(now.items, line, m) || listed(then.items, line, m)) continue;
        fprintf(stderr, "hj: %s: the line \"%.*s\" is in no cell, and would be lost: hj writes what is around the cells. "
                        "Declarations of your own go into a cell under \"//%%hj: header\"\nhj: nothing was changed\n", h_path, (int)m, line);
        return false;
    }
    finish_library(&text, &library);
    if (c.ours) { // the program follows
        if (!make_program(&cells, h_path, name, &body) || !reads_back(&body, &cells, h_path)) {
            fprintf(stderr, "hj: nothing was changed\n");
            return false;
        }
        finish_program(&body, &program);
    }
    if (!replace_file(nb_path, &notebook) || !replace_file(h_path, &library) || (c.ours && !replace_file(c_path, &program))) return false;
    fprintf(say, "%s: %s from %s\n%.*s", nb_path, have_nb ? "updated" : "written", h_path, (int)changes.count, changes.items ? changes.items : "");
    if (c.ours) fprintf(say, "%s: updated too\n", c_path);
    return true;
}

int main(int argc, char **argv)
{
    static const char *const commands[][2] = { { "sync", "--take" }, { "print", "--stdin" }, { "export", "--take" }, { "import", "--take" } };
    enum { SYNC, PRINT, EXPORT, IMPORT, NONE } command = SYNC;
    while (command < NONE && (argc < 2 || strcmp(argv[1], commands[command][0]) != 0)) command++;
    bool option = command < NONE && argc == 4 && strcmp(argv[2], commands[command][1]) == 0;
    if (command == NONE || (argc != 3 && !option) || (!option && argv[2][0] == '-')) {
        fprintf(stderr, "usage: hj sync [--take] <notebook>.ipynb | <notebook>.c\n       hj export [--take] <notebook>.ipynb | <notebook>.c\n"
                        "       hj import [--take] <notebook>.h\n       hj print [--stdin] <notebook>.ipynb\n\n"
                        "sync keeps a notebook and its program together: writes <notebook>.c, which does what the notebook does when all its\n"
                        "cells run, or puts the edits made there into the notebook. export writes the definition cells as a library in one\n"
                        "header, <notebook>.h; import puts the edits made there into the notebook. --take: this file's changes, when both\n"
                        "have some. print: prints the program and writes no file. --stdin: the notebook comes on stdin.\n");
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
    const char *path = argv[argc - 1];
    size_t length = strlen(path);
    bool ok = command == PRINT ? print_program(path, option)
            : command == EXPORT ? export_library(path, option)
            : command == IMPORT ? import_library(path, option)
            : sync_pair(path, !option ? 0 : length > 2 && strcmp(path + length - 2, ".c") == 0 ? 'c' : 'n');
    clean_scratch(true);
    fclose(say);
    fflush(stderr);
    _exit(!ok); // it runs once: its memory goes with it, and the leak checker has nothing to say
}
