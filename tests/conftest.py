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
import tempfile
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


def committed(folder, name):
    """The text of folder/name as last committed, so that outputs saved while trying a notebook in JupyterLab, or edits to
    it, do not count; from the disk when git does not have it (a source archive)."""
    r = subprocess.run(["git", "-C", folder, "show", f"HEAD:./{name}"], capture_output=True, text=True, encoding="utf-8")
    if r.returncode == 0:
        return r.stdout
    with open(os.path.join(folder, name), encoding="utf-8") as f:
        return f.read()


class Cell:
    """One run of a cell: its execute_reply and its IOPub messages between busy and idle (all: with them)."""

    def __init__(self, code, msg_id):
        self.code, self.msg_id, self.messages, self.all, self.done, self.reply = code, msg_id, [], [], False, None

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


def group(pgid):
    """The processes in a process group, as (pid, ppid, state, name) from Linux's /proc."""
    found = []
    for entry in os.listdir("/proc"):
        try:
            with open(f"/proc/{entry}/stat") as f:
                stat = f.read()
        except (OSError, ValueError):
            continue
        fields = stat[stat.rindex(")") + 2:].split()  # the name, in brackets, may hold spaces
        if entry.isdigit() and int(fields[2]) == pgid:
            found.append((int(entry), int(fields[1]), fields[0], stat[stat.index("(") + 1:stat.rindex(")")]))
    return found


class Kernel:
    """The bridge running one kernel, and a client connected to it. log: a file for the bridge's stderr."""

    def __init__(self, argv, env, folder, log=None):
        self.name = os.path.basename(argv[-1]) + (f" with CC={env['CC']}" if env.get("CC") else "")
        self.tmp, self.pid = env["TMPDIR"], None
        conn_file, _ = write_connection_file(os.path.join(folder, "conn.json"), ip="127.0.0.1", key=b"secret")
        # Like Jupyter: the bridge leads its own process group, which receives interrupts.
        err = open(log, "w") if log else None
        self.folder = folder  # the kernel's working directory, as a notebook's folder is
        self.proc = subprocess.Popen([BRIDGE, conn_file, *argv], env=env, cwd=folder, start_new_session=True, stderr=err)
        if err:
            err.close()
        self.kc = BlockingKernelClient(connection_file=conn_file)
        self.kc.load_connection_file()
        self.kc.start_channels()
        self.wait_until_ready()

    def wait_until_ready(self, timeout=30):
        """Like jupyter_client's wait_for_ready(), which waits 0.2 s each time IOPub missed a message, but with
        short waits: IOPub drops what the bridge publishes before the subscription has reached it."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            msg_id = self.kc.kernel_info()
            try:
                while self.kc.get_shell_msg(timeout=max(0.01, deadline - time.monotonic()))["parent_header"].get("msg_id") != msg_id:
                    pass
                while self.kc.get_iopub_msg(timeout=0.02)["parent_header"].get("msg_id") != msg_id:
                    pass
                return
            except queue.Empty:
                pass
        pytest.fail(f"the bridge ({self.name}) did not answer within {timeout} s")

    def __repr__(self):
        return f"<{self.name}>"

    def execute(self, code, cell_id=None, silent=False, store_history=True):
        """Sends a cell and returns at once; wait_for() and finish() follow it."""
        content = {"code": code, "silent": silent, "store_history": store_history,
                   "user_expressions": {}, "allow_stdin": False, "stop_on_error": True}
        msg = self.kc.session.msg("execute_request", content, metadata={"cellId": cell_id} if cell_id else {})
        self.kc.shell_channel.send(msg)
        return Cell(code, msg["header"]["msg_id"])

    def _read(self, cell, timeout):
        m = self.kc.get_iopub_msg(timeout=timeout)
        if m["parent_header"].get("msg_id") != cell.msg_id:
            return
        cell.all.append(m)
        if m["msg_type"] != "status":
            cell.messages.append(m)
        elif m["content"]["execution_state"] == "idle":
            cell.done = True

    def wait_for(self, cell, text, stream="stdout", timeout=10):
        """Waits until the running cell has printed text."""
        deadline = time.monotonic() + timeout
        while text not in cell.stream(stream):
            assert not cell.done, f"{cell!r} ended without printing {text!r}; it printed {cell.stream(stream)!r}"
            try:
                self._read(cell, max(0.01, deadline - time.monotonic()))
            except queue.Empty:
                pytest.fail(f"{text!r} did not arrive within {timeout} s; {cell!r} printed {cell.stream(stream)!r}")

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

    def ckernel(self):
        """The C kernel's process id (Linux)."""
        if self.pid is None:
            self.pid = next(p for p, parent, _, name in group(self.proc.pid) if parent == self.proc.pid and name == "ckernel")
        return self.pid

    def group(self):
        """The processes of the bridge's group (Linux): the bridge, the kernel, the hosts, compilers..."""
        return group(self.proc.pid)

    def running(self):
        """The processes of the bridge's group that have not ended."""
        return [p for p in group(self.proc.pid) if p[2] != "Z"]

    def scratch(self):
        """The C kernel's scratch directory."""
        return os.path.join(self.tmp, f"ckernel-{self.ckernel()}")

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


