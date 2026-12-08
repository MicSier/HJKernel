"""Statement cells run in the host process: live output, globals carried between cells, checkpoints with
rollback and //%undo, interrupts. Each test runs once with tcc and once with cc."""
import os
import sys

import pytest

pytestmark = pytest.mark.posix

COUNTER = "#include <stdio.h>\n#include <stdlib.h>\nint counter = 0;"
COUNT = 'counter++; printf("%d\\n", counter);'


def counter(kernel):
    kernel.ok(COUNTER, "counter")


def count(kernel):
    return kernel.ok(COUNT, "count").stdout


def test_output_arrives_while_the_cell_runs(kernel, tmp_path):
    go = os.path.join(tmp_path, "go")
    kernel.ok("#include <stdio.h>\n#include <unistd.h>", "includes")
    cell = kernel.execute(f'puts("first");\nwhile (access("{go}", F_OK) != 0) usleep(1000);\nputs("second");')
    kernel.wait_for(cell, "first\n")  # the cell waits for the file, so it is still running
    open(go, "w").close()
    assert kernel.finish(cell).stdout == "first\nsecond\n"


def test_crash_ends_only_the_cell(kernel):
    kernel.ok("#include <stdio.h>", "includes")
    kernel.ok("int square(int x) { return x * x; }", "square")
    cell = kernel.fails('puts("before"); int *p = 0; *p = 1;')
    assert "SIGSEGV" in cell.evalue
    assert cell.stdout == "before\n"
    assert kernel.ok('printf("%d\\n", square(2));').stdout == "4\n"


@pytest.mark.linux
def test_globals_keep_their_values(kernel):
    counter(kernel)
    assert [count(kernel), count(kernel), count(kernel)] == ["1\n", "2\n", "3\n"]


@pytest.mark.linux
def test_running_a_definition_again_resets_its_globals(kernel):
    counter(kernel)
    count(kernel)
    assert kernel.ok(COUNTER, "counter").stderr == "reset: counter (definition re-run)\n"
    assert count(kernel) == "1\n"


@pytest.mark.linux
def test_changed_array_definition_resets_it(kernel):
    kernel.ok("#include <stdio.h>\nint a[3];", "array")
    kernel.ok("a[0] = 7;")
    assert kernel.ok("#include <stdio.h>\nint a[4];", "array").stderr == "reset: a (definition re-run)\n"
    assert kernel.ok('printf("%d\\n", a[0]);').stdout == "0\n"


@pytest.mark.linux
def test_global_whose_size_changes_resets(kernel):
    """Another cell changes its size: it starts again from its initializer."""
    for code, cell_id in (("#include <stdio.h>\n#define N 3", "n"), ("int b[N];", "b"), ("b[0] = 7;", "set-b"),
                          ("#include <stdio.h>\n#define N 4", "n")):
        kernel.ok(code, cell_id)
    cell = kernel.ok('printf("%d\\n", b[0]);')
    assert cell.stderr == "reset: b (size changed)\n"
    assert cell.stdout == "0\n"


@pytest.mark.linux
def test_pointer_into_an_earlier_library_stays_valid(kernel):
    kernel.ok("#include <stdio.h>\nconst char *message;", "message")
    kernel.ok('message = "set in an earlier cell";')
    assert kernel.ok("puts(message);").stdout == "set in an earlier cell\n"


@pytest.mark.linux
@pytest.mark.parametrize("ending, says", [("int *p = 0; *p = 1;", "SIGSEGV"), ("exit(3);", "exit(3)")])
def test_cell_that_ends_the_host_rolls_back(kernel, ending, says):
    counter(kernel)
    count(kernel)
    cell = kernel.fails("counter = 100; " + ending)
    assert says in cell.evalue
    assert "as it was before the cell" in cell.evalue
    assert count(kernel) == "2\n"


@pytest.mark.linux
def test_interrupt_between_cells_does_no_harm(kernel):
    counter(kernel)
    count(kernel)
    kernel.interrupt()  # the host ignores SIGINT between cells
    assert count(kernel) == "2\n"


@pytest.mark.linux
def test_undo_goes_back_three_cells(kernel):
    counter(kernel)
    assert [count(kernel) for _ in range(4)] == ["1\n", "2\n", "3\n", "4\n"]
    for left in (2, 1, 0):
        cell = kernel.ok("//%undo")
        assert cell.stdout == f"undo: back to before `{COUNT}` ({left} more possible)\n"
    assert "nothing to undo" in kernel.fails("//%undo").evalue
    assert count(kernel) == "2\n"


@pytest.mark.linux
def test_undo_must_be_alone_in_its_cell(kernel):
    assert kernel.fails('//%undo\nputs("x");').evalue == "//%undo must be alone in its cell"


@pytest.mark.linux
def test_host_with_threads_runs_cells_without_checkpoints(kernel):
    counter(kernel)
    count(kernel)
    kernel.ok("#include <pthread.h>\n#include <unistd.h>\nstatic void *sleeper(void *arg) { for (;;) pause(); return arg; }",
              "sleeper")
    kernel.ok("pthread_t t; pthread_create(&t, 0, sleeper, 0);")
    cell = kernel.ok(COUNT)
    assert cell.stdout == "2\n"
    assert "the host has 2 threads" in cell.stderr
    assert "nothing to undo" in kernel.fails("//%undo").evalue
    cell = kernel.fails("int *p = 0; *p = 1;")
    assert "SIGSEGV" in cell.evalue
    assert "globals start again" in cell.stderr
    assert count(kernel) == "1\n"


@pytest.mark.parametrize("how", ["signal", "message"])
def test_interrupt_ends_only_the_running_cell(kernel, how):
    counter(kernel)
    count(kernel)
    cell = kernel.execute('counter = 100; puts("looping"); while (1) {}')
    kernel.wait_for(cell, "looping\n")
    if how == "signal":
        kernel.interrupt()
    else:
        kernel.interrupt_request()
    cell = kernel.finish(cell)
    assert cell.status == "error", cell
    assert "SIGINT" in cell.evalue
    if sys.platform.startswith("linux"):  # and the globals as before the cell
        assert kernel.ok('printf("%d\\n", counter);').stdout == "1\n"
