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
| kernel -> bridge | `info`   | sent once at start: JSON `language_info`, e.g. `{"name":"c","file_extension":".c","mimetype":"text/x-csrc"}` |
| bridge -> kernel | `cell`   | optional, right before `exec`: id of the notebook cell (when the frontend sends one) |
| bridge -> kernel | `exec`   | code of the cell to run                                                  |
| kernel -> bridge | `stdout` | output to show (any number of frames)                                   |
| kernel -> bridge | `stderr` | output to show as stderr                                                |
| kernel -> bridge | `ok`     | the cell finished successfully (empty payload)                          |
| kernel -> bridge | `error`  | the cell failed; payload is the message to show                         |

Every `exec` is answered by zero or more `stdout`/`stderr` frames and then exactly one `ok` or `error`.
The kernel's stderr is not part of the protocol: it is passed through to Jupyter's log.
If the kernel process exits, HJNKernel exits too and Jupyter restarts both.
On Windows, write stdout in binary mode (text mode turns `\n` into `\r\n` and breaks frame lengths).

[tests/echo_kernel.py](tests/echo_kernel.py) is a complete kernel in about 30 lines.

## Building

HJNKernel depends on [libzmq](https://github.com/zeromq/libzmq) and the header-only [cppzmq](https://github.com/zeromq/cppzmq).

With [nob.h](https://github.com/tsoding/nob.h) (Linux, macOS, Windows):

```bash
cc -o nob nob.c    # once; with MSVC: cl nob.c
./nob              # builds build/HJNKernel
```

On Linux install the libraries first (e.g. `apt install libzmq3-dev cppzmq-dev`). With MSVC, set the
libzmq/cppzmq paths at the top of `nob.c`. nob rebuilds itself whenever `nob.c` changes.

Visual Studio: open `HJNKernel.sln` and point the include/library directories of the project at your libzmq and cppzmq.

## Registering a kernel with Jupyter

A kernel spec is a directory with a `kernel.json`. HJNKernel takes the connection file first, then the
command that starts your kernel:

```json
{
  "argv": ["C:\\path\\to\\HJNKernel.exe", "{connection_file}", "python", "C:\\path\\to\\tests\\echo_kernel.py"],
  "display_name": "Echo",
  "language": "text"
}
```

Install it with `jupyter kernelspec install ./echo --user` (where `./echo` is the directory holding
`kernel.json`) and check with `jupyter kernelspec list`. A new notebook type appears in Launcher > Notebook.

## Tests

```bash
pip install jupyter_client
python tests/test_bridge.py            # or: python tests/test_bridge.py path/to/HJNKernel
```

The test starts HJNKernel with the echo kernel and talks to it the way Jupyter does.
