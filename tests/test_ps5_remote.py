"""A start of the title made from a PC (host/posix/ps5_remote.c), without the console: tests/ps5_remote_title.c is the title, this file the PC. What must hold: only a fresh, whole
start file of a PC of the same network counts, once, and the file is gone either way; its saves are not the player's; the title calls the PC and becomes a client of the
bridge, shots come over the connection; a button of the console's controller or a PC that goes away closes the title. (Linux)"""
import base64
import json
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parents[1]
KEY = "0123456789abcdef0123456789abcdef"
if sys.platform != "linux":
    print("SKIP: Linux only")
    sys.exit(0)


def build(tmp):
    exe = os.path.join(tmp, "title")
    subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-DHOS_CONTROL_NO_GAME", "-DHOS_CONTROL_PICTURES",
                    "-DHOS_REMOTE_ALONE_S=4", "-I" + str(ROOT / "host"), "-I" + str(ROOT / "host/posix"), str(ROOT / "tests/ps5_remote_title.c"),
                    str(ROOT / "host/control.c"), str(ROOT / "host/posix/ps5_remote.c"), "-lpthread", "-lm", "-o", exe], check=True)
    return exe


def start_text(port, key=KEY, up=None, wall=None, host="127.0.0.1", sets="NEXT_A=one\nHOOKSHOT_PS5_ROOT=/elsewhere\nnot a line\nNEXT_B=a=b\r\n"):
    up = time.clock_gettime(time.CLOCK_MONOTONIC) if up is None else up
    return "grapnel-next-remote 1 %s %d %d %s %d\n%s" % (key, up, time.time() if wall is None else wall, host, port, sets)


def own_start(exe, tmp, name, text, folder_mode=None):
    """A start that must be the player's own, whatever the file says; its output"""
    d = os.path.join(tmp, name)
    os.mkdir(d)
    if text is not None:
        with open(d + "/remote-start.txt", "w") as f:
            f.write(text)
    if folder_mode is not None:
        os.chmod(d, folder_mode)
    out = subprocess.run([exe, d], capture_output=True, text=True, timeout=10)
    if folder_mode is not None:
        os.chmod(d, 0o755)
    assert out.returncode == 0, (name, out)
    assert "the player's folder: %s;" % d in out.stdout and "NEXT_A=-" in out.stdout, (name, out.stdout)
    left = os.path.exists(d + "/remote-start.txt")
    assert left == (folder_mode is not None), (name, "the file stayed")
    return out.stdout


class PC:
    def __init__(self):
        self.s = socket.socket()
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.s.bind(("127.0.0.1", 0))
        self.s.listen(8)
        self.s.settimeout(10)
        self.port = self.s.getsockname()[1]

    def call(self):
        c, _ = self.s.accept()
        c.settimeout(10)
        f = c.makefile("rb")
        assert f.readline().decode() == "grapnel-next 1 %s\n" % KEY
        return c, f


def ask(c, f, **a):
    c.sendall(json.dumps(a).encode() + b"\n")
    while True:
        r = json.loads(f.readline())
        if r.get("id") == a["id"]:
            return r


def main():
    with tempfile.TemporaryDirectory() as tmp:
        exe = build(tmp)
        # the player's own starts
        assert "no start of a PC's" in own_start(exe, tmp, "none", None)
        assert "too old" in own_start(exe, tmp, "old", start_text(5000, up=time.clock_gettime(time.CLOCK_MONOTONIC) - 500, wall=time.time() - 500))
        for name, text in (("empty", ""), ("other", "hello\n"), ("key", start_text(5000, key=KEY[:-1] + "Z")), ("short", start_text(5000, key=KEY[:-1])),
                           ("far", start_text(5000, host="8.8.8.8")), ("port", start_text(70000)), ("name", start_text(5000, host="example.com"))):
            assert "is not one of a PC's starts" in own_start(exe, tmp, name, text), name
        if os.getuid():
            assert "cannot be taken away" in own_start(exe, tmp, "stuck", start_text(5000), 0o555)
        # a start of a PC's
        pc = PC()
        d = os.path.join(tmp, "good")
        os.mkdir(d)
        with open(d + "/remote-start.txt", "w") as f:
            f.write(start_text(pc.port))
        p = subprocess.Popen([exe, d], stdout=open(d + "/out.txt", "w"))
        c, f = pc.call()
        assert not os.path.exists(d + "/remote-start.txt")
        running = open(d + "/remote/running.txt").read().split()
        assert running == [KEY, str(p.pid)], running
        out = open(d + "/out.txt").read()
        assert "the player's folder: %s/remote; NEXT_A=one NEXT_B=a=b root=kept" % d in out, out
        c.sendall(b"beat\nbeat\ngo\n" + b'{"cmd":"status","id":1}\n')   # (what comes right behind "go" is the bridge's)
        r = json.loads(f.readline())
        assert r["ok"] and r["id"] == 1 and r["map"] == "Made_Up_Place", r
        spare, g = pc.call()   # (the next one is there at once)
        r = ask(c, f, cmd="shot", id=2)
        rgb = base64.b64decode(r["rgb"])
        assert r["ok"] and (r["width"], r["height"], len(rgb)) == (1280, 720, 1280 * 720 * 3), str(r)[:300]
        i = 1280 * 500 + 77
        assert rgb[i * 3:i * 3 + 3] == bytes((i & 255, i >> 8 & 255, i >> 16 & 255))
        r = ask(c, f, cmd="press", id=3, buttons="A", frames=5, wait=True)
        assert r["ok"] and "title: buttons 0x1" in open(d + "/out.txt").read(), r
        # a second client over the next connection, both answered
        spare.sendall(b"go\n")
        assert ask(spare, g, cmd="status", id=4)["ok"] and ask(c, f, cmd="status", id=5)["ok"]
        last, h = pc.call()
        # a word that is not known: closed, and called again
        last.sendall(b"what\n")
        assert h.read(1) == b""
        last, h = pc.call()
        for _ in range(12):   # (the PC's word every half second keeps the title: 6 s, its patience here is 4)
            last.sendall(b"beat\n")
            time.sleep(0.5)
        assert p.poll() is None
        # a button of the console's own controller
        open(d + "/press", "w").close()
        assert h.readline() == b"player\n"
        assert p.wait(5) == 0
        out = open(d + "/out.txt").read()
        assert "a button of the console's own controller was pressed: the title closes" in out and "title: closed after" in out, out
        assert not os.path.exists(d + "/remote/running.txt")
        # a PC that goes away: silent with the connection open, and gone altogether
        for name, gone in (("silent", False), ("gone", True)):
            pc = PC()
            d = os.path.join(tmp, name)
            os.mkdir(d)
            with open(d + "/remote-start.txt", "w") as f:
                f.write(start_text(pc.port))
            p = subprocess.Popen([exe, d], stdout=open(d + "/out.txt", "w"))
            c, f = pc.call()
            if gone:
                c.close(), f.close(), pc.s.close()
            t = time.time()
            assert p.wait(12) == 0
            assert 2.5 < time.time() - t < 9, (name, time.time() - t)
            assert ("is gone" if gone else "nothing was heard of the PC") in open(d + "/out.txt").read(), name
    print("PASS: a start made from a PC: taken once and only when fresh, saves of its own, played and seen over its own call, closed by the player's button or without its PC")


if __name__ == "__main__":
    main()
