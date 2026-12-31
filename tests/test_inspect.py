"""Shift+Tab (inspect) and Tab (complete) between cells: the bridge forwards them to the C kernel, which answers
from the definitions and the globals of the host (README). Kernels that do not list the frames get empty answers."""
import pytest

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
    assert found["found"] and found["data"] == {
        "text/plain": f"ball: struct Body, 16 bytes, defined in In[{notebook.cell}]\n{{x = 0.5, v = -2}}\n"}


def test_without_debug_information_a_global_shows_its_bytes(notebook, compiler, tmp_path):
    from conftest import writes_dwarf
    if writes_dwarf(compiler, tmp_path):
        pytest.skip(f"{compiler} writes DWARF")
    assert inspect(notebook, "ball")["data"]["text/plain"] == \
        "ball, 16 bytes\n00 00 00 00 00 00 e0 3f 00 00 00 00 00 00 00 c0\n"


def test_a_global_no_cell_has_loaded_shows_its_initial_value(kernel, typed):
    defs = kernel.ok("double level = 2.5;", "defs")
    n = defs.messages[0]["content"]["execution_count"]
    assert inspect(kernel, "level")["data"]["text/plain"] == f"level: double, 8 bytes, defined in In[{n}]\n2.5  (initial value)\n"


def test_a_function_and_a_macro_show_their_declaration(notebook):
    cell = f"(In[{notebook.cell}])\n"
    assert inspect(notebook, "x = step(1);", 6)["data"]["text/plain"] == "double step(double dt)\n" + cell
    assert inspect(notebook, "LIMIT")["data"]["text/plain"] == "#define LIMIT 10\n" + cell
    assert inspect(notebook, "hj_table_new")["data"]["text/plain"].endswith("(hj.h)\n")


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
