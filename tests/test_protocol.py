"""The bridge speaks Jupyter's protocol for any kernel: here the echo kernel, and the C kernel's basics."""
def test_kernel_info_comes_from_the_kernel(echo):
    info = echo.kc.kernel_info(reply=True, timeout=30)
    assert info["msg_type"] == "kernel_info_reply"
    assert info["content"]["language_info"]["name"] == "echo"


def test_execute_sends_input_then_output(echo):
    cell = echo.run("hello é")
    assert cell.status == "ok"
    assert cell.reply["execution_count"] == 1
    assert cell.messages[0]["msg_type"] == "execute_input"
    assert cell.stdout == "hello é"


def test_cell_id_reaches_the_kernel(echo):
    assert echo.run("with id", "abc").stderr == "cell abc"


def test_error_reply(echo):
    cell = echo.run("error: boom")
    assert cell.status == "error"
    assert cell.evalue == "error: boom"
    assert [m["msg_type"] for m in cell.messages] == ["execute_input", "error"]


def test_unknown_request_is_ignored(echo):
    echo.kc.complete("x", 1)
    assert echo.kc.history(reply=True, timeout=30)["content"]["history"] == []


def test_bridge_exits_when_the_kernel_dies(echo):
    assert "died" in echo.fails("exit").evalue
    assert echo.proc.wait(timeout=10) != 0  # so that Jupyter restarts it


def test_c_kernel_info(c_kernel):
    info = c_kernel.kc.kernel_info(reply=True, timeout=30)
    assert info["content"]["language_info"]["name"] == "c"


def test_heartbeat(c_kernel):
    assert c_kernel.kc.hb_channel.is_beating()


def test_shutdown(c_kernel):
    k = c_kernel
    k.kc.control_channel.send(k.kc.session.msg("shutdown_request", {"restart": False}))
    assert k.kc.control_channel.get_msg(timeout=10)["msg_type"] == "shutdown_reply"
    k.proc.wait(timeout=10)
