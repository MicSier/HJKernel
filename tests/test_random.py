"""Seeded random sequences of cells that define, increment, crash, exit, get interrupted and undo, checked
against a model of the counter and of the undo depth. HJ_SEQUENCES sets how many run (50), HJ_SEED replays
one: a failure names its seed, e.g. HJ_SEED=1234 ./nob test -k random."""
import os
import random

import pytest

pytestmark = pytest.mark.linux

DEFINE = "#include <stdio.h>\n#include <stdlib.h>\nint counter = 0;"
INCREMENT = 'counter++; printf("%d\\n", counter);'
ENDINGS = {"crash": ("counter = 999; int *p = 0; *p = 1;", "SIGSEGV"),
           "exit": ("counter = 999; exit(3);", "exit(3)")}
STEPS, WEIGHTS = ["define", "increment", "crash", "exit", "interrupt", "undo"], [1, 5, 1, 1, 1, 3]

SEEDS = ([int(os.environ["HJ_SEED"])] if os.environ.get("HJ_SEED")
         else random.Random().sample(range(1 << 30), int(os.environ.get("HJ_SEQUENCES", "50"))))


class Model:
    """What the kernel should do: the value the next cell sees, and per checkpoint the state before its cell."""

    def __init__(self):
        self.defined = False
        self.state = (0, False, False)  # (value, workspace kept by the host, reset pending)
        self.checkpoints = []           # states before the last statement cells, newest last, at most three


def check_step(k, model, step, rng):
    value, workspace, pending = model.state
    if step == "define":
        cell = k.ok(DEFINE, "counter")
        resets = model.defined and workspace and not pending
        assert cell.stderr == ("reset: counter (definition re-run)\n" if resets else "")
        model.defined = True
        model.state = (0, workspace, pending or resets)
    elif step == "increment":
        cell = k.ok(INCREMENT, "increment")
        assert cell.stdout == f"{value + 1}\n"
        model.checkpoints = (model.checkpoints + [model.state])[-3:]
        model.state = (value + 1, True, False)
    elif step == "interrupt":
        cell = k.execute('counter = 999; puts("looping"); for (;;) {}', "loop")
        k.wait_for(cell, "looping\n")
        if rng.random() < 0.5:
            k.interrupt()
        else:
            k.interrupt_request()
        assert "SIGINT" in k.finish(cell).evalue
    elif step == "undo" and not model.checkpoints:
        assert "nothing to undo" in k.fails("//%undo").evalue
    elif step == "undo":
        model.state = model.checkpoints.pop()
        assert k.ok("//%undo").stdout == f"undo: back to before `{INCREMENT}` ({len(model.checkpoints)} more possible)\n"
    else:
        code, says = ENDINGS[step]
        cell = k.fails(code, step)
        assert says in cell.evalue
        assert "as it was before the cell" in cell.evalue


@pytest.mark.parametrize("seed", SEEDS, ids=[f"seed={s}" for s in SEEDS])
def test_random_sequence(c_kernel, seed):
    rng = random.Random(seed)
    steps = ["define"] + rng.choices(STEPS, WEIGHTS, k=11) + ["increment"]  # the last one shows the value
    model = Model()
    for i, step in enumerate(steps):
        try:
            check_step(c_kernel, model, step, rng)
        except AssertionError as e:
            pytest.fail(f"step {i + 1} of {steps}: {e}\nreplay with HJ_SEED={seed} ./nob test -k random")
