"""Output on its way from a cell to Jupyter: frames from the kernel, streams to the notebook. Each test runs
once with tcc and once with cc, for a statement cell (in the host) and a program cell (main)."""
import os

import pytest

pytestmark = pytest.mark.posix

ALPHABET = "".join(chr(ord("a") + i % 26) for i in range(1 << 20))  # 1 MiB, more than a pipe holds


def as_cell(kind, body):
    return body if kind == "statement" else f"int main(void) {{\n{body}\nreturn 0;\n}}"


@pytest.fixture(params=["statement", "program"])
def kind(request):
    return request.param


def test_output_larger_than_a_pipe_buffer(kernel, kind):
    kernel.ok("#include <stdio.h>\nstatic char big[1 << 20];", "big")
    cell = kernel.ok(as_cell(kind, "for (int i = 0; i < (int)sizeof big; i++) big[i] = (char)('a' + i % 26);\n"
                                   "fwrite(big, 1, sizeof big, stdout); fwrite(big, 1, sizeof big, stderr);"))
    assert cell.stdout == ALPHABET
    assert cell.stderr == ALPHABET


def test_characters_split_between_reads_arrive_whole(kernel):
    """Three-byte characters: the kernel reads 64 KiB at a time, so some reads end inside a character."""
    kernel.ok("#include <stdio.h>", "includes")
    cell = kernel.ok('for (int i = 0; i < 100000; i++) fputs("漢", stdout);')
    assert cell.stdout == "漢" * 100000


def test_bytes_that_are_not_utf8_become_replacement_characters(kernel, kind):
    raw = b"a\xff\xfeb\xe6\xbc" + b"c\xed\xa0\x80d\xf0\x9f\x98\x80\n"  # a broken character, a surrogate, an emoji
    literal = "".join(f"\\x{byte:02x}" for byte in raw)
    kernel.ok("#include <stdio.h>", "includes")
    assert kernel.ok(as_cell(kind, f'fputs("{literal}", stdout);')).stdout == raw.decode("utf-8", "replace")


def test_last_line_without_a_newline(kernel, kind):
    kernel.ok("#include <stdio.h>", "includes")
    cell = kernel.ok(as_cell(kind, 'printf("no newline"); fprintf(stderr, "nor here");'))
    assert cell.stdout == "no newline"
    assert cell.stderr == "nor here"


def test_stdout_and_stderr_keep_the_order_they_were_written_in(kernel, tmp_path):
    """Written one after the other, with the test waiting for each line before the cell writes the next."""
    kernel.ok("#include <stdio.h>\n#include <unistd.h>\n"
              "static void await(const char *path) { while (access(path, F_OK) != 0) usleep(1000); }", "await")
    go = [os.path.join(tmp_path, f"go{i}") for i in range(2)]
    cell = kernel.execute(f'puts("1"); await("{go[0]}"); fputs("2\\n", stderr); await("{go[1]}"); puts("3");')
    kernel.wait_for(cell, "1\n")
    open(go[0], "w").close()
    kernel.wait_for(cell, "2\n", stream="stderr")
    open(go[1], "w").close()
    cell = kernel.finish(cell)
    assert [(m["content"]["name"], m["content"]["text"]) for m in cell.messages if m["msg_type"] == "stream"] == [
        ("stdout", "1\n"), ("stderr", "2\n"), ("stdout", "3\n")]
