# Developing on Arch Linux

Arch Linux with gcc and TinyCC is HJKernel's main test platform. These commands set up a development
checkout next to [RG](https://github.com/MicSier/RG), whose notebook is the reference workload.

## Setup

Install the compilers and libraries, make a Python virtual environment (Arch's system Python does not
accept `pip install`), clone both repositories, then build and register the C kernel:

```sh
sudo pacman -S --needed base-devel git gmp tcc zeromq cppzmq python bear
python -m venv ~/.venvs/hj && source ~/.venvs/hj/bin/activate
pip install jupyterlab jupyter_client nbclient pytest vl-convert-python
mkdir -p ~/src && cd ~/src
git clone https://github.com/MicSier/HJKernel
git clone https://github.com/MicSier/RG
cd HJKernel && cc -o nob nob.c && ./nob && ./nob install
pip install ./tools/nbconvert   # JupyterLab's export as a script gives a C program
```

`./nob install` registers the kernel as "C" in `~/.local/share/jupyter/kernels/c`, pointing at this
checkout's `build/` directory.

Check the result:

```sh
./nob test                    # ends with "N passed", and lists every skipped test with the reason
tcc -v                        # TinyCC on the PATH
pacman -Q tcc                 # Arch's tcc is a development snapshot, newer than the 0.9.27 release
```

## Every session

```sh
source ~/.venvs/hj/bin/activate
cd ~/src/HJKernel
git fetch origin && git checkout <branch>
./nob && ./nob install          # rebuild and re-register the kernel
./nob test                      # automated tests; ./nob test -k undo runs only the undo tests
./nob test --sanitize           # the same with AddressSanitizer and UBSan, when C code changed
jupyter lab                     # in open notebooks: Kernel > Restart Kernel
```

## Timing a notebook

`tests/bench.py` runs a notebook headless through the installed kernel, as Kernel > Restart Kernel and
Run All Cells would, three times by default. It prints each cell's median, minimum and maximum time and
whether its output equals the stored one, and saves the numbers to `build/bench/`:

```sh
python tests/bench.py ~/src/RG/rsrg_ising.ipynb
python tests/bench.py ~/src/RG/rsrg_ising.ipynb --compare build/bench/rsrg_ising-<date>-<time>.json
```

`--compare` adds the earlier file's medians and the ratio of new to old. `-n` sets the number of runs
and `-o` the output file. The script exits with 1 when a cell fails or its output differs from the
stored one.
