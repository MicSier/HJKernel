"""hj_viewer(): a notebook function shows the values of a type wherever they show; //%view: a pointer shown as an
array; char * shown as text. //%whos, Shift+Tab and the Variables panel share one preview, so most tests use one."""
import pytest

from test_inspect import inspect
from test_variables import inside, rows
from test_whos import whos

pytestmark = pytest.mark.linux

DEFS = """#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <hj.h>
typedef unsigned Index;
static const char *names[3] = { "x", "y", "z" };
static Index e = 1, all[3] = { 0, 1, 2 }, *some;
struct Pair { Index a; double b; } pair = { 2, 0.5 };
int calls;
static char *show_index(const Index *i)
{
    char *text = malloc(32);
    calls++;
    if (*i > 2) abort();
    snprintf(text, 32, "$%s_{%d}$", names[*i], calls);
    return text;
}
static char *show_pair(const struct Pair *p) { static char t[64]; sprintf(t, "%u & %g", p->a, p->b); return t; }"""


def values(kernel):
    return {r[0]: r[-1] for r in whos(kernel.ok("//%whos"))}


@pytest.fixture
def notebook(kernel, typed):
    kernel.ok(DEFS, "defs")
    kernel.ok('hj_viewer("Index", show_index);', "view")
    return kernel


def test_a_viewer_shows_its_type_everywhere(notebook):
    here = values(notebook)
    assert here["e"].startswith("$y_{") and here["calls"] == "0"  # what it changes does not stay
    assert [v.split("_")[0] for v in here["all"].strip("{}").split(", ")] == ["$x", "$y", "$z"] or here["all"].count("$") == 6
    assert inside(notebook, "all")["[2]"].startswith("Index = $z_{") or "$z_{" in inside(notebook, "all")["[2]"]
    assert rows(notebook)["e"][1].startswith("$y_{")
    assert "$y_{" in inspect(notebook, "e")["data"]["text/plain"]


def test_formulas_are_outside_code_so_that_they_typeset(notebook):
    cell = notebook.ok("//%whos")
    html = [m["content"]["data"]["text/html"] for m in cell.messages if m["msg_type"] == "display_data"][0]
    assert '<td style="text-align: left">$y_{' in html and "<code>0</code>" in html
    assert "</pre><div>$y_{" in inspect(notebook, "e")["data"]["text/html"]


def test_it_is_the_newest_librarys_function_with_its_globals(notebook):
    """Not the one registered: that would still see names as it was then. And it is found though it is static."""
    notebook.ok('names[1] = "w"; e = 1;', "change")
    assert values(notebook)["e"].startswith("$w_{")
    notebook.ok("//%undo")
    assert values(notebook)["e"].startswith("$y_{") or values(notebook)["e"] == "1"
    notebook.ok("e = 2;", "again")
    assert values(notebook)["e"].startswith("$z_{")


def test_editing_the_viewer_counts_from_the_next_statement_cell(notebook):
    notebook.ok(DEFS.replace("$%s_{%d}$", "<%s %d>"), "defs")
    notebook.ok("e = 0;", "run")
    assert values(notebook)["e"].startswith("<x ")


def test_a_struct_by_its_tag(notebook):
    notebook.ok('hj_viewer("struct Pair", show_pair);', "view2")
    assert values(notebook)["pair"] == "2 & 0.5"
    notebook.ok('hj_viewer("struct Pair", NULL);', "view2")
    assert values(notebook)["pair"].startswith("{a = ")


def test_a_viewer_that_crashes_hurts_nothing(notebook):
    notebook.ok("e = 7;", "bad")
    here = values(notebook)
    assert here["e"].startswith("7  (show_index ended by signal 6") and "$x_{" in here["all"]
    assert notebook.ok('printf("%u %d", e, calls);').stdout == "7 0"


def test_a_viewer_that_hangs_is_ended(kernel, typed):
    kernel.ok("#include <hj.h>\ntypedef int T;\nT t = 3;\nchar *slow(const T *v) { for (;;) {} return 0; }", "defs")
    kernel.ok('hj_viewer("T", slow);', "view")
    assert values(kernel)["t"] == "3  (slow took more than 2 s)"


