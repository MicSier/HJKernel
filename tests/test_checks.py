"""Checks and test cells: HJ_CHECK, HJ_CHECK_EQ and HJ_CHECK_NEAR in include/hj.h record each result, and the C
kernel shows a cell's checks in a table under it. A test cell, "//%test <name> of <cell>", tests the definition
or statement cell named <cell> ("//%name: <cell>"): it starts from the definitions with their globals as
initialized, keeps nothing, and runs again, redrawing its table, whenever that cell runs. A test of a statement
cell runs that cell's code where its line "//%run" stands, or first. Tests that build cells run once with tcc
and once with cc."""
import os
import subprocess
import time

import pytest

from test_display import build_program

HJ = "#include <hj.h>\n#include <math.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>"
BASE = "//%name: base\n" + HJ  # a definition cell for tests to name


def tables(cell):
    """The checks' tables in the cell's messages: (message type, display id, text/plain lines, text/html)."""
    return [(m["msg_type"], m["content"].get("transient", {}).get("display_id"), m["content"]["data"]["text/plain"].splitlines(),
             m["content"]["data"].get("text/html", "")) for m in cell.messages
            if m["msg_type"] in ("display_data", "update_display_data") and "text/html" in m["content"]["data"]]


def table(cell):
    """The table under the cell: (its text/plain lines, its text/html)."""
    found = tables(cell)
    assert len(found) == 1 and found[0][0] == "display_data", f"{cell!r} showed {found}"
    return found[0][2], found[0][3]


@pytest.mark.posix
def test_a_test_cell_shows_its_checks(kernel):
    kernel.ok(BASE)
    cell = kernel.ok('//%test basics of base\nHJ_CHECK(1 + 1 == 2);\nHJ_CHECK_EQ(6 * 7, 42);\n'
                     'HJ_CHECK_EQ(strchr("abc", \'b\'), "bc");\nHJ_CHECK_NEAR(0.1 + 0.2, 0.3, 1e-12);')
    lines, html = table(cell)
    assert lines == ["test basics of base: 4 checks passed",
                     "     2  passed  1 + 1 == 2",
                     "     3  passed  6 * 7 == 42    42 == 42",
                     "     4  passed  strchr(\"abc\", 'b') == \"bc\"    \"bc\" == \"bc\"",
                     "     5  passed  |0.1 + 0.2 - 0.3| <= 1e-12    0.30000000000000004 and 0.3: difference 5.55e-17 <= 1e-12"]
    assert html.count("✓ passed") == 4 and "<b>test basics of base</b>: 4 checks passed</div>\n<table>" in html


@pytest.mark.posix
def test_a_failed_check_fails_the_cell_without_stopping_it(kernel):
    kernel.ok(BASE)
    cell = kernel.fails('//%test sums of base\nHJ_CHECK_EQ(2 + 2, 5);\nprintf("after\\n");\nHJ_CHECK(1);')
    assert cell.evalue == "test sums of base: 1 of 2 checks failed"
    assert cell.stdout == "after\n"
    lines, html = table(cell)
    assert lines == ["test sums of base: 1 of 2 checks failed", "     2  FAILED  2 + 2 == 5    4 != 5", "     4  passed  1"]
    assert "✗ failed" in html


@pytest.mark.linux
def test_a_test_starts_from_the_definitions_and_keeps_nothing(kernel):
    """Its globals are as initialized, whatever statement cells did, and nothing it does stays: not when it
    passes, fails, returns early, calls exit() or crashes."""
    kernel.ok(BASE + "\nint counter = 1;")
    kernel.ok("counter = 7;")
    cell = kernel.ok("//%test fresh of base\nHJ_CHECK_EQ(counter, 1);\ncounter = 100;")
    assert table(cell)[0][1] == "     2  passed  counter == 1    1 == 1"
    cell = kernel.fails("//%test failing of base\ncounter = 100;\nHJ_CHECK(0);")
    cell = kernel.fails("//%test early of base\ncounter = 100;\nHJ_CHECK(0);\nreturn 3;")
    assert table(cell)[0][0] == "test early of base: failed: exit code 3 after 1 check (1 failed)"
    cell = kernel.fails("//%test leaving of base\ncounter = 100;\nexit(4);")
    assert table(cell)[0] == ["test leaving of base: failed: exit(4)"]
    cell = kernel.fails("//%test crash of base\ncounter = 100;\nHJ_CHECK(counter == 100);\nint *p = 0; *p = 1;")
    assert table(cell)[0] == ["test crash of base: failed: SIGSEGV (Segmentation fault) after 1 check",
                              "     3  passed  counter == 100"]
    assert "SIGSEGV" in cell.evalue
    assert kernel.ok('printf("%d\\n", counter);').stdout == "7\n"
    # tests take no checkpoints: undo goes back over the two statement cells only
    assert kernel.ok("//%undo").stdout == 'undo: back to before `printf("%d\\n", counter);` (1 more possible)\n'
    assert kernel.ok("//%undo").stdout == "undo: back to before `counter = 7;` (0 more possible)\n"


