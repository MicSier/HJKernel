"""A statement cell's declarations at its top level are globals: later cells see them, they keep their values, and
running the cell again assigns their initializers again. A name belongs to one cell, as a global belongs to one
definition. Each test runs once with tcc and once with cc."""
import pytest

from conftest import need

pytestmark = pytest.mark.linux

INCLUDES = "#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>"


def test_a_declared_variable_stays_for_later_cells(kernel):
    kernel.ok(INCLUDES, "includes")
    kernel.ok("int a = 1, b;\nb = a + 1;", "declare")
    kernel.ok("a += 10;")
    assert kernel.ok('printf("%d %d\\n", a, b);').stdout == "11 2\n"


def test_running_the_cell_again_assigns_its_initializers_again(kernel):
    kernel.ok(INCLUDES, "includes")
    declare = 'int a = 1, kept;\nkept++;\nprintf("%d %d\\n", a, kept);'
    assert kernel.ok(declare, "declare").stdout == "1 1\n"
    kernel.ok("a = 50;")
    assert kernel.ok(declare, "declare").stdout == "1 2\n"  # no initializer: it keeps its value


KINDS = [  # a declaration with its initializer, and what printing it shows
    ("array", "double xs[3] = { 1.5, 2, 3 };", 'printf("%g %g\\n", xs[0], xs[2]);', "1.5 3\n"),
    ("string", 'char name[8] = "ball";', "puts(name);", "ball\n"),
    ("struct", "struct P { int x, y; };\nstruct P p = { .y = 2, .x = 1 };", 'printf("%d %d\\n", p.x, p.y);', "1 2\n"),
    ("struct from a call", "struct P { int x, y; };\nstruct P make(void) { return (struct P){ 3, 4 }; }\nstruct P p = make();",
     'printf("%d %d\\n", p.x, p.y);', "3 4\n"),
    ("pointer", "int *heap = malloc(2 * sizeof *heap);\nheap[1] = 7;", 'printf("%d\\n", heap[1]);', "7\n"),
    ("typedef", "typedef unsigned long Count;\nCount n = 5;", 'printf("%lu\\n", n);', "5\n"),
    ("const pointer target", 'const char *msg = "hi";', "puts(msg);", "hi\n"),
]


@pytest.mark.parametrize("declaration, show, shows", [k[1:] for k in KINDS], ids=[k[0] for k in KINDS])
def test_kind_of_declaration_stays(kernel, declaration, show, shows):
    kernel.ok(INCLUDES, "includes")
    types = [line for line in declaration.splitlines() if line.startswith(("struct P {", "typedef", "struct P make"))]
    if types:
        kernel.ok("\n".join(types), "types")
        declaration = "\n".join(line for line in declaration.splitlines() if line not in types)
    kernel.ok(declaration + "\n(void)0;", "declare")
    assert kernel.ok(show).stdout == shows


def test_two_cells_cannot_declare_one_name(kernel):
    kernel.ok(INCLUDES, "includes")
    kernel.ok("int a = 1;\na++;", "first")
    failed = kernel.fails("int a = 2;\na++;", "second")
    assert failed.evalue.startswith("a is a global of another cell already: a statement cell's declarations at its top level")
    assert kernel.ok('printf("%d\\n", a);').stdout == "2\n"  # the first cell's


def test_a_definition_and_a_statement_cell_cannot_share_a_name(kernel):
    kernel.ok(INCLUDES + "\nint counter = 1;", "definition")
    assert "counter is a global of another cell already" in kernel.fails("int counter = 2;\ncounter++;", "cell").evalue
    kernel.ok("int total = 0;\ntotal++;", "cell")
    assert "total is a global of a" in kernel.fails("int total;", "definition2").evalue  # tentative or not


def test_variables_in_braces_stay_local(kernel):
    kernel.ok(INCLUDES, "includes")
    code = 'int sum = 0;\nfor (int i = 0; i < 3; i++) { int square = i * i; sum += square; }\nprintf("%d\\n", sum);'
    assert [kernel.ok(code, "local").stdout for _ in range(2)] == ["5\n", "5\n"]


def test_a_static_one_is_the_cells_own(kernel, typed):
    """Without debug information (TinyCC 0.9.27) it cannot be told from a definition's static, and is carried."""
    kernel.ok(INCLUDES, "includes")
    code = 'static int runs;\nprintf("%d\\n", ++runs);'
    assert [kernel.ok(code, "runs").stdout for _ in range(2)] == ["1\n", "1\n"]
    kernel.ok("int runs = 5;\nruns++;", "other")  # free
    kernel.ok("int i = 0, square = 0;\ni++;", "other")  # the names are free: nothing above took them


