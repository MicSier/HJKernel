// A small reader of DWARF debug information (versions 4 and 5) in a linked ELF64 file, a shared library or a
// program: the globals it defines, with address, declaring file and line, and C type. Included by the files
// that use it (tools/hj_dwarf.c; ckernel.c from step 4.2), like nob.h: every function here is static.
//
//     Dwarf d;
//     char error[256];
//     if (dwarf_read("cell.so", &d, error, sizeof error))
//         for (size_t i = 0; i < d.count; i++) printf("%s\n", d.globals[i].name);
//     dwarf_free(&d);
//
// Only what C writes is read: base, pointer, const, volatile, restrict, typedef, struct, union, enum, array
// and function types; globals at file scope, and statics in functions (DwarfGlobal.function names it). Thread
// locals, and variables without a fixed address, are left out. Object files are not read: their debug
// information needs relocating first.
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { DW_BASE, DW_POINTER, DW_CONST, DW_VOLATILE, DW_RESTRICT, DW_TYPEDEF, DW_STRUCT, DW_UNION, DW_ENUM,
               DW_ARRAY, DW_FUNCTION, DW_VOID } DwarfKind;

typedef struct DwarfType DwarfType;
typedef struct {
    const char *name;    // NULL for an unnamed member
    DwarfType *type;     // enumerators: NULL
    long long offset;    // byte offset in the struct or union; an enumerator's value
    int bit_size, bit_offset; // a bit-field's width and its first bit, counted from offset; 0 otherwise
} DwarfMember;
struct DwarfType {
    DwarfKind kind;
    const char *name;    // base, typedef, struct, union, enum (NULL when unnamed)
    size_t size;         // in bytes; for arrays, of the whole array (0 when unknown)
    DwarfType *target;   // pointer, const, volatile, restrict, typedef, enum (underlying), array (element),
                         // function (result); NULL for void
    long long *counts;   // array: the length of each dimension, -1 when unknown
    size_t dims;
    DwarfMember *members; // struct, union, enum; function: parameter types
    size_t member_count;
    bool complete;       // false for a struct declared but not defined here
};
typedef struct {
    const char *name, *function; // function: the one a static belongs to, NULL at file scope
    const char *file;            // the declaring file, without its directory ("definitions", "cell", ...)
    int line;
    uint64_t address;            // in the file, as the linker placed it
    DwarfType *type;
} DwarfGlobal;
typedef struct Dwarf {
    DwarfGlobal *globals;
    size_t count;
    void *arena; // everything above lives here
} Dwarf;

#if defined(__GNUC__) || defined(__clang__)
#  define DWARF__OPTIONAL __attribute__((unused)) // a file that includes this one may leave it out
#else
#  define DWARF__OPTIONAL
#endif
static size_t dwarf_size(const DwarfType *t);
static void dwarf_type_name(const DwarfType *t, char *buffer, size_t size) DWARF__OPTIONAL;

// ---- implementation ----

// Allocations that end together, with dwarf_free.
typedef struct DwarfBlock { struct DwarfBlock *next; size_t used, size; char data[]; } DwarfBlock;

static void *dwarf__alloc(void **arena, size_t n)
{
    DwarfBlock *b = (DwarfBlock *)*arena;
    n = (n + 15) & ~(size_t)15;
    if (!b || b->used + n > b->size) {
        size_t size = n > 65536 ? n : 65536;
        DwarfBlock *fresh = (DwarfBlock *)malloc(sizeof *fresh + size);
        if (!fresh) abort();
        fresh->next = b, fresh->used = 0, fresh->size = size;
        *arena = b = fresh;
    }
    void *p = b->data + b->used;
    b->used += n;
    memset(p, 0, n);
    return p;
}

enum { // the parts of the DWARF standard this reader uses
    TAG_array = 0x01, TAG_enumeration = 0x04, TAG_member = 0x0d, TAG_pointer = 0x0f, TAG_compile_unit = 0x11,
    TAG_structure = 0x13, TAG_subroutine_type = 0x15, TAG_typedef = 0x16, TAG_union = 0x17, TAG_formal_parameter = 0x05,
    TAG_subrange = 0x21, TAG_base = 0x24, TAG_const = 0x26, TAG_enumerator = 0x28, TAG_subprogram = 0x2e,
    TAG_variable = 0x34, TAG_volatile = 0x35, TAG_restrict = 0x37, TAG_atomic = 0x47,
    AT_location = 0x02, AT_name = 0x03, AT_byte_size = 0x0b, AT_bit_offset = 0x0c, AT_bit_size = 0x0d,
    AT_stmt_list = 0x10, AT_const_value = 0x1c, AT_upper_bound = 0x2f, AT_count = 0x37,
    AT_data_member_location = 0x38, AT_decl_file = 0x3a, AT_decl_line = 0x3b, AT_declaration = 0x3c,
    AT_specification = 0x47, AT_type = 0x49, AT_data_bit_offset = 0x6b, AT_str_offsets_base = 0x72,
    AT_addr_base = 0x73,
    FORM_addr = 0x01, FORM_block2 = 0x03, FORM_block4 = 0x04, FORM_data2 = 0x05, FORM_data4 = 0x06,
    FORM_data8 = 0x07, FORM_string = 0x08, FORM_block = 0x09, FORM_block1 = 0x0a, FORM_data1 = 0x0b,
    FORM_flag = 0x0c, FORM_sdata = 0x0d, FORM_strp = 0x0e, FORM_udata = 0x0f, FORM_ref_addr = 0x10,
    FORM_ref1 = 0x11, FORM_ref2 = 0x12, FORM_ref4 = 0x13, FORM_ref8 = 0x14, FORM_ref_udata = 0x15,
    FORM_indirect = 0x16, FORM_sec_offset = 0x17, FORM_exprloc = 0x18, FORM_flag_present = 0x19,
    FORM_strx = 0x1a, FORM_addrx = 0x1b, FORM_ref_sup4 = 0x1c, FORM_strp_sup = 0x1d, FORM_data16 = 0x1e,
    FORM_line_strp = 0x1f, FORM_ref_sig8 = 0x20, FORM_implicit_const = 0x21, FORM_loclistx = 0x22,
    FORM_rnglistx = 0x23, FORM_ref_sup8 = 0x24, FORM_strx1 = 0x25, FORM_strx2 = 0x26, FORM_strx3 = 0x27,
    FORM_strx4 = 0x28, FORM_addrx1 = 0x29, FORM_addrx2 = 0x2a, FORM_addrx3 = 0x2b, FORM_addrx4 = 0x2c,
    OP_addr = 0x03, OP_plus_uconst = 0x23, OP_addrx = 0xa1, OP_GNU_addr_index = 0xfb,
    LNCT_path = 1,
};

