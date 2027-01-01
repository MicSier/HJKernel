"""Whole notebooks run headless through the kernel: tests/bench.py, and RG's notebook as committed in RG."""
import json
import os
import subprocess
import sys

import nbformat
import pytest

from conftest import CKERNEL, ROOT, committed

HERE = os.path.dirname(os.path.abspath(__file__))
EXAMPLES = os.path.join(ROOT, "examples")
RG = os.path.abspath(os.environ.get("RG_DIR", os.path.join(HERE, "..", "..", "RG")))


@pytest.fixture
def bench(kernel_spec, tmp_path):
    """bench(notebook, *args, compiler=None) writes the notebook and runs tests/bench.py on it."""
    def bench(nb, *args, compiler=None):
        path = os.path.join(tmp_path, "notebook.ipynb")
        nb.metadata["kernelspec"] = {"name": "hjtest", "display_name": "C (test)", "language": "c"}
        nbformat.write(nb, path)
        out = os.path.join(tmp_path, "bench.json")
        r = subprocess.run([sys.executable, os.path.join(HERE, "bench.py"), path, "-o", out, *args],
                           env=kernel_spec(compiler), capture_output=True, text=True, timeout=600)
        return r, out
    return bench


def small_notebook(stored="42\n"):
    nb = nbformat.v4.new_notebook()
    nb.cells = [nbformat.v4.new_code_cell("#include <stdio.h>", execution_count=1),
                nbformat.v4.new_code_cell('printf("%d\\n", 6 * 7);', execution_count=2,
                                          outputs=[nbformat.v4.new_output("stream", name="stdout", text=stored)])]
    return nb


def test_bench_times_every_cell(bench):
    r, out = bench(small_notebook(), "-n", "2")
    assert r.returncode == 0, r.stdout + r.stderr
    with open(out) as f:
        data = json.load(f)
    assert [c["result"] for c in data["cells"]] == ["same", "same"]
    assert [len(c["ms"]) for c in data["cells"]] == [2, 2]
    assert data["total_median_ms"] > 0


def test_bench_compares_with_an_earlier_run(bench, tmp_path):
    r, out = bench(small_notebook(), "-n", "1")
    os.rename(out, os.path.join(tmp_path, "baseline.json"))
    r, _ = bench(small_notebook(), "-n", "1", "--compare", os.path.join(tmp_path, "baseline.json"))
    assert r.returncode == 0, r.stdout + r.stderr
    assert "baseline" in r.stdout


def test_bench_finds_an_output_that_differs(bench):
    r, _ = bench(small_notebook(stored="41\n"), "-n", "1")
    assert r.returncode == 1, r.stdout + r.stderr
    assert "DIFFERS" in r.stdout


def test_bench_finds_a_failing_cell(bench):
    nb = small_notebook()
    nb.cells[1].source = "printf(nope);"
    r, _ = bench(nb, "-n", "1")
    assert r.returncode == 1, r.stdout + r.stderr
    assert "ERROR" in r.stdout


@pytest.mark.posix
@pytest.mark.parametrize("name", ["display", "animation", "plots"])
def test_examples_reproduce_their_outputs(bench, compiler, name):
    """animation.ipynb stores one picture, which 50 updates of an area redrew while it ran."""
    nb = nbformat.reads(committed(EXAMPLES, f"{name}.ipynb"), as_version=4)
    r, _ = bench(nb, "-n", "1", compiler=compiler)
    assert r.returncode == 0, r.stdout + r.stderr


@pytest.mark.linux
def test_testing_example_reproduces_its_outputs(bench, compiler):
    """testing.ipynb, its last cell failing on purpose; the //%repeat: cell runs once here, so that it prints no
    run times, which differ from run to run."""
    nb = nbformat.reads(committed(EXAMPLES, "testing.ipynb"), as_version=4)
    cell = next(c for c in nb.cells if c.cell_type == "code" and "//%repeat: 20" in c.source)
    cell.source = cell.source.replace("//%repeat: 20", "//%repeat: 1")
    for o in cell.outputs:
        if o.output_type == "stream":
            o.text = "".join(l for l in o.text.splitlines(True) if not l.startswith("repeat: "))
    r, _ = bench(nb, "-n", "1", compiler=compiler)
    assert r.returncode == 0, r.stdout + r.stderr


