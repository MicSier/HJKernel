"""hj export and hj import: a notebook's definition cells as a library in one header, and its edits back in the notebook."""
import os
import re
import subprocess

import nbformat
import pytest

from conftest import BUILD, CKERNEL
from test_sync import STDIO, copied, notebook

pytestmark = pytest.mark.linux
HJ = os.path.join(BUILD, "hj")
CC = {**os.environ, "CC": "cc"}
SHAPES = ("# Shapes", "//%header\ntypedef struct { double w, h; } Box;\n#define UNIT 1.0",
          STDIO, "static int calls;\nstatic double twice(double x) { calls++; return 2 * x; }",
          "// the area\ndouble area(Box b) // of a box\n{\n    return b.w * b.h;\n}\nBox\nscaled(const Box *b, double by) { return (Box){by * b->w, by * b->h}; }\n"
          "double grown(Box b) { return area((Box){twice(b.w), b.h}); }\nint count(void) { return calls; }",
          'printf("%g\\n", area((Box){2, 3}));', "//%test area of x\nHJ_CHECK(1);", "//%undo")


def hj(*args):
    return subprocess.run([HJ, *map(str, args)], capture_output=True, text=True, env=CC)


@pytest.fixture
def shapes(tmp_path):
    class Shapes:
        nb, h, c = tmp_path / "shapes.ipynb", tmp_path / "shapes.h", tmp_path / "shapes.c"

        def edit(self, old, new, file=None):
            text = (file or self.h).read_text()
            assert text.count(old) == 1, old
            (file or self.h).write_text(text.replace(old, new))

        def cells(self):
            nb = nbformat.read(self.nb, as_version=4)
            nbformat.validate(nb)
            return nb.cells

        def refused(self, *args):
            files = {f: (tmp_path / f).read_bytes() for f in os.listdir(tmp_path)}
            r = hj(*args)
            assert r.returncode == 1 and {f: (tmp_path / f).read_bytes() for f in os.listdir(tmp_path)} == files, r.stdout
            return r.stderr

    notebook(Shapes.nb, ("markdown", SHAPES[0]), *SHAPES[1:-1], ("markdown", "the end"), SHAPES[-1])
    nb = nbformat.read(Shapes.nb, as_version=4)
    nb.cells[5].outputs = [nbformat.v4.new_output("stream", text="6\n")]
    nbformat.write(nb, Shapes.nb)
    r = hj("export", Shapes.nb)
    assert r.returncode == 0, r.stderr
    return Shapes()


def compile_and_run(folder, *files, flags=()):
    subprocess.run(["cc", "-Wall", "-Werror", *flags, *files, "-lm", "-o", "app"], cwd=folder, check=True)
    return subprocess.run([os.path.join(folder, "app")], capture_output=True, text=True, check=True).stdout


def test_an_application_of_two_files(shapes, tmp_path):
    (tmp_path / "one.c").write_text('#define SHAPES_IMPLEMENTATION\n#include "shapes.h"\n#include "shapes.h"\n')
    (tmp_path / "two.c").write_text('#include <stdio.h>\n#include "shapes.h"\nint main(void) { Box b = scaled(&(Box){2, UNIT}, 3); double g = grown(b); printf("%g %g %d\\n", area(b), g, count()); }\n')
    assert compile_and_run(tmp_path, "one.c", "two.c") == "18 36 1\n"


def test_what_is_in_it(shapes):
    text = shapes.h.read_text()
    assert re.search(r"^//%hj: declarations.*\n((?:.+\n)*)", text, re.M)[1] == (
        "double area(Box b);\nBox scaled(const Box *b, double by);\ndouble grown(Box b);\nint count(void);\n")
    header, implementation = text.split("//%hj: implementation\n")
    assert "typedef struct" in header and "# Shapes" in header and "static double twice" in implementation
    assert "printf" not in text.replace(STDIO, "") and "HJ_CHECK" not in text and "%undo" not in text and "the end" not in text


def test_in_another_notebook(shapes, start, compiler, tmp_path):
    kernel = start([CKERNEL], CC=compiler, XDG_CACHE_HOME=str(tmp_path / "cache"))
    kernel.ok(f'//%cflags: -I{tmp_path}\n//%use: shapes.h impl=SHAPES_IMPLEMENTATION\n#include <stdio.h>\n#include "shapes.h"', "defs")
    assert kernel.ok('printf("%g", grown((Box){2, 3}));').stdout == "12" and kernel.ok('printf("%d", count());').stdout == "1"


