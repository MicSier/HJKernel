"""End-to-end test: runs HJNKernel with echo_kernel.py and talks to it like Jupyter does.

    pip install jupyter_client
    python tests/test_bridge.py [path/to/HJNKernel]   (default: build/HJNKernel)
"""
import os
import subprocess
import sys
import tempfile

from jupyter_client import BlockingKernelClient
from jupyter_client.connect import write_connection_file

HERE = os.path.dirname(os.path.abspath(__file__))
EXE = ".exe" if os.name == "nt" else ""
BRIDGE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "..", "build", "HJNKernel" + EXE)


def start(kernel_cmd):
    conn_file, _ = write_connection_file(os.path.join(tempfile.mkdtemp(), "conn.json"), ip="127.0.0.1", key=b"secret")
    proc = subprocess.Popen([BRIDGE, conn_file, *kernel_cmd])
    kc = BlockingKernelClient(connection_file=conn_file)
    kc.load_connection_file()
    kc.start_channels()
    kc.wait_for_ready(timeout=30)  # also waits until IOPub is subscribed
    return proc, kc


def execute(kc, code, metadata=None):
    """Runs a cell; returns (execute_reply content, IOPub messages between busy and idle)."""
    content = {"code": code, "silent": False, "store_history": True,
               "user_expressions": {}, "allow_stdin": False, "stop_on_error": True}
    msg = kc.session.msg("execute_request", content, metadata=metadata or {})
    kc.shell_channel.send(msg)
    outputs = []
    while True:
        m = kc.get_iopub_msg(timeout=30)
        if m["parent_header"].get("msg_id") != msg["header"]["msg_id"]:
            continue
        if m["msg_type"] == "status":
            if m["content"]["execution_state"] == "idle":
                break
            continue
        outputs.append(m)
    return kc.get_shell_msg(timeout=30)["content"], outputs


def streams(outputs, name="stdout"):
    return "".join(m["content"]["text"] for m in outputs if m["msg_type"] == "stream" and m["content"]["name"] == name)


def test_echo():
    proc, kc = start([sys.executable, os.path.join(HERE, "echo_kernel.py")])
    try:
        info = kc.kernel_info(reply=True, timeout=30)
        assert info["msg_type"] == "kernel_info_reply"
        assert info["content"]["language_info"]["name"] == "echo"

        reply, out = execute(kc, "hello é")
        assert reply["status"] == "ok" and reply["execution_count"] == 1
        assert out[0]["msg_type"] == "execute_input"
        assert streams(out) == "hello é"

        reply, out = execute(kc, "with id", metadata={"cellId": "abc"})
        assert streams(out, "stderr") == "cell abc"

        reply, out = execute(kc, "error: boom")
        assert reply["status"] == "error" and reply["evalue"] == "error: boom"
        assert [m["msg_type"] for m in out] == ["execute_input", "error"]

        kc.complete("x", 1)  # unknown requests are ignored, not fatal
        assert kc.history(reply=True, timeout=30)["content"]["history"] == []

        reply, out = execute(kc, "exit")
        assert reply["status"] == "error" and "died" in reply["evalue"]
        assert proc.wait(timeout=10) != 0  # bridge exits so Jupyter can restart it
    finally:
        kc.stop_channels()
        proc.kill()


if __name__ == "__main__":
    test_echo()
    print("ok")
