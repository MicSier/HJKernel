"""Hot reload: a header of a //%use: line, or a file it includes, changes on disk, and the next cell runs with a new build
in the same host, which keeps the notebook's globals and the library's own (Linux)."""
import os

import pytest

pytestmark = pytest.mark.linux

LIB = """#ifndef LIB_H
#define LIB_H
int value(void);
int count(void);
void name_it(const char *s);
const char *name(void);
#endif
#ifdef LIB_IMPLEMENTATION
#include "part.h"
static int counter;
static int factor = 2;
static const char *label = "first";
static char names[64] = "nobody";
int value(void) { counter++; return factor * PART; }
int count(void) { static int calls; return 100 * ++calls + counter; }
void name_it(const char *s) { label = s; names[0] = s[0]; }
const char *name(void) { static char b[99]; __builtin_sprintf(b, "%s %s", label, names); return b; }
#endif
"""
SHOW = '{ int v = value(), c = count(); printf("%d %d %s %d", v, c, name(), ++mine); }'


@pytest.fixture
def lib(kernel, tmp_path):
    class Lib:
        folder = tmp_path
        defs = f'//%cflags: -I{tmp_path}\n//%use: lib.h impl=LIB_IMPLEMENTATION\n#include <stdio.h>\n#include "lib.h"\nint mine;'

        def write(self, *changes, part=10):
            text = LIB
            for old, new in changes:
                assert text.count(old) == 1, old
                text = text.replace(old, new)
            for name, now in (("lib.h", text), ("part.h", f"#define PART {part}\n")):
                if not (tmp_path / name).exists() or (tmp_path / name).read_text() != now:
                    (tmp_path / name).write_text(now)

        def show(self):
            cell = kernel.ok(SHOW, "show")
            return cell.stdout, cell.stderr

    Lib().write()
    kernel.ok(Lib.defs, "defs")
    assert Lib().show() == ("20 101 first nobody 1", "")
    return Lib()


def test_new_code_with_the_state_of_before(lib):
    lib.write(("return factor * PART;", "return factor * PART + 1;"))
    out, err = lib.show()
    assert out == "21 202 first nobody 2"
    assert err.startswith("(lib.h changed on disk: it is built again in ") and "start again" not in err
    assert lib.show() == ("21 303 first nobody 3", "")


def test_a_file_the_header_includes(lib):
    lib.write(part=30)
    out, err = lib.show()
    assert out == "60 202 first nobody 2" and err.startswith("(part.h changed on disk: lib.h is built again in ")


def test_initializers(lib, kernel):
    """A global whose initializer changed starts again; one that still has its first value takes the new one."""
    kernel.ok("name_it(\"x\");")
    lib.write(("factor = 2", "factor = 3"), ('"first"', '"second"'), ("static int counter;", "static int counter = 50;"))
    out, err = lib.show()
    assert out == "30 251 x xobody 2"  # counter started at 50, and value() added 1
    assert "; in it start again: " in err and "counter (its initializer changed)" in err and "label" not in err  # factor is a constant to cc -O2, as nothing changes it


def test_first_values(lib):
    lib.write(('"first"', '"second"'), ('names[64] = "nobody"', 'names[64] = "nobody"'))
    assert lib.show()[0] == "20 202 second nobody 2"


def test_types(lib):
    lib.write(("static int counter;", "static long counter;"), ("+ counter;", "+ (int)counter;"))
    out, err = lib.show()
    assert out == "20 201 first nobody 2" and "start again: counter (its " in err


def test_back_to_an_earlier_build(lib):
    """The library of before is still loaded: it goes on with the values of now, not with those it had."""
    lib.write(part=30)
    assert lib.show()[0] == "60 202 first nobody 2"
    lib.write()
    out, err = lib.show()
    assert out == "20 303 first nobody 3" and "lib.h is loaded again from the cache" in err
    lib.write(part=30)
    assert lib.show()[0] == "60 404 first nobody 4"


def test_undo_goes_back_before_the_change(lib, kernel):
    lib.write(part=30)
    assert lib.show()[0] == "60 202 first nobody 2"
    kernel.ok("//%undo")
    assert lib.show()[0] == "60 202 first nobody 2"  # the state of before, with the code of now
    kernel.ok("//%undo")
    kernel.ok("//%undo")
    assert lib.show()[0] == "60 101 first nobody 1"