typedef struct { const unsigned char *p, *end; bool bad; } DwarfCursor;

static uint64_t dwarf__fixed(DwarfCursor *c, int n)
{
    uint64_t v = 0;
    if (c->end - c->p < n) { c->bad = true; c->p = c->end; return 0; }
    for (int i = 0; i < n; i++) v |= (uint64_t)c->p[i] << (8 * i);
    c->p += n;
    return v;
}

static uint64_t dwarf__uleb(DwarfCursor *c)
{
    uint64_t v = 0;
    for (int shift = 0; c->p < c->end; shift += 7) {
        unsigned char b = *c->p++;
        if (shift < 64) v |= (uint64_t)(b & 0x7f) << shift;
        if (!(b & 0x80)) return v;
    }
    c->bad = true;
    return v;
}

static int64_t dwarf__sleb(DwarfCursor *c)
{
    int64_t v = 0;
    int shift = 0;
    unsigned char b = 0x80;
    while (c->p < c->end && (b & 0x80)) {
        b = *c->p++;
        if (shift < 64) v |= (int64_t)(b & 0x7f) << shift;
        shift += 7;
    }
    if (shift < 64 && (b & 0x40)) v |= -((int64_t)1 << shift);
    return v;
}

static const char *dwarf__cstring(DwarfCursor *c)
{
    const char *s = (const char *)c->p;
    const unsigned char *nul = (const unsigned char *)memchr(c->p, 0, (size_t)(c->end - c->p));
    if (!nul) { c->bad = true; c->p = c->end; return ""; }
    c->p = nul + 1;
    return s;
}

typedef struct { const unsigned char *data; size_t size; } DwarfSection;
typedef struct { DwarfSection info, abbrev, str, line_str, line, str_offsets, addr; } DwarfSections;

static const char *dwarf__string_at(DwarfSection s, uint64_t offset)
{
    if (offset >= s.size || !memchr(s.data + offset, 0, s.size - offset)) return NULL;
    return (const char *)s.data + offset;
}

// One attribute's value as read: an unsigned or signed number, a string, a block, or a reference.
typedef struct { int form; uint64_t u; int64_t s; const char *str; const unsigned char *block; size_t block_size; } DwarfValue;

// A debugging information entry, with the attributes this reader keeps.
typedef struct {
    size_t offset, parent; // parent: index of the parent entry, (size_t)-1 for a unit's top entry
    int tag;
    DwarfValue name, type, byte_size, location, member_location, bit_size, bit_offset, data_bit_offset,
               upper_bound, count, decl_file, decl_line, const_value, specification;
    bool declaration;
    size_t unit; // index into units
} DwarfDie;

typedef struct {
    int version, address_size;
    uint64_t str_offsets_base, addr_base, stmt_list;
    bool has_stmt_list;
    const char **files; // the line table's file names, without directories
    size_t file_count;
} DwarfUnit;

typedef struct { uint64_t code; int tag; bool children; const unsigned char *specs; } DwarfAbbrev;

typedef struct {
    DwarfSections sec;
    DwarfDie *dies;
    size_t die_count, die_capacity;
    DwarfUnit *units;
    size_t unit_count;
    DwarfType **types; // per entry, once built
    void *arena;
    char *error;
    size_t error_size;
} DwarfReader;

static bool dwarf__fail(DwarfReader *r, const char *what)
{
    snprintf(r->error, r->error_size, "%s", what);
    return false;
}

