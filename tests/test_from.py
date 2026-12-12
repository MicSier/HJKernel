"""Starting states and repeated runs: "//%from: <cell>" runs a statement cell in a copy of the state after the
named statement cell last ran (or, for a definition cell, of the definitions alone), and "//%repeat: <n>" runs it
n times, each from the same state, printing the run times. Such a cell keeps nothing: the session's state is as
before it. Tests that build cells run once with tcc and once with cc."""
import re

import pytest

from test_checks import table

HJ = "#include <hj.h>\n#include <stdio.h>\n#include <stdlib.h>"
TIMES = r"min [0-9.]+ ms, median [0-9.]+ ms, max [0-9.]+ ms"


@pytest.mark.linux
def test_from_starts_every_run_from_the_named_cells_state(kernel):
    kernel.ok(HJ + "\nint counter = 0;")
    kernel.ok("//%name: setup\ncounter = 10;", "setup")
    kernel.ok("counter = 500;")  # the session goes on
    for _ in range(2):  # the same state every time, and nothing kept
        assert kernel.ok('//%from: setup\ncounter++; printf("%d\\n", counter);').stdout == "11\n"
    assert kernel.ok('printf("%d\\n", counter);').stdout == "500\n"
    kernel.ok("//%name: setup\ncounter = 20;", "setup")  # running the named cell again keeps its new state
    assert kernel.ok('//%from: setup\nprintf("%d\\n", counter);').stdout == "20\n"


@pytest.mark.linux
def test_from_a_definition_starts_from_the_definitions_alone(kernel):
    kernel.ok("//%name: defs\n" + HJ + "\nint counter = 3;")
    kernel.ok("counter = 500;")
    assert kernel.ok('//%from: defs\nprintf("%d\\n", counter);').stdout == "3\n"


@pytest.mark.linux
def test_repeat_runs_from_one_state_and_shows_the_first_run(kernel):
    """Output, items and checks come from the first run only; the line after gives the run times."""
    kernel.ok(HJ + "\nint counter = 0;")
    kernel.ok("counter = 7;")
    cell = kernel.ok('//%repeat: 5\ncounter++; printf("%d\\n", counter);\nhj_text("item");\nHJ_CHECK(counter == 8);')
    first, times = cell.stdout.splitlines()
    assert first == "8" and re.fullmatch(r"repeat: 5 runs from the current state: " + TIMES, times)
    assert sum(m["msg_type"] == "display_data" and "text/html" not in m["content"]["data"] for m in cell.messages) == 1
    assert table(cell)[0][0] == "1 check passed"
    assert kernel.ok('printf("%d\\n", counter);').stdout == "7\n"
    kernel.ok("//%name: seven\ncounter = 70;", "seven")
    cell = kernel.ok("//%from: seven\n//%repeat: 3\ncounter++;")
    assert re.fullmatch(r"repeat: 3 runs from seven: " + TIMES + "\n", cell.stdout)


@pytest.mark.linux
def test_a_crash_in_a_copy_leaves_the_session_alone(kernel):
    kernel.ok(HJ + "\nint counter = 0;")
    kernel.ok("counter = 7;")
    cell = kernel.fails("//%repeat: 3\ncounter++;\nint *p = 0; *p = 1;")
    assert "SIGSEGV" in cell.evalue
    assert kernel.ok('printf("%d\\n", counter);').stdout == "7\n"


@pytest.mark.posix
def test_mistakes(kernel):
    kernel.ok(HJ + "\nint counter = 0;")
    assert kernel.fails("//%from: nobody\ncounter++;").evalue == \
        "//%from: names a cell with a line //%name: <name>, and no cell is named nobody"
    for count in ("0", "x", "100001", "3x"):
        assert kernel.fails(f"//%repeat: {count}\ncounter++;").evalue == "//%repeat: takes a count from 1 to 100000"
    kernel.fails("//%name: broken\nint *p = 0; *p = 1;", "broken")  # crashed: no state kept
    assert kernel.fails("//%from: broken\ncounter++;").evalue.startswith("broken has not run since the host started")
