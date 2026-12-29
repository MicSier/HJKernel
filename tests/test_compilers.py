"""Which compiler builds a cell: TinyCC by default, cc for what TinyCC cannot build, //%cc: to choose."""
import re

import pytest

pytestmark = pytest.mark.posix

WHICH = '#include <stdio.h>\n#ifdef __TINYC__\nputs("tcc");\n#else\nputs("cc");\n#endif'


def built_with(kernel):
    return kernel.ok(WHICH, "which").stdout.strip()


def test_cc_variable_chooses_the_compiler(kernel, compiler):
    assert built_with(kernel) == compiler


def test_tcc_is_the_default(tcc_kernel):
    assert built_with(tcc_kernel) == "tcc"


def test_statement_that_tcc_rejects_is_built_with_cc(tcc_kernel):
    cell = tcc_kernel.ok('#include <stdio.h>\n#include <complex.h>\nprintf("%.0f\\n", cimag(2 * I));')
    assert cell.stdout == "2\n"
    assert re.fullmatch(r'note: built with cc: tcc reported ".*error.*"\n', cell.stderr)
    assert built_with(tcc_kernel) == "tcc"


def test_definition_that_tcc_rejects_makes_every_cell_use_cc(tcc_kernel):
    cell = tcc_kernel.ok("#include <stdio.h>\n#include <complex.h>\ndouble complex unit = I;", "complex")
    assert cell.stderr.startswith("note: cells build with cc while this definition is in use: tcc reported")
    assert built_with(tcc_kernel) == "cc"
    assert re.fullmatch(r"1\ntime: build [0-9.]+ ms \(cc\), load .*\n",
                        tcc_kernel.ok('//%time\nprintf("%.0f\\n", cimag(unit));').stdout)
    tcc_kernel.ok("int no_complex;", "complex")  # the definition is replaced
    assert built_with(tcc_kernel) == "tcc"


def test_tcc_warnings_show_only_for_the_cell(tcc_kernel):
    """A definition's warnings would otherwise repeat in every cell."""
    tcc_kernel.ok("#include <stdio.h>", "includes")
    tcc_kernel.ok("int no_value(void) { }", "no-value")
    cell = tcc_kernel.ok('printf("%d\\n", abs(-3));')
    assert cell.stdout == "3\n"
    assert cell.stderr == "cell:1: warning: implicit declaration of function 'abs'\n"
    assert tcc_kernel.ok('puts("quiet");').stderr == ""


def test_definition_tcc_rejects_is_named_by_its_file_scope_error(tcc_kernel):
    stderr = tcc_kernel.ok("#include <link.h>", "link").stderr
    assert "bits/link.h" not in stderr
    assert re.fullmatch(r'note: .*"link\.h:[0-9]+: error: .*"\n', stderr)


@pytest.mark.linux
def test_tcc_libraries_have_a_gnu_stack_header(tcc_kernel):
    """glibc 2.41 and later load a library only with this program header, which TinyCC does not write."""
    definition = tcc_kernel.ok("""#include <elf.h>
#include <stdio.h>
#include <string.h>
struct dl_phdr_info { Elf64_Addr dlpi_addr; const char *dlpi_name; const Elf64_Phdr *dlpi_phdr; Elf64_Half dlpi_phnum; };
int dl_iterate_phdr(int (*callback)(struct dl_phdr_info *, size_t, void *), void *data);
static int count_cells(struct dl_phdr_info *info, size_t size, void *counts)
{
    int ok = 0;
    for (int i = 0; strstr(info->dlpi_name, "/cell") && i < info->dlpi_phnum; i++)
        ok |= info->dlpi_phdr[i].p_type == PT_GNU_STACK && !(info->dlpi_phdr[i].p_flags & PF_X);
    ((int *)counts)[ok] += strstr(info->dlpi_name, "/cell") != 0;
    return (int)(size * 0);
}""", "phdr-def")
    assert definition.stderr == ""
    cell = tcc_kernel.ok('int counts[2] = {0, 0}; dl_iterate_phdr(count_cells, counts); printf("%d %d\\n", counts[0], counts[1] > 0);')
    assert cell.stdout == "0 1\n", "cell libraries without a GNU_STACK program header"


@pytest.mark.linux
def test_constants_are_not_written_when_globals_are_carried(kernel):
    """A constant with an address in it is made read-only after loading: in .data.rel.ro with gcc, and in .data.ro,
    together with all other constants, with TinyCC newer than 0.9.27."""
    kernel.ok("#include <stdio.h>", "include")
    kernel.ok("int count;\nint *const list[1] = { &count };\nconst double table[4096] = { 1.5 };", "constants")
    assert kernel.ok('printf("%g %d\\n", table[0], ++count);').stdout == "1.5 1\n"
    assert kernel.ok('printf("%g %d\\n", table[0], ++count);').stdout == "1.5 2\n"


@pytest.mark.linux
def test_constant_addresses_are_those_of_the_new_library(kernel, typed):
    """A constant list of addresses starts from its initializer in every library, so it follows the globals."""
    kernel.ok("#include <stdio.h>", "include")
    kernel.ok("int value;\nint *const list[1] = { &value };", "list")
    for n in 1, 2:
        assert kernel.ok(f'value = {n};\nprintf("%d\\n", *list[0]);').stdout == f"{n}\n"


def test_cc_line_chooses_the_compiler_for_the_session(tcc_kernel):
    tcc_kernel.ok("//%cc: cc")
    assert built_with(tcc_kernel) == "cc"
    tcc_kernel.ok("//%cc: tcc")
    assert built_with(tcc_kernel) == "tcc"
