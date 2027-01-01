"""hj sync: a notebook's program does what the notebook does when the kernel restarts and runs all its cells."""
import json
import os
import re
import shlex
import subprocess

import nbformat
import pytest

from conftest import BUILD, CKERNEL, ROOT
from test_notebooks import RG

pytestmark = pytest.mark.linux
HJ = os.path.join(BUILD, "hj")
EXAMPLES = os.path.join(ROOT, "examples")


def notebook(path, *cells):
    """Writes a notebook; a cell is its code, or (type, text)."""
    nb = nbformat.v4.new_notebook()
    for cell in cells:
        kind, text = cell if isinstance(cell, tuple) else ("code", cell)
        nb.cells.append(getattr(nbformat.v4, f"new_{kind}_cell")(text))
    nbformat.write(nb, path)
    return path


def sync(path, compiler="cc"):
    return subprocess.run([HJ, "sync", str(path)], capture_output=True, text=True, env={**os.environ, "CC": compiler})


def program(path, compiler="cc", cwd=None):
    """Converts the notebook, compiles the program with the command hj prints, runs it in cwd, and returns what it printed."""
    r = sync(path, compiler)
    assert r.returncode == 0, r.stderr
    command, folder = r.stdout.splitlines()[-1], os.path.dirname(path)
    subprocess.run(command, shell=True, cwd=folder, check=True)
    exe = os.path.join(folder, shlex.split(command)[-1])
    return subprocess.run([exe], cwd=cwd or folder, capture_output=True, text=True, timeout=300)


@pytest.fixture
def clean_run(start, compiler, monkeypatch):
    """What all cells print in a new kernel, without those that are not in the program."""
    def clean_run(path):
        folder = os.path.dirname(path)
        with open(str(path).replace(".ipynb", ".c")) as f:
            left_out = re.findall(r"^//%% (\d+) \[kernel\]", f.read(), re.M)
        monkeypatch.chdir(folder)
        kernel, out, items = start([CKERNEL], CC=compiler), "", 0
        for i, c in enumerate(nbformat.read(path, as_version=4).cells):
            if c.cell_type != "code":
                continue
            cell = kernel.finish(kernel.execute(c.source, f"c{i}"))
            if str(i + 1) not in left_out:
                out += re.sub(r"^time: build .*\n", "", cell.stdout, flags=re.M)
                items += sum(m["msg_type"] == "display_data" for m in cell.messages)
        return out, items
    return clean_run


STDIO = "#include <stdio.h>\n#include <stdlib.h>"

SAME = {
    "state from cell to cell": ("int total; void add(int n) { total += n; }", "add(2);", "add(3);\nint twice = 2 * total;", 'printf("%d %d\\n", total, twice);'),
    "globals without an initializer are 0": (
        'int n; for (int i = 0; i < 3; i++) n++;\nprintf("%d\\n", n);', "double a[3], *p, x = 1, y, b[2][2];", "struct S { int i; char c[4]; };\nstruct S s;",
        'printf("%g %d %g %g %g %d %d\\n", a[2], p == NULL, x, y, b[1][1], s.i, s.c[3]);'),
    "a big array": ("double grid[3000][1000];", 'grid[2999][999] = 1; printf("%g\\n", grid[2999][999] + grid[0][0]);'),
    "names of one cell": ('const int k = 1; printf("%d\\n", k);', 'const int k = 2; printf("%d\\n", k);', 'int v[] = {1, 2}; printf("%zu\\n", sizeof v);',
                          'static long v = 7; printf("%ld\\n", v);'),
    "a name of one cell that hides a function": ("int step(void) { return 5; }", 'const int step = 1; printf("%d\\n", step);', 'printf("%d\\n", step());'),
    "a name of one cell that is a later function's": ('const int f = 1; printf("%d\\n", f);', "int f(void) { return 2; }", 'printf("%d\\n", f());'),
    "shadowing in braces": ("int a = 1;", '{ int a = 2; printf("%d\\n", a); }\nprintf("%d\\n", a);'),
    "macros": ('#define N 3\nint v[N]; printf("%zu\\n", sizeof v / sizeof *v);', 'printf("%d\\n", N);', '#define ONLY 4\nprintf("%d\\n", ONLY);',
               '#undef ONLY\n#define ONLY 5\nprintf("%d\\n", ONLY);'),
    "a definition after statements": ("int a = 4;", 'printf("%d\\n", a);', "int square(int x) { return x * x; }", 'printf("%d\\n", square(a));'),
    "statics in functions": ("int next(void) { static int n; return ++n; }", "next(); next();", 'printf("%d\\n", next());'),
    "a return in the last cell": ("int a = 1;", 'printf("%d\\n", a); if (a) return 0; printf("no\\n");'),
    "text": ('printf("zażółć 😀 \\\\ %%\\n");', ("markdown", "# A *title* \\\nand more\n"), 'puts("//%% 3");\n//%% not a marker\n//%%% nor this'),
    "cells for the kernel": ("int a = 1;", "//%whos", "//%name: double\na *= 2;", "//%test t of double\nHJ_CHECK(1);", '//%from: double\nprintf("copy");', 'printf("%d\\n", a);',
                             'printf("%d\\n", undeclared);', 'int main(void) { puts("program"); }', "", ("raw", "raw"), "//%time\na++;", 'printf("%d\\n", a);'),
}


@pytest.mark.parametrize("name", SAME)
def test_the_program_prints_what_the_cells_print(name, tmp_path, clean_run, compiler):
    path = notebook(tmp_path / "n.ipynb", STDIO, *SAME[name])
    r = program(path, compiler)
    assert (r.stdout, r.returncode) == (clean_run(path)[0], 0) and r.stdout


