Warning: this is a toy, small project that does not guarantee correctness or support.

# HJNKernel - bring your own Jupyter kernel

HJNKernel speaks the Jupyter messaging protocol (v5.3, over ZeroMQ) and hands every cell to a separate
*kernel process* that you provide. The kernel can be written in any language: it never sees ZeroMQ or JSON
messages, it only reads and writes small frames on its stdin/stdout.

```
JupyterLab  <--ZeroMQ-->  HJNKernel  <--stdin/stdout frames-->  your kernel
```

## Kernel protocol

Every message, in both directions, is a frame: a header line `<tag> <length>\n` followed by exactly
`<length>` bytes of payload. Tags are lowercase words; unknown tags must be ignored.

| direction        | tag      | payload                                                                 |
|------------------|----------|-------------------------------------------------------------------------|
| kernel -> bridge | `info`   | sent once at start: JSON `language_info`, e.g. `{"name":"c","file_extension":".c","mimetype":"text/x-csrc"}`, or `{"language_info": {...}, "frames": ["display"], "implementation_version": "..."}`; the bridge reports `implementation_version` in Jupyter's `kernel_info_reply` |
| bridge -> kernel | `cell`   | optional, right before `exec`: id of the notebook cell (when the frontend sends one) |
| bridge -> kernel | `count`  | optional, right before `exec`: Jupyter's execution count of the cell, the `3` of `In [3]` (when it has one) |
| bridge -> kernel | `inspect`, `complete` | Shift+Tab and Tab between cells, only to a kernel whose `info` lists them in `frames`: `<cursor_pos>\n<code>`, the position in Unicode code points as Jupyter counts it |
| kernel -> bridge | `inspect` | the answer: a MIME bundle as JSON (`{"text/plain": "..."}`), or empty for nothing found |
| bridge -> kernel | `variables` | for JupyterLab's Variables panel, between cells, when `info` lists it: `0` for the globals, or the number of a variable to open |
| kernel -> bridge | `variables` | the answer: a JSON array of `{"name", "type", "value", "variablesReference"}`, the last a variable's number when there is something inside it, else 0 |
| kernel -> bridge | `complete` | the answer: `<start> <end>\n` (code points: the text the matches replace) and a match a line |
| bridge -> kernel | `exec`   | code of the cell to run                                                  |
| kernel -> bridge | `stdout` | output to show (any number of frames)                                   |
| kernel -> bridge | `stderr` | output to show as stderr                                                |
| kernel -> bridge | `display`| rich output: JSON, the content of Jupyter's `display_data` message, e.g. `{"data": {"text/markdown": "**hi**"}, "metadata": {}}` |
| kernel -> bridge | `ok`     | the cell finished successfully (empty payload)                          |
| kernel -> bridge | `error`  | the cell failed; payload is the message to show                         |

Every `exec` is answered by zero or more `stdout`/`stderr`/`display` frames and then exactly one `ok` or
`error`. A `display` frame with `"transient": {"display_id": "<id>"}` whose id was shown before updates that
output in place (`update_display_data`); one that is not a JSON object with `"data"` is reported on
stderr instead. `frames` in `info` lists the optional frames a kernel uses, so that later requests from
the bridge (completion, for one) go only to kernels that answer them; a plain `language_info` works too.
Payloads are bytes, and a frame may end inside a character: HJNKernel joins split characters again and
replaces bytes that are not UTF-8 with U+FFFD before the text goes to Jupyter.
The kernel's stderr is not part of the protocol: it is passed through to Jupyter's log.
If the kernel process exits, HJNKernel ends whatever it started and exits too, and Jupyter restarts both.
On shutdown HJNKernel closes the kernel's stdin and gives it two seconds to exit (the C kernel removes its
scratch directory then), before it ends what is left. Completion, inspection and `is_complete` requests get
empty answers for now.

Interrupting: on Linux/macOS the process group of HJNKernel (which Jupyter starts as a new session) gets
`SIGINT`. HJNKernel ignores it and the kernel decides: the C kernel survives and only the running
program dies; a kernel that does nothing simply exits and is restarted. On Windows the kernel and
everything it started are terminated, and Jupyter restarts the kernel.

"Run All" in JupyterLab sends all cells at once. When a cell fails or is interrupted, HJNKernel answers the cells
that wait behind it with `aborted`, and they do not run (unless the request says `"stop_on_error": false`). The
same happens when the interrupt comes between two of these cells.

On Windows, write stdout in binary mode (text mode turns `\n` into `\r\n` and breaks frame lengths).

[tests/echo_kernel.py](tests/echo_kernel.py) is a complete kernel in about 30 lines.

## The C kernel