@pytest.mark.linux
def test_state_example_reproduces_its_outputs(bench, compiler):
    """state.ipynb: globals carried between cells, which only Linux does. Its //%whos cell is left out (types
    depend on the compiler, and the table shows a heap address), and so is its section on warnings, whose
    wording changes between gcc versions (test_cell_globals.py checks the warning)."""
    nb = nbformat.reads(committed(EXAMPLES, "state.ipynb"), as_version=4)
    nb.cells = [c for c in nb.cells if c.source != "//%whos"]
    nb.cells = nb.cells[:next(i for i, c in enumerate(nb.cells) if c.source.startswith("## Warnings"))]
    r, _ = bench(nb, "-n", "1", compiler=compiler)
    assert r.returncode == 0, r.stdout + r.stderr


@pytest.mark.linux
def test_watch_example_shows_its_last_values(start, typed, compiler):
    """watch.ipynb: how often a watch is redrawn depends on the machine, so only what each cell leaves counts.
    Its last part needs CymCalc from RG, and is left out without it."""
    nb = nbformat.reads(committed(EXAMPLES, "watch.ipynb"), as_version=4)
    last = next(i for i, c in enumerate(nb.cells) if c.source.startswith("## CymCalc"))
    if os.path.isdir(RG):
        nb.cells[last + 1].source = nb.cells[last + 1].source.replace("-I../../RG", "-I" + RG)
    else:
        nb.cells = nb.cells[:last]
    kernel = start([CKERNEL], CC=compiler)
    watched = 0
    for i, cell in enumerate(c for c in nb.cells if c.cell_type == "code"):
        ran = kernel.execute(cell.source, f"c{i}")
        kernel.finish(ran)
        errors = [o.evalue for o in cell.outputs if o.output_type == "error"]
        assert [ran.evalue] == errors if errors else ran.status == "ok"
        shown = [m["content"]["data"]["text/plain"] for m in ran.messages if m["msg_type"] in ("display_data", "update_display_data")]
        saved = [o.data["text/plain"] for o in cell.outputs if o.output_type == "display_data"]
        assert "".join(shown[-1:]) == "".join(saved), cell.source
        watched += len(saved)
    assert watched == (11 if os.path.isdir(RG) else 9)


@pytest.fixture
def rg_notebook():
    """RG's notebook (github.com/MicSier/RG next to this repository, or at $RG_DIR) as committed, so that
    outputs saved while trying it in JupyterLab do not count; cymcalc.h is found in RG's folder."""
    if not os.path.isdir(RG):
        pytest.skip(f"no RG checkout at {RG} (clone github.com/MicSier/RG there, or set RG_DIR)")
    r = subprocess.run(["git", "-C", RG, "show", "HEAD:rsrg_ising.ipynb"], capture_output=True, text=True)
    if r.returncode != 0:
        pytest.skip(f"no rsrg_ising.ipynb committed in {RG}: {r.stderr.strip()}")
    nb = nbformat.reads(r.stdout, as_version=4)
    nb.cells[1].source = nb.cells[1].source.replace("//%cflags: -I.", "//%cflags: -I" + RG)
    return nb


@pytest.mark.linux
def test_rg_notebook_reproduces_its_outputs(bench, compiler, rg_notebook):
    r, _ = bench(rg_notebook, "-n", "1", compiler=compiler)
    assert r.returncode == 0, r.stdout + r.stderr  # every output as committed


@pytest.mark.linux
def test_rg_notebook_on_prebuilt_libraries(bench, compiler, rg_notebook, tmp_path):
    """CymCalc built once by //%use: instead of in every cell, and GMP loaded by //%use: instead of linked
    (RG's notebook has these lines itself since it draws plots); the second run finds CymCalc in the cache."""
    setup = rg_notebook.cells[1]
    for old, new in (("//%ldflags: -lgmp", "//%use: gmp"),
                     ("#define CYMCALC_IMPLEMENTATION", "//%use: cymcalc.h impl=CYMCALC_IMPLEMENTATION")):
        if new not in setup.source:
            assert old in setup.source
            setup.source = setup.source.replace(old, new)
    built = []
    for _ in range(2):
        r, _ = bench(rg_notebook, "-n", "1", compiler=compiler)
        assert r.returncode == 0, r.stdout + r.stderr
        cache = os.path.join(tmp_path, "cache", "hjkernel")
        built.append({name: os.stat(os.path.join(cache, name)).st_mtime_ns for name in os.listdir(cache)})
    assert len(built[0]) == 1
    assert built[1] == built[0]  # the same library, not built again