// Reads one attribute value of form form; reads nothing for implicit_const (its value is in the abbreviation).
static DwarfValue dwarf__value(DwarfCursor *c, int form, int64_t implicit, int address_size)
{
    DwarfValue v;
    memset(&v, 0, sizeof v);
    v.form = form;
    switch (form) {
    case FORM_addr: v.u = dwarf__fixed(c, address_size); break;
    case FORM_data1: case FORM_ref1: case FORM_flag: case FORM_strx1: case FORM_addrx1: v.u = dwarf__fixed(c, 1); break;
    case FORM_data2: case FORM_ref2: case FORM_strx2: case FORM_addrx2: v.u = dwarf__fixed(c, 2); break;
    case FORM_strx3: case FORM_addrx3: v.u = dwarf__fixed(c, 3); break;
    case FORM_data4: case FORM_ref4: case FORM_strp: case FORM_line_strp: case FORM_sec_offset: case FORM_ref_addr:
    case FORM_strx4: case FORM_addrx4: case FORM_ref_sup4: case FORM_strp_sup: v.u = dwarf__fixed(c, 4); break;
    case FORM_data8: case FORM_ref8: case FORM_ref_sig8: case FORM_ref_sup8: v.u = dwarf__fixed(c, 8); break;
    case FORM_data16: c->p = c->end - c->p < 16 ? c->end : c->p + 16; break;
    case FORM_sdata: v.s = dwarf__sleb(c); v.u = (uint64_t)v.s; break;
    case FORM_udata: case FORM_ref_udata: case FORM_strx: case FORM_addrx: case FORM_loclistx: case FORM_rnglistx:
        v.u = dwarf__uleb(c); break;
    case FORM_string: v.str = dwarf__cstring(c); break;
    case FORM_flag_present: v.u = 1; break;
    case FORM_implicit_const: v.s = implicit; v.u = (uint64_t)implicit; break;
    case FORM_exprloc: case FORM_block: v.block_size = (size_t)dwarf__uleb(c); goto block;
    case FORM_block1: v.block_size = (size_t)dwarf__fixed(c, 1); goto block;
    case FORM_block2: v.block_size = (size_t)dwarf__fixed(c, 2); goto block;
    case FORM_block4: v.block_size = (size_t)dwarf__fixed(c, 4);
    block:
        if ((size_t)(c->end - c->p) < v.block_size) { c->bad = true; c->p = c->end; break; }
        v.block = c->p;
        c->p += v.block_size;
        break;
    case FORM_indirect: {
        int actual = (int)dwarf__uleb(c);
        return dwarf__value(c, actual, implicit, address_size);
    }
    default: c->bad = true; break;
    }
    if (form == FORM_data1 || form == FORM_data2 || form == FORM_data4 || form == FORM_data8) v.s = (int64_t)v.u;
    return v;
}

static bool dwarf__has(DwarfValue v) { return v.form != 0; }

static bool dwarf__number(DwarfValue v, int64_t *out) // a constant attribute
{
    switch (v.form) {
    case FORM_data1: case FORM_data2: case FORM_data4: case FORM_data8: case FORM_udata: case FORM_sdata:
    case FORM_implicit_const:
        *out = v.form == FORM_udata ? (int64_t)v.u : v.s;
        return true;
    default: return false;
    }
}

static const char *dwarf__str(DwarfReader *r, DwarfUnit *u, DwarfValue v)
{
    switch (v.form) {
    case FORM_string: return v.str;
    case FORM_strp: return dwarf__string_at(r->sec.str, v.u);
    case FORM_line_strp: return dwarf__string_at(r->sec.line_str, v.u);
    case FORM_strx: case FORM_strx1: case FORM_strx2: case FORM_strx3: case FORM_strx4: {
        uint64_t at = u->str_offsets_base + v.u * 4; // 32-bit DWARF
        if (at + 4 > r->sec.str_offsets.size) return NULL;
        DwarfCursor c = { r->sec.str_offsets.data + at, r->sec.str_offsets.data + at + 4, false };
        return dwarf__string_at(r->sec.str, dwarf__fixed(&c, 4));
    }
    default: return NULL;
    }
}

// The file names of the line table at offset, without directories.
static void dwarf__files(DwarfReader *r, DwarfUnit *u, uint64_t offset)
{
    if (offset >= r->sec.line.size) return;
    DwarfCursor c = { r->sec.line.data + offset, r->sec.line.data + r->sec.line.size, false };
    uint64_t length = dwarf__fixed(&c, 4);
    if (length >= 0xfffffff0u || length > (uint64_t)(c.end - c.p)) return;
    c.end = c.p + length;
    int version = (int)dwarf__fixed(&c, 2);
    if (version >= 5) c.p += 2; // address_size, segment_selector_size
    uint64_t header_length = dwarf__fixed(&c, 4);
    const unsigned char *program = c.p + header_length;
    c.p += version >= 4 ? 5 : 4; // minimum_instruction_length, [maximum_operations_per_instruction,] default_is_stmt, line_base, line_range
    int opcode_base = (int)dwarf__fixed(&c, 1);
    c.p += opcode_base > 0 ? opcode_base - 1 : 0;
    if (c.p > program || program > c.end) return;
    c.end = program;
    const char *names[4096];
    size_t n = 0;
    if (version < 5) {
        names[n++] = NULL; // file numbers start at 1
        while (c.p < c.end && *c.p) dwarf__cstring(&c); // include_directories
        c.p++;
        while (c.p < c.end && *c.p && n < 4096) {
            names[n++] = dwarf__cstring(&c);
            dwarf__uleb(&c), dwarf__uleb(&c), dwarf__uleb(&c);
        }
    } else {
        for (int pass = 0; pass < 2; pass++) { // directories, then files
            int format_count = (int)dwarf__fixed(&c, 1);
            uint64_t format[32][2];
            for (int i = 0; i < format_count && i < 32; i++) format[i][0] = dwarf__uleb(&c), format[i][1] = dwarf__uleb(&c);
            uint64_t count = dwarf__uleb(&c);
            for (uint64_t k = 0; k < count && !c.bad; k++) {
                const char *path = NULL;
                for (int i = 0; i < format_count && i < 32; i++) {
                    DwarfValue v = dwarf__value(&c, (int)format[i][1], 0, u->address_size);
                    if (format[i][0] == LNCT_path) path = dwarf__str(r, u, v);
                }
                if (pass == 1 && n < 4096) names[n++] = path;
            }
        }
    }
    u->files = (const char **)dwarf__alloc(&r->arena, n * sizeof *u->files);
    for (size_t i = 0; i < n; i++) {
        const char *slash = names[i] ? strrchr(names[i], '/') : NULL;
        u->files[i] = slash ? slash + 1 : names[i];
    }
    u->file_count = n;
}

