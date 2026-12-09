"""Rich output: include/hj.h sends display frames, the C kernel forwards them in order with what the cell
prints, and the bridge publishes them as display_data. Tests that build cells run once with tcc and once
with cc."""
import base64
import json
import os
import subprocess

import pytest

from conftest import ROOT, need

HJ = "#include <hj.h>\n#include <signal.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>"


def outputs(cell):
    """What the notebook shows for the cell, in order: (stream name, text) with consecutive text joined,
    and (message type, data) for display_data and update_display_data."""
    shown = []
    for m in cell.messages:
        kind, content = m["msg_type"], m["content"]
        if kind == "stream" and shown and shown[-1][0] == content["name"]:
            shown[-1] = (content["name"], shown[-1][1] + content["text"])
        elif kind == "stream":
            shown.append((content["name"], content["text"]))
        elif kind in ("display_data", "update_display_data"):
            shown.append((kind, content["data"]))
    return shown


def item(data):
    return ("display_data", data)


@pytest.mark.posix
def test_each_mime_type_arrives(kernel):
    kernel.ok(HJ, "hj")
    cell = kernel.ok('hj_text("plain");\n'
                     'hj_markdown("# Heading\\n*italic* and **bold**");\n'
                     'hj_latex("$$\\\\int_0^1 x^2\\\\,dx$$");\n'
                     'hj_html("<table><tr><td>a</td></tr></table>");\n'
                     "hj_svg(\"<svg xmlns='http://www.w3.org/2000/svg'/>\");\n"
                     'const char *json = "{\\"a\\": [1, 2.5, \\"x\\"], \\"b\\": null}";\n'
                     'hj_display("application/json", json, strlen(json));\n'
                     'hj_display("image/png", "\\x89PNG\\0\\xff", 6);')
    markdown, latex = "# Heading\n*italic* and **bold**", "$$\\int_0^1 x^2\\,dx$$"
    assert outputs(cell) == [
        item({"text/plain": "plain"}),
        item({"text/markdown": markdown, "text/plain": markdown}),
        item({"text/latex": latex, "text/plain": latex}),
        item({"text/html": "<table><tr><td>a</td></tr></table>"}),
        item({"image/svg+xml": "<svg xmlns='http://www.w3.org/2000/svg'/>"}),
        item({"application/json": {"a": [1, 2.5, "x"], "b": None}}),
        item({"image/png": base64.b64encode(b"\x89PNG\x00\xff").decode()}),
    ]
    assert all(m["content"]["metadata"] == {} for m in cell.messages if m["msg_type"] == "display_data")
    assert not os.path.exists(os.path.join(kernel.folder, "hj_out"))


@pytest.mark.posix
def test_items_come_in_order_with_what_the_cell_prints(kernel):
    kernel.ok(HJ, "hj")
    # printf() without a newline: the line-buffered text is flushed before the item
    cell = kernel.ok('printf("before"); hj_markdown("**middle**"); printf("after\\n"); hj_text("end");')
    assert outputs(cell) == [("stdout", "before"), item({"text/markdown": "**middle**", "text/plain": "**middle**"}),
                             ("stdout", "after\n"), item({"text/plain": "end"})]
    cell = kernel.ok('fputs("warning", stderr); hj_text("item"); fputs(" and more\\n", stderr);')
    assert outputs(cell) == [("stderr", "warning"), item({"text/plain": "item"}), ("stderr", " and more\n")]


@pytest.mark.posix
def test_many_items_between_lines(kernel):
    kernel.ok(HJ, "hj")
    cell = kernel.ok('for (int i = 0; i < 300; i++) {\n'
                     '    char text[16];\n'
                     '    snprintf(text, sizeof text, "item %d", i);\n'
                     '    printf("line %d\\n", i);\n'
                     '    hj_text(text);\n'
                     '}')
    expected = []
    for i in range(300):
        expected += [("stdout", f"line {i}\n"), item({"text/plain": f"item {i}"})]
    assert outputs(cell) == expected


