"""JupyterLab's Variables panel: debug_request messages on the control channel, answered between cells from the
kernel's "variables" frames (README). Rows open with the number they came with; types come from debug information."""
import os
import signal
import time

import pytest

pytestmark = pytest.mark.linux

DEFS = """#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
struct Vec { double x, y; };
struct Node { int id; struct Vec at; struct Node *next; };
struct Node last = { 2, { 5, 6 }, NULL }, first = { 1, { 3, 4 }, &last };
int grid[3][2] = { { 1, 2 }, { 3, 4 }, { 5, 6 } };
double many[250];
char title[8] = "a \\"q\\"";
struct Flags { unsigned a : 1, b : 3; } flags = { 1, 5 };
int *heap, *bad;
void (*call)(int);
int counter;"""


def debug(kernel, command, **arguments):
    kc = kernel.kc
    msg = kc.session.msg("debug_request", {"type": "request", "seq": 7, "command": command, "arguments": arguments})
    kc.control_channel.send(msg)
    while True:
        r = kc.control_channel.get_msg(timeout=20)
        if r["parent_header"].get("msg_id") == msg["header"]["msg_id"]:
            assert r["msg_type"] == "debug_reply" and r["content"]["command"] == command and r["content"]["request_seq"] == 7
            return r["content"]


def rows(kernel, number=None):
    """name -> (type as the tree shows it, value, number or 0)"""
    r = debug(kernel, "variables", variablesReference=number) if number else debug(kernel, "inspectVariables")
    return {v["name"]: (v.get("type"), v["value"], v["variablesReference"]) for v in r["body"]["variables"]}


def inside(kernel, *path):
    here = rows(kernel)
    for name in path:
        assert here[name][2] > 0, (name, here[name])
        here = rows(kernel, here[name][2])
    return {name: row[0] for name, row in here.items()}


@pytest.fixture
def notebook(kernel, typed):
    kernel.ok(DEFS, "defs")
    kernel.ok("counter++; many[249] = 1.5; heap = malloc(4); *heap = 42; bad = (int *)16;", "run")
    return kernel


def test_the_globals_in_notebook_order(notebook):
    here = rows(notebook)
    assert set(list(here)[:2]) == {"first", "last"} and list(here)[2:] == \
        ["grid", "many", "title", "flags", "bad", "heap", "call", "counter"]
    assert here["counter"] == ("int = 1", "1", 0)
    assert here["grid"][:2] == ("int [3][2]", "{{1, 2}, {3, 4}, {5, 6}}") and here["grid"][2] > 0
    assert here["title"][:2] == ('char [8] = "a \\"q\\""', '"a \\"q\\""')
    assert here["call"][1:] == ("NULL", 0)


def test_structs_arrays_and_pointers_open(notebook):
    assert inside(notebook, "first", "at") == {"x": "double = 3", "y": "double = 4"}
    assert inside(notebook, "grid", "[2]") == {"[0]": "int = 5", "[1]": "int = 6"}
    assert inside(notebook, "first", "next")["id"] == "int = 2"  # a pointer to a struct opens to its members
    assert inside(notebook, "first", "next")["next"] == "struct Node * = NULL"
    assert inside(notebook, "heap") == {"*": "int = 42"}
    assert inside(notebook, "bad") == {"*": "int = (cannot be read)"}
    assert inside(notebook, "flags")["b"].endswith(" = 5")


def test_a_long_array_opens_by_the_hundred(notebook):
    assert list(inside(notebook, "many")) == ["[0..99]", "[100..199]", "[200..249]"]
    part = inside(notebook, "many", "[200..249]")
    assert len(part) == 50 and part["[249]"] == "double = 1.5" and part["[200]"] == "double = 0"


def test_a_huge_array_opens_in_steps(kernel, typed):
    kernel.ok("char huge[3000000];", "defs")
    kernel.ok("huge[2999999] = 7;", "run")
    assert len(inside(kernel, "huge")) <= 100
    assert inside(kernel, "huge", "[2000000..2999999]", "[2990000..2999999]", "[2999900..2999999]")["[2999999]"] == "char = 7"