static size_t dwarf__find(DwarfReader *r, size_t offset) // the entry at offset in .debug_info, or (size_t)-1
{
    size_t lo = 0, hi = r->die_count;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (r->dies[mid].offset < offset) lo = mid + 1;
        else hi = mid;
    }
    return lo < r->die_count && r->dies[lo].offset == offset ? lo : (size_t)-1;
}

static size_t dwarf__ref(DwarfReader *r, size_t unit_start, DwarfValue v)
{
    switch (v.form) {
    case FORM_ref1: case FORM_ref2: case FORM_ref4: case FORM_ref8: case FORM_ref_udata:
        return dwarf__find(r, unit_start + v.u);
    case FORM_ref_addr: return dwarf__find(r, v.u);
    default: return (size_t)-1;
    }
}

// Every entry of every unit, in .debug_info order.
static bool dwarf__read_entries(DwarfReader *r)
{
    DwarfCursor c = { r->sec.info.data, r->sec.info.data + r->sec.info.size, false };
    size_t unit_capacity = 0;
    while (c.p < c.end) {
        uint64_t length = dwarf__fixed(&c, 4);
        if (length >= 0xfffffff0u) return dwarf__fail(r, "64-bit DWARF is not supported");
        if (length > (uint64_t)(c.end - c.p)) return dwarf__fail(r, "truncated .debug_info");
        DwarfCursor u = { c.p, c.p + length, false };
        c.p += length;
        int version = (int)dwarf__fixed(&u, 2), address_size;
        uint64_t abbrev_offset;
        if (version == 5) {
            int unit_type = (int)dwarf__fixed(&u, 1);
            address_size = (int)dwarf__fixed(&u, 1);
            abbrev_offset = dwarf__fixed(&u, 4);
            if (unit_type != 1) continue; // only full compilation units (DW_UT_compile)
        } else if (version >= 2 && version <= 4) {
            abbrev_offset = dwarf__fixed(&u, 4);
            address_size = (int)dwarf__fixed(&u, 1);
        } else {
            continue;
        }
        if (abbrev_offset >= r->sec.abbrev.size) return dwarf__fail(r, "bad abbreviation offset");

        // The unit's abbreviations.
        DwarfAbbrev *abbrevs = NULL;
        size_t abbrev_count = 0, abbrev_capacity = 0;
        DwarfCursor a = { r->sec.abbrev.data + abbrev_offset, r->sec.abbrev.data + r->sec.abbrev.size, false };
        for (;;) {
            uint64_t code = dwarf__uleb(&a);
            if (code == 0 || a.bad) break;
            if (abbrev_count == abbrev_capacity) {
                abbrev_capacity = abbrev_capacity ? 2 * abbrev_capacity : 64;
                abbrevs = (DwarfAbbrev *)realloc(abbrevs, abbrev_capacity * sizeof *abbrevs);
                if (!abbrevs) abort();
            }
            DwarfAbbrev *ab = &abbrevs[abbrev_count++];
            ab->code = code;
            ab->tag = (int)dwarf__uleb(&a);
            ab->children = dwarf__fixed(&a, 1) != 0;
            ab->specs = a.p;
            for (;;) {
                uint64_t name = dwarf__uleb(&a), form = dwarf__uleb(&a);
                if (form == FORM_implicit_const) dwarf__sleb(&a);
                if ((name == 0 && form == 0) || a.bad) break;
            }
        }

        if (r->unit_count == unit_capacity) {
            unit_capacity = unit_capacity ? 2 * unit_capacity : 16;
            r->units = (DwarfUnit *)realloc(r->units, unit_capacity * sizeof *r->units);
            if (!r->units) abort();
        }
        DwarfUnit *unit = &r->units[r->unit_count];
        memset(unit, 0, sizeof *unit);
        unit->version = version;
        unit->address_size = address_size;
        size_t stack[256], depth = 0;
        while (u.p < u.end && !u.bad) {
            size_t offset = (size_t)(u.p - r->sec.info.data);
            uint64_t code = dwarf__uleb(&u);
            if (code == 0) {
                if (depth > 0) depth--;
                continue;
            }
            DwarfAbbrev *ab = NULL;
            for (size_t i = 0; i < abbrev_count; i++)
                if (abbrevs[i].code == code) { ab = &abbrevs[i]; break; }
            if (!ab) { free(abbrevs); return dwarf__fail(r, "unknown abbreviation code"); }
            if (r->die_count == r->die_capacity) {
                r->die_capacity = r->die_capacity ? 2 * r->die_capacity : 1024;
                r->dies = (DwarfDie *)realloc(r->dies, r->die_capacity * sizeof *r->dies);
                if (!r->dies) abort();
            }
            DwarfDie *d = &r->dies[r->die_count];
            memset(d, 0, sizeof *d);
            d->offset = offset;
            d->tag = ab->tag;
            d->parent = depth > 0 ? stack[depth - 1] : (size_t)-1;
            d->unit = r->unit_count;
            DwarfCursor s = { ab->specs, r->sec.abbrev.data + r->sec.abbrev.size, false };
            for (;;) {
                uint64_t name = dwarf__uleb(&s), form = dwarf__uleb(&s);
                int64_t implicit = form == FORM_implicit_const ? dwarf__sleb(&s) : 0;
                if (name == 0 && form == 0) break;
                DwarfValue v = dwarf__value(&u, (int)form, implicit, address_size);
                switch (name) {
                case AT_name: d->name = v; break;
                case AT_type: d->type = v; break;
                case AT_byte_size: d->byte_size = v; break;
                case AT_location: d->location = v; break;
                case AT_data_member_location: d->member_location = v; break;
                case AT_bit_size: d->bit_size = v; break;
                case AT_bit_offset: d->bit_offset = v; break;
                case AT_data_bit_offset: d->data_bit_offset = v; break;
                case AT_upper_bound: d->upper_bound = v; break;
                case AT_count: d->count = v; break;
                case AT_decl_file: d->decl_file = v; break;
                case AT_decl_line: d->decl_line = v; break;
                case AT_const_value: d->const_value = v; break;
                case AT_specification: d->specification = v; break;
                case AT_declaration: d->declaration = v.u != 0; break;
                case AT_str_offsets_base: unit->str_offsets_base = v.u; break;
                case AT_addr_base: unit->addr_base = v.u; break;
                case AT_stmt_list: unit->stmt_list = v.u, unit->has_stmt_list = true; break;
                default: break;
                }
            }
            r->die_count++;
            if (ab->children) {
                if (depth == 256) { free(abbrevs); return dwarf__fail(r, "entries nested too deeply"); }
                stack[depth++] = r->die_count - 1;
            }
        }
        free(abbrevs);
        if (u.bad) return dwarf__fail(r, "malformed .debug_info");
        if (unit->has_stmt_list) dwarf__files(r, unit, unit->stmt_list);
        r->unit_count++;
    }
    return true;
}