def new_kernel(folder, argv, log=None, **env):
    """The bridge with a kernel. The kernel's scratch files go to folder, and CC is unset unless env sets it."""
    full_env = dict(os.environ, TMPDIR=str(folder), XDG_CACHE_HOME=os.path.join(folder, "cache"))  # //%use: builds
    full_env.pop("CC", None)
    full_env.update(env)
    return Kernel(argv, full_env, tempfile.mkdtemp(prefix="kernel", dir=folder), log)


@pytest.fixture
def start(tmp_path):
    """start(argv, log=None, **env) starts new_kernel(); it ends with the test."""
    kernels = []

    def start(argv, log=None, **env):
        kernels.append(new_kernel(tmp_path, argv, log, **env))
        return kernels[-1]

    yield start
    for k in kernels:
        k.close()


@pytest.fixture
def echo_argv():
    return [sys.executable, os.path.join(HERE, "echo_kernel.py")]


@pytest.fixture
def echo(start, echo_argv):
    return start(echo_argv)


@pytest.fixture(params=["tcc", "cc"])
def compiler(request):
    """Tests that build cells run once with each compiler."""
    need(request.param)
    return request.param


def writes_dwarf(compiler, tmp_path):
    """Whether the compiler writes the DWARF debug information types come from (TinyCC 0.9.27 does not)."""
    src, lib = os.path.join(tmp_path, "probe.c"), os.path.join(tmp_path, "probe.so")
    with open(src, "w") as f:
        f.write("int probe;\n")
    flag = "-gdwarf" if compiler == "tcc" else "-g"
    subprocess.run([compiler, flag, "-shared", "-fPIC", "-o", lib, src], check=True, capture_output=True)
    with open(lib, "rb") as f:
        return b".debug_info" in f.read()


@pytest.fixture
def typed(compiler, tmp_path):
    """For tests of what the kernel reads from debug information."""
    if not writes_dwarf(compiler, tmp_path):
        pytest.skip(f"{compiler} writes no DWARF: globals are compared by size alone")


@pytest.fixture
def kernel(start, compiler):
    """The C kernel, building cells with the compiler of this run."""
    return start([CKERNEL], CC=compiler)


@pytest.fixture(scope="module", params=["tcc", "cc"])
def shared_kernel(request, tmp_path_factory):
    """One C kernel per compiler for all tests of a module, for tests of a cell or two that leave nothing behind."""
    need(request.param)
    k = new_kernel(tmp_path_factory.mktemp("shared"), [CKERNEL], CC=request.param)
    yield k
    k.close()


@pytest.fixture
def start_c(start):
    """start_c(**env) starts the C kernel with these environment variables."""
    return lambda **env: start([CKERNEL], **env)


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
        env = dict(os.environ, JUPYTER_PATH=folder, TMPDIR=str(tmp_path), XDG_CACHE_HOME=os.path.join(tmp_path, "cache"))
        env.pop("CC", None)
        return env
    return kernel_spec
