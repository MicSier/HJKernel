"""Plots: include/hj_plot.h draws the same SVG text for the same figure on every machine, so tests compare
the figures of tests/plots/figures.c with the .svg files stored next to it, and read ticks, legends and
lines out of the SVG. After a deliberate change, `HJ_UPDATE_PLOTS=1 ./nob test -k plot` rewrites the stored
files: look at them before committing."""
import difflib
import os
import re
import subprocess
import xml.etree.ElementTree as ET

import pytest

from conftest import ROOT, need

PLOTS = os.path.join(ROOT, "tests", "plots")
INCLUDE = os.path.join(ROOT, "include")
NAMES = ["functions", "poles", "adaptive", "scatter", "loglog", "semilog", "factors", "grid", "options", "empty"]
NS = "{http://www.w3.org/2000/svg}"


@pytest.fixture(scope="module")
def drawn(tmp_path_factory):
    """The figures of tests/plots/figures.c as this checkout draws them: name -> SVG text."""
    need("cc")
    folder = str(tmp_path_factory.mktemp("plots"))
    exe = os.path.join(folder, "figures")
    subprocess.run(["cc", "-ffp-contract=off", "-I", INCLUDE, "-o", exe, os.path.join(PLOTS, "figures.c"),
                    os.path.join(INCLUDE, "hj.c"), "-lm"], check=True)
    subprocess.run([exe, folder], check=True)
    figures = {}
    for name in NAMES:
        with open(os.path.join(folder, name + ".svg"), encoding="utf-8") as f:
            figures[name] = f.read()
    return figures


@pytest.mark.parametrize("name", NAMES)
def test_figures_match_the_stored_svg(drawn, name):
    stored = os.path.join(PLOTS, name + ".svg")
    if os.environ.get("HJ_UPDATE_PLOTS"):
        with open(stored, "w", encoding="utf-8") as f:
            f.write(drawn[name])
    with open(stored, encoding="utf-8") as f:
        expected = f.read()
    if drawn[name] != expected:
        diff = "".join(difflib.unified_diff(expected.splitlines(True), drawn[name].splitlines(True),
                                            f"tests/plots/{name}.svg", "drawn now", n=0))
        pytest.fail(f"{name}.svg differs from the stored file (HJ_UPDATE_PLOTS=1 rewrites it):\n{diff[:4000]}")


def test_figures_under_the_sanitizers(drawn, tmp_path):
    """libhj.so is not built with the sanitizers (cells are not), so hj_plot.h's code runs under them here."""
    exe = os.path.join(tmp_path, "figures")
    subprocess.run(["cc", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-ffp-contract=off",
                    "-I", INCLUDE, "-o", exe, os.path.join(PLOTS, "figures.c"), os.path.join(INCLUDE, "hj.c"), "-lm"],
                   check=True)
    env = {k: v for k, v in os.environ.items() if k not in ("ASAN_OPTIONS", "UBSAN_OPTIONS")}
    run = subprocess.run([exe, str(tmp_path)], env=env, capture_output=True, text=True)
    assert run.returncode == 0 and run.stderr == "", run.stderr
    for name in NAMES:
        with open(os.path.join(tmp_path, name + ".svg"), encoding="utf-8") as f:
            assert f.read() == drawn[name], name


def test_every_stored_figure_is_drawn():
    assert sorted(f[:-4] for f in os.listdir(PLOTS) if f.endswith(".svg")) == sorted(NAMES)


def svg(drawn, name):
    return ET.fromstring(drawn[name])


def groups(root, cls):
    return [g for g in root.iter(NS + "g") if g.get("class") == cls]


def marked(text):
    """Text as written with hj_plot.h's markup: a superscript as ^{...} and a subscript as _{...}."""
    out = text.text or ""
    for span in text.iter(NS + "tspan"):
        dy = float(span.get("dy", "0"))
        if span.get("font-size"):
            out += ("^{" if dy < 0 else "_{") + (span.text or "") + "}"
        else:
            out += span.text or ""
    return out


def labels(root, cls, axes=0):
    """The tick labels of one axis ("x-ticks" or "y-ticks") of the axes-th axes, without the shared factor."""
    return [marked(t) for t in groups(root, cls)[axes].iter(NS + "text") if t.get("class") != "factor"]


