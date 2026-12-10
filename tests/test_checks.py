"""Checks and test cells: HJ_CHECK, HJ_CHECK_EQ and HJ_CHECK_NEAR in include/hj.h record each result, the C
kernel shows the cell's checks in a table under it, and a cell whose first line is "//%test <name>" is a test
cell. Tests that build cells run once with tcc and once with cc."""
import os
import subprocess
import time

import pytest

from test_display import build_program

HJ = "#include <hj.h>\n#include <math.h>\n#include <stdio.h>\n#include <string.h>"


def table(cell):
    """The checks' table under the cell, the last item shown: (its text/plain lines, its text/html)."""
    items = [m["content"]["data"] for m in cell.messages if m["msg_type"] == "display_data"]
    assert items, f"no table under {cell!r}"
    return items[-1]["text/plain"].splitlines(), items[-1]["text/html"]


@pytest.mark.posix
def test_a_test_cell_shows_its_checks(kernel):
    kernel.ok(HJ)
    cell = kernel.ok('//%test basics\nHJ_CHECK(1 + 1 == 2);\nHJ_CHECK_EQ(6 * 7, 42);\n'
                     'HJ_CHECK_EQ(strchr("abc", \'b\'), "bc");\nHJ_CHECK_NEAR(0.1 + 0.2, 0.3, 1e-12);')
    lines, html = table(cell)
    assert lines == ["test basics: 4 checks passed",
                     "     2  passed  1 + 1 == 2",
                     "     3  passed  6 * 7 == 42    42 == 42",
                     "     4  passed  strchr(\"abc\", 'b') == \"bc\"    \"bc\" == \"bc\"",
                     "     5  passed  |0.1 + 0.2 - 0.3| <= 1e-12    0.30000000000000004 and 0.3: difference 5.55e-17 <= 1e-12"]
    assert html.count("✓ passed") == 4 and "<b>test basics</b>: 4 checks passed</div>\n<table>" in html


@pytest.mark.posix
def test_a_failed_check_fails_the_cell_without_stopping_it(kernel):
    kernel.ok(HJ)
    cell = kernel.fails('//%test sums\nHJ_CHECK_EQ(2 + 2, 5);\nprintf("after\\n");\nHJ_CHECK(1);')
    assert cell.evalue == "test sums: 1 of 2 checks failed"
    assert cell.stdout == "after\n"
    lines, html = table(cell)
    assert lines == ["test sums: 1 of 2 checks failed", "     2  FAILED  2 + 2 == 5    4 != 5", "     4  passed  1"]
    assert "✗ failed" in html


@pytest.mark.linux
def test_a_crash_fails_the_test_and_rolls_back(kernel):
    kernel.ok(HJ + "\nint counter = 1;")
    cell = kernel.fails("//%test crash\ncounter = 5;\nHJ_CHECK(counter == 5);\nint *p = 0; *p = 1;")
    assert table(cell)[0] == ["test crash: failed: SIGSEGV (Segmentation fault) after 1 check", "     3  passed  counter == 5"]
    assert "SIGSEGV" in cell.evalue and "the workspace is as it was before the cell" in cell.evalue
    assert kernel.ok('printf("%d\\n", counter);').stdout == "1\n"
    cell = kernel.fails("//%test early\nHJ_CHECK(0);\nreturn 3;")
    assert table(cell)[0][0] == "test early: failed: exit code 3 after 1 check (1 failed)"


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
    kernel.ok(HJ + '\nunsigned crc = 0x352441c2u;\nconst char *quoted = "a\\"b\\n\\t\\x01", *none = 0;\n'
                   'char copy[] = "abc", long_text[300];')
    checks = "".join(f"HJ_CHECK_EQ({code});\n" for code, _, _ in EQUALITY)
    cell = kernel.fails(f'//%test equality\nmemset(long_text, \'y\', 299); long_text[299] = 0;\n{checks}')
    rows = table(cell)[0][1:]
    assert len(rows) == len(EQUALITY)
    for row, (code, passed, values) in zip(rows, EQUALITY):
        assert row.strip().split("  ", 2)[1:] == ["passed" if passed else "FAILED", f"{code.replace(', ', ' == ', 1)}    {values}"]
    assert cell.evalue == "test equality: 4 of 10 checks failed"


@pytest.mark.posix
def test_hj_check_near(kernel):
    kernel.ok(HJ)
    cell = kernel.fails("//%test near\nHJ_CHECK_NEAR(1.0 / 3, 0.333, 1e-3);\nHJ_CHECK_NEAR(1.0 / 3, 0.333, 1e-4);\n"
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
    assert not [m for m in kernel.ok('printf("x\\n");').messages if m["msg_type"] == "display_data"]


@pytest.mark.posix
def test_what_makes_a_test_cell(kernel):
    kernel.ok(HJ)
    assert kernel.fails("//%test\nHJ_CHECK(1);").evalue == "a test cell needs a name: //%test <name>"
    # after blank lines too; a statement cell even when its code would do at file scope, so x is local
    assert table(kernel.ok("\n\n  //%test   spaced name  \nint x = 1; (void)x;"))[0] == ["test spaced name: passed, with no checks"]
    assert kernel.fails('printf("%d\\n", x);').status == "error"
    lines, html = table(kernel.ok("//%test <&>\nHJ_CHECK(1 < 2 && 2 > 1);"))
    assert lines[0] == "test <&>: 1 check passed" and "<b>test &lt;&amp;&gt;</b>" in html and "1 &lt; 2 &amp;&amp; 2 &gt; 1" in html


@pytest.mark.posix
def test_many_checks_and_items_between_them(kernel):
    """Checks are not answered, so many are cheap; items between them still come in order. The table shows
    the first 100 checks and every failed one after them."""
    kernel.ok(HJ)
    start = time.monotonic()
    cell = kernel.fails('//%test loop\nhj_text("first");\nfor (int i = 0; i < 20000; i++) HJ_CHECK(i != 15000);\n'
                        'hj_text("last");')
    assert time.monotonic() - start < 20
    texts = [m["content"]["data"]["text/plain"] for m in cell.messages if m["msg_type"] == "display_data"]
    assert texts[:2] == ["first", "last"]
    lines = texts[2].splitlines()
    assert lines[0] == "test loop: 1 of 20000 checks failed" and len(lines) == 103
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
