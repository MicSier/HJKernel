"""tools/nbconvert: Jupyter's export of a C notebook as a script is the program of hj sync."""
import json
import os
import subprocess
import sys
from importlib.metadata import entry_points

import nbformat
import pytest

from conftest import BUILD, ROOT
from test_notebooks import RG
from test_sync import STDIO, copied, notebook, sync

pytest.importorskip("nbconvert", reason="could not import nbconvert: pip install ./tools/nbconvert")
sys.path.insert(0, os.path.join(ROOT, "tools", "nbconvert"))  # the source, not the installed copy
from hj_nbconvert import CProgramExporter  # noqa: E402
from nbconvert.utils.exceptions import ConversionException  # noqa: E402

pytestmark = pytest.mark.linux


@pytest.fixture
def spec(tmp_path, monkeypatch):
    """spec(folder, name) registers a kernel whose executables are in folder."""
    def spec(folder, name="c"):
        where = tmp_path / "jupyter" / "kernels" / name
        where.mkdir(parents=True)
        (where / "kernel.json").write_text(json.dumps({"argv": [os.path.join(folder, "HJNKernel"), "{connection_file}"], "display_name": name, "language": "c"}))
    monkeypatch.setenv("JUPYTER_PATH", str(tmp_path / "jupyter"))
    monkeypatch.setenv("JUPYTER_DATA_DIR", str(tmp_path / "none"))
    monkeypatch.setenv("CC", "cc")
    return spec


def export(path):
    return CProgramExporter().from_filename(str(path))


@pytest.mark.parametrize("name", ["hello_c", "plots", "testing", "watch", "rsrg_ising"])
def test_the_export_is_the_program_of_hj_sync(name, tmp_path, spec):
    spec(BUILD)
    path = copied(name, tmp_path)
    text, resources = export(path)
    assert resources["output_extension"] == ".c" and not path.with_suffix(".c").exists()
    assert sync(path).returncode == 0 and path.with_suffix(".c").read_text() == text


def test_names_and_includes_of_the_notebooks_folder(tmp_path, spec):
    spec(BUILD)
    (tmp_path / "mine.h").write_text("#define MINE 7\n")
    path = notebook(tmp_path / "zażółć 1.ipynb", STDIO, '#include "mine.h"', 'printf("%d ż\\n", MINE);')
    text, _ = export(path)
    assert sync(path).returncode == 0 and path.with_suffix(".c").read_text() == text


def test_the_notebook_given_counts_not_the_file(tmp_path, spec):
    """Jupyter hands over the notebook; its preprocessors may have changed it."""
    spec(BUILD)
    path = notebook(tmp_path / "n.ipynb", "int old;")
    nb = nbformat.read(path, as_version=4)
    nb.cells[0].source = "int new;"
    text, _ = CProgramExporter().from_notebook_node(nb, {"metadata": {"name": "n", "path": str(tmp_path)}})
    assert "int new;" in text and "int old;" not in text


@pytest.mark.parametrize("cell, why", [("//%undo", "cell 2 (//%undo): //%undo takes back"), ("//%use: nothing_like_it\nint a;", "nothing_like_it")])
def test_a_notebook_that_is_no_program_says_why(tmp_path, spec, cell, why):
    spec(BUILD)
    with pytest.raises(ConversionException) as error:
        export(notebook(tmp_path / "n.ipynb", STDIO, cell))
    assert why in str(error.value)


@pytest.mark.parametrize("other", [True, False])
def test_other_c_kernels_keep_jupyters_own_export(tmp_path, spec, other):
    """A kernel without hj next to it, or one that is not installed."""
    if other:
        spec("/opt/other", "other_c")
    nb = nbformat.read(notebook(tmp_path / "n.ipynb", "int a;", ("markdown", "text")), as_version=4)
    nb.metadata = {"kernelspec": {"name": "other_c", "display_name": "C"}, "language_info": {"name": "c", "file_extension": ".c", "mimetype": "text/x-csrc"}}
    text, resources = CProgramExporter().from_notebook_node(nb, {"metadata": {"name": "n", "path": str(tmp_path)}})
    assert "int a;" in text and "//%hj" not in text and resources["output_extension"] == ".c"


def test_hj_print_writes_no_file(tmp_path):
    path = notebook(tmp_path / "n.ipynb", "int a;", "a = 1;")
    r = subprocess.run([os.path.join(BUILD, "hj"), "print", str(path)], capture_output=True, text=True, env={**os.environ, "CC": "cc"})
    assert r.returncode == 0 and os.listdir(tmp_path) == ["n.ipynb"]
    sync(path)
    assert (tmp_path / "n.c").read_text() == r.stdout


def test_jupyter_finds_it_when_installed(tmp_path, spec):
    if not any(e.name == "c" and e.value.startswith("hj_nbconvert:") for e in entry_points(group="nbconvert.exporters.script")):
        pytest.skip("not installed: pip install ./tools/nbconvert")
    spec(BUILD)
    path = notebook(tmp_path / "n.ipynb", "int a;", "a = 1;")
    nb = nbformat.read(path, as_version=4)
    nb.metadata.language_info = {"name": "c", "file_extension": ".c"}  # as the kernel gives it
    nbformat.write(nb, path)
    subprocess.run([sys.executable, "-m", "nbconvert", "--to", "script", str(path)], check=True, capture_output=True)
    exported = path.with_suffix(".c").read_text()
    assert exported.startswith("//%hj: 1 ") and "unchanged" in sync(path).stdout