def factor(root, cls, axes=0):
    found = [t for t in groups(root, cls)[axes].iter(NS + "text") if t.get("class") == "factor"]
    return marked(found[0]) if found else None


def frames(root):
    return [{k: float(r.get(k)) for k in ("x", "y", "width", "height")}
            for r in root.iter(NS + "rect") if r.get("class") == "frame"]


def lines(root):
    """Each line as its subpaths, each a list of (x, y) pixels."""
    found = []
    for path in root.iter(NS + "path"):
        if path.get("class") != "line":
            continue
        subpaths = []
        for command, x, y in re.findall(r"([ML])(-?[\d.]+) (-?[\d.]+)", path.get("d")):
            if command == "M":
                subpaths.append([])
            subpaths[-1].append((float(x), float(y)))
        found.append(subpaths)
    return found


def test_ticks_fall_on_1_2_and_5_times_a_power_of_ten(drawn):
    root = svg(drawn, "functions")
    assert labels(root, "x-ticks") == ["0", "2", "4", "6", "8", "10"]
    assert labels(root, "y-ticks") == ["−1.0", "−0.5", "0.0", "0.5", "1.0"]
    assert labels(svg(drawn, "options"), "y-ticks") == ["0", "2", "4", "6", "8", "10"]
    assert labels(svg(drawn, "empty"), "x-ticks") == ["0.0", "0.2", "0.4", "0.6", "0.8", "1.0"]


def test_large_and_small_numbers_share_a_factor(drawn):
    root = svg(drawn, "factors")
    assert labels(root, "x-ticks") == ["−2", "−1", "0", "1", "2", "3"]
    assert factor(root, "x-ticks") == "×10^{−5}"
    assert labels(root, "y-ticks")[0] == "1.7" and labels(root, "y-ticks")[-1] == "2.3"
    assert factor(root, "y-ticks") == "×10^{6}"
    assert factor(svg(drawn, "functions"), "y-ticks") is None


def test_log_axes(drawn):
    root = svg(drawn, "loglog")
    assert labels(root, "x-ticks") == ["10^{0}", "10^{1}", "10^{2}", "10^{3}"]
    assert labels(root, "y-ticks") == ["10^{−8}", "10^{−6}", "10^{−4}", "10^{−2}", "10^{0}"]  # every second decade
    assert labels(svg(drawn, "semilog"), "y-ticks") == ["1", "2", "5", "10", "20"]  # under two decades


def test_titles_and_axis_labels(drawn):
    root = svg(drawn, "functions")
    shown = {t.get("class"): marked(t) for t in root.iter(NS + "text") if t.get("class")}
    assert shown == {"title": "Two functions", "xlabel": "x", "ylabel": "y"}
    legend = [marked(t) for t in groups(root, "legend")[0].iter(NS + "text")]
    assert legend == ["sin x", "e^{−x/4} cos 2x"]


def test_scripts_and_escapes_in_labels(drawn):
    ylabel = [t for t in svg(drawn, "factors").iter(NS + "text") if t.get("class") == "ylabel"][0]
    assert marked(ylabel) == "B_{λ} (W m^{−3}) & <escaped>"
    assert "&amp; &lt;escaped&gt;" in drawn["factors"]


def test_axes_in_a_grid_line_up(drawn):
    boxes = frames(svg(drawn, "grid"))
    assert len(boxes) == 4
    assert boxes[0]["x"] == boxes[2]["x"] and boxes[1]["x"] == boxes[3]["x"]  # columns
    assert boxes[0]["y"] == boxes[1]["y"] and boxes[2]["y"] == boxes[3]["y"]  # rows
    assert labels(svg(drawn, "grid"), "y-ticks", 1) == ["−0.2", "0.0", "0.2", "0.4", "0.6"]


def test_a_function_breaks_at_its_poles(drawn):
    root = svg(drawn, "poles")
    tan, = lines(root)
    assert len(tan) == 5  # four poles in (−5, 5)
    ys = [int(y) for y in labels(root, "y-ticks")[1:-1] if y.isdigit()]
    assert ys and max(ys) <= 60  # the spikes do not set the limits


