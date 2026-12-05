"""End-to-end tests: run HJNKernel with echo_kernel.py and with the C kernel, talking to them like Jupyter does.

    pip install jupyter_client
    python tests/test_bridge.py [path/to/HJNKernel]   (default: build/HJNKernel)
"""
import os
import signal
import subprocess
import sys
import tempfile
import time

from jupyter_client import BlockingKernelClient
from jupyter_client.connect import write_connection_file

HERE = os.path.dirname(os.path.abspath(__file__))
EXE = ".exe" if os.name == "nt" else ""
BRIDGE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "..", "build", "HJNKernel" + EXE)
CKERNEL = os.path.join(os.path.dirname(BRIDGE), "ckernel" + EXE)


def start(kernel_cmd):
    conn_file, _ = write_connection_file(os.path.join(tempfile.mkdtemp(), "conn.json"), ip="127.0.0.1", key=b"secret")
    # Like Jupyter: the bridge leads its own process group, which receives interrupts.
    proc = subprocess.Popen([BRIDGE, conn_file, *kernel_cmd], start_new_session=True)
    kc = BlockingKernelClient(connection_file=conn_file)
    kc.load_connection_file()
    kc.start_channels()
    kc.wait_for_ready(timeout=30)  # also waits until IOPub is subscribed
    return proc, kc


def execute(kc, code, metadata=None, meanwhile=None):
    """Runs a cell (and meanwhile(), if given); returns (execute_reply content, IOPub messages between busy and idle)."""
    content = {"code": code, "silent": False, "store_history": True,
               "user_expressions": {}, "allow_stdin": False, "stop_on_error": True}
    msg = kc.session.msg("execute_request", content, metadata=metadata or {})
    kc.shell_channel.send(msg)
    if meanwhile:
        meanwhile()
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


def test_c():
    proc, kc = start([CKERNEL])
    try:
        info = kc.kernel_info(reply=True, timeout=30)
        assert info["content"]["language_info"]["name"] == "c"

        def run(code, cell_id):
            return execute(kc, code, metadata={"cellId": cell_id})

        assert run("#include <stdio.h>", "includes")[0]["status"] == "ok"
        assert run("int square(int x) { return x * x; }", "square")[0]["status"] == "ok"
        reply, out = run('printf("%d\\n", square(7));', "print")
        assert reply["status"] == "ok" and streams(out) == "49\n"

        # re-running a cell replaces its definition
        run("int square(int x) { return x * x * x; }", "square")
        assert streams(run('printf("%d\\n", square(7));', "print")[1]) == "343\n"

        # a cell that defines main() is a whole program
        assert streams(run('int main(void) { puts("program"); return 0; }', "program")[1]) == "program\n"

        reply, out = run('printf("%d\\n", nope);', "typo")
        assert reply["status"] == "error" and "nope" in reply["evalue"]

        reply, out = run('fprintf(stderr, "oops\\n"); return 3;', "exit")
        assert streams(out, "stderr") == "oops\n" and "exit code 3" in reply["evalue"]

        # "//%cflags:" and "//%ldflags:" lines add compiler and linker flags
        assert run("//%cflags: -DANSWER=42", "flags")[0]["status"] == "ok"
        assert streams(run('printf("%d\\n", ANSWER);', "print")[1]) == "42\n"
        reply, out = run('//%ldflags: -lnosuchlib\nputs("x");', "link")
        assert reply["status"] == "error" and "nosuchlib" in reply["evalue"]

        assert kc.hb_channel.is_beating()

        if os.name != "nt":  # on Windows an interrupt restarts the kernel instead
            def interrupt_message():
                time.sleep(1)
                kc.control_channel.send(kc.session.msg("interrupt_request", {}))
                assert kc.control_channel.get_msg(timeout=10)["msg_type"] == "interrupt_reply"

            def interrupt_signal():  # Jupyter's default interrupt_mode
                time.sleep(1)
                os.killpg(proc.pid, signal.SIGINT)

            for interrupt in (interrupt_message, interrupt_signal):
                reply, out = execute(kc, "while (1) {}", {"cellId": "loop"}, meanwhile=interrupt)
                assert reply["status"] == "error" and "signal 2" in reply["evalue"]
                # only the program died: the kernel and its definitions are still there
                assert streams(run('printf("%d\\n", square(2));', "print")[1]) == "8\n"

        kc.control_channel.send(kc.session.msg("shutdown_request", {"restart": False}))
        assert kc.control_channel.get_msg(timeout=10)["msg_type"] == "shutdown_reply"
        proc.wait(timeout=10)
    finally:
        kc.stop_channels()
        proc.kill()


if __name__ == "__main__":
    test_echo()
    test_c()
    print("ok")
