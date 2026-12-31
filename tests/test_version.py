"""Which HJKernel runs a notebook: ./nob compiles git's facts into ckernel and the bridge, Jupyter's kernel_info
reports them, and //%version compares the build with main of its GitHub remote (git ls-remote). The cases run
offline: a scratch repository stands in for GitHub, and ckernel is built with the facts each case needs."""
import os
import re
import subprocess

import pytest

from conftest import CKERNEL, HERE

pytestmark = pytest.mark.skipif(os.name == "nt", reason="//%version runs git through a shell")


def git(cwd, *args):
    out = subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@t", "-c", "init.defaultBranch=main", *args],
                         cwd=cwd, check=True, capture_output=True, text=True).stdout
    return out.strip()


@pytest.fixture
def repos(tmp_path):
    """An "upstream" with two commits on main and a clone of it."""
    up, clone = tmp_path / "upstream", tmp_path / "clone"
    up.mkdir()
    git(up, "init", "-q")
    for name in ("a", "b"):
        (up / name).write_text(name)
        git(up, "add", name)
        git(up, "commit", "-q", "-m", name)
    git(tmp_path, "clone", "-q", str(up), str(clone))
    return up, clone


def build(tmp_path, commit="", changed="", branch="main", source="", remote=""):
    """A ckernel with these facts, as ./nob would compile them in."""
    exe = tmp_path / "ckernel"
    flags = [f'-DHJ_COMMIT="{commit}"', f'-DHJ_CHANGED="{changed}"', f'-DHJ_BRANCH="{branch}"',
             f'-DHJ_SOURCE="{source}"', f'-DHJ_REMOTE="{remote}"'] if commit else []
    subprocess.run(["cc", *flags, "-o", str(exe), os.path.join(HERE, "..", "ckernel.c")], check=True, capture_output=True)
    return str(exe)


def version(start, exe):
    return start([exe]).ok("//%version").stdout.splitlines()


def test_the_latest_main(start, tmp_path, repos):
    up, clone = repos
    head = git(clone, "rev-parse", "HEAD")
    lines = version(start, build(tmp_path, head, source=str(clone), remote=str(up)))
    assert lines == [f"HJKernel {head[:12]} (main), built in {clone}", f"This is the latest main of {up}."]


def test_behind_main(start, tmp_path, repos):
    up, clone = repos
    old = git(clone, "rev-parse", "HEAD~1")
    lines = version(start, build(tmp_path, old, source=str(clone), remote=str(up)))
    assert lines[1:] == [f"This build is 1 commit behind main of {up} ({git(up, 'rev-parse', 'HEAD')[:12]}).",
                         "Update with: git pull && ./nob"]


def test_main_moved_on_since_the_last_pull(start, tmp_path, repos):
    up, clone = repos
    (up / "c").write_text("c")
    git(up, "add", "c")
    git(up, "commit", "-q", "-m", "c")
    lines = version(start, build(tmp_path, git(clone, "rev-parse", "HEAD"), source=str(clone), remote=str(up)))
    assert lines[1:] == [f"Main of {up} is {git(up, 'rev-parse', 'HEAD')[:12]}, which this clone has not fetched: "
                         "this build is older than main.", "Update with: git pull && ./nob"]


def test_a_development_build(start, tmp_path, repos):
    up, clone = repos
    git(clone, "checkout", "-q", "-b", "idea")
    (clone / "d").write_text("d")
    git(clone, "add", "d")
    git(clone, "commit", "-q", "-m", "d")
    lines = version(start, build(tmp_path, git(clone, "rev-parse", "HEAD"), "1", "idea", str(clone), str(up)))
    assert re.fullmatch(r"HJKernel [0-9a-f]{12}\+changes \(idea\), built in .*", lines[0])
    assert lines[1:] == [f"This is a development build: 1 commit that main of {up} does not have "
                         f"(main is {git(up, 'rev-parse', 'HEAD')[:12]}).",
                         "Its files had changes not committed, so no commit describes it exactly."]


def test_github_out_of_reach(start, tmp_path, repos):
    _, clone = repos
    gone = tmp_path / "nowhere"
    lines = version(start, build(tmp_path, git(clone, "rev-parse", "HEAD"), source=str(clone), remote=str(gone)))
    assert lines[1:] == [f"Could not reach {gone} to compare this build with its main."]


def test_built_without_nob(start, tmp_path):
    assert version(start, build(tmp_path)) == ["HJKernel unknown (not built by ./nob in a git clone)"]


def test_must_be_alone(start):
    assert start([CKERNEL]).fails("//%version\nint x;").evalue == "//%version must be alone in its cell"


def test_kernel_info_reports_the_build(start):
    k = start([CKERNEL])
    info = k.kc.kernel_info(reply=True)["content"]
    assert re.fullmatch(r"[0-9a-f]{12}(\+changes)? \(.+\)|unknown .*", info["implementation_version"])
    assert info["banner"] == "HJNKernel with the c kernel " + info["implementation_version"]
    assert k.ok("//%version").stdout.startswith("HJKernel " + info["implementation_version"])
