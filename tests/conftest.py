"""Shared fixtures: the bridge with a kernel behind it, talked to the way Jupyter does.

Run everything with `./nob test`, which builds first; arguments after `test` go to pytest
(`./nob test -k undo`). HJ_BUILD names another build directory, RG_DIR another RG checkout.
"""
import json
import os
import queue
import shutil
import signal
import subprocess
import sys
import time

import pytest
from jupyter_client import BlockingKernelClient
from jupyter_client.connect import write_connection_file

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
EXE = ".exe" if os.name == "nt" else ""
BUILD = os.path.abspath(os.environ.get("HJ_BUILD", os.path.join(ROOT, "build")))
BRIDGE = os.path.join(BUILD, "HJNKernel" + EXE)
CKERNEL = os.path.join(BUILD, "ckernel" + EXE)


class Cell:
    """One run of a cell: its execute_reply and its IOPub messages between busy and idle."""

    def __init__(self, code, msg_id):
        self.code, self.msg_id, self.messages, self.done, self.reply = code, msg_id, [], False, None

    def stream(self, name):
        return "".join(m["content"]["text"] for m in self.messages
                       if m["msg_type"] == "stream" and m["content"]["name"] == name)

    stdout = property(lambda self: self.stream("stdout"))
    stderr = property(lambda self: self.stream("stderr"))
    status = property(lambda self: self.reply["status"])
    evalue = property(lambda self: self.reply.get("evalue", ""))

    def __repr__(self):  # what a failed assertion shows about the cell
        code = self.code if len(self.code) <= 80 else self.code[:77] + "..."
        state = "running" if self.reply is None else self.status
        error = f": {self.evalue[:300]}" if state == "error" else ""
        return f"<cell {code!r} {state}{error}>"


