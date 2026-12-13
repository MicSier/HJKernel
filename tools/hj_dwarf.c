// Prints the globals of a shared library or program from its DWARF debug information, with the layout of
// every struct, union and enum they use: what dwarf.c reads, for checking it by eye and in tests.
//
//     build/hj_dwarf cell.so
//
// Each global: name (function::name for a static in a function), address, size in bytes, where it is
// declared, and its C type. Then each struct, union and enum: size, and its members with their offsets.
#include "../dwarf.c"

static const DwarfType *shown[4096];
static const char *shown_as[4096]; // the typedef an unnamed struct, union or enum was met through
static size_t shown_count;

// Notes the structs, unions and enums t uses, each once, in the order they are met.
static void collect(const DwarfType *t, int depth)
{
    const char *via = NULL;
    for (; t && depth < 64; t = t->target, depth++) {
        if (t->kind == DW_TYPEDEF) via = t->name;
        if (t->kind == DW_STRUCT || t->kind == DW_UNION || t->kind == DW_ENUM) {
            for (size_t i = 0; i < shown_count; i++) if (shown[i] == t) return;
            if (shown_count < 4096) shown_as[shown_count] = t->name ? NULL : via, shown[shown_count++] = t;
            for (size_t i = 0; t->kind != DW_ENUM && i < t->member_count; i++) collect(t->members[i].type, depth + 1);
            return;
        }
        if (t->kind == DW_FUNCTION)
            for (size_t i = 0; i < t->member_count; i++) collect(t->members[i].type, depth + 1);
    }
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s FILE\n", argv[0]);
        return 2;
    }
    Dwarf d;
    char error[256], type[512];
    if (!dwarf_read(argv[1], &d, error, sizeof error)) {
        fprintf(stderr, "%s: %s\n", argv[1], error);
        return 1;
    }
    for (size_t i = 0; i < d.count; i++) {
        DwarfGlobal *g = &d.globals[i];
        char name[256], place[256];
        snprintf(name, sizeof name, g->function ? "%s::%s" : "%s%s", g->function ? g->function : "", g->name);
        snprintf(place, sizeof place, "%s:%d", g->file ? g->file : "?", g->line);
        dwarf_type_name(g->type, type, sizeof type);
        printf("%-24s 0x%-8llx %6zu  %-20s %s\n", name, (unsigned long long)g->address, dwarf_size(g->type), place, type);
        collect(g->type, 0);
    }
    for (size_t i = 0; i < shown_count; i++) {
        const DwarfType *t = shown[i];
        dwarf_type_name(t, type, sizeof type);
        if (!t->complete) {
            printf("\n%s: declared, not defined\n", type);
            continue;
        }
        if (shown_as[i]) printf("\n%s (%s), %zu bytes\n", shown_as[i], type, t->size);
        else printf("\n%s, %zu bytes\n", type, t->size);
        for (size_t m = 0; m < t->member_count; m++) {
            const DwarfMember *member = &t->members[m];
            if (t->kind == DW_ENUM) {
                printf("  %s = %lld\n", member->name, member->offset);
                continue;
            }
            dwarf_type_name(member->type, type, sizeof type);
            if (member->bit_size) printf("  %4lld.%d  %s : %d  %s\n", member->offset, member->bit_offset, member->name ? member->name : "(unnamed)", member->bit_size, type);
            else printf("  %6lld  %s  %s\n", member->offset, member->name ? member->name : "(unnamed)", type);
        }
    }
    dwarf_free(&d);
    return 0;
}