@pytest.mark.parametrize("cells, why", [
    (("int a = 1;", "if (a) return 0;", "a = 2;"), "cell 3: its return ends the cell in the notebook"),
    (("int a = 1;", "//%undo"), "cell 3: //%undo takes back"),
    (("int a; const int k = 1; a = k;", "int b; const int k = 2; b = k;"), "cell 2 keeps k to itself"),
    (("for (int size = 0; size < 2; size++) puts(\"\");", "#define size 4"), "cell 2 uses size, which a later cell defines as a macro"),
    (("#define M 3\nputs(\"\");", "int M;\nM = 2;"), "cell 2 defines the macro M for itself"),
    (("//%use: nothing_like_it\nint a;",), "cell 2: //%use: nothing_like_it"),
])
def test_it_refuses_what_a_program_would_do_differently(tmp_path, cells, why):
    path = notebook(tmp_path / "n.ipynb", STDIO, *cells)
    r = sync(path)
    assert r.returncode == 1 and why in r.stderr and not (tmp_path / "n.c").exists()


def test_the_file(tmp_path):
    """Definitions first, statement cells in main() as written, each under a marker with its place and id."""
    path = notebook(tmp_path / "my file.ipynb", ("markdown", "# Title\n\ntext"), "int f(void) { return 1; }", ("markdown", "about g"), "int g = f(), h;\n  h = g;",
                    "double d(void) { return 2; }", "h++;")
    ids = [c.id for c in nbformat.read(path, as_version=4).cells]
    r = sync(path)
    assert r.returncode == 0, r.stderr
    lines = (tmp_path / "my file.c").read_text().split("\n")
    assert re.fullmatch(r"//%hj: 1 [0-9a-f]{16}", lines[0]) and lines[3] == "//     cc 'my file.c' -lm -o 'my file'"
    assert "\n".join(lines[5:]) == f"""//%% 1 [markdown] id={ids[0]}
// # Title
//
// text

//%% 2 id={ids[1]}
int f(void) {{ return 1; }}

//%% 5 id={ids[4]}
double d(void) {{ return 2; }}

#ifndef HJ_NO_MAIN
int main(void)
{{
//%% 3 [markdown] id={ids[2]}
// about g

//%% 4 id={ids[3]}
int g = f(), h = {{0}}/*hj*/;
  h = g;

//%% 6 id={ids[5]}
h++;

return 0;
}}
#endif
"""


def test_it_overwrites_only_its_own_unedited_file(tmp_path):
    path, c = notebook(tmp_path / "n.ipynb", "int a;"), tmp_path / "n.c"
    assert sync(path).returncode == 0 and "unchanged" in sync(path).stdout
    notebook(path, "int b;")
    assert sync(path).returncode == 0 and "int b;" in c.read_text()
    c.write_text(c.read_text().replace("int b;", "int mine;"))
    r = sync(path)
    assert r.returncode == 1 and "was edited" in r.stderr and "int mine;" in c.read_text()
    c.write_text("int main(void) { return 0; }\n")
    r = sync(path)
    assert r.returncode == 1 and "is not from hj sync" in r.stderr and c.read_text().startswith("int main")


@pytest.mark.parametrize("text", ["", "{", "[]", '{"cells": [}', '{"cells": [{"source": ["a]}]}', '{"cells": [{"source": "\\u12"}]}', "{}", '{"cells": ' + "[" * 5000])
def test_files_that_are_not_notebooks(tmp_path, text):
    (tmp_path / "n.ipynb").write_text(text)
    r = sync(tmp_path / "n.ipynb")
    assert r.returncode == 1 and "is not a notebook" in r.stderr


def test_sources_as_one_string_and_cells_without_ids(tmp_path):
    (tmp_path / "n.ipynb").write_text(json.dumps({"nbformat": 4, "cells": [
        {"cell_type": "code", "source": "#include <stdio.h>", "metadata": {"a": [1, {"b": None}], "c": -1.5e3}},
        {"source": 'puts("\u00e9\U0001f600");', "cell_type": "code"}]}))
    assert program(tmp_path / "n.ipynb").stdout == "\u00e9\U0001f600\n"


@pytest.mark.parametrize("name", ["animation", "display", "hello_c", "plots", "testing", "watch", "rsrg_ising"])
def test_notebooks_as_programs(name, tmp_path, clean_run, typed, compiler):
    """The examples and RG's notebook: the same text, and a file for each item shown under a cell."""
    if name in ("watch", "rsrg_ising") and not os.path.isdir(RG):
        pytest.skip(f"no RG checkout at {RG}")
    with open(os.path.join(RG if name == "rsrg_ising" else EXAMPLES, name + ".ipynb")) as f:
        text = f.read()
    text = text.replace("//%cflags: -I. ", f"//%cflags: -I{RG} ").replace("//%cflags: -I.\\n", f"//%cflags: -I{RG}\\n").replace("-I../../RG", "-I" + RG)
    path = tmp_path / (name + ".ipynb")
    path.write_text(text)
    (tmp_path / "run").mkdir()
    r = program(path, compiler, cwd=tmp_path / "run")
    printed, files = "".join(l for l in r.stdout.splitlines(True) if not l.startswith("hj_out/")), len(re.findall(r"^hj_out/", r.stdout, re.M))
    expected, items = clean_run(path)
    assert r.returncode == 0 and re.sub(r"^sweep: .*\n", "", printed, flags=re.M) == expected
    if name not in ("testing", "watch"):  # tables of checks and watched values are the notebook's
        assert files == items