@pytest.mark.posix
def test_running_the_named_cell_runs_its_tests_again(kernel):
    """Each test redraws its own table (update_display_data with the id of the table its run showed); the
    named cell itself shows nothing of them."""
    kernel.ok("//%name: f\n#include <hj.h>\nint f(void) { return 1; }", "def")
    first = kernel.ok("//%test one of f\nHJ_CHECK_EQ(f(), 1);", "t1")
    second = kernel.ok("//%test two of f\nHJ_CHECK(f() > 0);", "t2")
    kernel.ok("//%name: other\nint g;", "other")
    (_, id1, _, _), = tables(first)
    (_, id2, _, _), = tables(second)
    assert id1 and id2 and id1 != id2
    again = kernel.ok("//%name: f\n#include <hj.h>\nint f(void) { return 2; }", "def")
    assert again.status == "ok" and again.stdout == ""
    assert [(kind, i, lines[0]) for kind, i, lines, _ in tables(again)] == [
        ("update_display_data", id1, "test one of f: 1 of 1 check failed"),
        ("update_display_data", id2, "test two of f: 1 check passed")]
    assert tables(again)[0][2][1] == "     2  FAILED  f() == 1    2 != 1"
    assert tables(kernel.ok("//%name: other\nint g;", "other")) == []  # tests of another cell
    # running a test cell again shows a new table; a cell that is no longer a test is not run again
    rerun = kernel.ok("//%test one of f\nHJ_CHECK_EQ(f(), 2);", "t1")
    (kind, id3, _, _), = tables(rerun)
    assert kind == "display_data" and id3 not in (id1, id2)
    kernel.ok('printf("plain\\n");', "t2")
    assert [(kind, i) for kind, i, _, _ in tables(kernel.ok("//%name: f\n#include <hj.h>\nint f(void) { return 2; }", "def"))] == \
        [("update_display_data", id3)]
    # a test that no longer builds or loads says so in its table
    gone = tables(kernel.ok("//%name: f\nint h;", "def"))
    assert len(gone) == 1 and gone[0][2][0].startswith("test one of f: failed: ")


@pytest.mark.posix
def test_names(kernel):
    kernel.ok("//%name: f\n#include <hj.h>\nint a;", "first")
    test = kernel.ok("//%test t of f\nHJ_CHECK(1);", "t")
    taken = kernel.ok("//%name: f\n#include <hj.h>\nint b;", "second")
    assert taken.stderr == "note: //%name: f names this cell now, no longer the one it named\n"
    assert [kind for kind, _, _, _ in tables(taken)] == ["update_display_data"]  # its tests follow the name
    assert tables(kernel.ok("//%name: f2\nint a;", "first")) == []
    assert tables(test)
    assert kernel.fails("//%name: two words\nint c;").evalue == "a //%name: line needs a name of letters, digits, _ and -"
    assert kernel.fails("//%name: s\nint main(void) { return 0; }").evalue == \
        "a //%name: line belongs in a definition or statement cell"
    assert kernel.fails("//%test t of f\n//%name: s\nHJ_CHECK(1);").evalue == \
        "a //%name: line belongs in a definition or statement cell"