def test_a_crash_after_the_change(lib, kernel):
    lib.write(part=30)
    kernel.fails("value(); *(volatile int *)0 = 1;")
    assert lib.show() == ("60 202 first nobody 2", "")


def test_saved_without_a_change(lib):
    os.utime(lib.folder / "lib.h", ns=(1, 1))
    assert lib.show() == ("20 202 first nobody 2", "")


def test_running_the_definitions_again(lib, kernel):
    """It is the same list of libraries, so the host stays: only the cell's own globals start again."""
    lib.write(part=30)
    cell = kernel.ok(lib.defs, "defs")
    assert "part.h changed on disk" in cell.stderr and "new host" not in cell.stderr
    assert lib.show()[0] == "60 202 first nobody 1"


def test_a_header_that_does_not_build(lib, kernel):
    lib.write(("return factor * PART;", "return factor * PART"))
    for _ in range(2):
        why = kernel.fails(SHOW).evalue
        assert "building its implementation with cc -O2 failed" in why and "expected" in why
    lib.write(part=30)
    assert lib.show()[0] == "60 202 first nobody 2"


def test_a_header_that_is_gone(lib, kernel):
    os.unlink(lib.folder / "part.h")
    assert "part.h" in kernel.fails(SHOW).evalue
    lib.write()
    assert lib.show() == ("20 202 first nobody 2", "")


def test_a_library_on_top_of_another(kernel, tmp_path):
    """top.h calls low.h's functions: a change of low.h builds both again."""
    def write(n):
        (tmp_path / "low.h").write_text(f"int low(void);\n#ifdef LOW_IMPLEMENTATION\nint low(void) {{ static int c; return 10 * ++c + {n}; }}\n#endif\n")
    write(1)
    (tmp_path / "top.h").write_text('int top(void);\n#ifdef TOP_IMPLEMENTATION\nint low(void);\nint top(void) { static int c; return 1000 * ++c + low(); }\n#endif\n')
    kernel.ok(f'//%cflags: -I{tmp_path}\n//%use: low.h impl=LOW_IMPLEMENTATION\n//%use: top.h impl=TOP_IMPLEMENTATION\n#include <stdio.h>\n#include "low.h"\n#include "top.h"', "defs")
    assert kernel.ok('int a = top(), b = low(); printf("%d %d", a, b);').stdout == "1011 21"
    write(2)
    cell = kernel.ok('printf("%d", top());')
    assert cell.stdout == "2032" and "(low.h changed on disk: it is built again" in cell.stderr and "top.h" in cell.stderr
    assert kernel.ok('printf("%d", low());').stdout == "42"


def test_tests_and_copies(lib, kernel):
    """A //%from: cell needs its state kept again, as that one has the library of before."""
    kernel.ok("//%name: start\nmine = 5;", "start")
    lib.write(part=30)
    assert "run it, then this cell" in kernel.fails('//%from: start\nprintf("%d", value());').evalue
    kernel.ok("//%name: start\nmine = 5;", "start")
    assert kernel.ok('//%from: start\nprintf("%d %d", value(), mine);').stdout == "60 5"
    assert kernel.ok('//%repeat: 1\nprintf("%d ", value());').stdout.startswith("60 ")


def test_a_cells_function_of_the_same_name(lib, kernel):
    """The library calls its own functions, before and after a change."""
    lib.write(("int count(void) {", "int helper(void) { return 7; }\nint count(void) {"), ("return factor * PART;", "return helper();"))
    kernel.ok("static int helper(void) { return 8; }\nint mine_too(void) { return helper(); }", "helper")
    assert kernel.ok('printf("%d %d", value(), mine_too());').stdout == "7 8"


def test_a_plain_header_needs_no_reload(kernel, tmp_path):
    """Every cell compiles the definitions, so a header without //%use: is read each time."""
    (tmp_path / "n.h").write_text("static int n(void) { return 1; }\n")
    kernel.ok(f'//%cflags: -I{tmp_path}\n#include <stdio.h>\n#include "n.h"\nint mine;', "defs")
    assert kernel.ok('printf("%d %d", n(), ++mine);').stdout == "1 1"
    (tmp_path / "n.h").write_text("static int n(void) { return 2; }\n")
    cell = kernel.ok('printf("%d %d", n(), ++mine);')
    assert (cell.stdout, cell.stderr) == ("2 2", "")