@pytest.mark.posix
def test_an_item_larger_than_a_pipe_buffer(kernel):
    kernel.ok(HJ + "\nstatic char big[1 << 20];", "big")
    cell = kernel.ok('for (int i = 0; i < (int)sizeof big - 1; i++) big[i] = (char)(\'a\' + i % 26);\n'
                     'hj_html(big); puts("after");')
    alphabet = "".join(chr(ord("a") + i % 26) for i in range((1 << 20) - 1))
    assert outputs(cell) == [item({"text/html": alphabet}), ("stdout", "after\n")]


@pytest.mark.posix
def test_text_is_escaped_and_bytes_that_are_not_utf8_are_replaced(kernel):
    kernel.ok(HJ, "hj")
    cell = kernel.ok('hj_text("tab\\t \\"quoted\\" back\\\\slash \\x01 é");\n'
                     'hj_html("a\\xff\\xfe" "b");')
    assert outputs(cell) == [item({"text/plain": 'tab\t "quoted" back\\slash \x01 é'}),
                             item({"text/html": "a��b"})]


@pytest.mark.posix
def test_a_malformed_item_is_reported_and_the_cell_goes_on(kernel):
    kernel.ok(HJ, "hj")
    cell = kernel.ok('hj_display("application/json", "{\\"a\\": }", 7);\n'
                     'hj_display("application/json", "not json", 8);\n'
                     'puts("after");')
    shown = outputs(cell)
    assert shown[-1] == ("stdout", "after\n")
    assert [kind for kind, _ in shown[:-1]] == ["stderr"]
    assert shown[0][1].count("not shown: a display frame needs a JSON object") == 2
    assert outputs(kernel.ok('hj_text("fine");')) == [item({"text/plain": "fine"})]


@pytest.mark.linux
def test_items_shown_before_a_crash_stay_and_the_next_cell_shows_its_own(kernel):
    kernel.ok(HJ, "hj")
    cell = kernel.fails('hj_text("shown"); fflush(stdout); raise(SIGSEGV);')
    assert outputs(cell)[0] == item({"text/plain": "shown"})
    for _ in range(3):
        cell = kernel.ok('puts("before"); hj_text("next"); puts("after");')
        assert outputs(cell) == [("stdout", "before\n"), item({"text/plain": "next"}), ("stdout", "after\n")]
    kernel.ok("//%undo")
    assert outputs(kernel.ok('hj_text("after undo");')) == [item({"text/plain": "after undo"})]


@pytest.mark.posix
def test_a_function_from_an_earlier_cell_shows_items(kernel):
    """Each cell's library has its own copy of hj.h, so its own count of items."""
    kernel.ok(HJ + '\nvoid show(int n) { char s[16]; snprintf(s, sizeof s, "shown %d", n); hj_text(s); }', "show")
    kernel.ok("show(1);")
    cell = kernel.ok('hj_text("mine"); show(2); hj_text("mine again"); show(3);')
    assert outputs(cell) == [item({"text/plain": t}) for t in ("mine", "shown 2", "mine again", "shown 3")]


@pytest.mark.posix
def test_a_silent_cell_shows_nothing(kernel):
    kernel.ok(HJ, "hj")
    cell = kernel.finish(kernel.execute('hj_text("hidden"); puts("hidden");', silent=True))
    assert cell.status == "ok"
    assert outputs(cell) == []
    assert outputs(kernel.ok('hj_text("visible");')) == [item({"text/plain": "visible"})]


def write_program(folder, body):
    """A C file using hj.h; returns its path."""
    path = os.path.join(folder, "show.c")
    with open(path, "w") as f:
        f.write(f"#include <hj.h>\n#include <stdio.h>\nint main(void) {{\n{body}\nreturn 0;\n}}\n")
    return path