static size_t dwarf__unit_start(DwarfReader *r, size_t die) // offset of the unit header the entry belongs to
{
    size_t i = die;
    while (r->dies[i].parent != (size_t)-1) i = r->dies[i].parent;
    // The top entry follows the header: 11 bytes in DWARF 4, 12 in DWARF 5.
    return r->dies[i].offset - (r->units[r->dies[i].unit].version >= 5 ? 12 : 11);
}

static DwarfType *dwarf__type(DwarfReader *r, size_t die);

static DwarfType *dwarf__type_of(DwarfReader *r, size_t die) // the type an entry's DW_AT_type names
{
    DwarfDie *d = &r->dies[die];
    if (!dwarf__has(d->type)) return NULL; // void
    size_t t = dwarf__ref(r, dwarf__unit_start(r, die), d->type);
    return t == (size_t)-1 ? NULL : dwarf__type(r, t);
}

static const char *dwarf__name(DwarfReader *r, size_t die)
{
    DwarfDie *d = &r->dies[die];
    const char *name = dwarf__has(d->name) ? dwarf__str(r, &r->units[d->unit], d->name) : NULL;
    return name && name[0] ? name : NULL; // TinyCC names an unnamed struct ""
}

// The C name of a base type, the same whichever compiler wrote it ("long unsigned int" is "unsigned long").
static const char *dwarf__base_name(const char *name)
{
    static const char *same[][2] = {
        { "short int", "short" }, { "short unsigned int", "unsigned short" }, { "long int", "long" },
        { "long unsigned int", "unsigned long" }, { "long long int", "long long" },
        { "long long unsigned int", "unsigned long long" }, { "unsigned int", "unsigned" },
        { "_Bool", "bool" }, { "signed char", "signed char" }, { "complex double", "double _Complex" },
        { "complex float", "float _Complex" }, { "complex long double", "long double _Complex" },
    };
    for (size_t i = 0; name && i < sizeof same / sizeof same[0]; i++)
        if (strcmp(name, same[i][0]) == 0) return same[i][1];
    return name;
}