def test_sampling_follows_the_function(drawn):
    root = svg(drawn, "adaptive")
    frame, = frames(root)
    wiggle, step, root_x = lines(root)
    x = lambda value: frame["x"] + value * frame["width"]  # x from 0 to 1, no margin
    points = [p for subpath in step for p in subpath]
    steep = [p for p in points if x(0.29) < p[0] < x(0.31)]
    assert len(steep) >= 20 and len(points) < 600  # dense where it turns, sparse where it is flat
    assert sum(len(s) for s in wiggle) < 4000
    assert root_x[0][0][0] < x(0.002)  # √x is found from where it is defined


def test_lines_break_at_missing_values_and_dots_stay_inside(drawn):
    root = svg(drawn, "options")
    gapped, = lines(root)
    assert [len(s) for s in gapped] == [3, 3, 4]  # NaN and infinity leave gaps
    assert len(list(groups(root, "dots")[0].iter(NS + "circle"))) == 10
    assert len(list(groups(svg(drawn, "scatter"), "dots")[0].iter(NS + "circle"))) == 30
    assert (root.get("width"), root.get("height")) == ("400", "300")


def legend_corner(root):
    frame, = frames(root)
    box = next(groups(root, "legend")[0].iter(NS + "rect"))
    right = float(box.get("x")) > frame["x"] + frame["width"] / 2
    lower = float(box.get("y")) > frame["y"] + frame["height"] / 2
    return ("lower " if lower else "upper ") + ("right" if right else "left")


def test_the_legend_finds_a_free_corner(drawn):
    assert legend_corner(svg(drawn, "functions")) == "lower right"  # the curves fill the top corners
    assert legend_corner(svg(drawn, "scatter")) == "upper left"
    assert legend_corner(svg(drawn, "options")) == "lower right"  # as set
    assert not groups(svg(drawn, "grid"), "legend")  # no labels, no legend
    texts = ["".join(t.itertext()) for t in groups(svg(drawn, "adaptive"), "legend")[0].iter(NS + "text")]
    assert texts == ["sin(1/x)", "tanh 200(x − 0.3)", "√x"]


@pytest.mark.posix
def test_a_cell_draws_the_same_figure(kernel, drawn):
    """libhj.so, built with -O2, draws what figures.c built with hj.c draws."""
    kernel.ok("#include <hj_plot.h>\n#include <math.h>\n"
              "double damped(double x) { return exp(-x / 4) * cos(2 * x); }", "plot")
    cell = kernel.ok('hj_axes *a = hj_axes_new();\n'
                     'hj_fplot(a, sin, 0, 10, "sin x");\n'
                     'hj_fplot(a, damped, 0, 10, "e^{−x/4} cos 2x");\n'
                     'hj_title(a, "Two functions"); hj_xlabel(a, "x"); hj_ylabel(a, "y");\n'
                     'puts("before"); hj_show(a); puts("after");')
    shown = [(m["msg_type"], m["content"].get("text") or m["content"]["data"]) for m in cell.messages
             if m["msg_type"] in ("stream", "display_data")]
    assert shown == [("stream", "before\n"), ("display_data", {"image/svg+xml": drawn["functions"]}),
                     ("stream", "after\n")]


@pytest.mark.posix
def test_a_plot_redraws_an_area(kernel):
    kernel.ok("#include <hj_plot.h>\n#include <math.h>", "plot")
    cell = kernel.ok('hj_area area = hj_display_open();\n'
                     'for (int i = 1; i <= 3; i++) {\n'
                     '    hj_axes *a = hj_axes_new();\n'
                     '    hj_fplot(a, sin, 0, i, NULL);\n'
                     '    hj_display_update(&area);\n'
                     '    hj_show(a);\n'
                     '}')
    kinds = [m["msg_type"] for m in cell.messages if "display" in m["msg_type"]]
    assert kinds == ["display_data", "update_display_data", "update_display_data"]


@pytest.mark.posix
def test_an_interval_that_cannot_be_plotted_is_reported(kernel):
    kernel.ok("#include <hj_plot.h>\n#include <math.h>", "plot")
    cell = kernel.ok('hj_axes *a = hj_axes_new();\n'
                     'hj_fplot(a, sin, 1, 0, NULL);\n'
                     'hj_xlog(a); hj_fplot(a, sin, -1, 1, NULL);\n'
                     'hj_figure_free(hj_axes_figure(a));')
    assert cell.stderr == "hj_fplot: no interval from 1 to 0\nhj_fplot: no interval from -1 to 1 on a log axis\n"
