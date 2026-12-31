"""The bridge speaks Jupyter's protocol for any kernel: here the echo kernel, and the C kernel's basics."""
import sys
import os
import signal
import time

import pytest


def test_kernel_info_comes_from_the_kernel(echo):
    info = echo.kc.kernel_info(reply=True, timeout=30)
    assert info["msg_type"] == "kernel_info_reply"
    assert info["content"]["language_info"]["name"] == "echo"


def test_kernel_info_reply_has_the_fields_jupyter_needs(c_kernel):
    content = c_kernel.kc.kernel_info(reply=True, timeout=30)["content"]
    assert content["status"] == "ok"
    assert content["protocol_version"] == "5.3"
    assert content["implementation"] == "HJNKernel"
    assert content["implementation_version"]
    assert content["banner"]
    assert content["help_links"] == []
    assert content["debugger"] is (sys.platform == "linux")  # the Variables panel
    language = content["language_info"]
    assert (language["name"], language["mimetype"], language["file_extension"]) == ("c", "text/x-csrc", ".c")


def test_execute_sends_input_then_output(echo):
    cell = echo.run("hello é")
    assert cell.status == "ok"
    assert cell.reply["execution_count"] == 1
    assert cell.messages[0]["msg_type"] == "execute_input"
    assert cell.stdout == "hello é"


def test_execution_count_counts_every_stored_cell(echo):
    """Errors count too; input and reply carry the same number."""
    counts = []
    for code in ("one", "error: two", "three"):
        cell = echo.run(code)
        counts.append((cell.messages[0]["content"]["execution_count"], cell.reply["execution_count"]))
    assert counts == [(1, 1), (2, 2), (3, 3)]


@pytest.mark.parametrize("silent", [True, False])
def test_cell_not_stored_keeps_the_count(echo, silent):
    echo.run("one")
    assert echo.finish(echo.execute("not stored", silent=silent, store_history=False)).reply["execution_count"] == 1
    assert echo.run("two").reply["execution_count"] == 2


def test_silent_cell_publishes_nothing(echo):
    """Jupyter's rule for silent=True: no input or output on IOPub, only busy and idle."""
    cell = echo.finish(echo.execute("quiet", silent=True))
    assert cell.status == "ok"
    assert [m["msg_type"] for m in cell.all] == ["status", "status"]


def test_busy_comes_first_and_idle_last(echo):
    cell = echo.run("hello")
    assert [(m["msg_type"], m["content"].get("execution_state")) for m in cell.all] == [
        ("status", "busy"), ("execute_input", None), ("stream", None), ("status", "idle")]


def test_cell_id_reaches_the_kernel(echo):
    assert echo.run("with id", "abc").stderr == "cell abc"


def test_execution_count_reaches_the_kernel(echo):
    """In a count frame before the cell, only when the cell counts."""
    echo.run("one")
    assert echo.run("count?").stdout == "2"
    assert echo.finish(echo.execute("count?", store_history=False)).stdout == "no count"


def test_error_reply(echo):
    cell = echo.run("error: boom")
    assert cell.status == "error"
    assert cell.evalue == "error: boom"
    assert [m["msg_type"] for m in cell.messages] == ["execute_input", "error"]


def test_unknown_request_is_ignored(echo):
    echo.kc.shell_channel.send(echo.kc.session.msg("no_such_request", {}))
    assert echo.kc.history(reply=True, timeout=30)["content"]["history"] == []


def test_completion_inspection_and_is_complete_get_empty_answers(start, echo_argv, tmp_path):
    """JupyterLab sends these on Tab, Shift+Tab and in consoles; the bridge answers them without the kernel."""
    log = os.path.join(tmp_path, "bridge.err")
    k = start(echo_argv, log=log)
    complete = k.kc.complete("pri", 3, reply=True, timeout=30)["content"]
    assert complete == {"status": "ok", "matches": [], "cursor_start": 3, "cursor_end": 3, "metadata": {}}
    inspect = k.kc.inspect("printf", 3, reply=True, timeout=30)["content"]
    assert inspect == {"status": "ok", "found": False, "data": {}, "metadata": {}}
    k.kc.is_complete("int x")
    assert k.kc.get_shell_msg(timeout=30)["content"] == {"status": "unknown"}
    with open(log) as f:
        assert "Unhandled" not in f.read()


def test_heartbeat(c_kernel):
    assert c_kernel.kc.hb_channel.is_beating()


@pytest.mark.parametrize("restart", [False, True])
def test_shutdown(c_kernel, restart):
    k = c_kernel
    k.kc.control_channel.send(k.kc.session.msg("shutdown_request", {"restart": restart}))
    reply = k.kc.control_channel.get_msg(timeout=10)
    assert reply["msg_type"] == "shutdown_reply"
    assert reply["content"] == {"status": "ok", "restart": restart}
    k.proc.wait(timeout=10)


def test_bridge_exits_when_the_kernel_dies(echo):
    assert "died" in echo.fails("exit").evalue
    assert echo.proc.wait(timeout=10) != 0  # so that Jupyter restarts it


@pytest.mark.linux
def test_kernel_that_dies_during_a_cell_takes_its_processes_along(c_kernel):
    k = c_kernel
    cell = k.execute('#include <stdio.h>\nputs("running"); for (;;) {}')
    k.wait_for(cell, "running\n")
    os.kill(k.ckernel(), signal.SIGKILL)  # the host goes on running the cell
    assert "died" in k.finish(cell).evalue
    assert k.proc.wait(timeout=10) != 0
    deadline = time.monotonic() + 10
    while k.running() and time.monotonic() < deadline:
        time.sleep(0.05)
    assert k.running() == []
