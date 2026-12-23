"""The smallest useful HJNKernel kernel: prints every cell back.

A cell starting with "error" fails with that text, and the cell "exit" kills the kernel. A cell
"display: <JSON>" sends <JSON> as a display frame instead of printing it.
"""
import json
import sys

out, inp = sys.stdout.buffer, sys.stdin.buffer


def send(tag, payload=b""):
    out.write(b"%s %d\n%s" % (tag, len(payload), payload))
    out.flush()


def recv():
    header = inp.readline()
    if not header:
        sys.exit(0)
    tag, length = header.split()
    return tag, inp.read(int(length))


send(b"info", json.dumps({"name": "echo", "mimetype": "text/plain", "file_extension": ".txt"}).encode())

cell_id = count = b""
while True:
    tag, payload = recv()
    if tag == b"cell":
        cell_id = payload
    elif tag == b"count":
        count = payload
    elif tag == b"exec":
        if payload == b"exit":
            sys.exit(1)
        if payload == b"count?":
            send(b"stdout", count or b"no count")
            send(b"ok")
            cell_id = count = b""
            continue
        if payload.startswith(b"error"):
            send(b"error", payload)
        elif payload.startswith(b"display: "):
            send(b"display", payload[len(b"display: "):])
            send(b"ok")
        else:
            send(b"stdout", payload)
            if cell_id:
                send(b"stderr", b"cell " + cell_id)
            send(b"ok")
        cell_id = count = b""