PROGRAM = 'hj_markdown("# Title"); hj_svg("<svg/>"); hj_display("application/x-thing", "\\1\\2", 2); hj_text("plain");'


@pytest.mark.posix
def test_a_program_cell_writes_files(kernel):
    """A program cell runs outside the host, as an application would: items go to hj_out/ next to the
    notebook."""
    first = kernel.ok(f"#include <hj.h>\n#include <stdio.h>\nint main(void) {{ {PROGRAM} return 0; }}")
    assert first.stdout == "hj_out/1.md\nhj_out/1.svg\nhj_out/1.bin\nplain\n"
    again = kernel.ok(f"#include <hj.h>\n#include <stdio.h>\nint main(void) {{ {PROGRAM} return 0; }}")
    assert again.stdout == "hj_out/2.md\nhj_out/2.svg\nhj_out/2.bin\nplain\n"
    out = os.path.join(kernel.folder, "hj_out")
    with open(os.path.join(out, "2.md")) as f:
        assert f.read() == "# Title"
    with open(os.path.join(out, "1.bin"), "rb") as f:
        assert f.read() == b"\x01\x02"


@pytest.mark.parametrize("compiler", ["cc", "c++"])
def test_outside_the_kernel_the_header_builds_cleanly_and_writes_files(compiler, tmp_path):
    need(compiler)
    language = ["-std=c99", "-pedantic"] if compiler == "cc" else ["-x", "c++"]
    exe = os.path.join(tmp_path, "show")
    subprocess.run([compiler, *language, "-Wall", "-Wextra", "-Werror", "-I", os.path.join(ROOT, "include"),
                    "-o", exe, write_program(tmp_path, PROGRAM)], check=True)
    env = {k: v for k, v in os.environ.items() if k != "HJ_DISPLAY"}
    run = subprocess.run([exe], cwd=tmp_path, env=env, capture_output=True, text=True, check=True)
    assert run.stdout == "hj_out/1.md\nhj_out/1.svg\nhj_out/1.bin\nplain\n"
    with open(os.path.join(tmp_path, "hj_out", "1.svg")) as f:
        assert f.read() == "<svg/>"


@pytest.mark.posix
def test_programs_a_cell_starts_show_items_under_it(kernel, tmp_path):
    need("cc")
    exe = os.path.join(tmp_path, "show")
    subprocess.run(["cc", "-I", os.path.join(ROOT, "include"), "-o", exe,
                    write_program(tmp_path, 'puts("from the program"); hj_text("its item");')], check=True)
    kernel.ok(HJ, "hj")
    cell = kernel.ok(f'puts("cell"); fflush(stdout); system("{exe}"); hj_text("the cell\'s item");')
    assert outputs(cell) == [("stdout", "cell\nfrom the program\n"), item({"text/plain": "its item"}),
                             item({"text/plain": "the cell's item"})]


def test_a_repeated_display_id_updates_the_item(echo):
    def display(text, display_id=None):
        content = {"data": {"text/plain": text}, "metadata": {}}
        if display_id:
            content["transient"] = {"display_id": display_id}
        return echo.ok("display: " + json.dumps(content))

    first = display("1", "progress")
    assert outputs(first) == [("display_data", {"text/plain": "1"})]
    assert [m["content"]["transient"] for m in first.messages if m["msg_type"] == "display_data"] == [{"display_id": "progress"}]
    second = display("2", "progress")
    assert outputs(second) == [("update_display_data", {"text/plain": "2"})]
    assert outputs(display("3")) == [("display_data", {"text/plain": "3"})]
    assert outputs(display("4", "other")) == [("display_data", {"text/plain": "4"})]


def test_the_info_frame_may_list_frames(c_kernel):
    language = c_kernel.kc.kernel_info(reply=True, timeout=30)["content"]["language_info"]
    assert language["name"] == "c"
    assert "frames" not in language and "language_info" not in language
