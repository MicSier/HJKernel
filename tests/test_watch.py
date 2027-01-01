"""//%watch: the values of globals under a cell while it runs, read from outside its process, redrawn in place; and
once it has ended, the values it left."""
import time

import pytest

from conftest import writes_dwarf

pytestmark = pytest.mark.linux

DEFS = """#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <hj.h>
int counter;
double xs[3];
const char *word = "a";"""


def shown(cell):
    """The watch's texts, in order, and the display ids they came under."""
    items = [m for m in cell.messages if m["msg_type"] in ("display_data", "update_display_data")]
    assert [m["msg_type"] for m in items[1:]] == ["update_display_data"] * (len(items) - 1)
    return [m["content"]["data"]["text/plain"] for m in items], {m["content"]["transient"]["display_id"] for m in items}


def whos(kernel):
    display, = [m for m in kernel.ok("//%whos", "whos").messages if m["msg_type"] == "display_data"]
    return display["content"]["data"]["text/plain"]


def wait(kernel, cell, msg_type):
    while not any(m["msg_type"] == msg_type for m in cell.messages):
        kernel._read(cell, 10)


@pytest.fixture
def notebook(kernel, typed):
    kernel.ok(DEFS, "defs")
    return kernel


def test_values_follow_a_running_cell(notebook):
    cell = notebook.ok("//%watch: counter xs\nfor (int i = 1; i <= 15; i++) { counter = i; xs[1] = i / 2.0; usleep(100000); }", "loop")
    texts, ids = shown(cell)
    assert len(ids) == 1 and 4 <= len(texts) <= 8  # a look every 250 ms in 1.5 s
    counts = [int(t.split("\n")[0].removeprefix("counter = ")) for t in texts]
    assert counts == sorted(counts) and counts[0] < 6 and counts[-1] == 15
    assert texts[-1] == "counter = 15\nxs = {0, 7.5, 0}\n"


def test_they_arrive_while_it_runs(notebook):
    cell = notebook.execute("//%watch: counter\ncounter = 5; sleep(3); counter = 6;", "slow")
    start = time.monotonic()
    wait(notebook, cell, "display_data")
    assert time.monotonic() - start < 2.5
    assert shown(notebook.finish(cell))[0] == ["counter = 5\n", "counter = 6\n"]


def test_a_short_cell_shows_the_end(notebook):
    assert shown(notebook.ok("//%watch: counter, word\ncounter = 3; word = \"b\";", "short"))[0] == ['counter = 3\nword = "b"\n']


def test_a_global_the_cell_declares_and_a_busy_cell(notebook):
    cell = notebook.ok('//%watch: total\nlong total = 0;\nfor (int i = 0; i < 40; i++) { for (int k = 0; k < 500; k++) puts("x"); '
                       'total += 500; usleep(20000); }', "busy")
    texts, _ = shown(cell)
    assert len(texts) >= 2 and texts[-1] == "total = 20000\n" and cell.stdout == "x\n" * 20000


def test_a_crash_leaves_the_last_look(notebook):
    cell = notebook.fails("//%watch: counter\ncounter = 8; usleep(600000); abort();", "crash")
    assert shown(cell)[0] == ["counter = 8\n"]
    assert notebook.ok('printf("%d", counter);').stdout == "0"
    assert not [m for m in notebook.ok("usleep(400000);").messages if m["msg_type"] == "display_data"]  # only that cell


def test_an_interrupt_ends_a_watched_cell(notebook):
    cell = notebook.execute("//%watch: counter\nfor (;;) { counter++; usleep(1000); }", "forever")
    wait(notebook, cell, "update_display_data")
    notebook.interrupt()
    assert notebook.finish(cell).status == "error"


def test_a_viewer_shows_the_end(notebook):
    notebook.ok(DEFS + "\ntypedef int T;\nT t;\nchar *view(const T *v) { static char s[32]; sprintf(s, \"$t_%d$\", *v); return s; }", "defs")
    notebook.ok('hj_viewer("T", view);', "view")
    cell = notebook.ok("//%watch: t\nt = 4; usleep(400000);", "run")
    assert shown(cell)[0] == ["t = 4\n", "t = $t_4$\n"]


