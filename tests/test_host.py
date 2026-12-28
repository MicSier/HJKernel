"""Statement cells run in the host process: live output, globals carried between cells, checkpoints with
rollback and //%undo, interrupts. Each test runs once with tcc and once with cc."""
import os
import stat
import sys
import time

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
def test_global_whose_type_changes_at_the_same_size_resets(kernel, typed):
    """Another cell swaps the fields of its struct: the bytes no longer mean the same, though there are as many."""
    kernel.ok("#include <stdio.h>\nstruct P { int a; float b; };", "type")
    kernel.ok("struct P p = { 1, 2 };", "p")
    kernel.ok("p.a = 7;")
    kernel.ok("#include <stdio.h>\nstruct P { float b; int a; };", "type")
    cell = kernel.ok('printf("%d %g\\n", p.a, p.b);')
    assert cell.stderr == "reset: p (type changed)\n"
    assert cell.stdout == "2 1\n"  # its initializer { 1, 2 } now sets b, then a


@pytest.mark.linux
def test_global_whose_type_stays_keeps_its_value(kernel):
    """Running the cell with its type again, unchanged, changes nothing."""
    kernel.ok("#include <stdio.h>\nstruct P { int a; float b; };", "type")
    kernel.ok("struct P p = { 1, 2 };", "p")
    kernel.ok("p.a = 7;")
    kernel.ok("#include <stdio.h>\nstruct P { int a; float b; };", "type")
    cell = kernel.ok('printf("%d %g\\n", p.a, p.b);')
    assert (cell.stderr, cell.stdout) == ("", "7 2\n")


TICK = "#include <stdio.h>\nint tick(void) { static int calls; return ++calls; }"


@pytest.mark.linux
def test_static_in_a_function_keeps_its_value(kernel, compiler, typed):
    kernel.ok(TICK, "tick")
    assert [kernel.ok('printf("%d\\n", tick());').stdout for _ in range(3)] == ["1\n", "2\n", "3\n"]
    name = "calls" if compiler == "tcc" else "tick::calls"  # TinyCC does not say which function it is in
    assert kernel.ok(TICK, "tick").stderr == f"reset: {name} (definition re-run)\n"
    assert kernel.ok('printf("%d\\n", tick());').stdout == "1\n"


@pytest.mark.linux
def test_static_in_a_statement_cell_starts_again(kernel, typed):
    """A statement cell is a new function each time it runs: its statics are its own."""
    kernel.ok("#include <stdio.h>", "includes")
    code = 'static int runs; printf("%d\\n", ++runs);'
    assert [kernel.ok(code, "runs").stdout for _ in range(2)] == ["1\n", "1\n"]


@pytest.mark.linux
def test_function_named_like_one_of_the_c_library_is_the_notebooks(kernel):
    """glibc exports step() and advance() (from <regexp.h>); the host loaded it before any cell."""
    kernel.ok("#include <stdio.h>\ndouble t;\nvoid step(double dt) { t += dt; }", "step")
    assert kernel.ok('step(0.5); printf("%g\\n", t);').stdout == "0.5\n"


@pytest.mark.linux
def test_pointer_into_an_earlier_library_stays_valid(kernel):
    kernel.ok("#include <stdio.h>\nconst char *message;", "message")
    kernel.ok('message = "set in an earlier cell";')
    assert kernel.ok("puts(message);").stdout == "set in an earlier cell\n"


KINDS = [  # a definition, a cell that changes the global, a cell that prints it, and what that prints
    ("double", "double ratio = 0.5;", "ratio *= 3;", 'printf("%.2f\\n", ratio);', "1.50\n"),
    ("struct", "struct point { int x, y; } here = { 1, 2 };", "here.y = 7;", 'printf("%d %d\\n", here.x, here.y);',
     "1 7\n"),
    ("char array", "#include <string.h>\nchar name[16] = \"start\";", 'strcpy(name, "changed");', "puts(name);",
     "changed\n"),
    ("static", "static int hidden = 1;", "hidden = 9;", 'printf("%d\\n", hidden);', "9\n"),
    ("heap pointer", "int *heap;", "heap = malloc(4 * sizeof *heap); heap[3] = 42;", 'printf("%d\\n", heap[3]);', "42\n"),
]


@pytest.mark.linux
@pytest.mark.parametrize("definition, change, show, shows", [k[1:] for k in KINDS], ids=[k[0] for k in KINDS])
def test_kind_of_global_keeps_its_value(kernel, definition, change, show, shows):
    kernel.ok("#include <stdio.h>\n#include <stdlib.h>", "includes")
    kernel.ok(definition, "global")
    kernel.ok(change)
    assert kernel.ok(show).stdout == shows


@pytest.mark.linux
def test_function_pointer_keeps_the_version_it_was_taken_from(kernel):
    kernel.ok("#include <stdio.h>\nint version(void) { return 1; }", "version")
    kernel.ok("int (*saved)(void);", "saved")
    kernel.ok("saved = version;")
    kernel.ok("#include <stdio.h>\nint version(void) { return 2; }", "version")
    assert kernel.ok('printf("%d %d\\n", saved(), version());').stdout == "1 2\n"