[ckernel.c](ckernel.c) is a kernel for C, written in C with [nob.h](https://github.com/tsoding/nob.h).
It needs a C compiler at run time: TinyCC (`tcc`) when it is on the PATH, otherwise `cc` (`cl.exe` if the
kernel itself was built with MSVC). `CC` in the kernel spec's `env` replaces that default, and a line
`//%cc: <compiler>` in a cell chooses the compiler for the rest of the session. When TinyCC rejects a cell
that `cc` accepts (TinyCC has no complex numbers, for one), `cc` builds it and the cell says so; while a
definition needs `cc`, every cell builds with `cc`. How the kernel treats a cell:

* a cell that compiles at file scope (includes, types, functions, globals) is a **definition**;
  running the same cell again replaces it,
* a cell that defines `main()` is a **whole program** and is just run,
* any other cell is a **statement cell**: it becomes the body of a function, compiled together with all
  definitions into a shared library that a long-lived host process ([hjhost.c](hjhost.c)) loads and calls.
  Its output reaches the notebook line by line while it runs. (On Windows statement cells still run as a
  program, and their output arrives when they end.)
* a cell whose first line is `//%test <name> of <cell>` is a **test cell** of the definition or statement
  cell with the line `//%name: <cell>`: it builds as a statement cell, whatever its code, but starts from the
  definitions alone and keeps nothing (see [Test cells](#test-cells-hj_check) below; not on Windows yet).

On Linux, globals keep their values from one statement cell to the next: every statement cell gets a new
library, and the host copies each global whose name, size and type are unchanged from the previous library
into it. Statics in a definition's functions are carried too (`tick::calls` for `calls` in `tick()`). Running
a definition cell again resets the globals it defines to their initializers, and a global whose size or type
changed starts again too (say another cell swapped two fields of its struct); the kernel prints a line such
as `reset: counter (definition re-run)` or `reset: p (type changed)` for each. (On other systems globals start
fresh in every statement cell.)

A statement cell's declarations at its top level are globals too, as in MATLAB: after a cell with
`int a = next_id(), b;`, later cells use `a` and `b`, which keep their values. Running the cell again assigns
the initializers again (`a = next_id()`), and leaves `b`, which has none, as it is. A name belongs to one cell,
as a global belongs to one definition in a C file: another cell, statement or definition, that declares `a`
fails with `a is a global of another cell already`. Type definitions and `#define`s before a declaration go
with it (`enum { N = 40 }; double xs[N];`), and two cells cannot define the same ones either. A declaration
inside braces may shadow a global, as in C; with gcc or clang, `//%cflags: -Wshadow` in a definition cell warns
about it (`//%cc: cc` switches from TinyCC, which has no such warning). These stay the cell's own and end with
it: variables inside braces (a `for` loop's `i`), `static` ones, which start again at each run, `const` objects,
and declarations that cannot be globals, such as a variable-length array; the kernel then says why the cell's
declarations stayed local. A test of a named statement cell runs its code with them all local, so its checks see
them as before. A cell that crashes declares nothing.

Types and the cells that define globals come from the debug information of each cell's library (built with
`-g`, read by [dwarf.c](#debug-information-dwarfc-buildhj_dwarf)). Each definition is compiled under its own
file name, `In[3]` after Jupyter's execution count when it last ran, which failed checks and compiler messages
about earlier definitions name too: `In[3]:6  FAILED  requires n >= 0`. TinyCC 0.9.27 writes no DWARF: with it
globals are compared by the names and sizes in the symbol table alone. Newer TinyCC writes a function's
statics at file scope without saying whose, so two of the same name are not carried.
[examples/state.ipynb](examples/state.ipynb) walks through all of this: what is carried, what starts again, and why.

A cell holding only `//%whos` lists the globals of the definitions in notebook order, with each one's type, size,
defining cell and a preview of its value, which the host reads for the kernel (through `process_vm_readv`, so a bad
pointer cannot crash it). A global that no statement cell has loaded yet (its definition is newer than the last
statement cell, or was run again since) shows its initial value, marked `(initial value)`. Previews show numbers,
the first elements of an array, one level of a struct and `char` arrays as strings:

```
name           type           size  cell   value
ball           struct Body      16  In[2]  {x = 5.5254, v = -1.772}
grid           int [3][2]       24  In[2]  {{1, 2}, {3, 4}, {0, 0}}
name           char [16]        16  In[2]  "ball"
next_id::last  int               4  In[8]  3
```

Without debug information (TinyCC 0.9.27) the table has no types and shows each value's first bytes in hex.

Between cells, Shift+Tab on a name shows what it is, and Tab completes the word before the cursor:

- **Shift+Tab** on a global shows its type, size, defining cell and value, as `//%whos` would
  (`ball: struct Body, 16 bytes, defined in In[2], line 3` and `{x = 5.5254, v = -1.772}`). On a function of the
  definitions it shows the declaration (`double step(double dt)`), on a struct, union, enum, typedef or enum
  constant the source of the type, and on a macro its `#define`. hj.h's names are included once a definition
  includes hj.h.
- **Go to the definition:** in JupyterLab, the place in that tooltip (`In[2], line 3`) is a link that selects the
  defining cell and scrolls to it. Escape or a click elsewhere closes the tooltip. The link needs the notebook's
  file name, which the kernel learns when it starts: after renaming a notebook, restart its kernel. A global's
  cell comes from debug information, so TinyCC 0.9.27 gives no link for globals, only for functions, types and
  macros.
- **Tab** offers, from the word typed so far: the globals, the functions, types and macros of the definitions (and of
  hj.h, when a definition includes it), C's keywords and the words already in the cell. After `ball.` or `aim->`
  it offers the members of that global's struct, which needs debug information.

While a cell runs, the kernel is busy, and both wait until it ends.

### Your own types: `hj_viewer` and `//%view`

`hj_viewer("Type", function)` in a statement cell makes `//%whos`, Shift+Tab and the Variables panel show each value
of that type through a function of the notebook, also inside arrays and structs. The function takes a pointer to the
value and returns its text, typeset when it starts with `$`:

```c
static char *view_expr(const ExprIndex *e)
{
    char *latex = expr_to_latex(&arena, *e), *text = malloc(strlen(latex) + 3);
    sprintf(text, "$%s$", latex);
    return text;
}
```

```c
hj_viewer("ExprIndex", view_expr);
```

The type is a typedef's name or `struct Name`. The viewer runs in a copy of the process: nothing it changes or
allocates stays, and one that crashes or takes more than 2 seconds is reported beside the plain value. It is always
the newest library's function, so an edited viewer counts from the next statement cell. The table shows formulas up to
1000 characters and 10 rows, and says how long a bigger one is; Shift+Tab shows more. The panel's tree shows a formula
as LaTeX source, and the magnifier beside a global opens it typeset. `hj_viewer("ExprIndex", NULL)` ends it.

`//%view xs[100]` or `//%view xs[n]`, `n` an integer global, shows the pointer `xs` as an array of that many elements
from then on. Such lines are alone in their cell, which prints what they show; `//%view xs` ends it. A `char *` shows
its text when there is text behind it, else its address.

TinyCC writes no typedef names, so the kernel takes those of globals from their declarations; a struct's member of a
typedef'd type has no viewer with TinyCC.

### While a cell runs: `//%watch:`

`//%watch: counter xs` in a statement cell shows those globals under it while it runs, redrawn in place up to four
times a second as they change, and at the end the values the cell left:

```c
//%watch: step error
for (step = 0; step < 1000000 && error > 1e-12; step++) error = relax(grid);
```

A colon and a `printf` conversion after a name say how its numbers are written, while the cell runs and at its end:

```c
//%watch: step:%06d error:%.3e x:%.16g mask:%#x
```

It is one conversion without spaces, and needs no `l` or `ll`. In an array or a struct it goes to every number it fits.
A format that fits nothing is an error before the cell runs. It comes before a viewer, and needs debug information.
To have one kind of number written your way everywhere, also in `//%whos`, name its type (`typedef double Precise;`)
and give that name an `hj_viewer`. [examples/watch.ipynb](examples/watch.ipynb) compares the two, and a struct.
It also shows growing arrays, lists, trees and CymCalc's expressions: while the cell runs the watch follows no
pointers, so these show an address (or an `ExprIndex`'s number) until the cell ends.

The kernel reads the globals from outside the cell's process, so your code runs unchanged. After a crash or an interrupt the
last values read stay, which shows how far it got. While the cell runs values are plain; viewers and the text of a
`char *` come with the end. With `//%cflags: -O2` the compiler may keep a global in a register during a loop, and the
watch sees it change late: declare it `volatile`. Tests and cells with `//%from:` or `//%repeat:` cannot be watched.
Where the system forbids reading another process, only the end shows.

### JupyterLab's Variables panel

Turn on the debugger with the bug icon in the notebook's toolbar, and open the Variables panel behind the bug icon
in the right sidebar. It lists what `//%whos` lists, and follows each cell that ends. Rows open: a struct's members,
an array's elements (by the hundred when there are more), and what a pointer points at, so a linked list opens
node by node. A pointer to memory that cannot be read says so, and crashes nothing. A pointer to the first of many
elements shows only that one, since C does not say how many there are: `//%view` does.

Only the variables are there: no breakpoints and no stepping, so clicking in the margin sets none, and
the panel's other sections are empty. JupyterLab's tree shows the type of a value it does not know from Python, so
numbers read `double = 1.5` there. The icon comes from `"metadata": {"debugger": true}` in `kernel.json`, which
`./nob install` writes: run it again after an update from a version without the panel. With TinyCC 0.9.27, which
writes no debug information, rows show bytes and do not open.

Before each statement cell the host forks: the cell runs in the child, and the parent waits as a
checkpoint of the state before the cell. If the cell crashes, is interrupted or calls `exit()`, the
checkpoint takes over, so the globals are as they were before the cell; the error names the signal, as in
`cell was terminated by SIGSEGV (Segmentation fault); the workspace is as it was before the cell`.
A cell containing only `//%undo` goes back to before the last statement cell; checkpoints are kept for the
last three. A process with several threads cannot be forked safely, so while the host has more than one
thread (say, a thread pool a cell started), cells run without checkpoints and the kernel says so; a crash
then starts a new host, with globals from their initializers.

Lines `//%cflags: ...` and `//%ldflags: ...` in a cell add compiler and linker flags; in a definition
they stay for later cells, e.g. `//%cflags: -I.` for headers next to the notebook and `//%ldflags: -lgmp`.
A line `//%time` in a cell prints how long it took to build (and with which compiler), load, fork and run.
A line `//%plot: interactive` makes the figures `hj_plot.h` shows carry Vega-Lite too (see below).
A comment may follow any of these lines: `//%cflags: -I.   // headers next to the notebook` (it starts at
whitespace and `//`, so `-DURL="http://x"` keeps its `//`).

On Linux, a line `//%use: ...` in a definition cell names a library that is built once: every later cell
links it, and the host loads it when it starts, so cells compile only notebook code.

| Line | Library |
| --- | --- |
| `//%use: gmp` | a library of the system, `libgmp.so`, with the compiler flags pkg-config gives for it |
| `//%use: build/libfoo.so` | a library built elsewhere |
| `//%use: cymcalc.h impl=CYMCALC_IMPLEMENTATION` | a single-header library: its implementation, built once with `cc -O2` into `~/.cache/hjkernel/` (`$XDG_CACHE_HOME/hjkernel/`) and found there again by a hash of the header, the files it includes, the macro and the libraries listed before it |

Paths are relative to the notebook's folder; a header is also looked for in the `-I` folders of
`//%cflags:` lines. Cells include the header without the macro. A library comes after the libraries it
needs, e.g. `//%use: gmp` before `//%use: cymcalc.h ...`. When the list changes, a new host process starts
with the new libraries, so globals start again from their initializers, and the cell says so. Building
and finding libraries prints nothing, so stored outputs do not depend on the cache; `//%time` shows the
time and whether a library was built or taken from the cache.

**Editing a header while the notebook runs.** Save `cymcalc.h` in your editor and run any cell: when the header of an `impl=`
line changed, or a file it includes, the kernel builds the library again, says so, and runs the cell with it. The host process
stays, and with it the notebook's globals and everything they point to.

- The library's own globals, those in functions too, keep their values, unless their type or initializer changed in
  the header: those start again, and the message names them. A global that nothing had changed takes the new header's
  initializer. A pointer to one of the library's globals still points to the old one.
- If the header does not build, the cell shows the compiler's message and does not run. The next cell tries again.
- `//%undo` takes back what cells did, not the edit: the state of before runs on with the library of now.
- States kept for `//%from:` cells go, as they are processes with the old library: run the named cell again.

Headers without a `//%use:` line need none of this, as every cell compiles the definitions. A library built elsewhere
(`//%use: build/libfoo.so`) stays as it was loaded: the kernel tells you when its file changed, and a restart loads the new one.
Each build stays in `~/.cache/hjkernel/`, a folder you may delete while no kernel runs.

Cells are recognised by the cell id JupyterLab sends; without one (classic Notebook, nbconvert) the cell's
code is its id, so after editing a definition there, restart the kernel.
See [examples/hello_c.ipynb](examples/hello_c.ipynb).

### Rich output: `hj.h`

[include/hj.h](include/hj.h) shows Markdown, LaTeX, HTML, SVG, PNG or data of any MIME type under the cell,
in order with what the cell prints. Cell builds find it without a `-I` flag:

```c
#include <hj.h>                                       // a definition cell (hj.h includes <stdio.h>)

hj_markdown("# Results\n*italic* and **bold**");      // statement cells
hj_latex("$$\\int_0^1 x^2\\,dx = \\frac{1}{3}$$");
hj_html("<table><tr><td>a</td><td>b</td></tr></table>");
hj_svg("<svg width='120' height='120' xmlns='http://www.w3.org/2000/svg'><circle cx='60' cy='60' r='50' fill='teal'/></svg>");
hj_png(rgba, width, height);                          // 8-bit RGBA pixels, row by row from the top
hj_text("plain text");
hj_display("application/json", json, strlen(json));  // any MIME type; text and JSON as they are, others in base64
```

An **area** is one output that redraws in place, for pictures that change while a cell runs: after
`hj_display_update(&area)` the next item replaces what the area shows. The area appears where its first item
is shown, and an area kept in a global can be updated from a later cell too. A saved notebook keeps the last
picture. [examples/animation.ipynb](examples/animation.ipynb) redraws a solution of the heat equation 50 times:

```c
hj_area chart = hj_display_open();
for (int frame = 1; frame <= 50; frame++) {
    ...                                               // 50 time steps
    hj_display_update(&chart);
    hj_svg(svg);
}
```

Cells only include `hj.h` (and `hj_plot.h`), which declare the functions: `./nob` builds their
implementation once into `build/libhj.so`, which every cell links, so including them costs a cell nothing. PNG encoding is
[stb_image_write](https://github.com/nothings/stb)'s, in
[include/hj_stb_image_write.h](include/hj_stb_image_write.h) with every name prefixed `hj__`, so a notebook can
include its own copy of stb too.

The host gives each cell two extra pipes, named in `HJ_DISPLAY="5 6"`: hj.h flushes stdout and stderr,
writes the item to the first and waits for the kernel's acknowledgement on the second, so an item always
comes after what was printed before it. Programs a cell starts inherit the pipes, so their items show too.
Elsewhere (a program cell, or an application) each item goes to a new file `hj_out/<n>.<ext>` in the
working directory and its path is printed; `hj_text()` prints its text, and an area is one file that its
items rewrite. An application builds [include/hj.c](include/hj.c) with its own files
(`cc -I path/to/HJKernel/include app.c path/to/HJKernel/include/hj.c -lm`), or defines `HJ_IMPLEMENTATION` in
one of them before including `hj.h`. Show items from one thread at a time. (On Windows, where cells run as
programs, items go to files for now.)

### Plots: `hj_plot.h`

[include/hj_plot.h](include/hj_plot.h) draws figures as SVG and shows them with `hj_svg()`;
[examples/plots.ipynb](examples/plots.ipynb) is a gallery of its features.

```c
#include <hj_plot.h>                                  // a definition cell
#include <math.h>

hj_axes *ax = hj_axes_new();                          // a figure with one axes, 640 x 400 pixels
hj_fplot(ax, sin, 0, 10, "sin x");                    // a function, sampled where it bends
hj_line(ax, n, x, y, "data");                         // points joined by lines (x NULL: 0, 1, 2, ...)
hj_scatter(ax, n, x, y, "measured");                  // points as dots
hj_style(ax, "stroke-dasharray: 6 3");               // SVG style for the series just added
hj_title(ax, "Title"); hj_xlabel(ax, "t (s)"); hj_ylabel(ax, "B_{λ} (W m^{−3})");
hj_show(ax);                                          // one item under the cell; frees the figure
```

- **Functions:** `hj_fplot()` takes `double f(double)`; `hj_fplot_with()` takes `double f(double, void *)`
  and a pointer for parameters. 128 equal steps are halved while the curve bends within them, up to ten
  times, which finds poles (the line breaks there and the y limits stay clear of the spikes) and the edges
  of a function's domain.
- **Axes:** limits follow the data unless `hj_xlim()`/`hj_ylim()` set them. Ticks fall on 1, 2 or 5 times a
  power of ten, and labels too large or small to read share a factor ×10ⁿ at the end of the axis.
  `hj_xlog()`/`hj_ylog()` make an axis logarithmic (call `hj_xlog()` before `hj_fplot()`).
- **Text:** titles, axis labels and legend entries take `^{...}` and `_{...}` for superscripts and
  subscripts. A legend appears when a series has a label, in the corner that hides the least of the data,
  or where `hj_legend()` says.
- **Figures:** `hj_figure_new(rows, cols)` makes a grid, `hj_figure_axes()` reaches each axes, and axes in a
  column or row line up. `hj_size()`/`hj_figure_size()` set the size, `hj_figure_show()` shows a grid, and
  `hj_figure_svg()` returns the SVG text, to save to a file. `hj_aspect(ax, 1)` makes a unit as long in y
  as in x. A figure is one item, so `hj_display_update()` before `hj_show()` redraws an area.

Fields sampled on a grid, `z[j * nx + i]` at `x0 + i (x1 − x0)/(nx − 1)`, `y0 + j (y1 − y0)/(ny − 1)`, so
that row 0 is at the bottom:

```c
hj_heatmap(ax, nx, ny, z, x0, x1, y0, y1);           // a cell of colour per sample, and a colour bar
hj_contour(ax, nx, ny, z, x0, x1, y0, y1, 8, NULL);  // lines of constant z at about 8 chosen levels, labelled
hj_contour(ax, nx, ny, z, x0, x1, y0, y1, 3, levels); // or at the levels given
hj_quiver(ax, nx, ny, u, v, x0, x1, y0, y1, "E");    // an arrow (u, v) at each sample
hj_colormap(ax, "diverging");                        // "viridis" (default), "diverging" (0 white), "gray"
hj_zlim(ax, -3, 3); hj_zlabel(ax, "φ");             // the colours' range and the colour bar's label
```

A heat map is a PNG inside the SVG, one pixel per sample; a missing value (NaN) leaves its cell out.
Contours come from marching squares, and each line long enough gets one label where it meets no other.
The longest arrow of a quiver is 0.9 of the grid's step.

**Interactive figures:** a line `//%plot: interactive` in a cell (or `hj_interactive(ax)`) makes the cell's
figures carry [Vega-Lite](https://vega.github.io/vega-lite/) JSON as well as SVG. JupyterLab prefers the
Vega-Lite and shows it with tooltips (values under the pointer) and zoom; GitHub and other static views show
the SVG. Vega-Lite draws its own ticks and legend, and heat maps over 100 × 100 show every k-th cell.
JupyterLab asks before rendering Vega-Lite in a notebook it does not trust, and saves a PNG of it beside the
JSON. `hj_figure_vegalite()` returns the JSON.

The same figure gives the same SVG text on every machine, so `tests/test_plot.py` compares the figures of
[tests/plots/figures.c](tests/plots/figures.c) with the files stored beside it; after a deliberate change,
`HJ_UPDATE_PLOTS=1 ./nob test -k plot` rewrites them.

### Test cells: `HJ_CHECK`

A test cell tests one definition or statement cell, which names itself with a line `//%name: <name>`:

```c
//%use: cymcalc.h impl=CYMCALC_IMPLEMENTATION          // a definition cell
//%name: cymcalc
#include "cymcalc.h"
#include <hj.h>
static ExprArena a;
```

```c
//%test x_plus_x of cymcalc                            // a test cell
expr_arena_init(&a);                                   // a test sets up all it needs
expr_symbol(&a, "x"); expr_symbol(&a, "x");
HJ_CHECK_EQ(expr_to_string(&a, expr_simplify(&a, expr_add(&a, 2))), "(2 * x)");
HJ_CHECK(a.used > 0);                                  // the condition holds
HJ_CHECK_NEAR(expr_eval_numeric(&a, expr_pi(&a)), 3.14159265, 1e-8);   // |a - b| <= tol
```

A test starts from the definitions, with every global as initialized, whatever statement cells did before:
the host forks, and the copy loads the test's library, runs it and ends. So a test runs the same in any
order, and nothing it does is kept, whether it passes, fails, crashes or calls `exit()`. Running the named
cell again, after an edit say, runs its tests again, and each redraws the table under its own cell. A
`//%name:` belongs in a definition or statement cell; a name another cell had moves to the cell that ran
last with it.

A test of a statement cell runs that cell's code where the test's line `//%run` stands: the lines before it
set up the state the cell needs, the lines after it check what the cell did, and can use the cell's local
variables. Without a `//%run` line the cell runs first. Compiler messages about the cell's lines name it
(`add:2:5: error: ...`).

```c
//%name: exp_zero                                      // a statement cell
expr_symbol(&a, "x"); expr_symbol(&a, "x"); expr_number(&a, "-1");
expr_mul(&a, 2); expr_add(&a, 2);
one = expr_simplify(&a, expr_func(&a, FUNC_EXP));
```

```c
//%test simplifies of exp_zero
expr_arena_init(&a);                                   // setup
//%run
HJ_CHECK_EQ(expr_to_string(&a, one), "1");             // checks
```

### A notebook as a C program: `hj sync`

```
build/hj sync rsrg_ising.ipynb      # writes rsrg_ising.c and prints the command that compiles it
```

The program does what the notebook does when the kernel restarts and runs all cells. The definition cells stand first,
in notebook order, then `main()` with the statement cells one after the other, as you wrote them and without a
scope of their own. Every cell is under a marker with its place in the notebook; Markdown cells are comments. The
file needs HJKernel's `include/` only if the notebook includes `hj.h` or `hj_plot.h`: what they show goes to files in
`hj_out/`. With `-DHJ_NO_MAIN` the definitions compile alone.

Three things are added, each marked, and only where C would otherwise do something else than the kernel:

| In the program | Why |
| --- | --- |
| `static/*hj*/ int n;` | the kernel makes this declaration a global, which starts at 0 |
| `int a = 1, b = {0}/*hj*/;` | the same, next to a declaration with an initializer |
| `{ //hj` ... `} //hj` | the cell has a name of its own (`const`, `static`, `typedef`, `int v[] = ...`) that a later cell uses for something else |

**Editing the program.** `hj sync` again, with either file's name, puts your edits into the notebook's cells, whose outputs
stay, and writes the program anew. Reload the notebook in JupyterLab afterwards (File > Reload Notebook from Disk).

- A line `//%%` starts a new cell, `//%% [markdown]` a text cell (its lines are comments). A new cell follows the one before it.
- A marker removed with what is under it removes the cell, its outputs included; cells that change places do so in the notebook.
- The definitions stay before `main()`, and code stays between markers: the lines around `main()` are written by `hj`.
- A cell that does not build any more changes nothing: both files stay as they are, and `hj` shows the compiler's message.
- When both files changed, `hj` names the cells that differ and changes nothing. `hj sync --take rsrg_ising.c` takes the program's
  side, `--take rsrg_ising.ipynb` the notebook's. Running and saving a notebook is no change, only editing its cells is.
- Without the notebook, `hj sync rsrg_ising.c` makes one, without outputs.

**From JupyterLab's menu.** After `pip install ./tools/nbconvert` in Jupyter's Python environment, and a restart of JupyterLab,
File > Save and Export Notebook As > Executable Script downloads the same file, and `jupyter nbconvert --to script` writes
it. A notebook that `hj` refuses shows the reason instead. The package asks the `hj` next to the notebook's kernel, so it
need not be installed again after `./nob`. `build/hj print` writes the program to the terminal.

`hj` writes nothing, and names the cell, where the program would differ: a `return` before the last cell, `//%undo`, a
macro that a later definition cell defines under a name already used, or a name that two cells use differently and a scope
cannot separate. Rename it. It also leaves a `.c` file alone that it did not write.

Not in the program, but in it as comments: tests, cells with `//%from:` or `//%repeat:`, `//%whos`, `//%view`, whole programs,
and cells that do not build. Differences that remain: a cell that fails while it runs, as a failed `HJ_CHECK` does, stops
Run All but not the program, and `cc` compiles what TinyCC compiled in the notebook. Only on
Linux.

### A notebook as a library: `hj export` and `hj import`

```
build/hj export rsrg_ising.ipynb    # writes rsrg_ising.h
```

The header has the notebook's definition cells in the style of `cymcalc.h` and `nob.h`. Define
`RSRG_ISING_IMPLEMENTATION` before the `#include` in one C file, and only include it in the others; its first lines say how to
compile. In another notebook:

```c
//%use: gmp
//%use: rsrg_ising.h impl=RSRG_ISING_IMPLEMENTATION
#include "rsrg_ising.h"
```

What users of the library see is up to you, as in any C file:

- **Functions** that are not `static` are declared in the header by themselves. `static` ones stay private. When all are static,
  `hj` says so and writes nothing.
- **Types, macros and `extern` globals** go into the header when their cell has a line `//%header`. Those cells come first, so they
  must compile without the others. A function whose types are in no such cell is not declared, and `hj` names it.
- Statement cells, tests, and what is only for the kernel (`//%whos`, `//%view`) stay out.
- Single headers of `//%use:` lines bring their implementation along: `CYMCALC_IMPLEMENTATION` must not be defined elsewhere in the
  same program, unless `RSRG_ISING_NO_CYMCALC_IMPLEMENTATION` is defined with `RSRG_ISING_IMPLEMENTATION`.

`hj import rsrg_ising.h` puts edits made in the library back into the notebook, with the rules of `hj sync`: only changed cells
change, outputs stay, `//%%` starts a new cell, a slip or changes on both sides change nothing (`--take` picks a side). The program
`rsrg_ising.c` follows if there is one. The declarations and the lines around the cells are written by `hj`.

### Testing notebooks in CI: `tools/hj_test.py`

```bash
python tools/hj_test.py rsrg_ising.ipynb           # one or more notebooks
```

runs each notebook headless through the installed kernel, as Restart Kernel and Run All Cells would. Its
test cells must pass, as their tables say after any redraw, and every other cell must give its stored output,
apart from execution counts and the times `//%time` and `//%repeat:` print. It prints a line per notebook and
the failed tests and differing cells with a diff, and exits with 1 if there are any. Its first line names the
kernel build that ran them (`kernel 1a2b3c4d5e6f (main)`, see `//%version`), so a CI log shows it.
[tools/notebook-ci.yml](tools/notebook-ci.yml) is a GitHub Actions workflow that builds HJKernel and runs it;
copy it to a notebook repository's `.github/workflows/` and list the notebooks in its last step.
### Result tables: `hj_table_*`

A result table names its columns once and takes rows printf-style, cells separated by tabs. It shows as an
HTML table, columns of numbers aligned right, and as aligned text, which an application prints:

```c
hj_table *t = hj_table_new("T\tC (RG)\tC (exact)");
for (int i = 0; i < 10; i++) hj_table_add(t, "%.2f\t%.6f\t%.6f", T[i], rg[i], exact[i]);
hj_table_show(t);                                    // shows the table and frees it
```

### Starting states and repeated runs: `//%from:`, `//%repeat:`

A line `//%from: <cell>` runs a statement cell from the state right after the named statement cell last ran
(the host keeps a copy of its state for every named statement cell), or, when the named cell is a definition,
from the definitions alone. A line `//%repeat: <n>` runs it n times, each from that same state (without
`//%from:`, the current one), and prints the run times. Only the first run shows output, items and checks.
Either way the cell runs in copies of the host and keeps nothing: the session's state is as before it.

```c
//%name: stages                                        // a statement cell
build_basis(); build_projector(); build_hamiltonian(); decimate(); solve_recursion();
```

```c
//%from: stages
//%repeat: 20
heat_capacity_table();       // repeat: 20 runs from stages: min 3.1 ms, median 3.2 ms, max 4.0 ms
```

### Contracts and sweeps: `HJ_REQUIRES`, `HJ_ENSURES`

A contract states what a function needs and what it gives back. Cells are built with `HJ_CONTRACTS` defined,
so contracts are checked there; elsewhere they compile to nothing, unless an application defines it too.

```c
int isqrt(int n)
{
    HJ_REQUIRES(n >= 0);                              // what the caller must give
    int r = 0;
    while ((r + 1) * (r + 1) <= n) r++;
    HJ_ENSURES(r * r <= n && (r + 1) * (r + 1) > n);  // what the function gives back
    return r;
}
```

A violated contract shows in the cell's table as a failed check. `HJ_ENSURES` lets the cell go on;
`HJ_REQUIRES` ends it with SIGABRT, since the function must not run on such input, and the state goes back to
before the cell. A sweep tries inputs one after another: an input that breaks a precondition is skipped (the
rest of its `HJ_SWEEP` statement does not run), one that breaks a postcondition counts as failed, and
`hj_sweep_end()` shows the counts and the first 20 failed inputs, and fails the cell if any input failed:

```c
hj_sweep_begin();
for (int n = -10; n <= 1000; n++)
    HJ_SWEEP("n = %d", n) isqrt(n);                 // printf-style: how the table names the input
hj_sweep_end();                                      // sweep: 1001 passed, 10 skipped, 0 failed
```

Contracts in a library built once for `//%use:` are not checked, as that build is not a cell's.

[examples/testing.ipynb](examples/testing.ipynb) shows all of it on one routine, Welford's running variance.

`hj.h` has three checks. Each records its result and returns 1 if it passed; a failed one does not stop
the cell.

`HJ_CHECK_EQ` compares numbers by value (so `-1` is not `0xffffffffu`, and `1` is `1.0`), strings
(`char *`) by content and other pointers by address, and shows both values: strings quoted with C's escapes,
doubles in the fewest digits that read back the same, unsigned numbers from 0x10000 on in hex too. It needs
C11's `_Generic`, which TinyCC has; C++ has the other two checks.

Under a cell that made checks comes a table: the line of each check, passed or failed, what it checked and
its values, below a summary such as `test x_plus_x of cymcalc: 1 of 3 checks failed`. It shows the first
100 checks, then only failed ones, up to 1000 rows. A failed check fails the cell with that summary as its
error, so "Run All" stops there; a test run again by its named cell does not fail that cell. A test's
table shows even with no checks, and if the test does not finish, its summary says why
(`failed: SIGSEGV (Segmentation fault) after 2 checks`), with the checks made before. Checks work in any
statement cell; there the table has no name.

Checks reach the kernel through the display pipe, as `check` items that the kernel keeps for the table
and does not acknowledge, so a check costs about as much as a `write()`. In an application, a failed
check prints its file, line and values to stderr, and one that passes prints nothing.

### Which build runs a notebook: `//%version`

`./nob` compiles git's facts into `ckernel` and the bridge: the commit, the branch, whether files had uncommitted
changes, the clone it was built in and that clone's remote. A cell holding only `//%version` prints them and
compares the build with main of that remote (`git ls-remote`), so that a notebook from another project does not
run on a development build without anyone knowing:

```
HJKernel 1a2b3c4d5e6f (whos), built in /home/m/repos/HJKernel
This is a development build: 2 commits that main of https://github.com/MicSier/HJKernel does not have (main is 9f8e7d6c5b4a).
```

The other answers: the latest main; so many commits behind main, or main having commits the clone has not fetched
(both with "Update with: git pull && ./nob"); no answer from the remote; and a note when the files had
uncommitted changes. Jupyter's `kernel_info` reply carries the same version (`implementation_version`, and the
banner a console shows).

## Building

HJNKernel depends on [libzmq](https://github.com/zeromq/libzmq) and the header-only [cppzmq](https://github.com/zeromq/cppzmq).

With [nob.h](https://github.com/tsoding/nob.h) (Linux, macOS, Windows):

```bash
cc -o nob nob.c    # once; with MSVC: cl nob.c
./nob              # builds build/HJNKernel, build/ckernel, build/hjhost and build/libhj.so, and copies hj.h to build/include/
./nob install      # ...and registers the C kernel with Jupyter
./nob test         # ...and runs the tests (see Tests below)
```

On Linux install the libraries first (e.g. `apt install libzmq3-dev cppzmq-dev`; for a full development
setup on Arch Linux see [docs/arch.md](docs/arch.md)). With MSVC, set the
libzmq/cppzmq paths at the top of `nob.c`. nob rebuilds itself whenever `nob.c` changes.

Visual Studio: open `HJNKernel.sln` (projects `HJNKernel` and `ckernel`) and point the include/library
directories of the `HJNKernel` project at your libzmq and cppzmq.

## Registering a kernel with Jupyter

`./nob install` does this for the C kernel. For any other kernel: a kernel spec is a directory with a
`kernel.json`. HJNKernel takes the connection file first, then the command that starts your kernel:

```json
{
  "argv": ["C:\\path\\to\\HJNKernel.exe", "{connection_file}", "python", "C:\\path\\to\\tests\\echo_kernel.py"],
  "display_name": "Echo",
  "language": "text",
  "interrupt_mode": "message"
}
```

Install it with `jupyter kernelspec install ./echo --user` (where `./echo` is the directory holding
`kernel.json`) and check with `jupyter kernelspec list`. A new notebook type appears in Launcher > Notebook.

## Debug information: `dwarf.c`, `build/hj_dwarf`

`dwarf.c` reads the DWARF debug information (versions 4 and 5) of a linked 64-bit ELF file: every global, with
its address, size, declaring file and line, and C type, and the layout of every struct, union and enum. The C
kernel carries globals with it (see above). `build/hj_dwarf` prints it:

```
$ build/hj_dwarf rg.so          # RG's definitions, built with gcc -g -shared -fPIC into rg.so from rgdefs.c
a                        0x263e0        88  rgdefs.c:11          ExprArena
s                        0x26460        64  rgdefs.c:53          ExprIndex [8]
...
ExprArena (struct {...}), 88 bytes
       0  chunks  Expr **
       8  nchunks  size_t
```

Build the file with `-g` (TinyCC: `-gdwarf`, which needs a snapshot newer than the 0.9.27 release). Object files
are not read, as their debug information needs relocating.

## Tests

```bash
pip install jupyter_client nbclient pytest vl-convert-python   # the last only to check Vega-Lite
pip install ./tools/nbconvert   # the export from JupyterLab's menu
./nob test                 # builds, then runs every test
./nob test -k undo         # arguments after "test" go to pytest: here only the tests named *undo*
./nob test --sanitize      # the same tests against a build with AddressSanitizer and UBSan
```

The tests start HJNKernel with the echo kernel and with the C kernel and talk to them the way Jupyter
does, one kernel per test unless noted. They are grouped by subject, with shared fixtures in
[conftest.py](tests/conftest.py):

| File | What it tests |
| --- | --- |
| [test_protocol.py](tests/test_protocol.py) | Jupyter messages: kernel info, execution counts, busy and idle, silent cells, empty completion replies, shutdown, a kernel that dies |
| [test_frames.py](tests/test_frames.py) | Output on its way: more than a pipe holds, UTF-8 split between reads, invalid bytes, no final newline, stdout and stderr order |
| [test_cells.py](tests/test_cells.py) | Kinds of cells and magics |
| [test_cell_rules.py](tests/test_cell_rules.py) | A table of 46 cells and the kind each must be (one kernel per compiler) |
| [test_cell_globals.py](tests/test_cell_globals.py) | A statement cell's declarations as globals: every kind, initializers assigned at each run, clashes between cells and with definitions, what stays local, enums and `#define`s that go along, a cell that does not use them (gcc and clang, with and without `-O2`), a crash, `//%whos`, tests of a named cell |
| [test_inspect.py](tests/test_inspect.py) | Shift+Tab and Tab: a global's type, cell and value (or bytes, or initial value), a function's declaration, types, a macro, the link to the defining cell, nothing found, names by prefix, struct members, hj.h names, positions in code points, a kernel without the frames |
| [test_variables.py](tests/test_variables.py) | The Variables panel's requests: the globals, structs, arrays, long arrays, pointers, a list, bit-fields, bad pointers, initial values, numbers from before a cell, waiting for a cell, the requests JupyterLab starts with, a host process that is gone |
| [test_viewers.py](tests/test_viewers.py) | `hj_viewer()`: everywhere a value shows, typeset, the newest function and globals, structs, a viewer that crashes, hangs or says too much, a failing cell; `//%view`; `char *` as text |
| [test_version.py](tests/test_version.py) | `//%version` against a scratch repository standing in for GitHub: the latest main, behind main, main not fetched, a development build with uncommitted changes, no answer, built without nob; the version in `kernel_info` |
| [test_watch.py](tests/test_watch.py) | `//%watch:`: values during a run and at its end, a cell with much output, a crash, an interrupt, a viewer, errors; formats of numbers |
| [test_whos.py](tests/test_whos.py) | `//%whos`: types, sizes, defining cells and previews of every kind of global, notebook order, the first bytes without debug information, after `//%undo`, nothing changed |
| [test_host.py](tests/test_host.py) | Live output, kinds of globals, a function named like one of the C library's, resets when a type changes at the same size, function statics, crashes and rollback, `//%undo`, interrupts during the build and the run, cells waiting behind a failed or interrupted one |
| [test_compilers.py](tests/test_compilers.py) | TinyCC and its fallback to `cc` |
| [test_resources.py](tests/test_resources.py) | Processes, open files and scratch files after 300 cells and after shutdown |
| [test_random.py](tests/test_random.py) | Random sequences of define, increment, crash, `exit()`, interrupt and undo, checked against a model |
| [test_display.py](tests/test_display.py) | `hj.h` and `display` frames: each MIME type, PNG pixels decoded again, order with stdout and stderr, many and large items, escaping and bytes that are not UTF-8, malformed items, areas redrawn in place (also from a later cell), crashes and undo, silent cells, program cells and applications writing `hj_out/`, `hj.c` under the sanitizers |
| [test_plot.py](tests/test_plot.py) | `hj_plot.h`: figures compared with stored SVG (and Vega-Lite) files, ticks, factors, log axes, scripts, grids that line up, poles and adaptive sampling, gaps, the legend's corner; heat maps' orientation and missing values, the colour bar, contours on circles and their labels, arrows of the rotation field, equal aspect; Vega-Lite layers and rendering (with vl-convert-python); `//%plot: interactive`; the figures under the sanitizers, cells drawing the same SVG and redrawing an area |
| [test_use.py](tests/test_use.py) | `//%use:` lines: system libraries, single headers built once and cached, libraries built elsewhere, a changed list |
| [test_reload.py](tests/test_reload.py) | headers of `//%use:` lines edited while the notebook runs: new code with the values of before, included files, changed types and initializers, libraries on top of others, going back, `//%undo`, crashes, headers that do not build |
| [test_checks.py](tests/test_checks.py) | `HJ_CHECK`, `HJ_CHECK_EQ` and `HJ_CHECK_NEAR` and the table under the cell; test cells: passed and failed (the cell goes on), tests of a statement cell (`//%run`, its locals, its lines in messages), the definitions' state and nothing kept (returns, `exit()`, crashes, no checkpoints), runs again when the named cell runs (tables redrawn by display id), `//%name:`, interrupts; how values compare and show, NaN, checks in other statement cells, HTML escaping, 20000 checks, an application's checks |
| [test_from.py](tests/test_from.py) | `//%from:` (a named statement cell's kept state, a definition's fresh one, kept again when the cell runs again), `//%repeat:` (one state, first run's output, items and checks only, the times line), nothing kept, a crash in a copy, mistakes |
| [test_contracts.py](tests/test_contracts.py) | `HJ_REQUIRES` and `HJ_ENSURES`: kept ones show nothing, a failed precondition ends the cell (SIGABRT, state back), a failed postcondition fails it and it goes on; sweeps: skipped and failed inputs, counts, the first 20 failures in text and HTML; an application with and without `HJ_CONTRACTS` |
| [test_hj_test.py](tests/test_hj_test.py) | `tools/hj_test.py`: a notebook that passes, a failed test and a changed output (with its diff), times and execution counts ignored, a test judged by its redrawn table, no stored outputs |
| [test_sync.py](tests/test_sync.py) | `hj sync`: programs print what the notebook's clean run prints, for small notebooks made to differ, the examples and RG's; what it refuses; the file's layout; edits in the program back into the notebook, new, removed and moved cells, both sides changed, slips that change nothing; round trips of the examples and RG's notebook byte for byte; damaged notebooks |
| [test_library.py](tests/test_library.py) | `hj export` and `hj import`: libraries used by applications of two files and by notebooks, public and private functions, types outside the header cells, libraries that display, single headers once; edits back into the notebook, both sides changed, slips that change nothing; RG's notebook as a library |
| [test_nbconvert.py](tests/test_nbconvert.py) | `tools/nbconvert`: the export is the file of `hj sync`, for the examples and RG's notebook; the reason when there is none; other C kernels keep Jupyter's own export; `hj print` |
| [test_dwarf.py](tests/test_dwarf.py) | `dwarf.c` via `build/hj_dwarf`: [a fixture](tests/dwarf/fixture.c) of every kind of global and type reads the same from gcc and clang in DWARF 4 and 5 (and TinyCC, when it writes DWARF); files it cannot read |
| [test_tables.py](tests/test_tables.py) | `hj_table_*`: text and HTML, numbers aligned right, escaping and UTF-8 widths, no rows, short and long rows, 5000 rows, an application |
| [test_notebooks.py](tests/test_notebooks.py) | `tests/bench.py`; `examples/display.ipynb`, `animation.ipynb`, `plots.ipynb`, `testing.ipynb`, `state.ipynb` and `watch.ipynb` reproduce their outputs; RG's notebook as committed and with `//%use:` lines |

Tests that build cells run once with `tcc` and once with `cc`. `test_random.py` runs 50 sequences with new
seeds each time; `HJ_SEQUENCES=500` runs more, and a failure names its seed, which `HJ_SEED=<seed>` replays.

The notebooks of `examples/` and RG's are tested as last committed, so running and saving them in JupyterLab breaks no
test. A change to an example counts once it is committed.

A test that needs something missing is skipped, and the summary at the end gives the reason: `tcc` not on
the PATH, or no [RG](https://github.com/MicSier/RG) checkout next to this repository (`RG_DIR` names
another). The RG test reads the notebook as committed in RG, so outputs saved while trying it in
JupyterLab do not count. `PYTHON` chooses the Python that runs pytest, and `HJ_BUILD` a build directory
other than `build/`.

`--sanitize` builds the bridge, `ckernel` and `hjhost` with AddressSanitizer and UndefinedBehaviorSanitizer
into `build/sanitize/` and runs the tests against them. A memory error or undefined behaviour in HJKernel's
own code ends the process with a report, so a test fails. AddressSanitizer also writes its reports, leaks
found when a process exits included, to `build/sanitize/report.*`, and any such file fails the run. Cells
themselves are not instrumented, and their crashes stay plain signals. `HJ_WERROR=1` makes compiler warnings in HJKernel's own files errors.

CI runs the tests on every pull request in four jobs: `ubuntu` (Ubuntu 24.04, TinyCC 0.9.27), `arch` (an
Arch Linux container with Arch's current gcc, glibc and TinyCC), `no-tcc` (every cell built with `cc`) and
`sanitize`. Each prints its compiler, glibc, TinyCC and Python versions first, and builds with
`HJ_WERROR=1`.

`python tests/bench.py NOTEBOOK` runs a notebook through the installed kernel and times every cell; see
[docs/arch.md](docs/arch.md#timing-a-notebook).