static DwarfType *dwarf__type(DwarfReader *r, size_t die)
{
    if (r->types[die]) return r->types[die];
    DwarfDie *d = &r->dies[die];
    DwarfType *t = (DwarfType *)dwarf__alloc(&r->arena, sizeof *t);
    r->types[die] = t; // before following references: a struct can point to itself
    int64_t n;
    t->name = dwarf__name(r, die);
    if (dwarf__number(d->byte_size, &n)) t->size = (size_t)n;
    t->complete = !d->declaration;
    switch (d->tag) {
    case TAG_base: t->kind = DW_BASE; t->name = dwarf__base_name(t->name); break;
    case TAG_pointer: t->kind = DW_POINTER; t->target = dwarf__type_of(r, die); if (!t->size) t->size = 8; break;
    case TAG_const: t->kind = DW_CONST; t->target = dwarf__type_of(r, die); break;
    case TAG_volatile: t->kind = DW_VOLATILE; t->target = dwarf__type_of(r, die); break;
    case TAG_restrict: t->kind = DW_RESTRICT; t->target = dwarf__type_of(r, die); break;
    case TAG_atomic: t->kind = DW_VOLATILE; t->target = dwarf__type_of(r, die); break; // close enough for C here
    case TAG_typedef: t->kind = DW_TYPEDEF; t->target = dwarf__type_of(r, die); break;
    case TAG_structure: case TAG_union: case TAG_enumeration: case TAG_subroutine_type: case TAG_array: {
        t->kind = d->tag == TAG_structure ? DW_STRUCT : d->tag == TAG_union ? DW_UNION
                : d->tag == TAG_enumeration ? DW_ENUM : d->tag == TAG_array ? DW_ARRAY : DW_FUNCTION;
        if (d->tag != TAG_structure && d->tag != TAG_union) t->target = dwarf__type_of(r, die);
        size_t count = 0, dims = 0;
        for (size_t i = die + 1; i < r->die_count && r->dies[i].offset > d->offset; i++) {
            if (r->dies[i].parent != die) {
                if (r->dies[i].parent == (size_t)-1 || r->dies[i].parent < die) break;
                continue;
            }
            int tag = r->dies[i].tag;
            if (tag == TAG_subrange) dims++;
            else if (tag == TAG_member || tag == TAG_enumerator || tag == TAG_formal_parameter) count++;
        }
        t->members = (DwarfMember *)dwarf__alloc(&r->arena, (count ? count : 1) * sizeof *t->members);
        t->counts = (long long *)dwarf__alloc(&r->arena, (dims ? dims : 1) * sizeof *t->counts);
        for (size_t i = die + 1; i < r->die_count; i++) {
            DwarfDie *c = &r->dies[i];
            int64_t v;
            if (c->parent != die) {
                if (c->parent == (size_t)-1 || c->parent < die) break;
                continue;
            }
            if (c->tag == TAG_subrange) {
                long long length = -1;
                if (dwarf__number(c->count, &v)) length = v;
                else if (dwarf__number(c->upper_bound, &v)) length = v + 1;
                t->counts[t->dims++] = length;
            } else if (c->tag == TAG_member || c->tag == TAG_enumerator || c->tag == TAG_formal_parameter) {
                DwarfMember *m = &t->members[t->member_count++];
                m->name = dwarf__name(r, i);
                if (c->tag == TAG_enumerator) {
                    if (dwarf__number(c->const_value, &v)) m->offset = c->const_value.form == FORM_udata ? (long long)c->const_value.u : v;
                    continue;
                }
                m->type = dwarf__type_of(r, i);
                if (dwarf__number(c->member_location, &v)) m->offset = v;
                else if (c->member_location.block_size >= 1 && c->member_location.block[0] == OP_plus_uconst) {
                    DwarfCursor e = { c->member_location.block + 1, c->member_location.block + c->member_location.block_size, false };
                    m->offset = (long long)dwarf__uleb(&e);
                }
                if (dwarf__number(c->bit_size, &v)) {
                    m->bit_size = (int)v;
                    int64_t at;
                    if (dwarf__number(c->data_bit_offset, &at)) {
                        m->offset = at / 8, m->bit_offset = (int)(at % 8);
                    } else if (dwarf__number(c->bit_offset, &at)) { // DWARF 2 and 3: counted from the top bit
                        int64_t storage = dwarf__number(c->byte_size, &v) ? v : (m->type ? (int64_t)dwarf_size(m->type) : 4);
                        int64_t low = storage * 8 - at - m->bit_size;
                        m->offset += low / 8, m->bit_offset = (int)(low % 8);
                    }
                }
            }
        }
        if (t->kind == DW_ARRAY && t->target) {
            size_t total = dwarf_size(t->target);
            for (size_t i = 0; i < t->dims; i++) total = t->counts[i] < 0 ? 0 : total * (size_t)t->counts[i];
            if (!t->size) t->size = total;
        }
        break;
    }
    default: t->kind = DW_VOID; break;
    }
    return t;
}

// The address of a variable at a fixed place: its location is a single DW_OP_addr or DW_OP_addrx.
static bool dwarf__address(DwarfReader *r, size_t die, uint64_t *address)
{
    DwarfDie *d = &r->dies[die];
    DwarfUnit *u = &r->units[d->unit];
    if (!d->location.block || d->location.block_size < 2) return false;
    DwarfCursor c = { d->location.block, d->location.block + d->location.block_size, false };
    int op = (int)dwarf__fixed(&c, 1);
    if (op == OP_addr) *address = dwarf__fixed(&c, u->address_size);
    else if (op == OP_addrx || op == OP_GNU_addr_index) {
        uint64_t at = u->addr_base + dwarf__uleb(&c) * (uint64_t)u->address_size;
        if (at + (uint64_t)u->address_size > r->sec.addr.size) return false;
        DwarfCursor a = { r->sec.addr.data + at, r->sec.addr.data + r->sec.addr.size, false };
        *address = dwarf__fixed(&a, u->address_size);
    } else {
        return false;
    }
    return !c.bad && c.p == c.end; // anything after the address (thread locals, pieces): not a plain variable
}

static int dwarf__by_address(const void *a, const void *b)
{
    const DwarfGlobal *x = (const DwarfGlobal *)a, *y = (const DwarfGlobal *)b;
    return (x->address > y->address) - (x->address < y->address);
}