def test_a_library_that_displays(start, compiler, tmp_path):
    """hj.h's functions are there before the libraries of //%use: lines."""
    notebook(tmp_path / "say.ipynb", "#include <hj.h>\nvoid say(void) { hj_markdown(\"*hi*\"); }")
    assert hj("export", tmp_path / "say.ipynb").returncode == 0
    kernel = start([CKERNEL], CC=compiler, XDG_CACHE_HOME=str(tmp_path / "cache"))
    kernel.ok(f'//%cflags: -I{tmp_path}\n//%use: say.h impl=SAY_IMPLEMENTATION\n#include "say.h"', "defs")
    shown, = [m for m in kernel.ok("say();").messages if m["msg_type"] == "display_data"]
    assert shown["content"]["data"]["text/markdown"] == "*hi*"


@pytest.fixture
def double_h(tmp_path):
    """A single header in the style of stb: its implementation is there each time the macro is."""
    (tmp_path / "double.h").write_text("#ifndef DOUBLE_H\n#define DOUBLE_H\nint dbl(int x);\n#endif\n#ifdef DOUBLE_IMPLEMENTATION\nint dbl(int x) { return 2 * x; }\n#endif\n")
    return notebook(tmp_path / "n.ipynb", "#define _GNU_SOURCE\n//%cflags: -I.\n//%use: double.h impl=DOUBLE_IMPLEMENTATION\n#include <stdio.h>\n#include \"double.h\"",
                    '#include "double.h"\nint quad(int x) { return dbl(dbl(x)); }\nchar *text(void) { char *s; return asprintf(&s, "%d", quad(1)) < 0 ? NULL : s; }', "puts(text());")


def test_a_single_header_included_by_two_cells(double_h, tmp_path):
    """Its implementation is in the program and in the library once."""
    assert hj("sync", double_h).returncode == 0 and hj("export", double_h).returncode == 0
    subprocess.run(["cc", "-I.", "n.c", "-o", "n"], cwd=tmp_path, check=True)
    assert subprocess.run([str(tmp_path / "n")], capture_output=True, text=True).stdout == "4\n"
    (tmp_path / "a.c").write_text('#define N_IMPLEMENTATION\n#include "n.h"\nint main(void) { puts(text()); }\n')
    assert compile_and_run(tmp_path, "a.c") == "4\n"
    (tmp_path / "d.c").write_text('#define DOUBLE_IMPLEMENTATION\n#include "double.h"\n')
    assert compile_and_run(tmp_path, "a.c", "d.c", flags=["-DN_NO_DOUBLE_IMPLEMENTATION"]) == "4\n"


def test_a_type_outside_the_header_cells(tmp_path):
    r = hj("export", notebook(tmp_path / "n.ipynb", "struct In { int a; };\ntypedef int Id;\nint get(struct In *p) { return p->a; }\nId id(void) { return 1; }\nint one(void) { return 1; }"))
    assert r.returncode == 0 and "not declared: int get(struct In *p)\n" in r.stdout and "not declared: Id id(void)\n" in r.stdout
    assert "\nint one(void);\n" in (tmp_path / "n.h").read_text()


@pytest.mark.parametrize("cells, why", [
    (("static int f(void) { return 1; }",), "all 1 functions are static"),
    (("typedef int Id;\nId f(void) { return 1; }",), "types that are in no cell with a //%header line"),
    (("int a;", "a = 1;"), "no definition cell defines a function"),
    (("//%header\nint a = 1; a++;",), "runs statements"),
    (("typedef int Id;", "//%header\nextern Id id;", "int f(void) { return 1; }"), "do not compile without the cells between them"),
])
def test_notebooks_that_are_no_library(tmp_path, cells, why):
    r = hj("export", notebook(tmp_path / "n.ipynb", *cells))
    assert r.returncode == 1 and why in r.stderr and os.listdir(tmp_path) == ["n.ipynb"]


# ---- Back into the notebook ----

def test_an_edit(shapes):
    before = shapes.cells()
    shapes.edit("return b.w * b.h;", "return b.w * b.h * UNIT;")
    r = hj("import", shapes.h)
    assert r.returncode == 0 and r.stdout.count("cell ") == 1, r.stdout + r.stderr
    after = shapes.cells()
    assert "b.h * UNIT;" in after[4].source and after[5].outputs == before[5].outputs
    after[4].source = before[4].source
    assert after == before
    assert "unchanged" in hj("import", shapes.h).stdout and "unchanged" in hj("export", shapes.nb).stdout


def test_new_cells_and_a_changed_declaration(shapes):
    shapes.edit("//%hj: declarations", "//%%\n#define TWO 2\n\n//%hj: declarations")
    shapes.edit("//%hj: end", "//%%\nint two(void) { return TWO; }\n\n//%hj: end")
    shapes.edit("int count(void) {", "long count(void) {")  # its declaration is written anew
    r = hj("import", shapes.h)
    assert r.returncode == 0, r.stderr
    assert [c.source for c in shapes.cells()][2] == "//%header\n#define TWO 2"
    assert [c.source for c in shapes.cells()][6:8] == ["int two(void) { return TWO; }", 'printf("%g\\n", area((Box){2, 3}));']
    assert "\nlong count(void);\nint two(void);\n" in shapes.h.read_text()


