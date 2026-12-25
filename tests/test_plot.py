"""Plots: include/hj_plot.h draws the same SVG text for the same figure on every machine, so tests compare
the figures of tests/plots/figures.c with the .svg files stored next to it, and read ticks, legends and
lines out of the SVG. After a deliberate change, `HJ_UPDATE_PLOTS=1 ./nob test -k plot` rewrites the stored
files: look at them before committing."""
import base64
import difflib
import json
import math
import os
import re
import subprocess
import xml.etree.ElementTree as ET

import pytest

from conftest import ROOT, need

PLOTS = os.path.join(ROOT, "tests", "plots")
INCLUDE = os.path.join(ROOT, "include")
NAMES = ["functions", "poles", "adaptive", "scatter", "loglog", "semilog", "factors", "grid", "options", "empty",
         "heatmap", "diverging", "rings", "quiver", "orientation", "lines"]
VEGA = ["quiver", "lines"]           # Vega-Lite stored as well; heatmap's is drawn but too large to store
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
    for name in VEGA + ["heatmap"]:
        with open(os.path.join(folder, name + ".vl.json"), encoding="utf-8") as f:
            figures[name + ".vl.json"] = f.read()
    return figures


@pytest.mark.parametrize("name", NAMES + [name + ".vl.json" for name in VEGA])
def test_figures_match_the_stored_svg(drawn, name):
    stored = os.path.join(PLOTS, name if name.endswith(".json") else name + ".svg")
    if os.environ.get("HJ_UPDATE_PLOTS"):
        with open(stored, "w", encoding="utf-8") as f:
            f.write(drawn[name])
    with open(stored, encoding="utf-8") as f:
        expected = f.read()
    if drawn[name] != expected:
        diff = "".join(difflib.unified_diff(expected.splitlines(True), drawn[name].splitlines(True),
                                            f"tests/plots/{name}", "drawn now", n=0))
        pytest.fail(f"{name} differs from the stored file (HJ_UPDATE_PLOTS=1 rewrites it):\n{diff[:4000]}")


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
    for name in VEGA:
        with open(os.path.join(tmp_path, name + ".vl.json"), encoding="utf-8") as f:
            assert f.read() == drawn[name + ".vl.json"], name


def test_every_stored_figure_is_drawn():
    assert sorted(f[:-4] for f in os.listdir(PLOTS) if f.endswith(".svg")) == sorted(NAMES)
    assert sorted(f[:-8] for f in os.listdir(PLOTS) if f.endswith(".vl.json")) == sorted(VEGA)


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


def image_pixels(root, cls=None):
    """The (x, y, width, height) and decoded pixels of the first <image> (in a group of class cls)."""
    from test_display import png_pixels
    scope = groups(root, cls)[0] if cls else root
    image = next(scope.iter(NS + "image"))
    data = image.get("href").split(",", 1)[1]
    box = tuple(float(image.get(k)) for k in ("x", "y", "width", "height"))
    return box, png_pixels(base64.b64decode(data))


def test_a_heat_maps_rows_go_up(drawn):
    """z = 10 j + i on a 3 x 2 grid, gray from black (0) to white (12): the image's top row is j = 1."""
    root = svg(drawn, "orientation")
    box, (width, height, pixels) = image_pixels(root)
    assert (width, height) == (3, 2)
    grays = [pixels[4 * k] for k in range(6)]
    assert grays == [round(255 * z / 12 + 1e-9) for z in (10, 11, 12, 0, 1, 2)]
    assert all(pixels[4 * k + 3] == 255 for k in range(6))
    frame, = frames(root)
    assert box == (frame["x"], frame["y"], frame["width"], frame["height"])  # half a cell beyond the samples


def test_a_missing_value_leaves_a_cell_out(drawn):
    root = svg(drawn, "heatmap")
    _, (width, height, pixels) = image_pixels(root)
    corner = 4 * ((height - 1) * width)  # the sample at (x0, y0): bottom left
    assert pixels[corner + 3] == 0 and pixels[corner + 4 + 3] == 255


def test_the_colour_bar(drawn):
    bar = groups(svg(drawn, "heatmap"), "colorbar")[0]
    assert [marked(t) for t in bar.iter(NS + "text")] == ["0.2", "0.4", "0.6", "0.8", "1.0", "z"]
    _, (width, height, pixels) = image_pixels(svg(drawn, "heatmap"), "colorbar")
    assert (width, height) == (1, 256)
    assert tuple(pixels[:3]) == (0xfd, 0xe7, 0x25) and tuple(pixels[-4:-1]) == (0x44, 0x01, 0x54)  # viridis, top to bottom


def contours(root):
    """Each contour line's subpaths as lists of (x, y) pixels."""
    found = []
    for path in root.iter(NS + "path"):
        if path.get("class") == "contour":
            for command, x, y in re.findall(r"([ML])(-?[\d.]+) (-?[\d.]+)", path.get("d")):
                if command == "M":
                    found.append([])
                found[-1].append((float(x), float(y)))
    return found


def test_contours_follow_the_function(drawn):
    """x² + y² at 0.25, 1 and 2.25: circles of radius 0.5, 1 and 1.5, each labelled."""
    root = svg(drawn, "rings")
    frame, = frames(root)
    assert frame["width"] == frame["height"]  # hj_aspect(a, 1) over a square
    unit = frame["width"] / 4                 # the grid from −2 to 2, with no margin
    cx, cy = frame["x"] + frame["width"] / 2, frame["y"] + frame["height"] / 2
    radii = sorted({round(math.hypot(x - cx, y - cy) / unit, 1) for line in contours(root) for x, y in line})
    assert radii == [0.5, 1.0, 1.5]
    for line in contours(root):
        for x, y in line:
            r = math.hypot(x - cx, y - cy) / unit
            assert min(abs(r - 0.5), abs(r - 1), abs(r - 1.5)) < 0.01
    labels = groups(root, "contour-labels")[0]
    assert sorted(t.text for t in labels.iter(NS + "text")) == ["0.25", "1", "2.25"]


