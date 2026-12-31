"""//%watch: the values of globals under a cell while it runs, read from outside its process, redrawn in place; and
once it has ended, the values it left."""
import time

import pytest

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


def test_errors(notebook):
    assert notebook.fails("//%watch: nothing\ncounter = 9;").evalue.startswith("//%watch: no global is named nothing")
    assert notebook.ok('printf("%d", counter);').stdout == "0"  # it did not run
    assert notebook.fails("//%repeat: 3\n//%watch: counter\ncounter++;").evalue.startswith("//%watch: is for a statement cell")


def test_without_debug_information(kernel):
    kernel.ok("#include <unistd.h>\nint counter;", "defs")
    assert shown(kernel.ok("//%watch: counter\ncounter = 3; usleep(400000);", "run"))[0][-1] in ("counter = 3\n", "counter = 03 00 00 00\n")