class Kernel:
    """The bridge running one kernel, and a client connected to it."""

    def __init__(self, argv, env, folder):
        self.name = os.path.basename(argv[-1]) + (f" with CC={env['CC']}" if env.get("CC") else "")
        os.makedirs(folder)
        conn_file, _ = write_connection_file(os.path.join(folder, "conn.json"), ip="127.0.0.1", key=b"secret")
        # Like Jupyter: the bridge leads its own process group, which receives interrupts.
        self.proc = subprocess.Popen([BRIDGE, conn_file, *argv], env=env, start_new_session=True)
        self.kc = BlockingKernelClient(connection_file=conn_file)
        self.kc.load_connection_file()
        self.kc.start_channels()
        self.kc.wait_for_ready(timeout=30)  # also waits until IOPub is subscribed

    def __repr__(self):
        return f"<{self.name}>"

    def execute(self, code, cell_id=None):
        """Sends a cell and returns at once; wait_for() and finish() follow it."""
        content = {"code": code, "silent": False, "store_history": True,
                   "user_expressions": {}, "allow_stdin": False, "stop_on_error": True}
        msg = self.kc.session.msg("execute_request", content, metadata={"cellId": cell_id} if cell_id else {})
        self.kc.shell_channel.send(msg)
        return Cell(code, msg["header"]["msg_id"])

    def _read(self, cell, timeout):
        m = self.kc.get_iopub_msg(timeout=timeout)
        if m["parent_header"].get("msg_id") != cell.msg_id:
            return
        if m["msg_type"] != "status":
            cell.messages.append(m)
        elif m["content"]["execution_state"] == "idle":
            cell.done = True

    def wait_for(self, cell, text, timeout=10):
        """Waits until the running cell has printed text."""
        deadline = time.monotonic() + timeout
        while text not in cell.stdout:
            assert not cell.done, f"{cell!r} ended without printing {text!r}; it printed {cell.stdout!r}"
            try:
                self._read(cell, max(0.01, deadline - time.monotonic()))
            except queue.Empty:
                pytest.fail(f"{text!r} did not arrive within {timeout} s; {cell!r} printed {cell.stdout!r}")

    def finish(self, cell, timeout=60):
        """Waits until the cell has ended, and returns it."""
        try:
            while not cell.done:
                self._read(cell, timeout)
            while cell.reply is None:
                m = self.kc.get_shell_msg(timeout=timeout)
                if m["parent_header"].get("msg_id") == cell.msg_id:
                    cell.reply = m["content"]
        except queue.Empty:
            pytest.fail(f"{cell!r} did not end within {timeout} s; it printed {cell.stdout!r}")
        return cell

    def run(self, code, cell_id=None):
        return self.finish(self.execute(code, cell_id))

    def ok(self, code, cell_id=None):
        """Runs a cell that must succeed."""
        cell = self.run(code, cell_id)
        assert cell.status == "ok", f"{cell!r}" + (f"\nits stderr:\n{cell.stderr}" if cell.stderr else "")
        return cell

    def fails(self, code, cell_id=None):
        """Runs a cell that must fail."""
        cell = self.run(code, cell_id)
        assert cell.status == "error", f"{cell!r} printed {cell.stdout!r}"
        return cell

    def interrupt(self):
        """What Jupyter does with interrupt_mode "signal": SIGINT to the bridge's process group."""
        os.killpg(self.proc.pid, signal.SIGINT)

    def interrupt_request(self):
        """What Jupyter does with interrupt_mode "message", the mode ./nob install chooses."""
        self.kc.control_channel.send(self.kc.session.msg("interrupt_request", {}))
        assert self.kc.control_channel.get_msg(timeout=10)["msg_type"] == "interrupt_reply"

    def close(self):
        self.kc.stop_channels()
        if os.name == "nt":
            self.proc.kill()
        else:
            try:  # the bridge, the kernel and everything the kernel started
                os.killpg(self.proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
        self.proc.wait(timeout=10)


def pytest_configure(config):
    config.addinivalue_line("markers", "posix: needs the host process, which Windows does not have yet")
    config.addinivalue_line("markers", "linux: needs globals carried between cells, which only Linux has")


def pytest_sessionstart(session):
    for exe in (BRIDGE, CKERNEL):
        if not os.path.exists(exe):
            pytest.exit(f"{exe} does not exist: run the tests with ./nob test, which builds first (HJ_BUILD names "
                        "another build directory)", returncode=1)


def pytest_runtest_setup(item):
    if item.get_closest_marker("posix") and os.name == "nt":
        pytest.skip("Windows has no host process yet")
    if item.get_closest_marker("linux") and not sys.platform.startswith("linux"):
        pytest.skip("globals are carried between cells only on Linux")


def need(tool):
    if not shutil.which(tool):
        pytest.skip(f"{tool} is not on the PATH")


@pytest.fixture
def start(tmp_path):
    """start(argv, **env) starts the bridge with a kernel; it ends with the test. The kernel's scratch
    files go to the test's temporary directory, and CC is unset unless env sets it."""
    kernels = []

    def start(argv, **env):
        full_env = dict(os.environ, TMPDIR=str(tmp_path))
        full_env.pop("CC", None)
        full_env.update(env)
        kernels.append(Kernel(argv, full_env, os.path.join(tmp_path, f"kernel{len(kernels)}")))
        return kernels[-1]

    yield start
    for k in kernels:
        k.close()


@pytest.fixture
def echo(start):
    return start([sys.executable, os.path.join(HERE, "echo_kernel.py")])


@pytest.fixture(params=["tcc", "cc"])
def compiler(request):
    """Tests that build cells run once with each compiler."""
    need(request.param)
    return request.param


@pytest.fixture
def kernel(start, compiler):
    """The C kernel, building cells with the compiler of this run."""
    return start([CKERNEL], CC=compiler)


@pytest.fixture
def c_kernel(start):
    """The C kernel choosing its compiler itself: tcc when it is on the PATH, else cc."""
    return start([CKERNEL])


@pytest.fixture
def tcc_kernel(start):
    """The C kernel choosing its compiler itself on a machine with TinyCC."""
    need("tcc")
    return start([CKERNEL])


@pytest.fixture
def kernel_spec(tmp_path):
    """kernel_spec(compiler) returns an environment in which the Jupyter kernel "hjtest" is this build of
    the C kernel, so notebook tests need no `./nob install`."""
    def kernel_spec(compiler=None):
        folder = os.path.join(tmp_path, "jupyter")
        os.makedirs(os.path.join(folder, "kernels", "hjtest"), exist_ok=True)
        spec = {"argv": [BRIDGE, "{connection_file}", CKERNEL], "display_name": "C (test)", "language": "c",
                "env": {"CC": compiler} if compiler else {}}
        with open(os.path.join(folder, "kernels", "hjtest", "kernel.json"), "w") as f:
            json.dump(spec, f)
        env = dict(os.environ, JUPYTER_PATH=folder, TMPDIR=str(tmp_path))
        env.pop("CC", None)
        return env
    return kernel_spec
