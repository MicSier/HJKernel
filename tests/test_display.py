"""Rich output: include/hj.h sends display frames, the C kernel forwards them in order with what the cell
prints, and the bridge publishes them as display_data. Tests that build cells run once with tcc and once
with cc."""
import base64
import json
import os
import struct
import subprocess
import zlib

import pytest

from conftest import ROOT, need

INCLUDE = os.path.join(ROOT, "include")

HJ = "#include <hj.h>\n#include <signal.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>"


# A 3x2 picture: red, green, blue; then transparent, grey, half-transparent white.
PIXELS = "unsigned char rgba[] = {255,0,0,255, 0,255,0,255, 0,0,255,255, 0,0,0,0, 128,128,128,255, 255,255,255,128};\n"
RGBA = bytes([255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 0, 0, 0, 0, 128, 128, 128, 255, 255, 255, 255, 128])


def png_pixels(png):
    """(width, height, pixels) of an 8-bit RGBA PNG: its chunks checked, its data inflated and unfiltered."""
    assert png[:8] == b"\x89PNG\r\n\x1a\n"
    pos, data = 8, b""
    while pos < len(png):
        length, kind = struct.unpack(">I4s", png[pos:pos + 8])
        body = png[pos + 8:pos + 8 + length]
        assert struct.unpack(">I", png[pos + 8 + length:pos + 12 + length])[0] == zlib.crc32(kind + body)
        if kind == b"IHDR":
            width, height, depth, color = struct.unpack(">IIBB", body[:10])
            assert (depth, color) == (8, 6)  # 8 bits, RGBA
        elif kind == b"IDAT":
            data += body
        pos += 12 + length
    raw, stride = zlib.decompress(data), width * 4
    pixels, above = bytearray(), bytearray(stride)
    for y in range(height):
        kind, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for x in range(stride):
            a, b = line[x - 4] if x >= 4 else 0, above[x]
            c = above[x - 4] if x >= 4 else 0
            p = a + b - c
            nearest = a if abs(p - a) <= abs(p - b) and abs(p - a) <= abs(p - c) else b if abs(p - b) <= abs(p - c) else c
            line[x] = (line[x] + (0, a, b, (a + b) // 2, nearest)[kind]) & 255
        pixels += line
        above = line
    return width, height, bytes(pixels)


def display_ids(cell):
    """The display id of each display_data and update_display_data message, None for an item without one."""
    return [m["content"].get("transient", {}).get("display_id") for m in cell.messages
            if m["msg_type"] in ("display_data", "update_display_data")]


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


@pytest.mark.posix
def test_a_png_arrives_whole(kernel):
    kernel.ok(HJ, "hj")
    cell = kernel.ok(PIXELS + 'hj_png(rgba, 3, 2); puts("after");')
    shown = outputs(cell)
    assert [kind for kind, _ in shown] == ["display_data", "stdout"]
    assert list(shown[0][1]) == ["image/png"]
    assert png_pixels(base64.b64decode(shown[0][1]["image/png"])) == (3, 2, RGBA)


@pytest.mark.posix
def test_a_png_that_cannot_be_encoded_is_reported(kernel):
    kernel.ok(HJ, "hj")
    cell = kernel.ok(PIXELS + 'hj_area a = hj_display_open();\n'
                              'hj_display_update(&a); hj_png(rgba, 0, 2); hj_text("not in the area");')
    assert outputs(cell) == [("stderr", "hj_png: cannot encode a 0x2 image\n"), item({"text/plain": "not in the area"})]
    assert display_ids(cell) == [None]


@pytest.mark.posix
def test_an_area_redraws_in_place(kernel):
    kernel.ok(HJ, "hj")
    cell = kernel.ok(AREA + 'hj_text("below the area");', "area")
    update = "update_display_data"
    assert outputs(cell) == [item({"image/svg+xml": "<svg>1</svg>"}), (update, {"image/svg+xml": "<svg>2</svg>"}),
                             (update, {"image/svg+xml": "<svg>3</svg>"}),
                             (update, {"text/markdown": "# Area", "text/plain": "# Area"}),
                             item({"text/plain": "below the area"})]
    ids = display_ids(cell)
    assert ids[0] and ids[:4] == [ids[0]] * 4 and ids[4] is None
    again = display_ids(kernel.ok(AREA, "area"))  # the same cell, run again
    assert again == [again[0]] * 4 and again[0] != ids[0]  # a new area each run


@pytest.mark.posix
def test_two_areas_take_turns(kernel):
    kernel.ok(HJ, "hj")
    cell = kernel.ok('hj_area plot = hj_display_open(), status = hj_display_open();\n'
                     'for (int i = 0; i < 3; i++) {\n'
                     '    char s[16]; snprintf(s, sizeof s, "step %d", i);\n'
                     '    hj_display_update(&plot); hj_svg(s);\n'
                     '    hj_display_update(&status); hj_text(s);\n'
                     '}')
    ids = display_ids(cell)
    assert len(set(ids)) == 2 and ids == ids[:2] * 3
    assert [m["msg_type"] for m in cell.messages if "display" in m["msg_type"]] == ["display_data"] * 2 + ["update_display_data"] * 4


@pytest.mark.linux
def test_an_area_in_a_global_is_updated_from_a_later_cell(kernel):
    kernel.ok(HJ + "\nhj_area status;", "hj")
    first = kernel.ok('status = hj_display_open(); hj_display_update(&status); hj_text("working");')
    later = kernel.ok('hj_display_update(&status); hj_text("done");')
    assert outputs(first) == [item({"text/plain": "working"})]
    assert outputs(later) == [("update_display_data", {"text/plain": "done"})]
    assert display_ids(first) == display_ids(later)


def write_program(folder, body):
    """A C file using hj.h; returns its path."""
    path = os.path.join(folder, "show.c")
    with open(path, "w") as f:
        f.write(f"#include <hj.h>\n#include <stdio.h>\nint main(void) {{\n{body}\nreturn 0;\n}}\n")
    return path


def build_program(folder, body, compiler="cc", flags=()):
    """A program using hj.h, built with hj.c as an application would be; returns its path."""
    need(compiler)
    exe = os.path.join(folder, "show")
    language = ["-x", "c++"] if compiler == "c++" else []
    subprocess.run([compiler, *flags, "-I", INCLUDE, "-o", exe, *language, write_program(folder, body),
                    os.path.join(INCLUDE, "hj.c"), "-lm"], check=True)
    return exe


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


AREA = ('hj_area a = hj_display_open();\n'
        'for (int i = 1; i <= 3; i++) { char s[16]; snprintf(s, sizeof s, "<svg>%d</svg>", i); hj_display_update(&a); hj_svg(s); }\n'
        'hj_display_update(&a); hj_markdown("# Area");\n')


@pytest.mark.parametrize("compiler,flags", [("cc", ["-std=c99", "-pedantic"]), ("c++", []), ("tcc", [])])
def test_an_application_builds_cleanly_and_writes_files(compiler, flags, tmp_path):
    strict = [] if compiler == "tcc" else ["-Wall", "-Wextra", "-Werror"]
    exe = build_program(tmp_path, PROGRAM + AREA + PIXELS + "hj_png(rgba, 3, 2);", compiler, [*flags, *strict])
    env = {k: v for k, v in os.environ.items() if k != "HJ_DISPLAY"}
    run = subprocess.run([exe], cwd=tmp_path, env=env, capture_output=True, text=True, check=True)
    # an area is one file, rewritten by its items of the same type
    assert run.stdout == "hj_out/1.md\nhj_out/1.svg\nhj_out/1.bin\nplain\nhj_out/2.svg\nhj_out/2.md\nhj_out/1.png\n"
    out = os.path.join(tmp_path, "hj_out")
    with open(os.path.join(out, "1.svg")) as f:
        assert f.read() == "<svg/>"
    with open(os.path.join(out, "2.svg")) as f:
        assert f.read() == "<svg>3</svg>"
    with open(os.path.join(out, "1.png"), "rb") as f:
        assert png_pixels(f.read()) == (3, 2, RGBA)


def test_hj_c_under_the_sanitizers(tmp_path):
    """libhj.so is not built with the sanitizers (cells are not), so its code runs under them here."""
    sanitize = ["-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    body = PROGRAM + AREA + PIXELS + "hj_png(rgba, 3, 2); hj_png(rgba, 0, 2);\n" + \
        "static unsigned char big[300 * 200 * 4]; for (int i = 0; i < (int)sizeof big; i++) big[i] = (unsigned char)(i * 7);\n" + \
        "hj_png(big, 300, 200); hj_text(\"tab\\t\\\"q\\\" \\x01\");"
    exe = build_program(tmp_path, body, "cc", sanitize)
    env = {k: v for k, v in os.environ.items() if k not in ("HJ_DISPLAY", "ASAN_OPTIONS", "UBSAN_OPTIONS")}
    run = subprocess.run([exe], cwd=tmp_path, env=env, capture_output=True, text=True)
    assert run.returncode == 0, run.stderr
    assert run.stderr == "hj_png: cannot encode a 0x2 image\n"
    with open(os.path.join(tmp_path, "hj_out", "2.png"), "rb") as f:
        assert png_pixels(f.read()) == (300, 200, bytes(i * 7 % 256 for i in range(300 * 200 * 4)))


@pytest.mark.posix
def test_programs_a_cell_starts_show_items_under_it(kernel, tmp_path):
    exe = build_program(tmp_path, 'puts("from the program"); hj_text("its item");')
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
