"""Shift+Tab (inspect) and Tab (complete) between cells: the bridge forwards them to the C kernel, which answers
from the definitions and the globals of the host (README). Kernels that do not list the frames get empty answers."""
import re

import pytest

from conftest import CKERNEL

pytestmark = pytest.mark.linux

DEFS = """#include <stdio.h>
#include <hj.h>
#define LIMIT 10
struct Body { double x, v; };
struct Body ball = { 1.5, -2 }, *aim = &ball;
double step(double dt) { ball.x += ball.v * dt; return ball.x; }"""


def inspect(kernel, code, pos=None):
    return kernel.kc.inspect(code, len(code) if pos is None else pos, reply=True)["content"]


def complete(kernel, code, pos=None):
    return kernel.kc.complete(code, len(code) if pos is None else pos, reply=True)["content"]


@pytest.fixture
def notebook(kernel):
    defs = kernel.ok(DEFS, "defs")
    kernel.ok("step(0.5);\nint count = 3;", "run")
    kernel.cell = defs.messages[0]["content"]["execution_count"]  # In[n] of the definitions
    return kernel


def test_a_global_shows_its_type_cell_and_value(notebook, typed):
    found = inspect(notebook, "ball.x", 2)  # the cursor inside the name
    text = f"ball: struct Body, 16 bytes, defined in In[{notebook.cell}], line 5\n{{x = 0.5, v = -2}}"
    assert found["found"] and found["data"] == {"text/plain": text + "\n", "text/html": f"<pre>{text}</pre>"}


def test_without_debug_information_a_global_shows_its_bytes(notebook, compiler, tmp_path):
    from conftest import writes_dwarf
    if writes_dwarf(compiler, tmp_path):
        pytest.skip(f"{compiler} writes DWARF")
    assert inspect(notebook, "ball")["data"]["text/plain"] == \
        "ball, 16 bytes\n00 00 00 00 00 00 e0 3f 00 00 00 00 00 00 00 c0\n"


def test_a_global_no_cell_has_loaded_shows_its_initial_value(kernel, typed):
    defs = kernel.ok("double level = 2.5;", "defs")
    n = defs.messages[0]["content"]["execution_count"]
    assert inspect(kernel, "level")["data"]["text/plain"] == f"level: double, 8 bytes, defined in In[{n}], line 1\n2.5  (initial value)\n"


def test_a_function_and_a_macro_show_their_declaration(notebook):
    cell = f"(In[{notebook.cell}], line %d)\n"
    assert inspect(notebook, "x = step(1);", 6)["data"]["text/plain"] == "double step(double dt)\n" + cell % 6
    assert inspect(notebook, "LIMIT")["data"]["text/plain"] == "#define LIMIT 10\n" + cell % 3
    assert inspect(notebook, "hj_table_new")["data"]["text/plain"].splitlines()[-1].startswith("(hj.h, line ")


TYPES = """struct Body { double x, v; };
typedef struct Body Body, *BodyRef;
typedef enum { RED, GREEN = 5 } Color;
typedef double Vec[3];
typedef int (*Op)(int);
union Bits { float f; int i; };"""


def test_types_show_their_source(kernel):
    n = kernel.ok(TYPES, "types").messages[0]["content"]["execution_count"]
    lines = TYPES.splitlines()
    for name, line, source in [("Body", 1, lines[0][:-1]), ("BodyRef", 2, lines[1][:-1]), ("GREEN", 3, "enum { RED, GREEN = 5 }"),
                               ("Color", 3, lines[2][:-1]), ("Vec", 4, lines[3][:-1]), ("Op", 5, lines[4][:-1]), ("Bits", 6, lines[5][:-1])]:
        assert inspect(kernel, name)["data"]["text/plain"] == f"{source}\n(In[{n}], line {line})\n"
    assert complete(kernel, "Bo")["matches"] == ["Body", "BodyRef"]


def test_a_functions_definition_goes_before_its_prototype(kernel):
    kernel.ok("int twice(int x);", "prototype")
    n = kernel.ok("int twice(int x)\n{\n    return 2 * x;\n}", "definition").messages[0]["content"]["execution_count"]
    assert inspect(kernel, "twice")["data"]["text/plain"] == f"int twice(int x)\n(In[{n}], line 1)\n"


