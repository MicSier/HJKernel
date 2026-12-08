"""What a long session leaves behind: processes, open files and scratch files (Linux, from /proc)."""
import os
import time

import pytest

pytestmark = pytest.mark.linux

COUNTER = "#include <stdio.h>\nint counter = 0;"
COUNT = 'counter++; printf("%d\\n", counter);'


def open_files(pid):
    return len(os.listdir(f"/proc/{pid}/fd"))


def test_300_statement_cells_leave_nothing_behind(kernel):
    kernel.ok(COUNTER, "counter")
    for _ in range(5):
        kernel.ok(COUNT, "count")
    files = open_files(kernel.ckernel())
    for i in range(6, 301):
        assert kernel.ok(COUNT, "count").stdout == f"{i}\n"
    processes = kernel.running()
    hosts = [p for p in processes if p[3] == "hjhost"]
    assert len(hosts) <= 5, processes  # the host and its three checkpoints
    assert [p for p in kernel.group() if p[2] == "Z"] == [], "zombies"
    assert open_files(kernel.ckernel()) == files
    assert os.listdir(kernel.scratch()) == []


def test_shutdown_leaves_no_process_and_no_scratch_directory(c_kernel):
    k = c_kernel
    k.ok(COUNTER, "counter")
    for _ in range(5):
        k.ok(COUNT, "count")
    scratch = k.scratch()
    k.kc.control_channel.send(k.kc.session.msg("shutdown_request", {"restart": False}))
    assert k.kc.control_channel.get_msg(timeout=10)["msg_type"] == "shutdown_reply"
    k.proc.wait(timeout=10)
    deadline = time.monotonic() + 10
    while k.running() and time.monotonic() < deadline:
        time.sleep(0.05)
    assert k.running() == []
    assert not os.path.exists(scratch)