def test_the_program_follows(shapes, tmp_path):
    nb = nbformat.read(shapes.nb, as_version=4)
    del nb.cells[-1]  # //%undo, which no program has
    nbformat.write(nb, shapes.nb)
    assert hj("sync", shapes.nb).returncode == 0
    shapes.edit("return b.w * b.h;", "return b.h * b.w;")
    assert "shapes.c: updated too" in hj("import", shapes.h).stdout
    assert "return b.h * b.w;" in shapes.c.read_text() and "unchanged" in hj("sync", shapes.c).stdout
    shapes.edit("calls++;", "calls += 1;", shapes.c)
    assert "run hj sync shapes.c first" in shapes.refused("export", shapes.nb)
    shapes.edit("return b.h * b.w;", "return b.w;")
    assert "run hj sync shapes.c first" in shapes.refused("import", shapes.h)


@pytest.mark.parametrize("old, new, why", [
    ("return b.w * b.h;", "return b.w * b.h", "does not build"),
    ("Box b) // of a box", "Box b, int n) // of a box", "does not build"),  # grown() calls it
    ("int count(void);", "int count(void);\nextern int mine;", 'the line "extern int mine;" is in no cell'),
    ("#endif // SHAPES_H", "int mine;\n#endif // SHAPES_H", 'the line "int mine;" is in no cell'),
    ("//%hj: implementation\n", "", 'the line "//%hj: implementation" is missing'),
    ("//%hj: implementation\n", "//%hj: implementation\nint mine;\n", "this line is in no cell"),
])
def test_edits_that_change_nothing(shapes, old, new, why):
    shapes.edit(old, new)
    assert why in shapes.refused("import", shapes.h)


def test_changes_on_both_sides(shapes):
    shapes.edit("return b.w * b.h;", "return b.h;")
    assert "hj import shapes.h puts it into the notebook" in shapes.refused("export", shapes.nb)
    nb = nbformat.read(shapes.nb, as_version=4)
    nb.cells[5].source = "puts(\"\");"  # not in the library: no conflict
    nbformat.write(nb, shapes.nb)
    nb.cells[3].source = nb.cells[3].source.replace("calls++", "calls += 1")
    both = shapes.h.read_bytes()
    nbformat.write(nb, shapes.nb)
    assert "Cells that differ: 4, 5\n" in shapes.refused("import", shapes.h)
    assert hj("export", "--take", shapes.nb).returncode == 0 and "calls += 1" in shapes.h.read_text() and "return b.w * b.h;" in shapes.h.read_text()
    shapes.h.write_bytes(both)
    assert hj("import", "--take", shapes.h).returncode == 0
    assert "calls++" in shapes.cells()[3].source and "return b.h;" in shapes.cells()[4].source and shapes.cells()[5].source == 'puts("");'


def test_a_notebook_from_a_library_alone(shapes):
    before = shapes.cells()
    shapes.nb.unlink()
    assert hj("import", shapes.h).returncode == 0
    assert [(c.cell_type, c.id, c.source) for c in shapes.cells()] == [(c.cell_type, c.id, c.source) for c in before[:5]]


def test_files_of_others(shapes, tmp_path):
    (tmp_path / "shapes.h").write_text("int mine;\n")
    assert "is not from hj export, and would be overwritten" in shapes.refused("export", shapes.nb)
    assert "is not from hj export" in shapes.refused("import", shapes.h)


def test_rg_as_a_library(tmp_path, start, compiler, typed):
    """RG's stages made public, used from another notebook; its library back into the notebook byte for byte."""
    path = copied("rsrg_ising", tmp_path)
    assert "functions are static" in hj("export", path).stderr
    path.write_text(re.sub(r"static ((?:void|double) (?:build_\w+|decimate|solve_recursion|rg_heat_capacity)\()", r"\1", path.read_text()))
    before = path.read_bytes()
    assert hj("export", path).returncode == 0
    assert hj("import", "--take", tmp_path / "rsrg_ising.h").returncode == 0 and path.read_bytes() == before
    folder = re.search(r"//%cflags: -I(\S+)", before.decode())[1].split("\\n")[0]
    kernel = start([CKERNEL], CC=compiler, XDG_CACHE_HOME=str(tmp_path / "cache"))
    defs = kernel.execute(f'//%cflags: -I{tmp_path} -I{folder}\n//%use: gmp\n//%use: rsrg_ising.h impl=RSRG_ISING_IMPLEMENTATION\n#include <stdio.h>\n#include "rsrg_ising.h"', "defs")
    assert kernel.finish(defs, timeout=180).status == "ok", defs.evalue
    run = kernel.ok('build_basis(); build_projector(); build_hamiltonian(); decimate(); solve_recursion();\nprintf("%.6f", rg_heat_capacity(1.0));')
    assert abs(float(run.stdout) - 0.419974342) < 2e-6  # 1/cosh(1)^2