@pytest.mark.parametrize("declare, watch, text", [
    ("double x = 1.4142135623730951;", "x:%.15g", "1.4142135623731"),
    ("double x = 1.4142135623730951;", "x:%.17lf", "1.41421356237309515"),
    ("double x = 0.1;", "x:%a", "0x1.999999999999ap-4"),
    ("float x = 0.1f;", "x:%+.9e", "+1.000000015e-01"),
    ("long double x = 0.5L;", "x:%.3f", "0.500"),
    ("int x = -1;", "x:%x", "ffffffff"),
    ("int x = -7;", "x:%05d", "-0007"),
    ("unsigned char x = 200;", "x:%#x", "0xc8"),
    ("char x[3] = {1, 2, -1};", "x:%02x", "{01, 02, ff}"),
    ("enum { A, B } x = B;", "x:%d", "1"),
    ("double x[2][2] = {{1, 2}, {3, 4}};", "x:%.1f", "{{1.0, 2.0}, {3.0, 4.0}}"),
    ("struct { double v; int n; unsigned b : 5; } x = {0.5, 10, 17};", "x:%.3f", "{v = 0.500, n = 10, b = 17}"),
    ("struct { double v; int n; unsigned b : 5; } x = {0.5, 10, 17};", "x:%x", "{v = 0.5, n = a, b = 11}"),
])
def test_formats(kernel, typed, declare, watch, text):
    kernel.ok("#include <unistd.h>\n" + declare, "defs")
    assert shown(kernel.ok(f"//%watch: {watch}\nusleep(400000);", "run"))[0] == [f"x = {text}\n"]  # running and at its end


def test_a_format_is_of_one_name(notebook):
    cell = notebook.ok("//%watch: xs:%.2f, counter:%03d xs\nxs[0] = 1; counter = 4;", "run")
    assert shown(cell)[0] == ["xs = {1.00, 0.00, 0.00}\ncounter = 004\nxs = {1, 0, 0}\n"]
    assert "{1, 0, 0}" in whos(notebook)


def test_a_format_of_a_pointer_with_a_view(notebook):
    notebook.ok(DEFS + "\ndouble *ys; int n;", "defs")
    assert "ys has none" in notebook.fails("//%watch: ys:%.2f\nn = 0;").evalue
    notebook.ok("//%view ys[n]", "view")
    cell = notebook.ok("//%watch: ys:%.2f\nn = 2; ys = calloc(2, sizeof *ys); ys[1] = 0.5;", "run")
    assert shown(cell)[0][-1] == "ys = {0.00, 0.50}\n"


PRECISE = """#include <stdio.h>
#include <unistd.h>
#include <hj.h>
typedef double Precise;
Precise x = 1.4142135623730951;
char *precise(const Precise *v) { static char s[32]; sprintf(s, "%.15g", *v); return s; }"""


def test_a_viewer_of_a_typedef_or_a_format(kernel, typed):
    """A viewer of "typedef double Precise" counts everywhere, but not while the cell runs; a format comes before it."""
    kernel.ok(PRECISE, "defs")
    kernel.ok('hj_viewer("Precise", precise);', "view")
    assert "1.4142135623731" in whos(kernel)
    assert shown(kernel.ok("//%watch: x\nusleep(400000);", "run"))[0] == ["x = 1.41421\n", "x = 1.4142135623731\n"]
    assert shown(kernel.ok("//%watch: x:%.3f\nusleep(400000);", "run"))[0] == ["x = 1.414\n"]


@pytest.mark.parametrize("watch, message", [
    *((f"counter:{bad}", "the format must be one printf conversion") for bad in
      ("", "15", "%", "%s", "%n", "%p", "%*d", "%.*f", "%d%d", "%d%n", "%100d", "%.100f", "%-+#0-+#0-+#0-+#0d", "x%d")),
    ("counter:%.3f", "%f is for floating-point numbers, and counter has none"),
    ("xs:%d", "%d is for integers, and xs has none"),
    ("word:%x", "%x is for integers, and word has none"),
    ("nothing:%d", "no global is named nothing"),
])
def test_format_errors(notebook, watch, message):
    assert message in notebook.fails(f"//%watch: {watch}\ncounter = 9;").evalue
    assert notebook.ok('printf("%d", counter);').stdout == "0"  # it did not run


def test_errors(notebook):
    assert notebook.fails("//%watch: nothing\ncounter = 9;").evalue.startswith("//%watch: no global is named nothing")
    assert notebook.ok('printf("%d", counter);').stdout == "0"  # it did not run
    assert notebook.fails("//%repeat: 3\n//%watch: counter\ncounter++;").evalue.startswith("//%watch: is for a statement cell")


def test_without_debug_information(kernel):
    kernel.ok("#include <unistd.h>\nint counter;", "defs")
    assert shown(kernel.ok("//%watch: counter\ncounter = 3; usleep(400000);", "run"))[0][-1] in ("counter = 3\n", "counter = 03 00 00 00\n")


def test_a_format_needs_the_type(kernel, compiler, tmp_path):
    if writes_dwarf(compiler, tmp_path):
        pytest.skip(f"{compiler} writes debug information")
    kernel.ok("int counter;", "defs")
    assert "the type of counter is not known" in kernel.fails("//%watch: counter:%d\ncounter = 3;").evalue
