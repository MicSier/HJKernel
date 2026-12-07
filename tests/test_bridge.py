"""End-to-end tests: run HJNKernel with echo_kernel.py and with the C kernel, talking to them like Jupyter does,
and run a small notebook through tests/bench.py.

    pip install jupyter_client nbclient
    python tests/test_bridge.py [path/to/HJNKernel]   (default: build/HJNKernel)
"""
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

import nbformat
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
    """Runs a cell (and meanwhile(), if given); returns (execute_reply content, IOPub messages between busy and idle).
    Each message gets "received", the time.monotonic() at which it arrived."""
    content = {"code": code, "silent": False, "store_history": True,
               "user_expressions": {}, "allow_stdin": False, "stop_on_error": True}
    msg = kc.session.msg("execute_request", content, metadata=metadata or {})
    kc.shell_channel.send(msg)
    if meanwhile:
        meanwhile()
    outputs = []
    while True:
        m = kc.get_iopub_msg(timeout=30)
        m["received"] = time.monotonic()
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

        if os.name != "nt":  # statement cells run in the host process
            # output reaches Jupyter while the cell is still running
            assert run("#include <unistd.h>", "unistd")[0]["status"] == "ok"
            reply, out = run('puts("first"); sleep(2); puts("second");', "sleepy")
            assert reply["status"] == "ok" and streams(out) == "first\nsecond\n"
            first = next(m["received"] for m in out if m["msg_type"] == "stream")
            assert out[-1]["received"] - first > 1.5, "the first line arrived only when the cell ended"

            # a crash ends only the process that ran the cell; its output so far is kept
            reply, out = run('puts("before"); int *p = 0; *p = 1;', "crash")
            assert reply["status"] == "error" and "SIGSEGV" in reply["evalue"] and streams(out) == "before\n"
            assert streams(run('printf("%d\\n", square(2));', "print")[1]) == "8\n"

            # a call to a function that does not exist fails before the cell runs (at load time with TinyCC)
            reply, out = run("no_such_function();", "missing")
            assert reply["status"] == "error" and "no_such_function" in reply["evalue"]

            # "//%time" prints build, load and run times after the cell's output
            reply, out = run('//%time\nputs("timed");', "timed")
            assert re.fullmatch(r"timed\ntime: build [0-9.]+ ms \(t?cc\), load [0-9.]+ ms, fork [0-9.]+ ms, run [0-9.]+ ms\n",
                                streams(out))
            reply, out = run("//%time\nint timed_definition;", "timed-def")
            assert re.fullmatch(r"time: build [0-9.]+ ms \(t?cc\)\n", streams(out))

            # a statement that TinyCC would also take as an old-style declaration ("int call();") still runs
            run("int calls;\nvoid call(void) { calls++; }", "call-def")
            assert run("call();", "call")[0]["status"] == "ok"
            assert streams(run('printf("%d\\n", calls);', "calls")[1]) == ("1\n" if sys.platform.startswith("linux") else "0\n")

        if os.name != "nt" and shutil.which("tcc"):  # TinyCC builds the cells, and cc what TinyCC cannot
            which = '#ifdef __TINYC__\nputs("tcc");\n#else\nputs("cc");\n#endif'
            assert streams(run(which, "which")[1]) == "tcc\n"

            # a statement cell that TinyCC rejects is built with cc, and says so
            reply, out = run('#include <complex.h>\nprintf("%.0f\\n", cimag(2 * I));', "complex-statement")
            assert reply["status"] == "ok" and streams(out) == "2\n"
            assert re.fullmatch(r'note: built with cc: tcc reported ".*error.*"\n', streams(out, "stderr"))
            assert streams(run(which, "which")[1]) == "tcc\n"

            # while a definition needs cc, every cell builds with cc
            reply, out = run("#include <complex.h>\ndouble complex unit = I;", "complex")
            assert reply["status"] == "ok"
            assert streams(out, "stderr").startswith("note: cells build with cc while this definition is in use: tcc reported")
            assert streams(run(which, "which")[1]) == "cc\n"
            reply, out = run('//%time\nprintf("%.0f\\n", cimag(unit));', "use-complex")
            assert re.fullmatch(r"1\ntime: build [0-9.]+ ms \(cc\), load .*\n", streams(out))
            run("int no_complex;", "complex")  # the definition is replaced
            assert streams(run(which, "which")[1]) == "tcc\n"

            # TinyCC's warnings about the cell itself show, and a definition's do not repeat in every cell
            run("int no_value(void) { }", "no-value")
            reply, out = run('printf("%d\\n", abs(-3));', "abs")
            assert streams(out) == "3\n" and streams(out, "stderr") == "cell:1: warning: implicit declaration of function 'abs'\n"
            assert streams(run('puts("quiet");', "quiet")[1], "stderr") == ""

            # a definition that TinyCC cannot compile is named by its error at file scope
            reply, out = run("#include <link.h>", "link")
            assert "bits/link.h" not in streams(out, "stderr") and re.fullmatch(r'note: .*"link\.h:[0-9]+: error: .*"\n', streams(out, "stderr"))
            run("int no_link;", "link")

            # glibc 2.41 and later load a library only if it has a GNU_STACK program header, which TinyCC does not write
            reply, out = run("""#include <elf.h>
#include <string.h>
struct dl_phdr_info { Elf64_Addr dlpi_addr; const char *dlpi_name; const Elf64_Phdr *dlpi_phdr; Elf64_Half dlpi_phnum; };
int dl_iterate_phdr(int (*callback)(struct dl_phdr_info *, size_t, void *), void *data);
static int count_cells(struct dl_phdr_info *info, size_t size, void *counts)
{
    int ok = 0;
    for (int i = 0; strstr(info->dlpi_name, "/cell") && i < info->dlpi_phnum; i++)
        ok |= info->dlpi_phdr[i].p_type == PT_GNU_STACK && !(info->dlpi_phdr[i].p_flags & PF_X);
    ((int *)counts)[ok] += strstr(info->dlpi_name, "/cell") != 0;
    return (int)(size * 0);
}""", "phdr-def")
            assert reply["status"] == "ok" and streams(out, "stderr") == ""
            reply, out = run('int counts[2] = {0, 0}; dl_iterate_phdr(count_cells, counts); printf("%d %d\\n", counts[0], counts[1] > 0);', "phdr")
            assert streams(out) == "0 1\n", "cell libraries without a GNU_STACK program header: " + streams(out)

            # "//%cc:" chooses the compiler for the session
            run("//%cc: cc", "choose")
            assert streams(run(which, "which")[1]) == "cc\n"
            run("//%cc: tcc", "choose")
            assert streams(run(which, "which")[1]) == "tcc\n"

        if sys.platform.startswith("linux"):  # globals keep their values from one statement cell to the next
            assert run("int counter = 0;", "counter")[0]["status"] == "ok"
            for expected in ("1\n", "2\n", "3\n"):
                assert streams(run('counter++; printf("%d\\n", counter);', "count")[1]) == expected
            reply, out = run("int counter = 0;", "counter")  # running a definition again resets its globals
            assert streams(out, "stderr") == "reset: counter (definition re-run)\n"
            assert streams(run('counter++; printf("%d\\n", counter);', "count")[1]) == "1\n"

            run("int a[3];", "array")
            run("a[0] = 7;", "set-a")
            assert streams(run("int a[4];", "array")[1], "stderr") == "reset: a (definition re-run)\n"
            assert streams(run('printf("%d\\n", a[0]);', "get-a")[1]) == "0\n"

            # a global whose size another cell changes starts again from its initializer
            for code, cell_id in (("#define N 3", "n"), ("int b[N];", "b"), ("b[0] = 7;", "set-b"), ("#define N 4", "n")):
                assert run(code, cell_id)[0]["status"] == "ok"
            reply, out = run('printf("%d\\n", b[0]);', "get-b")
            assert streams(out, "stderr") == "reset: b (size changed)\n" and streams(out) == "0\n"

            # earlier libraries stay loaded, so a pointer into one still works
            run("const char *message;", "message")
            run('message = "set in an earlier cell";', "set-message")
            assert streams(run("puts(message);", "use-message")[1]) == "set in an earlier cell\n"

            # the host keeps checkpoints: a crash or exit() rolls the globals back to before the cell
            def count():
                return streams(run('counter++; printf("%d\\n", counter);', "count")[1])

            run("#include <stdlib.h>\nint counter = 0;", "counter")
            assert [count(), count()] == ["1\n", "2\n"]
            reply, out = run("counter = 100; int *p = 0; *p = 1;", "crash")
            assert "SIGSEGV" in reply["evalue"] and "as it was before the cell" in reply["evalue"]
            reply, out = run("counter = 100; exit(3);", "exit")
            assert "exit(3)" in reply["evalue"] and "as it was before the cell" in reply["evalue"]
            assert count() == "3\n"

            # an interrupt between cells does no harm
            os.killpg(proc.pid, signal.SIGINT)
            time.sleep(0.5)
            assert count() == "4\n"

            # "//%undo" goes back to before the last statement cell, three times at most
            assert [count(), count()] == ["5\n", "6\n"]
            for left in (2, 1, 0):
                reply, out = run("//%undo", "undo")
                assert reply["status"] == "ok", reply
                assert streams(out) == 'undo: back to before `counter++; printf("%d\\n", counter);` (' + str(left) + ' more possible)\n'
            reply, out = run("//%undo", "undo")
            assert reply["status"] == "error" and "nothing to undo" in reply["evalue"]
            assert count() == "4\n"
            assert run("//%undo\nputs(\"x\");", "undo-more")[0]["evalue"] == "//%undo must be alone in its cell"

            # a host with more than one thread cannot fork safely: it runs cells without checkpoints and says so
            run("#include <pthread.h>\n#include <unistd.h>\nstatic void *sleeper(void *arg) { for (;;) pause(); return arg; }",
                "sleeper")
            assert run("pthread_t t; pthread_create(&t, 0, sleeper, 0);", "thread")[0]["status"] == "ok"
            reply, out = run('counter++; printf("%d\\n", counter);', "count")
            assert streams(out) == "5\n" and "the host has 2 threads" in streams(out, "stderr")
            assert "nothing to undo" in run("//%undo", "undo")[0]["evalue"]
            reply, out = run("int *p = 0; *p = 1;", "crash")
            assert "SIGSEGV" in reply["evalue"] and "globals start again" in streams(out, "stderr")
            assert count() == "1\n"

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
                reply, out = execute(kc, "counter = 100; while (1) {}", {"cellId": "loop"}, meanwhile=interrupt)
                assert reply["status"] == "error" and "SIGINT" in reply["evalue"]
                # only the cell died: the kernel and its definitions are still there, and the globals as before
                assert streams(run('printf("%d\\n", square(2));', "print")[1]) == "8\n"
                if sys.platform.startswith("linux"):
                    assert streams(run('printf("%d\\n", counter);', "print-counter")[1]) == "1\n"

        kc.control_channel.send(kc.session.msg("shutdown_request", {"restart": False}))
        assert kc.control_channel.get_msg(timeout=10)["msg_type"] == "shutdown_reply"
        proc.wait(timeout=10)
    finally:
        kc.stop_channels()
        proc.kill()