def test_a_block_may_shadow_a_global_and_minus_wshadow_says_so(kernel):
    """Legal C, so no error; gcc's -Wshadow warns, and the cells' own globals add no warnings of their own."""
    kernel.ok("//%cc: cc\n//%cflags: -Wall -Wshadow\n" + INCLUDES, "includes")
    kernel.ok("double t = 1, n = 2;\nt++;", "globals")
    cell = kernel.ok('double xs[2] = { 1, 2 };\n{ double t = 0; printf("%g %g\\n", t, xs[1]); }', "shadow")
    assert cell.stdout == "0 2\n"
    assert "warning: declaration of \u2018t\u2019 shadows a global declaration" in cell.stderr.replace("'", "\u2018", 1).replace("'", "\u2019", 1)
    assert "defined but not used" not in cell.stderr and "hj__" not in cell.stderr


def test_a_const_object_stays_local(kernel):
    kernel.ok(INCLUDES, "includes")
    kernel.ok('const int limit = 3;\nprintf("%d\\n", limit);', "limit")
    kernel.ok("int limit = 4;\nlimit++;", "other")  # free


def test_a_variable_length_array_stays_local_and_says_why(kernel):
    kernel.ok(INCLUDES, "includes")
    cell = kernel.ok('int n = 3;\nint vla[n];\nvla[0] = n;\nprintf("%d\\n", vla[0]);', "vla")
    assert cell.stdout == "3\n"
    assert cell.stderr.startswith("note: this cell's declarations stay local to it: as globals, ")


def test_an_enum_in_the_cell_goes_with_the_arrays_it_sizes(kernel):
    kernel.ok(INCLUDES, "includes")
    kernel.ok("enum { N = 4 };\ndouble xs[N];\nfor (int i = 0; i < N; i++) xs[i] = i;", "fill")
    assert kernel.ok('printf("%g %d\\n", xs[3], N);').stdout == "3 4\n"
    assert "N is a global of another cell already" in kernel.fails("enum { N = 5 };\nint ys[N];\nys[0] = 1;", "other").evalue


def test_a_cell_that_no_longer_declares_a_name_frees_it(kernel):
    kernel.ok(INCLUDES, "includes")
    kernel.ok("int a = 1;\na++;", "cell")
    kernel.ok('puts("no a here");', "cell")  # the same cell, edited
    kernel.ok("int a = 7;\na++;", "other")
    assert kernel.ok('printf("%d\\n", a);').stdout == "8\n"


def test_messages_keep_the_cells_line_numbers(kernel):
    kernel.ok(INCLUDES, "includes")
    failed = kernel.fails("int a = 1,\n    b = 2;\nint c = undeclared_thing;\n(void)0;", "cell")
    assert "cell:3" in failed.evalue or "In[" in failed.evalue


def test_a_cell_that_crashes_takes_its_declarations_back(kernel):
    kernel.ok(INCLUDES, "includes")
    assert "SIGSEGV" in kernel.fails("int a = 1;\nint *p = 0; *p = 1;", "crash").evalue
    kernel.ok("int a = 2;\na++;", "other")  # the crashed cell holds no name
    assert kernel.ok('printf("%d\\n", a);').stdout == "3\n"


@pytest.mark.parametrize("cc, flags", [("cc", "-O0"), ("cc", "-O2"), ("clang", "-O0"), ("clang", "-O2")])
def test_a_cell_that_does_not_use_them_keeps_their_values(start_c, cc, flags):
    """Such a cell's library holds them too, or their values would end with it: clang leaves out a static variable
    that nothing uses, and so does gcc with -O1 or more."""
    need(cc)
    kernel = start_c(CC=cc)
    kernel.ok(f"//%cflags: {flags} -Wall -Werror=unused-variable\n{INCLUDES}", "includes")
    kernel.ok("int a = 5;\na++;\ndouble xs[3];\nfor (int i = 0; i < 3; i++) xs[i] = i + 1;", "declare")
    kernel.ok('puts("uses none of them");')
    assert kernel.ok('printf("%d %g\\n", a, xs[2]);').stdout == "6 3\n"


def test_whos_lists_them_with_their_cell(kernel, typed):
    from test_whos import whos
    kernel.ok(INCLUDES, "includes")
    declare = kernel.ok("double level = 2.5;\nlevel *= 2;", "declare")
    n = declare.messages[0]["content"]["execution_count"]
    rows = {r[0]: r[1:] for r in whos(kernel.ok("//%whos"))}
    assert rows["level"] == ["double", "8", f"In[{n}]", "5"]


def test_tests_of_a_named_statement_cell_still_see_its_variables(kernel):
    kernel.ok(INCLUDES + "\n#include <hj.h>", "includes")
    kernel.ok("//%name: compute\nint result = 6 * 7;\nresult++;", "compute")
    cell = kernel.ok("//%test answer of compute\n//%run\nHJ_CHECK_EQ(result, 43);", "test")
    assert "1 check passed" in [m["content"]["data"]["text/plain"] for m in cell.messages if m["msg_type"] == "display_data"][0]