def test_numbers_from_before_a_cell_open_nothing(notebook):
    old = rows(notebook)["first"][2]
    assert rows(notebook, old)
    notebook.ok("counter = 99;", "next")
    assert rows(notebook, old) == {}
    assert rows(notebook)["counter"][0] == "int = 99"
    assert rows(notebook, 10**6) == {}


def test_a_global_no_cell_has_loaded_opens_too(kernel, typed):
    kernel.ok(DEFS, "defs")
    here = rows(kernel)
    assert here["counter"][1] == "0  (initial value)"
    assert inside(kernel, "first", "at") == {"x": "double = 3", "y": "double = 4"}
    assert rows(kernel, here["first"][2])["next"][2] == 0  # not relocated: it points nowhere yet


def test_without_debug_information_bytes(kernel, compiler, tmp_path):
    from conftest import writes_dwarf
    if writes_dwarf(compiler, tmp_path):
        pytest.skip(f"{compiler} writes DWARF")
    kernel.ok("int counter = 258;", "defs")
    kernel.ok("counter++;", "run")
    assert rows(kernel) == {"counter": (None, "03 01 00 00", 0)}


def test_requests_wait_for_the_running_cell(notebook):
    """And interrupts, on the same channel, do not wait for them."""
    kc = notebook.kc
    notebook.execute("sleep(2); counter = 5;")
    time.sleep(0.5)  # the cell and the request come on different channels: the cell first
    assert rows(notebook)["counter"][1] == "5"
    notebook.execute("sleep(30);")
    time.sleep(0.5)
    ask = kc.session.msg("debug_request", {"type": "request", "seq": 1, "command": "inspectVariables", "arguments": {}})
    kc.control_channel.send(ask)
    start = time.monotonic()
    kc.control_channel.send(kc.session.msg("interrupt_request", {}))
    seen = [kc.control_channel.get_msg(timeout=20)["msg_type"] for _ in range(2)]
    assert seen == ["interrupt_reply", "debug_reply"] and time.monotonic() - start < 10


def test_the_requests_jupyterlab_starts_with(kernel):
    assert kernel.kc.kernel_info(reply=True)["content"]["debugger"] is True
    info = debug(kernel, "debugInfo")["body"]
    assert info["isStarted"] is False and info["breakpoints"] == [] and info["stoppedThreads"] == []
    assert debug(kernel, "initialize")["success"] and debug(kernel, "attach")["success"]
    assert debug(kernel, "debugInfo")["body"]["isStarted"] is True
    assert debug(kernel, "setBreakpoints", breakpoints=[{"line": 1}])["body"]["breakpoints"] == []
    assert debug(kernel, "inspectVariables")["body"]["variables"] == []
    refused = debug(kernel, "evaluate", expression="1")
    assert refused["success"] is False and "only lists variables" in refused["message"]
    assert debug(kernel, "disconnect")["success"]
    assert debug(kernel, "debugInfo")["body"]["isStarted"] is False


def test_a_kernel_without_the_frame(echo):
    assert echo.kc.kernel_info(reply=True)["content"]["debugger"] is False
    assert debug(echo, "inspectVariables")["success"] is False


def test_a_host_process_that_is_gone(kernel):
    """The kernel says so when it is asked; that must not pass for the answer, nor shift the next ones."""
    kernel.ok('#include <unistd.h>\n#include <stdio.h>\nint counter = 1;', "defs")
    pid = int(kernel.ok('counter = 2; printf("%d", (int)getpid());', "run").stdout)
    os.kill(pid, signal.SIGKILL)
    time.sleep(0.3)
    rows(kernel)
    assert "counter" in rows(kernel) and rows(kernel)["counter"][1].endswith("(initial value)")
    assert kernel.ok('printf("%d", counter);').stdout == "1"
