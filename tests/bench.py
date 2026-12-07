"""Times every cell of a notebook run headless through an installed Jupyter kernel.

    pip install nbclient
    python tests/bench.py NOTEBOOK [-n RUNS] [-o OUT.json] [--compare BASELINE.json]

Each run starts a fresh kernel in the notebook's directory and runs every code cell in order, like
Kernel > Restart Kernel and Run All Cells. For every code cell the table shows the median, minimum and
maximum time over the runs, from sending the cell until its last output arrived, and whether its output
equals the one stored in the notebook. The same numbers go to a JSON file, by default
build/bench/<notebook>-<date>-<time>.json; --compare adds a column with an earlier file's medians.
Exits with 1 when a cell fails or its output differs from the stored one.
"""
import argparse
import datetime
import difflib
import json
import os
import platform
import statistics
import subprocess
import sys
import time

import nbformat
from nbclient import NotebookClient

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")


def output_text(outputs):
    """A cell's outputs as one string; stream text counts the same however it was split between messages."""
    parts = []  # [kind, text]
    for o in outputs:
        if o.output_type == "stream":
            kind, text = o.name, o.text
        elif o.output_type == "error":
            kind, text = "error", f"{o.ename}: {o.evalue}"
        else:  # display_data, execute_result
            kind, text = "data", json.dumps(o.data, sort_keys=True)
        if parts and parts[-1][0] == kind != "data":
            parts[-1][1] += text
        else:
            parts.append([kind, text])
    return "".join(f"[{kind}]\n{text}" for kind, text in parts)


def first_line(source):
    line = next((l.strip() for l in source.splitlines() if l.strip()), "")
    return line if len(line) <= 40 else line[:37] + "..."


def command_output(*cmd):
    """First line a tool prints about itself, or None when it is not there."""
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, cwd=ROOT, timeout=10)
    except (OSError, subprocess.TimeoutExpired):
        return None
    lines = (r.stdout + r.stderr).strip().splitlines()
    return lines[0] if r.returncode == 0 and lines else None


