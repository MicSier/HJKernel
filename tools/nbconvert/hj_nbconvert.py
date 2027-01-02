"""JupyterLab's File > Save and Export Notebook As > Executable Script, and `jupyter nbconvert --to script`, for C
notebooks: the program that `hj sync` writes, compiled once to check it. `hj` itself makes it (tools/hj.c); it is
found next to the notebook's kernel. A C notebook of another kernel is exported as Jupyter does without this package."""
import json
import os
import subprocess

from jupyter_client.kernelspec import KernelSpecManager, NoSuchKernel
from nbconvert.exporters.exporter import Exporter
from nbconvert.exporters.script import ScriptExporter
from nbconvert.utils.exceptions import ConversionException


class CProgramExporter(ScriptExporter):
    export_from_notebook = None  # Jupyter's menu has it under "Executable Script", no entry of its own

    def _get_language_exporter(self, lang_name):
        return None  # that is this class: what is left is Jupyter's own export

    def from_notebook_node(self, nb, resources=None, **kw):
        hj = find_hj(nb)
        if not hj:
            return super().from_notebook_node(nb, resources, **kw)
        self.file_extension, self.output_mimetype = ".c", "text/x-csrc"
        nb, resources = Exporter.from_notebook_node(self, nb, resources, **kw)
        metadata = resources.get("metadata", {})
        path = os.path.join(metadata.get("path") or os.curdir, metadata.get("name") or "notebook") + ".ipynb"
        r = subprocess.run([hj, "print", "--stdin", path], input=json.dumps(nb), capture_output=True, encoding="utf-8")
        if r.returncode != 0:
            raise ConversionException(r.stderr.strip() or f"{hj} ended with {r.returncode}")
        return r.stdout, resources


def find_hj(nb):
    """hj in the folder of the notebook's kernel, or None."""
    name = nb.metadata.get("kernelspec", {}).get("name", "c")
    try:
        argv = KernelSpecManager().get_kernel_spec(name).argv
    except NoSuchKernel:
        return None
    hj = os.path.join(os.path.dirname(argv[0]), "hj") if argv else ""
    return hj if os.access(hj, os.X_OK) else None