def test_what_a_statement_cell_declares_has_its_line(kernel):
    n = kernel.ok("(void)0;\n#define SIDE 2\nenum { N = 4 };\nint grid[N];\ngrid[0] = SIDE;", "cell").messages[0]["content"]["execution_count"]
    assert inspect(kernel, "SIDE")["data"]["text/plain"] == f"#define SIDE 2\n(In[{n}], line 2)\n"
    assert inspect(kernel, "N")["data"]["text/plain"] == f"enum {{ N = 4 }}\n(In[{n}], line 3)\n"


def href(kernel, name):
    found = re.search('<a href="([^"]*)"[^>]*>([^<]*)</a>', inspect(kernel, name)["data"]["text/html"])
    return found and found.groups()


def test_the_place_links_to_the_defining_cell(start, compiler, typed):
    """JupyterLab selects the cell of "<notebook>#cell-id=<id>"; Jupyter Server gives the notebook's path."""
    k = start([CKERNEL], CC=compiler, JPY_SESSION_NAME="/home/m/a dir/my n\u00f3te & co.ipynb")
    n = k.ok(DEFS, "0a1b-c_d").messages[0]["content"]["execution_count"]
    k.ok("int count = 3;\ncount++;", "run")
    file = "my%20n%C3%B3te%20%26%20co.ipynb"
    assert href(k, "ball") == (f"{file}#cell-id=0a1b-c_d", f"In[{n}], line 5")
    assert href(k, "step") == (f"{file}#cell-id=0a1b-c_d", f"In[{n}], line 6")
    assert href(k, "count") == (f"{file}#cell-id=run", f"In[{n + 1}], line 1")
    assert href(k, "hj_table_new") is None  # in no cell
    n = k.ok(DEFS, "0a1b-c_d").messages[0]["content"]["execution_count"]  # run again: a new number, the same cell
    assert href(k, "step") == (f"{file}#cell-id=0a1b-c_d", f"In[{n}], line 6")


@pytest.mark.parametrize("env, cell", [({}, "defs"), ({"JPY_SESSION_NAME": "/tmp/console-1"}, "defs"),
                                       ({"JPY_SESSION_NAME": "/tmp/n.ipynb"}, None),
                                       ({"JPY_SESSION_NAME": "/tmp/n.ipynb"}, 'x"><b>')],
                         ids=["no notebook", "a console", "no cell ids", "an id no notebook file holds"])
def test_without_a_notebook_or_a_cell_id_no_link(start, env, cell):
    k = start([CKERNEL], **env)
    k.ok("int f(int x) { return x < 1 && x > 2; }", cell)
    assert href(k, "f") is None and inspect(k, "f")["data"]["text/plain"].startswith("int f(int x)\n(")


def test_an_unknown_name_is_not_found(notebook):
    assert inspect(notebook, "printf")["found"] is False  # in no definition: a header's
    assert inspect(notebook, "  ", 1)["found"] is False


def test_names_that_start_with_the_word(notebook):
    found = complete(notebook, "x = st")
    assert (found["cursor_start"], found["cursor_end"]) == (4, 6)
    assert found["matches"] == ["static", "step", "struct"]
    assert complete(notebook, "co")["matches"] == ["const", "continue", "count"]  # count: a statement cell's global
    assert complete(notebook, "LI")["matches"] == ["LIMIT"]
    assert complete(notebook, "double total; tot")["matches"] == ["total"]  # a word of the cell


def test_the_members_of_a_struct_global(notebook, typed):
    assert complete(notebook, "ball.")["matches"] == ["v", "x"]
    assert complete(notebook, "aim->")["matches"] == ["v", "x"]
    assert complete(notebook, "ball.x")["matches"] == ["x"]


def test_hj_h_only_once_a_definition_includes_it(kernel):
    kernel.ok("#include <stdio.h>", "defs")
    assert complete(kernel, "hj_table_n")["matches"] == []
    kernel.ok("#include <stdio.h>\n#include <hj.h>", "defs")
    assert complete(kernel, "hj_table_n")["matches"] == ["hj_table_new"]


def test_positions_count_code_points(notebook):
    code = "// łódź\nst"  # four letters of two bytes each before the word
    found = complete(notebook, code)
    assert (found["cursor_start"], found["cursor_end"]) == (len(code) - 2, len(code))
    assert "step" in found["matches"]


def test_a_kernel_without_the_frames_gets_empty_answers(echo):
    assert echo.kc.complete("ab", 2, reply=True)["content"]["matches"] == []
    assert echo.kc.inspect("ab", 2, reply=True)["content"]["found"] is False