def run_once(path, kernel, timeout):
    """Runs the notebook once in a fresh kernel; returns (kernel start ms, [(ms, outputs) per code cell])."""
    nb = nbformat.read(path, as_version=4)
    client = NotebookClient(nb, kernel_name=kernel, timeout=timeout, allow_errors=True,
                            resources={"metadata": {"path": os.path.dirname(path)}})
    results = []
    start = time.perf_counter()
    with client.setup_kernel():
        start_ms = (time.perf_counter() - start) * 1000
        for index, cell in enumerate(nb.cells):
            if cell.cell_type != "code":
                continue
            t = time.perf_counter()
            client.execute_cell(cell, index)
            results.append(((time.perf_counter() - t) * 1000, cell.outputs))
    return start_ms, results


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("notebook")
    parser.add_argument("-n", "--runs", type=int, default=3, help="runs, each in a fresh kernel (default 3)")
    parser.add_argument("-o", "--output", help="JSON file to write (default build/bench/<notebook>-<date>-<time>.json)")
    parser.add_argument("--compare", metavar="BASELINE", help="JSON file of an earlier run to compare with")
    parser.add_argument("--kernel", help="kernel name (default: the notebook's kernelspec)")
    parser.add_argument("--timeout", type=int, default=600, help="seconds a cell may take (default 600)")
    args = parser.parse_args()

    path = os.path.abspath(args.notebook)
    nb = nbformat.read(path, as_version=4)
    kernel = args.kernel or nb.metadata.get("kernelspec", {}).get("name", "c")
    code = [c for c in nb.cells if c.cell_type == "code"]
    stored = [output_text(c.outputs) for c in code]
    has_stored = any(c.outputs or c.get("execution_count") for c in code)

    starts, times, results = [], [[] for _ in code], ["same" if has_stored else "new" for _ in code]
    seen = list(stored)  # per cell, the first output that differs from the stored one
    for run in range(args.runs):
        print(f"run {run + 1} of {args.runs}...", file=sys.stderr)
        start_ms, cells = run_once(path, kernel, args.timeout)
        starts.append(round(start_ms, 1))
        for i, (ms, outputs) in enumerate(cells):
            times[i].append(round(ms, 1))
            text = output_text(outputs)
            if "[error]" in text and "[error]" not in stored[i]:
                results[i] = "ERROR"
            elif has_stored and text != stored[i] and results[i] != "ERROR":
                results[i] = "DIFFERS"
            if text != stored[i] and seen[i] == stored[i]:
                seen[i] = text

    totals = [sum(t[run] for t in times) for run in range(args.runs)]
    data = {
        "notebook": path,
        "kernel": kernel,
        "date": datetime.datetime.now().astimezone().isoformat(timespec="seconds"),
        "runs": args.runs,
        "environment": {
            "hjkernel": command_output("git", "rev-parse", "--short", "HEAD"),
            "cc": command_output("cc", "--version"),
            "tcc": command_output("tcc", "-v"),
            "python": platform.python_version(),
            "platform": platform.platform(),
        },
        "kernel_start_ms": starts,
        "total_median_ms": round(statistics.median(totals), 1),
        "cells": [{"in": i + 1, "id": c.get("id"), "first_line": first_line(c.source), "ms": t,
                   "median_ms": statistics.median(t), "result": r}
                  for i, (c, t, r) in enumerate(zip(code, times, results))],
    }

    baseline = {}
    if args.compare:
        with open(args.compare) as f:
            old = json.load(f)
        baseline = {c["id"] or c["in"]: c["median_ms"] for c in old["cells"]}
        baseline["total"], baseline["start"] = old["total_median_ms"], statistics.median(old["kernel_start_ms"])

    def row(label, text, ms, key, result=""):
        cols = f"{label:>5}  {text:<40} {statistics.median(ms):8.0f}"
        if args.runs > 1:
            cols += f" {min(ms):8.0f} {max(ms):8.0f}"
        if args.compare:
            old = baseline.get(key)
            cols += f" {old:9.0f} {statistics.median(ms) / old:6.2f}x" if old else f" {'':9} {'':7}"
        print(f"{cols}  {result}".rstrip())

    print(f"\n{os.path.basename(path)}: {args.runs} run(s), kernel \"{kernel}\", times in ms\n")
    header = f"{'In':>5}  {'first line':<40} {'median' if args.runs > 1 else 'ms':>8}"
    if args.runs > 1:
        header += f" {'min':>8} {'max':>8}"
    if args.compare:
        header += f" {'baseline':>9} {'ratio':>7}"
    print(header + "  output")
    for cell in data["cells"]:
        row(cell["in"], cell["first_line"], cell["ms"], cell["id"] or cell["in"], cell["result"])
    print()
    row("", "all cells", totals, "total")
    row("", "kernel start", starts, "start")

    out = args.output or os.path.join(
        ROOT, "build", "bench", f"{os.path.splitext(os.path.basename(path))[0]}-{time.strftime('%Y%m%d-%H%M%S')}.json")
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, "w") as f:
        json.dump(data, f, indent=1)
    shown = os.path.relpath(out)
    print(f"\nwrote {os.path.abspath(out) if shown.startswith('..') else shown}")

    bad = sum(r in ("ERROR", "DIFFERS") for r in results)
    for i, result in enumerate(results):
        if result in ("ERROR", "DIFFERS"):
            print(f"\nIn {i + 1}: stored output (-), this run's (+)")
            diff = list(difflib.unified_diff(stored[i].splitlines(), seen[i].splitlines(), lineterm="", n=1))[2:]
            print("\n".join(diff[:30] + (["..."] if len(diff) > 30 else [])))
    if bad:
        print(f"{bad} cell(s) failed or differ from the stored output")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