def kernel_spec(tmp):
    """Environment in which the kernel "hjtest" is this build of the C kernel, so tests need no `./nob install`."""
    os.makedirs(os.path.join(tmp, "kernels", "hjtest"))
    with open(os.path.join(tmp, "kernels", "hjtest", "kernel.json"), "w") as f:
        json.dump({"argv": [os.path.abspath(BRIDGE), "{connection_file}", os.path.abspath(CKERNEL)],
                   "display_name": "C (test)", "language": "c"}, f)
    return dict(os.environ, JUPYTER_PATH=tmp)


def test_bench():
    tmp = tempfile.mkdtemp()
    env = kernel_spec(tmp)

    nb = nbformat.v4.new_notebook(metadata={"kernelspec": {"name": "hjtest", "display_name": "C (test)", "language": "c"}})
    nb.cells = [nbformat.v4.new_code_cell("#include <stdio.h>", execution_count=1),
                nbformat.v4.new_code_cell('printf("%d\\n", 6 * 7);', execution_count=2,
                                          outputs=[nbformat.v4.new_output("stream", name="stdout", text="42\n")])]
    path = os.path.join(tmp, "nb.ipynb")

    def bench(name, *args):
        nbformat.write(nb, path)
        out = os.path.join(tmp, name + ".json")
        r = subprocess.run([sys.executable, os.path.join(HERE, "bench.py"), path, "-o", out, *args],
                           env=env, capture_output=True, text=True, timeout=120)
        return r, out

    r, first = bench("first", "-n", "2")
    assert r.returncode == 0, r.stdout + r.stderr
    with open(first) as f:
        data = json.load(f)
    assert [c["result"] for c in data["cells"]] == ["same", "same"]
    assert [len(c["ms"]) for c in data["cells"]] == [2, 2] and data["total_median_ms"] > 0

    r, _ = bench("compared", "-n", "1", "--compare", first)
    assert r.returncode == 0 and "baseline" in r.stdout, r.stdout + r.stderr

    nb.cells[1].outputs[0].text = "41\n"  # the stored output no longer matches
    r, _ = bench("differs", "-n", "1")
    assert r.returncode == 1 and "DIFFERS" in r.stdout, r.stdout + r.stderr

    nb.cells[1].source = "printf(nope);"  # the cell fails
    r, _ = bench("fails", "-n", "1")
    assert r.returncode == 1 and "ERROR" in r.stdout, r.stdout + r.stderr