def test_long_texts(kernel, typed):
    kernel.ok("""#include <hj.h>
#include <string.h>
typedef int T;
T t = 3;
char mark = '$';
char *big(const T *v) { static char s[3001]; memset(s, 'x', 3000); s[0] = mark; s[2999] = mark; return s; }""", "defs")
    kernel.ok('hj_viewer("T", big);', "view")
    assert values(kernel)["t"] == "3  (a formula of 3000 characters)"  # cut short it would not typeset
    assert "xxx$" in inspect(kernel, "t")["data"]["text/plain"]  # one value has room
    kernel.ok("""#include <hj.h>
#include <string.h>
typedef int T;
T t = 40;
char *rows(const T *v) { static char s[999]; strcpy(s, "$"); for (int i = 1; i < *v; i++) strcat(s, "1 \\\\\\\\ "); return strcat(s, "1$"); }
typedef int U;
U u = 3;
char mark = '$';
char *big(const U *v) { static char s[3001]; memset(s, 'x', 3000); s[0] = mark; s[899] = '$'; if (mark == '$') s[900] = 0; return s; }""", "defs")
    kernel.ok('hj_viewer("T", rows); hj_viewer("U", big);', "view")
    here = values(kernel)
    assert here["t"].startswith("40  (a formula of ") and here["u"] == "$" + "x" * 898 + "$"  # many rows; whole up to 1000
    kernel.ok('hj_viewer("T", big);', "view")
    kernel.ok("mark = 'x';", "plain")
    assert values(kernel)["t"] == "x" * 300 + "..."


def test_a_cell_that_fails_registers_nothing(notebook):
    notebook.fails('hj_viewer("struct Pair", show_pair); abort();', "crash")
    assert values(notebook)["pair"].startswith("{a = ")


def test_the_panels_magnifier(notebook):
    from test_variables import debug
    assert debug(notebook, "debugInfo")["body"]["richRendering"] is True
    shown = debug(notebook, "richInspectVariables", variableName="e")["body"]["data"]
    assert "$y_{" in shown["text/html"]
    assert "only globals" in debug(notebook, "richInspectVariables", variableName="[0]")["body"]["data"]["text/plain"]


def test_char_pointers_show_text(kernel, typed):
    kernel.ok('#include <sys/mman.h>\nconst char *hello = "a \\"b\\"", *none, *bad, *edge, *freed = "ab\\x01\\xc2", *utf = "\u0142\u00f3d\u017a\\n";\nconst char *list[2] = { "D", "E" };\n'
              "unsigned char *bytes = (unsigned char *)\"x\";", "defs")
    kernel.ok('bad = (char *)16; edge = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);\n'
              'edge = (char *)edge + 4093; ((char *)edge)[0] = \'h\'; ((char *)edge)[1] = \'i\';', "run")
    here = values(kernel)
    assert here["hello"] == '"a \\"b\\""' and here["none"] == "NULL" and here["bad"] == "0x10"
    assert here["list"] == '{"D", "E"}' and here["edge"] == '"hi"' and here["bytes"].startswith("0x")
    assert here["freed"].startswith("0x") and here["utf"] == '"\u0142\u00f3d\u017a\\n"'  # not text, and text
    assert rows(kernel)["hello"][0].removeprefix("const ") == 'char * = "a \\"b\\""'  # TinyCC writes no const


VIEW = """#include <stdlib.h>
double *xs;
int n = 3, *none;
struct P { int x; } *ps;"""


def test_view_shows_a_pointer_as_an_array(kernel, typed):
    kernel.ok(VIEW, "defs")
    kernel.ok("xs = calloc(200, 8); xs[1] = 1.5; xs[150] = 7; ps = calloc(2, sizeof *ps); ps[1].x = 4;", "run")
    assert kernel.ok("//%view xs[n]\n//%view ps[2]").stdout == "xs = {0, 1.5, 0}\nps = {{...}, {...}}\n"
    assert values(kernel)["xs"] == "{0, 1.5, 0}"
    assert list(inside(kernel, "xs")) == ["[0]", "[1]", "[2]"] and inside(kernel, "ps", "[1]") == {"x": "int = 4"}
    kernel.ok("n = 200;", "more")  # the length follows the global
    assert inside(kernel, "xs", "[100..199]")["[150]"] == "double = 7"
    assert kernel.ok("//%view xs").stdout.startswith("xs = 0x")
    assert list(inside(kernel, "xs")) == ["*"]


def test_view_errors(kernel, typed):
    kernel.ok(VIEW, "defs")
    kernel.ok("n = 2;", "run")
    for line, message in [("//%view zs[2]", "no global is named zs"), ("//%view n[2]", "n is not a pointer to elements"),
                          ("//%view xs[k]", "k is not a number or an integer global"), ("//%view xs[2", "a cell with //%view holds only"),
                          ("//%view xs[2]\nn = 1;", "a cell with //%view holds only")]:
        assert kernel.fails(line).evalue.startswith(message)
    assert kernel.ok("//%view none[4]").stdout == "none = NULL\n"
