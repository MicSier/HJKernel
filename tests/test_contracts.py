"""Contracts (HJ_REQUIRES, HJ_ENSURES in include/hj.h) and sweeps: a violation shows in the cell's table and
fails the cell, HJ_REQUIRES ends it; in a sweep a failed precondition skips the input and a failed postcondition
counts it as failed. Outside the kernel, without HJ_CONTRACTS, contracts compile to nothing. Tests that build
cells run once with tcc and once with cc."""
import os
import re
import subprocess

import pytest

from conftest import ROOT
from test_checks import table, tables

ISQRT = """//%name: isqrt
#include <hj.h>
#include <stdio.h>
int isqrt(int n)
{
    HJ_REQUIRES(n >= 0);
    int r = 0;
    while ((r + 1) * (r + 1) <= n) r++;
    HJ_ENSURES(r * r <= n && (r + 1) * (r + 1) > n);
    return r;
}"""
# Off by one at perfect squares: isqrt(9) is 2.
BROKEN = ISQRT.replace("while ((r + 1) * (r + 1) <= n)", "while ((r + 1) * (r + 1) < n)")
SWEEP = 'hj_sweep_begin();\nfor (int n = -10; n <= 1000; n++)\n    HJ_SWEEP("n = %d", n) isqrt(n);\nhj_sweep_end();'


def checks_table(cell):
    """The checks' table, beside the sweep's own item: its text/plain lines."""
    found = [t for t in tables(cell) if not t[2][0].startswith("sweep:")]
    assert len(found) == 1, f"{cell!r}"
    return found[0][2]


def sweep_item(cell):
    """The sweep's own item: its text/plain lines."""
    found = [m["content"]["data"]["text/plain"].splitlines() for m in cell.messages
             if m["msg_type"] == "display_data" and m["content"]["data"].get("text/plain", "").startswith("sweep:")]
    assert len(found) == 1, f"{cell!r}"
    return found[0]


@pytest.mark.posix
def test_kept_contracts_show_nothing(kernel):
    kernel.ok(ISQRT)
    cell = kernel.ok('printf("%d\\n", isqrt(1000));')
    assert cell.stdout == "31\n" and tables(cell) == []


@pytest.mark.linux
def test_a_failed_precondition_ends_the_cell(kernel):
    kernel.ok(ISQRT + "\nint calls = 0;")
    kernel.ok("calls = 5;")
    cell = kernel.fails('calls++;\nprintf("%d\\n", isqrt(-4));\nputs("not reached");')
    assert "SIGABRT" in cell.evalue and "not reached" not in cell.stdout
    lines, _ = table(cell)
    assert lines[0] == "failed: SIGABRT (Aborted) after 1 check (1 failed)"
    assert re.fullmatch(r"In\[\d+\]:6  FAILED  requires n >= 0", lines[1])  # the definition cell's In [n], line 6
    assert kernel.ok('printf("%d\\n", calls);').stdout == "5\n"  # back to before the cell


@pytest.mark.posix
def test_a_failed_postcondition_fails_the_cell_and_it_goes_on(kernel):
    kernel.ok(BROKEN)
    cell = kernel.fails('printf("%d\\n", isqrt(9));\nputs("goes on");')
    assert cell.stdout == "2\ngoes on\n"
    lines, _ = table(cell)
    assert "FAILED  ensures r * r <= n && (r + 1) * (r + 1) > n" in lines[1]


@pytest.mark.posix
def test_a_sweep_skips_inputs_that_break_a_precondition(kernel):
    kernel.ok(ISQRT)
    cell = kernel.ok(SWEEP)
    assert sweep_item(cell) == ["sweep: 1001 passed, 10 skipped, 0 failed"]
    assert checks_table(cell) == ["1 check passed", "     4  passed  sweep    1001 passed, 10 skipped, 0 failed"]


@pytest.mark.posix
def test_a_sweep_lists_the_inputs_that_break_a_postcondition(kernel):
    """Perfect squares 1 to 961 fail: 31 of them, of which the item lists 20."""
    kernel.ok(BROKEN)
    cell = kernel.fails(SWEEP)
    item = sweep_item(cell)
    assert item[0] == "sweep: 970 passed, 10 skipped, 31 failed"
    assert re.fullmatch(r"  n = 1: ensures r \* r <= n && \(r \+ 1\) \* \(r \+ 1\) > n \(In\[\d+\]:9\)", item[1])
    assert item[2].startswith("  n = 4: ") and item[20].startswith("  n = 400: ") and item[21] == "  ... and 11 more"
    html = next(m["content"]["data"]["text/html"] for m in cell.messages
                if m["msg_type"] == "display_data" and m["content"]["data"].get("text/plain", "").startswith("sweep:"))
    assert "<td><code>n = 1</code></td>" in html and "&amp;&amp;" in html
    assert checks_table(cell) == ["1 of 1 check failed", "     4  FAILED  sweep    970 passed, 10 skipped, 31 failed"]


@pytest.mark.posix
def test_contracts_in_an_application(compiler, tmp_path):
    """Without HJ_CONTRACTS a contract is not even evaluated; with it a failed precondition aborts."""
    if compiler != "cc":
        pytest.skip("one compiler is enough")
    src = tmp_path / "app.c"
    src.write_text('#define HJ_IMPLEMENTATION\n#include <hj.h>\nstatic int calls;\n'
                   'int main(void) { HJ_REQUIRES(++calls > 100); printf("calls %d\\n", calls); return 0; }\n')
    include = os.path.join(ROOT, "include")
    for flags, expect_abort in (([], False), (["-DHJ_CONTRACTS"], True)):
        exe = tmp_path / ("app" + "".join(flags))
        subprocess.run(["cc", *flags, f"-I{include}", str(src), "-o", str(exe), "-lm"], check=True)
        run = subprocess.run([str(exe)], cwd=tmp_path, capture_output=True, text=True)
        if expect_abort:
            assert run.returncode < 0 and "check failed: requires ++calls > 100" in run.stderr
        else:
            assert run.returncode == 0 and run.stdout == "calls 0\n"