STAGES = ("build_basis();", "build_projector();", "build_hamiltonian();", "decimate();", "solve_recursion();")


def test_rg_persistent():
    """RG's notebook (github.com/MicSier/RG, next to this repository or at $RG_DIR) with every stage run once:
    the first cell that calls a stage keeps the call, later cells use the globals it computed."""
    rg = os.path.abspath(os.environ.get("RG_DIR", os.path.join(HERE, "..", "..", "RG")))
    if not os.path.exists(os.path.join(rg, "rsrg_ising.ipynb")) or not sys.platform.startswith("linux"):
        print("skipped test_rg_persistent: needs Linux and RG at", rg)
        return
    nb = nbformat.read(os.path.join(rg, "rsrg_ising.ipynb"), as_version=4)
    called = set()
    for cell in nb.cells:
        if cell.cell_type == "code":
            lines = cell.source.split("\n")
            cell.source = "\n".join(l for l in lines if l.strip() not in STAGES or l.strip() not in called)
            called |= {l.strip() for l in lines if l.strip() in STAGES}
    nb.cells[1].source = nb.cells[1].source.replace("//%cflags: -I.", "//%cflags: -I" + rg)
    assert not any(stage in nb.cells[-2].source for stage in STAGES)  # the heat-capacity cell
    nb.metadata.kernelspec.name = "hjtest"

    tmp = tempfile.mkdtemp()
    path = os.path.join(tmp, "rsrg_persistent.ipynb")
    nbformat.write(nb, path)
    r = subprocess.run([sys.executable, os.path.join(HERE, "bench.py"), path, "-n", "1", "-o", os.path.join(tmp, "b.json")],
                       env=kernel_spec(tmp), capture_output=True, text=True, timeout=300)
    assert r.returncode == 0, r.stdout + r.stderr  # every output as in the original notebook


if __name__ == "__main__":
    test_echo()
    test_c()
    test_bench()
    test_rg_persistent()
    print("ok")
