"""How the C kernel treats each kind of cell, and the magics that change a build. Each test runs once
with tcc and once with cc."""
import re
import sys

import pytest

SQUARE = "int square(int x) { return x * x; }"


def test_definitions_reach_statement_cells(kernel):
    kernel.ok("#include <stdio.h>", "includes")
    kernel.ok(SQUARE, "square")
    assert kernel.ok('printf("%d\\n", square(7));').stdout == "49\n"


def test_running_a_definition_again_replaces_it(kernel):
    kernel.ok("#include <stdio.h>", "includes")
    kernel.ok(SQUARE, "square")
    kernel.ok("int square(int x) { return x * x * x; }", "square")
    assert kernel.ok('printf("%d\\n", square(7));').stdout == "343\n"


def test_a_cell_with_main_is_a_program(kernel):
    kernel.ok("#include <stdio.h>", "includes")
    assert kernel.ok('int main(void) { puts("program"); return 0; }').stdout == "program\n"


def test_compiler_error_names_the_identifier(kernel):
    assert "nope" in kernel.fails('printf("%d\\n", nope);').evalue


def test_return_value_is_an_exit_code(kernel):
    kernel.ok("#include <stdio.h>", "includes")
    cell = kernel.fails('fprintf(stderr, "oops\\n"); return 3;')
    assert "exit code 3" in cell.evalue
    assert cell.stderr == "oops\n"


def test_cflags_line_adds_compiler_flags(kernel):
    kernel.ok("#include <stdio.h>", "includes")
    kernel.ok("//%cflags: -DANSWER=42", "flags")
    assert kernel.ok('printf("%d\\n", ANSWER);').stdout == "42\n"


def test_ldflags_line_adds_linker_flags(kernel):
    kernel.ok("#include <stdio.h>", "includes")
    assert "nosuchlib" in kernel.fails('//%ldflags: -lnosuchlib\nputs("x");').evalue


@pytest.mark.posix
def test_a_comment_after_a_magic_line_is_not_part_of_it(kernel):
    """A magic line's value ends where a comment begins, at whitespace and "//"; a "//" inside it stays."""
    kernel.ok('//%cflags: -DANSWER=42 -DURL="http://x"   // two macros\n//%name: answer   // tested below\n'
              "//%plot: interactive // tooltips\n#include <hj.h>\n#include <stdio.h>\nint answer = ANSWER;\n"
              "const char *url = URL;", "flags")
    cell = kernel.ok('//%test value of answer   // a test\nHJ_CHECK_EQ(answer, 42);\nHJ_CHECK_EQ(url, "http://x");')
    assert [m["content"]["data"]["text/plain"].splitlines()[0] for m in cell.messages
            if m["msg_type"] == "display_data"] == ["test value of answer: 2 checks passed"]
    assert kernel.ok('//%cc: cc   // gcc from here on\nputs("built");').stdout == "built\n"
    if sys.platform.startswith("linux"):
        assert kernel.ok("//%undo   // back").stdout.startswith("undo: back to before")


@pytest.mark.posix
def test_missing_function_fails_before_the_cell_runs(kernel):
    # at load time with TinyCC, at link time with cc
    assert "no_such_function" in kernel.fails("no_such_function();").evalue


@pytest.mark.posix
def test_time_line_on_a_statement(kernel, compiler):
    kernel.ok("#include <stdio.h>", "includes")
    cell = kernel.ok('//%time\nputs("timed");')
    assert re.fullmatch(rf"timed\ntime: build [0-9.]+ ms \({compiler}\), load [0-9.]+ ms, fork [0-9.]+ ms, run [0-9.]+ ms\n",
                        cell.stdout)


@pytest.mark.posix
def test_time_line_on_a_definition(kernel, compiler):
    assert re.fullmatch(rf"time: build [0-9.]+ ms \({compiler}\)\n", kernel.ok("//%time\nint timed_definition;").stdout)


@pytest.mark.posix
def test_call_that_looks_like_a_declaration_is_a_statement(kernel):
    """TinyCC also takes "call();" at file scope, as an old-style declaration."""
    kernel.ok("#include <stdio.h>", "includes")
    kernel.ok("int calls;\nvoid call(void) { calls++; }", "call-def")
    kernel.ok("call();")
    assert kernel.ok('printf("%d\\n", calls);').stdout == ("1\n" if sys.platform.startswith("linux") else "0\n")
