"""dwarf.c through tools/hj_dwarf: tests/dwarf/fixture.c, built as a shared library by every compiler there is
and in DWARF 4 and 5, gives the globals and types in tests/dwarf/fixture.txt, apart from addresses and the order
the compiler placed them in. TinyCC counts when it writes DWARF (a snapshot newer than 0.9.27, with -gdwarf), against
tests/dwarf/fixture-tcc.txt: its types keep no typedef names, const or volatile, its function pointers are void *,
and a function's static is written at file scope."""
import os
import re
import shutil
import subprocess

import pytest

from conftest import ROOT

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(ROOT, "build", "hj_dwarf")
FIXTURE = os.path.join(HERE, "dwarf", "fixture.c")
BUILDS = [("gcc", ["-gdwarf-4"]), ("gcc", ["-gdwarf-5"]), ("clang", ["-gdwarf-4"]), ("clang", ["-gdwarf-5"]),
          ("tcc", ["-gdwarf"])]


def normal(dump):
    """The dump without addresses, globals and type blocks each in a fixed order."""
    dump = re.sub(r"0x[0-9a-f]+ +", "ADDR  ", dump)
    globals_, _, types = dump.partition("\n\n")
    blocks = sorted(b.strip("\n") for b in types.split("\n\n") if b.strip())
    return sorted(globals_.splitlines()), blocks


def dump(path):
    return subprocess.run([TOOL, path], capture_output=True, text=True)


@pytest.mark.linux
@pytest.mark.parametrize("cc,flags", BUILDS, ids=[f"{c}{f[0]}" for c, f in BUILDS])
def test_the_fixture_reads_the_same_from_every_compiler(cc, flags, tmp_path):
    if not shutil.which(cc):
        pytest.skip(f"no {cc}")
    lib = os.path.join(tmp_path, "fixture.so")
    subprocess.run([cc, "-g", *flags, "-shared", "-fPIC", "-o", lib, FIXTURE], check=True, capture_output=True)
    r = dump(lib)
    if cc == "tcc" and "no DWARF debug information" in r.stderr:
        pytest.skip("this TinyCC writes no DWARF (0.9.27 writes stabs)")
    assert r.returncode == 0, r.stderr
    with open(os.path.join(HERE, "dwarf", "fixture-tcc.txt" if cc == "tcc" else "fixture.txt")) as f:
        assert normal(r.stdout) == normal(f.read())
    # Addresses, which normal() leaves out, are the symbol table's (the C kernel copies values by them).
    symbols = {}
    for line in subprocess.run(["nm", lib], capture_output=True, text=True, check=True).stdout.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[1] in "bBdDrR":
            for word in parts[2].split("."):  # gcc names a function's static calls.0, clang tick.calls
                symbols.setdefault(word, set()).add(int(parts[0], 16))
    addresses = {}
    for line in r.stdout.partition("\n\n")[0].splitlines():
        name, address = line.split()[:2]
        addresses[name.split("::")[-1]] = int(address, 16)
    assert {n: a for n, a in addresses.items() if a not in symbols.get(n, ())} == {}


@pytest.mark.linux
def test_files_it_cannot_read(tmp_path):
    obj, plain, text = (os.path.join(tmp_path, n) for n in ("fixture.o", "plain.so", "text.txt"))
    subprocess.run(["cc", "-g", "-c", "-o", obj, FIXTURE], check=True)
    subprocess.run(["cc", "-shared", "-fPIC", "-o", plain, FIXTURE], check=True)
    with open(text, "w") as f:
        f.write("not ELF\n")
    assert "an object file" in dump(obj).stderr
    assert "no DWARF debug information" in dump(plain).stderr
    assert "not a 64-bit little-endian ELF file" in dump(text).stderr
    assert "cannot open" in dump(os.path.join(tmp_path, "missing.so")).stderr
    assert all(dump(p).returncode == 1 for p in (obj, plain, text))
