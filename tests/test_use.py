"""//%use: lines: libraries built once, linked into the cells' builds and loaded by the host when it starts
(Linux). Each test runs once with tcc and once with cc; //%use: builds go to the test's own cache."""
import os
import re
import subprocess

import pytest

pytestmark = pytest.mark.linux

HEADER = """#ifndef TWICE_H
#define TWICE_H
int twice(int x);
int calls(void);
#endif
#ifdef TWICE_IMPLEMENTATION
int twice(int x) { return FACTOR * x; }
int calls(void) { static int n; return ++n; } /* counts across cells only if the host has one copy */
#endif
"""


def write_header(folder, factor=2):
    with open(os.path.join(folder, "twice.h"), "w") as f:
        f.write(f"#define FACTOR {factor}\n" + HEADER)


def use_twice(folder):
    return f'//%time\n//%cflags: -I{folder}\n//%use: twice.h impl=TWICE_IMPLEMENTATION\n#include <stdio.h>\n#include "twice.h"'


@pytest.fixture
def answer_library(tmp_path):
    """A library built elsewhere, with int answer(void)."""
    src, lib = os.path.join(tmp_path, "answer.c"), os.path.join(tmp_path, "libanswer.so")
    with open(src, "w") as f:
        f.write("int answer(void) { return 42; }\n")
    subprocess.run(["cc", "-shared", "-fPIC", "-o", lib, src], check=True)
    return lib


def test_system_library(kernel):
    found = subprocess.run(["cc", "-print-file-name=libgmp.so"], capture_output=True, text=True).stdout.strip()
    if "/" not in found:
        pytest.skip("GMP's development files are not installed")
    kernel.ok("//%use: gmp\n#include <gmp.h>\n#include <stdio.h>", "gmp")
    power = 'mpz_t z; mpz_init_set_ui(z, 2); mpz_pow_ui(z, z, 100); gmp_printf("%Zd\\n", z); mpz_clear(z);'
    assert kernel.ok(power).stdout == f"{2 ** 100}\n"
    assert kernel.ok(f"int main(void) {{ {power} return 0; }}").stdout == f"{2 ** 100}\n"


def test_header_library_is_built_once_and_cached(kernel, start_c, compiler, tmp_path):
    write_header(tmp_path)
    assert re.match(r"time: use [0-9.]+ ms \(built twice\.h\), build ", kernel.ok(use_twice(tmp_path), "twice").stdout)
    assert kernel.ok('printf("%d %d\\n", twice(21), calls());').stdout == "42 1\n"
    assert kernel.ok('printf("%d %d\\n", twice(21), calls());').stdout == "42 2\n"  # the implementation is in the host
    other = start_c(CC=compiler)  # a new kernel, with the same cache
    assert re.match(r"time: use [0-9.]+ ms \(cached twice\.h\), build ", other.ok(use_twice(tmp_path), "twice").stdout)
    assert other.ok('printf("%d\\n", twice(21));').stdout == "42\n"


def test_changed_header_is_built_again_and_the_host_stays(kernel, tmp_path):
    """More in test_reload.py."""
    write_header(tmp_path)
    kernel.ok(use_twice(tmp_path), "twice")
    kernel.ok("#include <stdio.h>\nint counter;", "counter")
    kernel.ok('counter++; printf("%d\\n", twice(21));')
    write_header(tmp_path, factor=3)
    cell = kernel.ok(use_twice(tmp_path), "twice")
    assert "(built twice.h)" in cell.stdout
    assert "(twice.h changed on disk: it is built again in " in cell.stderr and "new host" not in cell.stderr
    assert kernel.ok('printf("%d %d\\n", twice(21), counter);').stdout == "63 1\n"


def test_library_built_elsewhere(kernel, answer_library):
    kernel.ok(f"//%use: {answer_library}\n#include <stdio.h>\nint answer(void);", "answer")
    assert kernel.ok('printf("%d\\n", answer());').stdout == "42\n"
    assert kernel.ok('int main(void) { printf("%d\\n", answer()); return 0; }').stdout == "42\n"


def test_library_built_elsewhere_changes(kernel, answer_library):
    kernel.ok(f"//%use: {answer_library}\n#include <stdio.h>\nint answer(void);\nint counter;", "answer")
    kernel.ok("counter++;")
    os.utime(answer_library, ns=(1, 1))
    assert "changed on disk, and the host still has the one from before: restart the kernel" in kernel.ok("counter++;").stderr
    assert kernel.ok('printf("%d", counter);').stdout == "2" and kernel.ok("counter++;").stderr == ""


def test_only_a_changed_list_starts_a_new_host(kernel, answer_library, tmp_path):
    kernel.ok("#include <stdio.h>\nint counter;", "counter")
    count = 'counter++; printf("%d\\n", counter);'
    kernel.ok(f"//%use: {answer_library}", "uses")
    assert kernel.ok(count).stdout == "1\n"
    assert kernel.ok(f"//%use: {answer_library}", "uses").stderr == ""  # the same libraries
    assert kernel.ok(count).stdout == "2\n"
    write_header(tmp_path)
    cell = kernel.ok(f"//%use: {answer_library}\n" + use_twice(tmp_path), "uses")
    assert "(the libraries of //%use: lines changed: a new host process loads them" in cell.stderr
    assert kernel.ok(count).stdout == "1\n"


def test_use_line_belongs_in_a_definition_cell(kernel, answer_library):
    cell = kernel.fails(f'//%use: {answer_library}\n#include <stdio.h>\nputs("x");')
    assert "belongs in a definition cell" in cell.evalue


@pytest.mark.parametrize("line, says", [
    ("//%use: nosuchlib", "no libnosuchlib.so"),
    ("//%use: /no/such/libx.so", "no such file"),
    ("//%use: missing.h impl=MISSING_IMPLEMENTATION", "missing.h: no such file"),
    ("//%use: twice.h", "needs impl="),
    ("//%use: gmp extra", "only impl=<macro> may follow"),
], ids=["unknown library", "missing library file", "missing header", "header without impl", "extra word"])
def test_use_line_that_cannot_be_used_names_the_problem(c_kernel, line, says):
    assert says in c_kernel.fails(line, "uses").evalue
    assert c_kernel.ok('#include <stdio.h>\nputs("still fine");').stdout == "still fine\n"


def test_implementation_that_does_not_compile_shows_why(c_kernel, tmp_path):
    with open(os.path.join(tmp_path, "broken.h"), "w") as f:
        f.write("#ifdef BROKEN_IMPLEMENTATION\nint broken(void) { return nope; }\n#endif\n")
    cell = c_kernel.fails(f"//%use: {tmp_path}/broken.h impl=BROKEN_IMPLEMENTATION", "broken")
    assert "building its implementation with cc -O2 failed" in cell.evalue
    assert "nope" in cell.evalue
