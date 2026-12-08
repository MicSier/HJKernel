"""Which kind of cell the C kernel makes of each piece of code, under tcc and cc. One kernel per compiler runs
every row after a setup cell; a row's definition is emptied again after it, so rows do not meet.

    definition   compiles at file scope and has no main(): kept, part of every later build
    statement    anything else: the body of a function, run in the host
    program      defines main(): built and run on its own
"""
import re

import pytest

pytestmark = pytest.mark.posix

SETUP = """#include <stdio.h>
int g;
void f(void) {}
struct pt { int x; };
"""

ROWS = [
    # definitions
    ("include", "#include <string.h>", "definition"),
    ("macro", "#define ROWS 3", "definition"),
    ("conditional", "#ifndef GUARD\n#define GUARD\n#endif", "definition"),
    ("tentative", "int tentative;", "definition"),
    ("initialized", "int initialized = 1;", "definition"),
    ("static", "static int hidden = 2;", "definition"),
    ("extern", "extern int g;", "definition"),
    ("const table", "const char *names[] = { \"a\", \"b\" };", "definition"),
    ("array", "int numbers[3] = { 1, 2, 3 };", "definition"),
    ("function pointer", "int (*handler)(int) = 0;", "definition"),
    ("struct variable", "struct pt origin = { 0 };", "definition"),
    ("prototype", "int twice(int);", "definition"),
    ("function", "int twice2(int a) { return 2 * a; }", "definition"),
    ("static inline", "static inline int square(int a) { return a * a; }", "definition"),
    ("prototype and body", "void noop(void);\nvoid noop(void) {}", "definition"),
    ("struct", "struct rect { int w, h; };", "definition"),
    ("typedef", "typedef struct { double re, im; } cplx;", "definition"),
    ("enum", "enum color { RED, GREEN };", "definition"),
    ("union", "union bits { int i; float f; };", "definition"),
    ("static assert", "_Static_assert(sizeof(int) >= 2, \"int\");", "definition"),
    ("comment only", "// nothing but a comment", "definition"),
    ("empty", "", "definition"),
    ("flags only", "//%cflags: -DFLAG=1", "definition"),
    ("main in a name", "int maintain(void) { return 0; }", "definition"),
    ("main in a variable", "int main_count = 0;", "definition"),
    ("main( in a comment", "// main() is elsewhere\nint commented;", "definition"),
    ("main( in a string", "const char *usage = \"main(void)\";", "definition"),
    # statements
    ("call", "f();", "statement"),
    ("two calls", "f(), f();", "statement"),
    ("assignment", "g = 1;", "statement"),
    ("increment", "g++;", "statement"),
    ("cast to void", "(void)g;", "statement"),
    ("printf", "printf(\"%d\\n\", g);", "statement"),
    ("local and statement", "int local = 3; g = local;", "statement"),
    ("non-constant initializer", "int copy = g;", "statement"),
    ("for loop", "for (int i = 0; i < 3; i++) g += i;", "statement"),
    ("if", "if (g) g = 0;", "statement"),
    ("block", "{ int a = 1; g = a; }", "statement"),
    ("return", "return 0;", "statement"),
    ("goto", "goto end; end: ;", "statement"),
    ("struct local", "struct pt p = { 1 }; g = p.x;", "statement"),
    ("static local", "static int calls; calls++;", "statement"),
    ("sizeof", "g = (int)sizeof(struct pt);", "statement"),
    # programs
    ("main", "int main(void) { return 0; }", "program"),
    ("main with arguments", "int main(int argc, char **argv) { (void)argc; (void)argv; return 0; }", "program"),
    ("main on its own lines", "int main(void)\n{\n    puts(\"x\");\n    return 0;\n}", "program"),
]


def kind_of(cell):
    """//%time tells the kinds apart: a definition is only built, a statement loaded and forked too."""
    line = re.search(r"time: .*", cell.stdout).group(0)
    return "statement" if ", load " in line else "program" if ", run " in line else "definition"


@pytest.fixture(scope="module")
def rules_kernel(shared_kernel):
    shared_kernel.ok(SETUP, "setup")
    return shared_kernel


@pytest.mark.parametrize("name, code, kind", ROWS, ids=[row[0] for row in ROWS])
def test_cell_kind(rules_kernel, name, code, kind):
    try:
        cell = rules_kernel.ok("//%time\n" + code, name)
        assert kind_of(cell) == kind, cell
    finally:
        rules_kernel.run("", name)  # empties the row's definition