def test_contour_levels_are_chosen_and_labelled(drawn):
    labels = groups(svg(drawn, "heatmap"), "contour-labels")[0]
    texts = [t.text for t in labels.iter(NS + "text")]
    assert sorted(set(texts)) == [f"0.{k}" for k in range(1, 10)]  # every level, and none twice but 0.1's two arcs
    for t in labels.iter(NS + "text"):
        angle = float(re.match(r"rotate\((-?[\d.]+)", t.get("transform")).group(1))
        assert -95 <= angle <= 85  # upright
    diverging = groups(svg(drawn, "diverging"), "contour-labels")[0]
    assert {"−0.4", "0.0", "0.4"} <= {t.text for t in diverging.iter(NS + "text")}


def arrows(root):
    """Each arrow of a quiver as (tail, tip) in pixels."""
    path = next(p for p in root.iter(NS + "path") if p.get("class") == "quiver")
    found = []
    for tail, tip in re.findall(r"M(-?[\d.]+ -?[\d.]+)L-?[\d.]+ -?[\d.]+M(-?[\d.]+ -?[\d.]+)L", path.get("d")):
        found.append((tuple(map(float, tail.split())), tuple(map(float, tip.split()))))
    return found


def test_arrows_go_round_for_the_rotation_field(drawn):
    root = svg(drawn, "quiver")
    frame, = frames(root)
    cx, cy = frame["x"] + frame["width"] / 2, frame["y"] + frame["height"] / 2
    found = arrows(root)
    assert len(found) == 15 * 15 - 1  # all but the centre's, which has no length
    longest = 0
    for (x0, y0), (x1, y1) in found:
        mx, my, dx, dy = (x0 + x1) / 2, (y0 + y1) / 2, x1 - x0, y1 - y0
        rx, ry = mx - cx, my - cy
        r, d = math.hypot(rx, ry), math.hypot(dx, dy)
        longest = max(longest, d)
        assert abs(rx * dx + ry * dy) / (r * d) < 0.01  # along the circle through it
        assert rx * dy - ry * dx < 0                   # counterclockwise in x, y (y is up, pixels go down)
    step = frame["width"] / (2 + 2 / 14) / 7       # the grid's step, 1/7, in pixels
    assert abs(longest - 0.9 * step) < 0.05
    assert legend_corner(root) in ("upper right", "upper left", "lower right", "lower left")


def test_vegalite_layers(drawn):
    spec = json.loads(drawn["lines.vl.json"])
    assert spec["$schema"].endswith("vega-lite/v5.json")
    marks = [layer.get("mark", {}).get("type") if "mark" in layer else [m["mark"]["type"] for m in layer["layer"]]
             for layer in spec["layer"]]
    assert marks == [["line", "point"], "point"]
    assert spec["title"] == "e^(−x/4) and x₁"  # scripts as Unicode where they exist
    dots = spec["layer"][1]
    assert dots["mark"]["filled"] is False and dots["mark"]["color"] == "#222"  # its style's stroke
    assert dots["encoding"]["color"]["scale"]["domain"] == ["sin x", "measured"]
    heat = json.loads(drawn["heatmap.vl.json"])
    assert heat["layer"][0]["mark"]["type"] == "rect" and heat["layer"][0]["encoding"]["fill"]["scale"]["scheme"] == "viridis"
    assert heat["title"] == "e^(−((x − 1/2)² + y²)/2)"


@pytest.mark.parametrize("name", VEGA + ["heatmap"])
def test_vegalite_renders(drawn, name):
    vl_convert = pytest.importorskip("vl_convert")
    rendered = vl_convert.vegalite_to_svg(json.loads(drawn[name + ".vl.json"]))
    assert rendered.startswith("<svg")


@pytest.mark.posix
def test_interactive_figures_carry_vegalite(kernel):
    kernel.ok("#include <hj_plot.h>\n#include <math.h>", "plot")
    # One cell, edited and run again: its globals are its own.
    figure = 'hj_axes *a = hj_axes_new(); hj_fplot(a, sin, 0, 3, "sin x"); hj_show(a);'

    def kinds(cell):
        return [sorted(m["content"]["data"]) for m in cell.messages if m["msg_type"] == "display_data"]

    assert kinds(kernel.ok(figure, "figure")) == [["image/svg+xml"]]
    both = [["application/vnd.vegalite.v5+json", "image/svg+xml"]]
    assert kinds(kernel.ok("//%plot: interactive\n" + figure, "figure")) == both
    assert kinds(kernel.ok(figure.replace("hj_show(a);", "hj_interactive(a); hj_show(a);"), "figure")) == both
    grid = 'hj_figure *f = hj_figure_new(1, 2); hj_fplot(hj_figure_axes(f, 0, 1), sin, 0, 3, NULL); hj_figure_show(f);'
    cell = kernel.ok("//%plot: interactive\n" + grid)
    assert kinds(cell) == both
    spec = [m["content"]["data"] for m in cell.messages if m["msg_type"] == "display_data"][0]["application/vnd.vegalite.v5+json"]
    assert [len(row["hconcat"]) for row in spec["vconcat"]] == [2]
    assert kinds(kernel.ok(figure, "figure")) == [["image/svg+xml"]]  # the next cell is not interactive
    failed = kernel.fails("//%plot: zoomable\n" + figure, "figure")
    assert "//%plot: zoomable: the only option is interactive" in failed.evalue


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
