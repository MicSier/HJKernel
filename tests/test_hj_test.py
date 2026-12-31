"""tools/hj_test.py: a notebook passes when its test cells pass and its other cells give their stored outputs,
times aside."""
import os
import re
import subprocess
import sys

import nbformat
import pytest

from conftest import ROOT

md, code = nbformat.v4.new_markdown_cell, nbformat.v4.new_code_cell
F = "//%name: f\n#include <hj.h>\n#include <stdio.h>\nstatic int f(int x) { return 2 * x; }"


def stream(text, name="stdout"):
    return nbformat.v4.new_output("stream", name=name, text=text)


@pytest.fixture
def hj_test(kernel_spec, tmp_path):
    """hj_test(cells) writes a notebook of the cells and runs tools/hj_test.py on it."""
    def hj_test(cells):
        nb = nbformat.v4.new_notebook(cells=cells)
        nb.metadata["kernelspec"] = {"name": "hjtest", "display_name": "C (test)", "language": "c"}
        path = os.path.join(tmp_path, "notebook.ipynb")
        nbformat.write(nb, path)
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "hj_test.py"), path],
                           env=kernel_spec(), capture_output=True, text=True, timeout=600)
        # Its first line says which build ran the notebook; the tests here look at the rest.
        first, _, r.stdout = r.stdout.partition("\n")
        assert re.fullmatch(r"kernel ([0-9a-f]{12}(\+changes)? \(.+\)|unknown .*)", first), first
        return r
    return hj_test


@pytest.mark.posix
def test_a_notebook_passes(hj_test):
    r = hj_test([md("# A notebook"), code(F, execution_count=1),
                 code('printf("%d\\n", f(21));', execution_count=2, outputs=[stream("42\n")]),
                 code("//%test doubles of f\nHJ_CHECK_EQ(f(2), 4);")])
    assert r.returncode == 0 and r.stdout == "notebook.ipynb: 1 of 1 tests passed, 2 of 2 other cells as stored\n", r.stdout + r.stderr


@pytest.mark.posix
def test_a_failed_test_and_a_changed_output_fail(hj_test):
    r = hj_test([code(F, execution_count=1),
                 code('printf("%d\\n", f(21));', execution_count=2, outputs=[stream("41\n")]),
                 code("//%test doubles of f\nHJ_CHECK_EQ(f(2), 5);")])
    assert r.returncode == 1
    lines = r.stdout.splitlines()
    assert lines[0] == "notebook.ipynb: 0 of 1 tests passed, 1 of 2 other cells as stored"
    assert lines[1] == '  In [2] differs from its stored output: printf("%d\\n", f(21));'
    assert "    -41" in lines and "    +42" in lines
    assert "  In [3] test doubles of f: test doubles of f: 1 of 1 check failed" in lines


@pytest.mark.posix
def test_times_and_execution_counts_do_not_count(hj_test):
    r = hj_test([code(F, execution_count=7),
                 code('//%time\nputs("x");', execution_count=9, outputs=[stream("x\ntime: build 1.0 ms, load 0.1 ms, run 0.0 ms\n")])])
    assert r.returncode == 0, r.stdout + r.stderr


@pytest.mark.linux
def test_a_test_counts_as_its_table_was_last_drawn(hj_test):
    """The test passes where it stands; then a later cell takes the name s, the test runs again with that cell's
    code, and its table, redrawn in place, fails."""
    r = hj_test([code("#include <hj.h>\nint counter;"), code("//%name: s\ncounter = 1;"),
                 code("//%test one of s\n//%run\nHJ_CHECK_EQ(counter, 1);"), code("//%name: s\ncounter = 2;")])
    assert r.returncode == 1 and "0 of 1 tests passed" in r.stdout, r.stdout + r.stderr


@pytest.mark.posix
def test_without_stored_outputs_only_tests_count(hj_test):
    r = hj_test([code(F), code('printf("%d\\n", f(21));'), code("//%test doubles of f\nHJ_CHECK_EQ(f(2), 4);")])
    assert r.returncode == 0 and r.stdout == "notebook.ipynb: 1 of 1 tests passed, no stored outputs to compare\n"