@pytest.mark.linux
def test_const_global_follows_its_definition(kernel):
    """cc puts it in read-only memory, which is never copied into; TinyCC 0.9.27 puts it with the other
    globals, so it is carried like them (until step 4.2 reads types from debug information)."""
    kernel.ok("#include <stdio.h>\nconst int limits[3] = { 1, 2, 3 };", "limits")
    show = 'printf("%d %d %d\\n", limits[0], limits[1], limits[2]);'
    assert kernel.ok(show).stdout == "1 2 3\n"
    kernel.ok("#include <stdio.h>\nconst int limits[3] = { 4, 5, 6 };", "limits")
    assert kernel.ok(show).stdout == "4 5 6\n"


ENDINGS = [  # how a cell ends the host, and what the error says
    ("segfault", "int *p = 0; *p = 1;", "SIGSEGV"),
    ("divide by zero", "volatile int zero = 0; counter = counter / zero;", "SIGFPE"),
    ("abort", "abort();", "SIGABRT"),
    ("stack overflow", "deep(0);", "SIGSEGV"),
    ("exit", "exit(3);", "exit(3)"),
]


@pytest.mark.linux
@pytest.mark.parametrize("ending, says", [e[1:] for e in ENDINGS], ids=[e[0] for e in ENDINGS])
def test_cell_that_ends_the_host_rolls_back(kernel, ending, says):
    counter(kernel)
    kernel.ok("int deep(int n) { volatile char pad[256]; pad[0] = (char)n; return deep(n + 1) + pad[0]; }", "deep")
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
def test_undo_after_running_a_definition_again(kernel):
    """Re-running a definition is not undone; undo goes back through the statement cells around it."""
    counter(kernel)
    assert [count(kernel), count(kernel)] == ["1\n", "2\n"]
    kernel.ok(COUNTER, "counter")  # counter starts again from 0
    assert count(kernel) == "1\n"
    assert kernel.ok("//%undo").stdout.startswith("undo: back to before")  # to just after the reset
    assert count(kernel) == "1\n"
    kernel.ok("//%undo")
    assert kernel.ok("//%undo").stdout.endswith("(1 more possible)\n")  # to before the second count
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


def test_cells_behind_a_failed_one_do_not_run(kernel):
    """JupyterLab's "Run All" sends all cells at once."""
    counter(kernel)
    cells = [kernel.execute(code) for code in (COUNT, "abort();", COUNT, COUNT)]
    assert [kernel.finish(cell).status for cell in cells] == ["ok", "error", "aborted", "aborted"]
    assert count(kernel) == "2\n"  # a cell sent after the failure runs


def test_cells_behind_an_interrupted_one_do_not_run(kernel):
    counter(kernel)
    cells = [kernel.execute(code) for code in ('puts("looping"); while (1) {}', COUNT, COUNT)]
    kernel.wait_for(cells[0], "looping\n")
    kernel.interrupt_request()
    assert [kernel.finish(cell).status for cell in cells] == ["error", "aborted", "aborted"]
    assert count(kernel) == "1\n"


def test_interrupt_between_the_cells_of_run_all(kernel):
    """Most of the time passes between these cells, which are short: wherever the interrupt hits, the rest must not run."""
    counter(kernel)
    cells = [kernel.execute(COUNT) for _ in range(200)]
    status = [kernel.finish(cell).status for cell in cells[:4]]
    kernel.interrupt_request()
    status += [kernel.finish(cell).status for cell in cells[4:]]
    assert status[-1] == "aborted"
    ran = status.index("aborted")
    assert set(status[ran:]) == {"aborted"} and status[:ran].count("error") <= 1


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


def wait_for_file(path, timeout=10):
    deadline = time.monotonic() + timeout
    while not os.path.exists(path):
        assert time.monotonic() < deadline, f"{path} did not appear within {timeout} s"
        time.sleep(0.01)


@pytest.mark.linux
@pytest.mark.parametrize("how", ["signal", "message"])
def test_interrupt_during_the_build_stops_the_cell(start_c, tmp_path, how):
    """The compiler is a script that, once HOLD exists, deletes it, says so and waits to be interrupted."""
    compiler = os.path.join(tmp_path, "held-cc")
    with open(compiler, "w") as f:
        f.write('#!/bin/sh\nif [ -e "$HOLD" ]; then rm "$HOLD"; : > "$HOLD.held"; while :; do sleep 0.01; done; fi\n'
                'exec cc "$@"\n')
    os.chmod(compiler, stat.S_IRWXU)
    hold = os.path.join(tmp_path, "hold")
    k = start_c(CC=compiler, HOLD=hold)
    counter(k)
    count(k)
    open(hold, "w").close()
    cell = k.execute(COUNT, "count")
    wait_for_file(hold + ".held")
    if how == "signal":
        k.interrupt()
    else:
        k.interrupt_request()
    cell = k.finish(cell)
    assert cell.status == "error", f"{cell!r} printed {cell.stdout!r}"
    assert "interrupted" in cell.evalue
    assert count(k) == "2\n"