static bool dwarf__section(const unsigned char *file, size_t size, const char *wanted, DwarfSection *out)
{
    if (size < 64) return false;
    uint64_t shoff;
    uint16_t shentsize, shnum, shstrndx;
    memcpy(&shoff, file + 0x28, 8);
    memcpy(&shentsize, file + 0x3a, 2);
    memcpy(&shnum, file + 0x3c, 2);
    memcpy(&shstrndx, file + 0x3e, 2);
    if (shentsize < 64 || shoff > size || (uint64_t)shnum * shentsize > size - shoff || shstrndx >= shnum) return false;
    const unsigned char *names_header = file + shoff + (size_t)shstrndx * shentsize;
    uint64_t names_offset;
    memcpy(&names_offset, names_header + 0x18, 8);
    for (int i = 0; i < shnum; i++) {
        const unsigned char *h = file + shoff + (size_t)i * shentsize;
        uint32_t name, type;
        uint64_t flags, offset, length;
        memcpy(&name, h, 4);
        memcpy(&type, h + 4, 4);
        memcpy(&flags, h + 8, 8);
        memcpy(&offset, h + 0x18, 8);
        memcpy(&length, h + 0x20, 8);
        if (names_offset + name >= size || strncmp((const char *)file + names_offset + name, wanted, size - names_offset - name) != 0)
            continue;
        if (type == 8 || offset > size || length > size - offset) return false; // SHT_NOBITS
        if (flags & 0x800) return false; // SHF_COMPRESSED: not read
        out->data = file + offset;
        out->size = (size_t)length;
        return true;
    }
    return false;
}

static void dwarf_free(Dwarf *d)
{
    DwarfBlock *b = (DwarfBlock *)d->arena;
    while (b) {
        DwarfBlock *next = b->next;
        free(b);
        b = next;
    }
    memset(d, 0, sizeof *d);
}

// Reads the globals of the ELF64 file at path, sorted by address. On failure, error says why.
// TinyCC leaves the address of an external global 0 in a shared library's debug information (its relocation is
// for a loader, which does not read debug information): the symbol table has it.
static void dwarf__symbol_addresses(const unsigned char *file, size_t size, Dwarf *out)
{
    DwarfSection symbols, names;
    if (!dwarf__section(file, size, ".symtab", &symbols) || !dwarf__section(file, size, ".strtab", &names)) return;
    for (size_t i = 0; i < out->count; i++) {
        DwarfGlobal *g = &out->globals[i];
        size_t length = strlen(g->name);
        for (size_t k = 0; g->address == 0 && !g->function && k + 24 <= symbols.size; k += 24) { // Elf64_Sym
            const unsigned char *sym = symbols.data + k;
            uint32_t name;
            memcpy(&name, sym, 4);
            if ((sym[4] & 0xf) != 1 || name >= names.size || names.size - name <= length // STT_OBJECT
                || memcmp(names.data + name, g->name, length + 1) != 0) continue;
            memcpy(&g->address, sym + 8, 8);
        }
    }
}

static bool dwarf_read(const char *path, Dwarf *out, char *error, size_t error_size)
{
    memset(out, 0, sizeof *out);
    DwarfReader r;
    memset(&r, 0, sizeof r);
    r.error = error, r.error_size = error_size;
    FILE *f = fopen(path, "rb");
    if (!f) return dwarf__fail(&r, "cannot open the file");
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    unsigned char *file = (unsigned char *)dwarf__alloc(&r.arena, size > 0 ? (size_t)size : 1);
    bool read = size > 0 && fread(file, 1, (size_t)size, f) == (size_t)size;
    fclose(f);
    bool ok = false;
    if (!read || size < 64 || memcmp(file, "\177ELF", 4) != 0 || file[4] != 2 || file[5] != 1) {
        dwarf__fail(&r, "not a 64-bit little-endian ELF file");
    } else if (file[16] == 1) {
        dwarf__fail(&r, "an object file: its debug information needs relocating, so link it first");
    } else if (!dwarf__section(file, (size_t)size, ".debug_info", &r.sec.info)
               || !dwarf__section(file, (size_t)size, ".debug_abbrev", &r.sec.abbrev)) {
        dwarf__fail(&r, "no DWARF debug information (build with -g; TinyCC: -gdwarf)");
    } else {
        dwarf__section(file, (size_t)size, ".debug_str", &r.sec.str);
        dwarf__section(file, (size_t)size, ".debug_line_str", &r.sec.line_str);
        dwarf__section(file, (size_t)size, ".debug_line", &r.sec.line);
        dwarf__section(file, (size_t)size, ".debug_str_offsets", &r.sec.str_offsets);
        dwarf__section(file, (size_t)size, ".debug_addr", &r.sec.addr);
        ok = dwarf__read_entries(&r);
    }
    if (ok) {
        r.types = (DwarfType **)calloc(r.die_count ? r.die_count : 1, sizeof *r.types);
        if (!r.types) abort();
        size_t count = 0;
        for (size_t i = 0; i < r.die_count; i++) count += r.dies[i].tag == TAG_variable;
        out->globals = (DwarfGlobal *)dwarf__alloc(&r.arena, (count ? count : 1) * sizeof *out->globals);
        for (size_t i = 0; i < r.die_count; i++) {
            uint64_t address;
            if (r.dies[i].tag != TAG_variable || !dwarf__address(&r, i, &address)) continue;
            size_t named = i; // a definition may refer to its declaration for name, type and place
            if (dwarf__has(r.dies[i].specification)) {
                size_t s = dwarf__ref(&r, dwarf__unit_start(&r, i), r.dies[i].specification);
                if (s != (size_t)-1) named = s;
            }
            DwarfGlobal *g = &out->globals[out->count];
            g->name = dwarf__name(&r, named);
            if (!g->name) continue;
            g->address = address;
            g->type = dwarf__type_of(&r, dwarf__has(r.dies[i].type) ? i : named);
            DwarfDie *place = dwarf__has(r.dies[i].decl_file) ? &r.dies[i] : &r.dies[named];
            DwarfUnit *u = &r.units[place->unit];
            int64_t file, line;
            if (dwarf__number(place->decl_file, &file) && file >= 0 && (size_t)file < u->file_count) g->file = u->files[file];
            if (dwarf__number(place->decl_line, &line)) g->line = (int)line;
            for (size_t p = r.dies[i].parent; p != (size_t)-1; p = r.dies[p].parent)
                if (r.dies[p].tag == TAG_subprogram) { g->function = dwarf__name(&r, p); break; }
            out->count++;
        }
        dwarf__symbol_addresses(file, (size_t)size, out);
        qsort(out->globals, out->count, sizeof *out->globals, dwarf__by_address);
    }
    free(r.dies);
    free(r.units);
    free(r.types);
    out->arena = r.arena;
    if (!ok) dwarf_free(out);
    return ok;
}

