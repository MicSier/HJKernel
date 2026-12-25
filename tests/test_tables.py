"""Result tables (hj_table_new, hj_table_add, hj_table_show in include/hj.h): one item with aligned text and an
HTML table, columns of numbers aligned right. Tests that build cells run once with tcc and once with cc."""
import os
import subprocess

import pytest

from conftest import ROOT

HJ = "#include <hj.h>\n#include <stdio.h>"


def items(cell):
    return [m["content"]["data"] for m in cell.messages if m["msg_type"] == "display_data"]


@pytest.mark.posix
def test_a_table_shows_as_text_and_html(kernel):
    kernel.ok(HJ)
    cell = kernel.ok('hj_table *t = hj_table_new("x\\tsquare\\tnote");\n'
                     'for (int x = 1; x <= 3; x++) hj_table_add(t, "%d\\t%d\\t%s", x, x * x, x == 2 ? "<even> & μ" : "");\n'
                     'hj_table_show(t);')
    [data] = items(cell)
    assert data["text/plain"].splitlines() == [
        "x  square  note",
        "-  ------  ----------",
        "1       1",
        "2       4  <even> & μ",
        "3       9",
    ]
    html = data["text/html"]
    assert html.startswith('<table><tr><th style="text-align: right">x</th>')
    assert '<td style="text-align: right">4</td><td style="text-align: left">&lt;even&gt; &amp; μ</td>' in html


@pytest.mark.posix
def test_tables_with_no_rows_short_rows_and_many_rows(kernel):
    kernel.ok(HJ)
    [data] = items(kernel.ok('hj_table_show(hj_table_new("a\\tb"));'))
    assert data["text/plain"].splitlines() == ["a  b", "-  -"]
    [data] = items(kernel.ok('hj_table *t = hj_table_new("a\\tb\\tc");\nhj_table_add(t, "%s", "word");\n'
                             'hj_table_add(t, "1\\t2\\t3\\t4");\nhj_table_show(t);', "table"))
    assert data["text/plain"].splitlines() == ["a     b  c", "----  -  -  -", "word", "1     2  3  4"]  # a 4th column, unnamed
    [data] = items(kernel.ok('hj_table *t = hj_table_new("i");\nfor (int i = 0; i < 5000; i++) hj_table_add(t, "%d", i);\n'
                             'hj_table_show(t);', "table"))  # the same cell, edited
    assert len(data["text/plain"].splitlines()) == 5002 and data["text/plain"].endswith("\n4999") and data["text/plain"].startswith("   i\n----\n   0\n")


@pytest.mark.posix
def test_a_table_in_an_application_prints_its_text(compiler, tmp_path):
    if compiler != "cc":
        pytest.skip("one compiler is enough")
    src = tmp_path / "app.c"
    src.write_text('#define HJ_IMPLEMENTATION\n#include <hj.h>\nint main(void) {\n'
                   '    hj_table *t = hj_table_new("n\\tn!");\n'
                   '    long f = 1;\n    for (int n = 1; n <= 12; n += 11) { f = n == 1 ? 1 : 479001600; hj_table_add(t, "%d\\t%ld", n, f); }\n'
                   '    hj_table_show(t);\n    return 0;\n}\n')
    exe = tmp_path / "app"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", f"-I{os.path.join(ROOT, 'include')}", str(src),
                    "-o", str(exe), "-lm"], check=True)
    env = {k: v for k, v in os.environ.items() if k != "HJ_DISPLAY"}
    run = subprocess.run([str(exe)], cwd=tmp_path, env=env, capture_output=True, text=True, check=True)
    assert run.stdout == " n         n!\n--  ---------\n 1          1\n12  479001600\n"
