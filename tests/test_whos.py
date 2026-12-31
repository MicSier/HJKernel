"""//%whos: a table of the globals in the workspace, in notebook order, with type, size, defining cell and a
preview of the value read from the host. Types come from debug information (the typed fixture); without it the
table has names, sizes and the first bytes. Each test runs once with tcc and once with cc."""
import re

import pytest

pytestmark = pytest.mark.linux

TYPES = "#include <stdio.h>\nstruct Body { double x, v; };\nenum Color { RED, GREEN = 5 };\ntypedef unsigned long Count;"
GLOBALS = """struct Body ball = { 1.5, -2 };
int grid[3][2] = { { 1, 2 }, { 3, 4 } };
char name[16] = "ball";
enum Color color = GREEN;
Count n = 7;
static double r;
int next_id(void) { static int last; return ++last; }
struct Flags { unsigned a : 1, b : 3; } flags = { 1, 5 };
double *none;
_Bool done = 1;
char letter = 'A';
double many[20];"""


def whos(cell):
    """The table's text/plain rows, each split into its columns."""
    shown = [m["content"]["data"] for m in cell.messages if m["msg_type"] == "display_data"]
    assert len(shown) == 1 and "<table>" in shown[0]["text/html"], cell
    header, *rows = shown[0]["text/plain"].splitlines()
    starts = [header.index(c) for c in ("name", "type", "size", "cell", "value")]
    starts[2] = starts[1] + 1 + header[starts[1]:starts[3]].rstrip().rfind(" ")  # size is right-aligned
    return [[row[a:b].strip() for a, b in zip(starts, starts[1:] + [None])] for row in rows]


def test_without_definitions_no_globals(kernel):
    assert kernel.ok("//%whos").stdout == "no globals\n"


def test_globals_no_statement_cell_has_loaded_show_their_initial_value(kernel, typed):
    """Before any statement cell, a definition newer than the last one, and one run again since."""
    kernel.ok("int counter = 1;", "counter")
    assert [r[-1] for r in whos(kernel.ok("//%whos"))] == ["1  (initial value)"]
    kernel.ok("counter = 2;")
    kernel.ok("int table[4] = { 1, 2, 3, 4 };", "table")
    assert [r[-1] for r in whos(kernel.ok("//%whos"))] == ["2", "{1, 2, 3, 4}  (initial value)"]
    kernel.ok("int counter = 5;", "counter")  # reset: counter (definition re-run)
    assert [r[-1] for r in whos(kernel.ok("//%whos"))] == ["5  (initial value)", "{1, 2, 3, 4}  (initial value)"]
    kernel.ok("table[0] = 9;")
    assert [r[-1] for r in whos(kernel.ok("//%whos"))] == ["5", "{9, 2, 3, 4}"]


def test_table_has_type_size_cell_and_value(kernel, compiler, typed):
    kernel.ok(TYPES, "types")
    globals_ = kernel.ok(GLOBALS, "globals")
    cell = globals_.messages[0]["content"]["execution_count"]
    kernel.ok("next_id(); r = 0.25; many[19] = 1;")
    rows = {r[0]: r[1:] for r in whos(kernel.ok("//%whos"))}
    static = "last" if compiler == "tcc" else "next_id::last"  # TinyCC does not say whose static it is
    where = f"In[{cell}]"
    assert rows == {
        "ball": ["struct Body", "16", where, "{x = 1.5, v = -2}"],
        "grid": ["int [3][2]", "24", where, "{{1, 2}, {3, 4}, {0, 0}}"],
        "name": ["char [16]", "16", where, '"ball"'],
        "color": ["enum Color", "4", where, "GREEN"],
        "n": ["Count", "8", where, "7"],  # TinyCC keeps no typedef names: the kernel reads it in the source
        "r": ["double", "8", where, "0.25"],
        static: ["int", "4", where, "1"],
        "flags": ["struct Flags", "4", where, "{a = 1, b = 5}"],
        "none": ["double *", "8", where, "NULL"],
        "done": ["bool", "1", where, "true"],
        "letter": ["char", "1", where, "65 'A'"],
        "many": ["double [20]", "160", where, "{0, 0, 0, 0, 0, 0, 0, 0, ...}"],
    }


def test_rows_follow_the_notebook(kernel, typed):
    kernel.ok("int b = 2;\nint a = 1;", "first")
    kernel.ok("int c = 3;", "second")
    kernel.ok("a++;")
    assert [r[0] for r in whos(kernel.ok("//%whos"))] == ["b", "a", "c"]


def test_without_debug_information_the_first_bytes(kernel, compiler, tmp_path):
    from conftest import writes_dwarf
    if writes_dwarf(compiler, tmp_path):
        pytest.skip(f"{compiler} writes DWARF")
    kernel.ok("int counter = 258;\nchar name[4] = \"hi\";", "globals")
    kernel.ok("counter++;")
    rows = {r[0]: r for r in whos(kernel.ok("//%whos"))}
    assert rows["counter"] == ["counter", "", "4", "", "03 01 00 00"]
    assert rows["name"] == ["name", "", "4", "", "68 69 00 00"]


def test_after_undo_the_values_before_the_cell(kernel):
    kernel.ok("double level = 1;", "level")
    kernel.ok("level = 2;")
    kernel.ok("level = 3;")
    kernel.ok("//%undo")
    row = next(r for r in whos(kernel.ok("//%whos")) if r[0] == "level")
    assert row[-1] in ("2", "00 00 00 00 00 00 00 40")  # 2.0, typed or not


def test_whos_changes_nothing(kernel):
    kernel.ok("#include <stdio.h>\nint counter;", "counter")
    kernel.ok("counter++;")
    kernel.ok("//%whos")
    assert kernel.ok('printf("%d\\n", ++counter);').stdout == "2\n"
    kernel.ok("//%undo")  # the //%whos cell left no checkpoint of its own
    assert kernel.ok('printf("%d\\n", counter);').stdout == "1\n"


def test_whos_must_be_alone(kernel):
    assert kernel.fails("//%whos\nint x = 1;").evalue == "//%whos must be alone in its cell"


def test_a_statement_cells_statics_are_not_listed(kernel, typed):
    """Without debug information they cannot be told from a definition's statics."""
    kernel.ok("int kept = 1;", "kept")
    kernel.ok("static int mine = 5; kept += mine;")
    assert [r[0] for r in whos(kernel.ok("//%whos"))] == ["kept"]


def test_no_note_when_all_is_loaded(kernel):
    kernel.ok("int counter;", "defs")
    kernel.ok("counter++;", "run")
    assert kernel.ok("//%whos").stderr == ""
    kernel.ok("counter++;", "again")
    assert kernel.ok("//%whos").stderr == ""