@pytest.mark.linux
def test_a_test_of_a_statement_cell_runs_it_between_setup_and_checks(kernel):
    """The named cell's code runs where the test's line //%run stands, in a fresh state: the lines before set
    up, the lines after check and see the cell's locals. Without //%run the cell runs first. Running the named
    cell again runs its tests with its new code; compiler messages name the tested cell's lines."""
    kernel.ok(BASE + "\nint total = 0;")
    kernel.ok("total = 1000;")  # the session's state, which tests do not see
    kernel.ok("//%name: add\nint before = total;\ntotal += 5;", "add")
    cell = kernel.ok("//%test adds of add\ntotal = 10;\n//%run\nHJ_CHECK_EQ(before, 10);\nHJ_CHECK_EQ(total, 15);", "t1")
    assert table(cell)[0][0] == "test adds of add: 2 checks passed"
    cell = kernel.ok("//%test alone of add\nHJ_CHECK_EQ(total, 5);", "t2")
    assert table(cell)[0][0] == "test alone of add: 1 check passed"
    again = kernel.ok("//%name: add\nint before = total;\ntotal += 6;", "add")
    assert [lines[0] for _, _, lines, _ in tables(again)] == \
        ["test adds of add: 1 of 2 checks failed", "test alone of add: 1 of 1 check failed"]
    assert kernel.ok('printf("%d\\n", total);').stdout == "1011\n"  # the named cell ran in the session twice
    clash = kernel.fails("//%test clash of add\nint before = 1;\n//%run\nHJ_CHECK(1);", "t3")
    assert "add:2:5: error: redefinition of" in clash.evalue and "cell:2:5" in clash.evalue


@pytest.mark.posix
def test_what_makes_a_test_cell(kernel):
    kernel.ok(BASE)
    usage = "a test cell names itself and the cell it tests: //%test <name> of <cell>"
    assert kernel.fails("//%test\nHJ_CHECK(1);").evalue == usage
    assert kernel.fails("//%test lonely\nHJ_CHECK(1);").evalue == usage
    assert kernel.fails("//%test t of nobody\nHJ_CHECK(1);").evalue == \
        "no cell is named nobody: a definition or statement cell takes that name with a line //%name: nobody"
    # after blank lines too; the last " of " separates; a statement cell even when its code would do at
    # file scope, so x is local
    assert table(kernel.ok("\n\n  //%test   one of two of base  \nint x = 1; (void)x;"))[0] == \
        ["test one of two of base: passed, with no checks"]
    assert kernel.fails('printf("%d\\n", x);').status == "error"
    lines, html = table(kernel.ok("//%test <&> of base\nHJ_CHECK(1 < 2 && 2 > 1);"))
    assert lines[0] == "test <&> of base: 1 check passed" and "<b>test &lt;&amp;&gt; of base</b>" in html
    assert "1 &lt; 2 &amp;&amp; 2 &gt; 1" in html


@pytest.mark.posix
def test_an_interrupted_test(kernel):
    kernel.ok(BASE)
    cell = kernel.execute('//%test loop of base\nHJ_CHECK(1);\nputs("looping");\nwhile (1) {}')
    kernel.wait_for(cell, "looping\n")
    kernel.interrupt_request()
    cell = kernel.finish(cell)
    assert cell.status == "error" and "SIGINT" in cell.evalue
    assert table(cell)[0][0] == "test loop of base: failed: SIGINT (Interrupt) after 1 check"
    assert kernel.ok('puts("still here");').stdout == "still here\n"


# (code, passed, the values the table shows)
EQUALITY = [
    ("1, 1.0", True, "1 == 1"),
    ("-1, 0xffffffffu", False, "-1 != 4294967295 (0xffffffff)"),
    ("crc, 891568578", True, "891568578 (0x352441c2) == 891568578"),
    ("(char)65, 'A'", True, "65 == 65"),
    ("0.1 + 0.2, 0.3", False, "0.30000000000000004 != 0.3"),
    ('quoted, "a\\"b\\n\\t\\x01"', True, '"a\\"b\\n\\t\\x01" == "a\\"b\\n\\t\\x01"'),
    ('copy, "abc"', True, '"abc" == "abc"'),
    ('none, "abc"', False, 'NULL != "abc"'),
    ("none, NULL", True, "NULL == NULL"),
    ('long_text, "x"', False, '"' + "y" * 200 + '"... != "x"'),
]


@pytest.mark.posix
def test_hj_check_eq_compares_and_shows_values_by_type(kernel):
    """Numbers by value, strings by content, pointers by address."""
    kernel.ok(BASE + '\nunsigned crc = 0x352441c2u;\nconst char *quoted = "a\\"b\\n\\t\\x01", *none = 0;\n'
                     'char copy[] = "abc", long_text[300];')
    checks = "".join(f"HJ_CHECK_EQ({code});\n" for code, _, _ in EQUALITY)
    cell = kernel.fails(f"//%test equality of base\nmemset(long_text, 'y', 299); long_text[299] = 0;\n{checks}")
    rows = table(cell)[0][1:]
    assert len(rows) == len(EQUALITY)
    for row, (code, passed, values) in zip(rows, EQUALITY):
        assert row.strip().split("  ", 2)[1:] == ["passed" if passed else "FAILED", f"{code.replace(', ', ' == ', 1)}    {values}"]
    assert cell.evalue == "test equality of base: 4 of 10 checks failed"


