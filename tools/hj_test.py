"""Tests a notebook the way CI should: runs it headless and checks its test cells and stored outputs.

    pip install nbclient
    python tools/hj_test.py NOTEBOOK... [--kernel NAME] [--timeout SECONDS]

Each notebook runs once in a fresh kernel started in its directory, every code cell in order, like Kernel >
Restart Kernel and Run All Cells, through the installed kernel ("c", or the notebook's kernelspec). Then:

- a test cell ("//%test <name> of <cell>") passes when its table says so, after any redraw by a later run of
  the cell it tests;
- every other cell's output must equal the stored one, apart from execution counts and the times that
  "//%time" and "//%repeat:" print. A cell stored with an error must fail the same way.

Prints one line per notebook and the failed tests and differing cells after it, with a diff for each, and exits
with 1 when anything failed or differed.
"""
import argparse
import difflib
import json
import os
import re
import sys

import nbformat
from nbclient import NotebookClient

TIMES = re.compile(r"^(time: build .* ms.*|repeat: \d+ runs from .*: min .* ms, median .* ms, max .* ms)$")


def output_text(outputs):
    """A cell's outputs as text: stream text however it was split between messages, items as JSON, errors by
    name and message; without the lines that give times."""
    parts = []  # [kind, text]
    for o in outputs:
        if o.output_type == "stream":
            kind, text = o.name, "".join(l for l in o.text.splitlines(True) if not TIMES.match(l.rstrip("\n")))
        elif o.output_type == "error":
            kind, text = "error", f"{o.ename}: {o.evalue}\n"
        else:  # display_data, execute_result
            kind, text = "data", json.dumps(o.data, sort_keys=True, indent=1) + "\n"
        if parts and parts[-1][0] == kind != "data":
            parts[-1][1] += text
        else:
            parts.append([kind, text])
    return "".join(f"[{kind}]\n{text}" for kind, text in parts if text)


def test_name(cell):
    first = cell.source.lstrip().split("\n", 1)[0].strip()
    return first[len("//%test"):].strip() if first.startswith("//%test") else None


def test_result(cell):
    """(passed, what its table's first line says) for a test cell."""
    errors = [o for o in cell.outputs if o.output_type == "error"]
    lines = [o.data.get("text/plain", "").split("\n", 1)[0] for o in cell.outputs
             if o.output_type in ("display_data", "execute_result") and "text/html" in o.data]
    summary = lines[-1] if lines else (f"{errors[0].ename}: {errors[0].evalue}".strip() if errors else "no table")
    failed = errors or not lines or re.search(r"\bfailed\b", summary)
    return not failed, summary


def check(path, kernel, timeout):
    """Runs one notebook; returns (its line, the problems: (title, details) each, the kernel's version)."""
    nb = nbformat.read(path, as_version=4)
    code = [c for c in nb.cells if c.cell_type == "code"]
    stored = [output_text(c.outputs) for c in code]
    has_stored = any(c.outputs or c.get("execution_count") for c in code)
    name = kernel or nb.metadata.get("kernelspec", {}).get("name", "c")
    version = []
    client = NotebookClient(nb, kernel_name=name, timeout=timeout, allow_errors=True,
                            resources={"metadata": {"path": os.path.dirname(os.path.abspath(path))}})

    async def ask_version(**_):  # which build runs the notebook: kernel_info's implementation_version
        reply = await client.kc.kernel_info(reply=True)
        version.append(reply["content"].get("implementation_version", "unknown"))

    client.on_notebook_start = ask_version
    client.execute()

    problems, tests, passed, compared = [], 0, 0, 0
    for i, cell in enumerate(code):
        test = test_name(cell)
        if test is not None:
            tests += 1
            ok, summary = test_result(cell)
            passed += ok
            if not ok:
                problems.append((f"In [{i + 1}] test {test}: {summary}", ""))
        elif has_stored:
            compared += 1
            now = output_text(cell.outputs)
            if now != stored[i]:
                diff = difflib.unified_diff(stored[i].splitlines(), now.splitlines(), "stored", "now", lineterm="", n=2)
                first = cell.source.strip().split("\n", 1)[0][:60]
                problems.append((f"In [{i + 1}] differs from its stored output: {first}", "\n".join(diff)))
    line = f"{os.path.basename(path)}: {passed} of {tests} tests passed"
    if has_stored:
        same = compared - (len(problems) - (tests - passed))
        line += f", {same} of {compared} other cells as stored"
    else:
        line += ", no stored outputs to compare"
    return line, problems, version[0] if version else "unknown"


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("notebooks", nargs="+")
    parser.add_argument("--kernel", help="kernel name (default: each notebook's kernelspec, else c)")
    parser.add_argument("--timeout", type=int, default=600, help="seconds a cell may take (default 600)")
    args = parser.parse_args()
    bad, shown = 0, None
    for path in args.notebooks:
        line, problems, version = check(path, args.kernel, args.timeout)
        if version != shown:  # once, unless a notebook ran on another kernel
            print(f"kernel {version}")
            shown = version
        print(line)
        for title, details in problems:
            print(f"  {title}")
            for d in details.splitlines():
                print(f"    {d}")
        bad += len(problems)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