static size_t dwarf_size(const DwarfType *t)
{
    for (int hops = 0; t && hops < 64; hops++) {
        if (t->size || (t->kind != DW_TYPEDEF && t->kind != DW_CONST && t->kind != DW_VOLATILE && t->kind != DW_RESTRICT))
            return t->size;
        t = t->target;
    }
    return 0;
}

// The type as C writes it in a declaration without a name: "const char *", "int [3][4]", "struct P",
// "void (*)(int)", "char *const".
// snprintf that may cut its result short: long type names are shortened, not refused.
static int dwarf__fmt(char *out, size_t size, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int n = vsnprintf(out, size, format, args);
    va_end(args);
    return n < 0 ? 0 : (size_t)n < size ? n : (int)size - 1;
}

static void dwarf__decl(const DwarfType *t, const char *inner, char *out, size_t size, int depth)
{
    char next[512];
    if (depth > 32) { dwarf__fmt(out, size, "..."); return; }
    if (!t || t->kind == DW_VOID) { dwarf__fmt(out, size, inner[0] ? "void %s" : "void", inner); return; }
    switch (t->kind) {
    case DW_POINTER:
        dwarf__fmt(next, sizeof next, "*%s", inner);
        dwarf__decl(t->target, next, out, size, depth + 1);
        return;
    case DW_CONST: case DW_VOLATILE: case DW_RESTRICT: {
        const char *q = t->kind == DW_CONST ? "const" : t->kind == DW_VOLATILE ? "volatile" : "restrict";
        const DwarfType *e = t->target;
        while (e && e->kind == DW_ARRAY) e = e->target;
        if (e != t->target && e && e->kind == t->kind) { // gcc qualifies an array and its elements: say it once
            dwarf__decl(t->target, inner, out, size, depth + 1);
        } else if (t->target && t->target->kind == DW_POINTER) { // the pointer itself is qualified: "char *const"
            dwarf__fmt(next, sizeof next, inner[0] ? "%s %s" : "%s", q, inner);
            dwarf__decl(t->target, next, out, size, depth + 1);
        } else {
            char rest[512];
            dwarf__decl(t->target, inner, rest, sizeof rest, depth + 1);
            dwarf__fmt(out, size, "%s %s", q, rest);
        }
        return;
    }
    case DW_ARRAY: case DW_FUNCTION: {
        size_t at = (size_t)dwarf__fmt(next, sizeof next, inner[0] == '*' ? "(%s)" : "%s", inner);
        if (t->kind == DW_ARRAY) {
            for (size_t i = 0; (i < t->dims || (i == 0 && !t->dims)) && at < sizeof next; i++) {
                long long n = t->dims ? t->counts[i] : -1;
                at += (size_t)dwarf__fmt(next + at, sizeof next - at, n >= 0 ? "[%lld]" : "[]", n);
            }
        } else {
            at += (size_t)dwarf__fmt(next + at, sizeof next - at, "(");
            for (size_t i = 0; i < t->member_count && at < sizeof next; i++) {
                char param[256];
                dwarf__decl(t->members[i].type, "", param, sizeof param, depth + 1);
                at += (size_t)dwarf__fmt(next + at, sizeof next - at, "%s%s", i ? ", " : "", param);
            }
            if (at < sizeof next) dwarf__fmt(next + at, sizeof next - at, t->member_count ? ")" : "void)");
        }
        dwarf__decl(t->target, next, out, size, depth + 1);
        return;
    }
    default: {
        char name[256];
        const char *word = t->kind == DW_STRUCT ? "struct " : t->kind == DW_UNION ? "union " : t->kind == DW_ENUM ? "enum " : "";
        dwarf__fmt(name, sizeof name, "%s%s", word, t->name ? t->name : word[0] ? "{...}" : "?");
        dwarf__fmt(out, size, inner[0] ? "%s %s" : "%s", name, inner);
        return;
    }
    }
}

static void dwarf_type_name(const DwarfType *t, char *buffer, size_t size) { dwarf__decl(t, "", buffer, size, 0); }