@pytest.mark.posix
def test_hj_check_near(kernel):
    kernel.ok(BASE)
    cell = kernel.fails("//%test near of base\nHJ_CHECK_NEAR(1.0 / 3, 0.333, 1e-3);\nHJ_CHECK_NEAR(1.0 / 3, 0.333, 1e-4);\n"
                        "HJ_CHECK_NEAR(NAN, NAN, 1.0);\nHJ_CHECK_NEAR(2, 2, 0);")
    assert table(cell)[0][1:] == [
        "     2  passed  |1.0 / 3 - 0.333| <= 1e-3    0.3333333333333333 and 0.333: difference 0.000333 <= 0.001",
        "     3  FAILED  |1.0 / 3 - 0.333| <= 1e-4    0.3333333333333333 and 0.333: difference 0.000333 > 0.0001",
        "     4  FAILED  |NAN - NAN| <= 1.0    nan and nan: difference nan > 1",
        "     5  passed  |2 - 2| <= 0    2 and 2: difference 0 <= 0"]


@pytest.mark.posix
def test_checks_in_any_statement_cell(kernel):
    """A statement cell that makes checks shows them too, without a name; one that makes none shows nothing."""
    kernel.ok(HJ)
    assert table(kernel.ok("HJ_CHECK(2 > 1);"))[0] == ["1 check passed", "     1  passed  2 > 1"]
    assert kernel.fails("HJ_CHECK(2 < 1);").evalue == "1 of 1 check failed"
    assert table(kernel.ok("//%testing\nHJ_CHECK(1);"))[0][0] == "1 check passed"  # not "//%test"
    assert tables(kernel.ok('printf("x\\n");')) == []


@pytest.mark.posix
def test_many_checks_and_items_between_them(kernel):
    """Checks are not answered, so many are cheap; items between them still come in order. The table shows
    the first 100 checks and every failed one after them."""
    kernel.ok(BASE)
    start = time.monotonic()
    cell = kernel.fails('//%test loop of base\nhj_text("first");\nfor (int i = 0; i < 20000; i++) HJ_CHECK(i != 15000);\n'
                        'hj_text("last");')
    assert time.monotonic() - start < 20
    texts = [m["content"]["data"]["text/plain"] for m in cell.messages if m["msg_type"] == "display_data"]
    assert texts[:2] == ["first", "last"]
    lines = texts[2].splitlines()
    assert lines[0] == "test loop of base: 1 of 20000 checks failed" and len(lines) == 103
    assert lines[1] == lines[100] == "     3  passed  i != 15000"
    assert lines[101:] == ["     3  FAILED  i != 15000", "        and 19899 more checks, 0 failed"]


@pytest.mark.parametrize("compiler", ["cc", "tcc"])
def test_checks_in_an_application(compiler, tmp_path):
    """Outside the kernel a failed check prints its file, line and values to stderr; one that passes, nothing."""
    exe = build_program(tmp_path, 'HJ_CHECK_EQ(2 + 2, 4);\nHJ_CHECK_EQ(2 + 2, 5);\nHJ_CHECK(0 > 1);\n'
                                  'printf("%d\\n", HJ_CHECK_NEAR(1.0, 1.5, 0.1));', compiler,
                        [] if compiler == "tcc" else ["-std=c11", "-Wall", "-Wextra", "-Werror"])
    env = {k: v for k, v in os.environ.items() if k != "HJ_DISPLAY"}
    run = subprocess.run([exe], cwd=tmp_path, env=env, capture_output=True, text=True, check=True)
    source = os.path.join(tmp_path, "show.c")
    assert run.stdout == "0\n"
    assert run.stderr == (f"{source}:5: check failed: 2 + 2 == 5: 4 != 5\n{source}:6: check failed: 0 > 1\n"
                          f"{source}:7: check failed: |1.0 - 1.5| <= 0.1: 1 and 1.5: difference 0.5 > 0.1\n")
