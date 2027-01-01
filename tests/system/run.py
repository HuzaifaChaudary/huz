#!/usr/bin/env python3
"""Compares huz's libraries for the system with Python: python3 tests/system/run.py [options] [parts...]

worker.huz is a program that does what it is asked for with lib/files.huz, lib/os.huz and lib/input.huz. This script asks
for the same that it does itself with Python, and compares what comes back, what is on the disk afterwards, and the reasons
of failures. Nothing leaves this computer: every file is in a folder for temporary files.

  parts             own (the tests in the library files) files parts os input stop, default: all
  --compiler PATH   default build/huz
  --ways a,b        how worker.huz runs: run (inside the compiler), native (huz build), llvm (huz build -O). Default: all
  --count N         random steps with files, default 400
  --seed N          default 1
"""
import argparse, errno, json, os, pathlib, platform, random, shutil, signal, stat, subprocess, sys, tempfile, time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import started

HERE = os.path.dirname(os.path.abspath(__file__))
WINDOWS = sys.platform == "win32"
WHY = {
    errno.ENOENT: "there is no such file or folder", errno.EACCES: "this is not allowed", errno.EPERM: "this is not allowed",
    errno.EEXIST: "it is there already", errno.ENOTDIR: "a part of the path is not a folder", errno.EISDIR: "it is a folder",
    errno.ENOTEMPTY: "the folder is not empty", errno.ENOSPC: "the disk is full", errno.ENAMETOOLONG: "the name is too long",
    errno.ELOOP: "a link leads back to itself", errno.EINVAL: "the system does not accept this", errno.EXDEV: "it is on another disk",
}
LIBRARIES = ["os", "files", "input"]
failures = []


def fail(text):
    failures.append(text)
    if len(failures) <= 20:
        print("FAILED", text[:700])


class Worker:
    def __init__(self, command, **more):
        self.p = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, **more)

    def send(self, *words):
        line = " ".join((w if isinstance(w, bytes) else str(w).encode("utf-8", "surrogateescape")).hex() for w in words)
        self.p.stdin.write(line.encode() + b"\n")
        self.p.stdin.flush()

    def answer(self):
        """(True, values) or (False, the reason)"""
        line = self.p.stdout.readline().decode().rstrip("\r\n")
        if not line:
            raise SystemExit(f"the worker has stopped with exit code {self.p.wait()}")
        ok, *words = line.split(" ")
        words = [bytes.fromhex(w) for w in words]
        return (True, words) if ok == "1" else (False, words[0].decode("utf-8", "replace"))

    def ask(self, *words):
        self.send(*words)
        return self.answer()

    def end(self):
        self.p.stdin.close()
        return self.p.wait(20)


# ---- files: the same steps on two trees

NAMES = ["a", "b", "c", "dd", "x.txt", ".hidden", "with space", "ä ö", "UPPER", "n" * 60]


def tree(root):
    """Everything below a folder: path -> what it is"""
    found = {}

    def look(folder, below):
        for e in sorted(os.scandir(folder), key=lambda e: os.fsencode(e.name)):
            name = below + e.name
            st = e.stat(follow_symlinks=False)
            if e.is_symlink():
                found[name] = ("link", os.readlink(e.path).replace(root, ""))
            elif e.is_dir(follow_symlinks=False):
                found[name] = ("folder", stat.S_IMODE(st.st_mode) & (0 if WINDOWS else 0o7777))
                look(e.path, name + "/")
            else:
                mode = stat.S_IMODE(st.st_mode) & (0o200 if WINDOWS else 0o7777)
                found[name] = ("file", mode, open(e.path, "rb").read() if os.access(e.path, os.R_OK) else None)

    look(root, "")
    return found


def in_python(root, op, a):
    """Does one step with Python. Gives the values that huz should give, or raises OSError."""
    path = [root + "/" + x if isinstance(x, str) else None for x in a]
    if op == "read":
        return [open(path[0], "rb").read()]
    if op in ("write", "append"):
        with open(path[0], "wb" if op == "write" else "ab") as f:
            f.write(a[1])
        return []
    if op == "replace":
        at = os.path.realpath(path[0]) if os.path.islink(path[0]) else path[0]
        with open(at + ".new", "wb") as f:
            f.write(a[1])
        try:
            if os.path.exists(at):
                os.chmod(at + ".new", stat.S_IMODE(os.stat(at).st_mode))
            os.replace(at + ".new", at)
        except OSError:
            os.remove(at + ".new")
            raise
        return []
    if op == "info":
        st = os.lstat(path[0]) if a[1] else os.stat(path[0])
        kind = b"d" if stat.S_ISDIR(st.st_mode) else b"l" if stat.S_ISLNK(st.st_mode) else b"f"
        return [kind, None if kind != b"f" else str(st.st_size).encode(), None, None if WINDOWS else str(stat.S_IMODE(st.st_mode)).encode()]
    if op in ("list", "walk"):
        found = []

        def look(folder, below):
            for name in sorted(os.listdir(os.fsencode(folder))):
                full = os.path.join(os.fsencode(folder), name)
                link, folder_too = os.path.islink(full), os.path.isdir(full)
                found.append(below + name + (b"@" if link else b"/" if folder_too else b""))
                if op == "walk" and folder_too and not link:
                    look(os.fsdecode(full), below + name + b"/")

        look(path[0], b"")
        return found
    if op == "make":
        os.makedirs(path[0], exist_ok=True)
    elif op == "remove":
        (os.rmdir if os.path.isdir(path[0]) and not os.path.islink(path[0]) else os.unlink)(path[0])
    elif op == "remove_all":
        (shutil.rmtree if os.path.isdir(path[0]) and not os.path.islink(path[0]) else os.unlink)(path[0])
    elif op == "rename":
        os.replace(path[0], path[1])
    elif op == "copy":
        if os.path.isdir(path[0]):
            shutil.copytree(path[0], path[1], symlinks=True, dirs_exist_ok=True, copy_function=copy_file)
        else:
            copy_file(path[0], path[1])
    elif op == "link":
        if a[2] == "hard":  # of the file, not of a link to it
            os.link(os.path.realpath(path[0]), path[1])
        else:
            os.symlink(a[0], path[1])
    elif op == "target":
        return [os.fsencode(os.readlink(path[0]))]
    elif op == "real":
        return [os.fsencode(os.path.realpath(path[0], strict=True)).replace(os.fsencode(os.path.realpath(root)), b"")]
    elif op == "set_mode":
        os.chmod(os.path.realpath(path[0], strict=True), a[1])  # without this Python changes the link on Windows
    elif op == "set_changed":
        os.utime(path[0], ns=(0, a[1]))
    return []


def copy_file(a, b):
    with open(a, "rb") as f:
        data = f.read()
    if os.path.exists(b) and os.path.samefile(a, b):
        raise OSError(errno.EEXIST, "the same file")
    with open(b, "wb") as f:
        f.write(data)
    os.chmod(b, stat.S_IMODE(os.stat(a).st_mode))


def real(path):
    try:
        return os.path.realpath(path)
    except OSError:  # Windows, if a part of it is a file
        return path


def any_path(rng):
    return "/".join(rng.choice(NAMES) for _ in range(rng.choice([1, 1, 2, 2, 3])))


def any_bytes(rng):
    n = rng.choice([0, 1, 5, 100, 5000, 70000 if rng.random() < 0.1 else 20])
    return bytes(rng.choice(b"ab\n\r\0 \xc3\xa4") for _ in range(n)) if n < 1000 else rng.randbytes(n)


def files_part(w, o, folder):
    rng = random.Random(o.seed)
    a, b = os.path.join(folder, "huz"), os.path.join(folder, "python")
    for p in (a, b):
        os.mkdir(p)
    root = os.fsdecode(os.fsencode(a)).replace("\\", "/")
    counts = {}
    for step in range(o.count):
        op = rng.choice(["read", "write", "write", "write", "append", "replace", "info", "list", "walk", "make", "make", "remove", "remove_all",
                         "rename", "rename", "copy", "copy", "link", "target", "real", "set_mode", "set_changed"])
        args = [any_path(rng)]
        if op in ("write", "append", "replace"):
            args.append(any_bytes(rng))
        elif op == "info":
            args.append(rng.choice(["", "link"]))
        elif op in ("rename", "copy"):
            args.append(any_path(rng))
            if op == "copy" and (real(f"{b}/{args[1]}") + "/").startswith(real(f"{b}/{args[0]}") + "/"):
                continue  # into itself: Python copies a part of the copy, too
        elif op == "link":
            args += [any_path(rng), rng.choice(["hard", "soft"])]
            if args[2] == "soft":
                args[0] = rng.choice(NAMES)
        elif op == "set_mode":
            args.append(rng.choice([0o644, 0o600, 0o755, 0o700, 0o444, 0o640]) | (0o700 if os.path.isdir(f"{b}/{args[0]}") else 0))
        elif op == "set_changed":
            args.append(rng.randrange(0, 2 * 10**18, 100))
        try:
            want = (True, in_python(b, op, args))
        except (OSError, shutil.Error) as e:
            want = (False, WHY.get(getattr(e, "errno", None)))
        whole = {"rename": [0, 1], "copy": [0, 1], "link": [0, 1] if args[-1] == "hard" else [1]}.get(op, [0])  # which are paths here
        sent = [root + "/" + x if i in whole else x for i, x in enumerate(args)]
        ok, got = w.ask(op, *sent)
        counts[op, ok] = counts.get((op, ok), 0) + 1
        what = f"files step {step}: {op} {str(args)[:200]}"
        if ok != want[0]:
            fail(f"{what}: huz {'worked' if ok else got}, Python {want}")
        elif not ok:
            # On Windows it often knows no more, and a file in the way is the same to it as nothing. make: Python tries in another order
            vague = WINDOWS and (want[1] in (WHY[errno.EACCES], WHY[errno.EINVAL]) or got.endswith(WHY[errno.ENOTDIR]))
            if want[1] and not got.endswith(": " + want[1]) and op != "make" and not vague:
                fail(f"{what}: huz says '{got}', Python '{want[1]}'")
        else:
            if op == "real":
                got = [os.fsencode(os.path.realpath(os.fsdecode(got[0]))).replace(os.fsencode(os.path.realpath(a)), b"")]
            if op == "info":
                changed = (os.lstat if args[1] else os.stat)(f"{a}/{args[0]}").st_mtime_ns
                if int(got[2]) != changed:
                    fail(f"{what}: changed at {got[2]}, not {changed}")
            if len(got) != len(want[1]) or any(y is not None and x != y for x, y in zip(got, want[1])):
                fail(f"{what}: huz gives {got}, Python {want[1]}")
        if not ok and op in ("copy", "remove_all"):  # what was done before the failure may differ
            shutil.rmtree(b)
            shutil.copytree(a, b, symlinks=True)
            shutil.rmtree(a)  # two names of one file have become two files
            shutil.copytree(b, a, symlinks=True)
        x, y = tree(a), tree(b)
        if x != y:
            fail(f"{what}: " + "; ".join(f"{n}: huz {str(x.get(n))[:80]}, Python {str(y.get(n))[:80]}" for n in sorted(x.keys() | y.keys()) if x.get(n) != y.get(n))[:900])
            break
        if len(x) > 60:
            for p in (a, b):
                shutil.rmtree(p)
                os.mkdir(p)
    return counts


def same(what, got, want):
    if got != want:
        fail(f"{what}: {str(got)[:500]} instead of {str(want)[:500]}")
    return got == want


def same_end(what, got, want):
    same(what, str(got)[-len(want):], want)


def parts_part(w, o, folder):
    """Reading and writing at places of one file, against a bytearray; locks; names for what is not needed for long"""
    rng = random.Random(o.seed)
    path, model = os.path.join(folder, "data").replace("\\", "/"), bytearray()
    steps = 0
    same("open", w.ask("open", path, "w"), (True, []))
    for _ in range(o.count):
        steps += 1
        op, at, n = rng.choice(["read_at", "read_at", "write_at", "write_at", "truncate"]), rng.randrange(0, 9000), rng.choice([0, 1, 10, 5000])
        if op == "read_at":
            same(f"read_at {at} {n}", w.ask(op, 0, at, n), (True, [bytes(model[at : at + n])]))
        elif op == "write_at":
            data = rng.randbytes(n)
            same(f"write_at {at} {n}", w.ask(op, 0, at, data), (True, []))
            if data:
                model.extend(bytes(max(0, at - len(model))))
                model[at : at + n] = data
        else:
            same(f"truncate {at}", w.ask(op, 0, at), (True, []))
            del model[at:]
            model.extend(bytes(at - len(model)))
    same("what is in the file", open(path, "rb").read(), bytes(model))

    other = Worker(w.p.args)  # only one of two programs can lock a file
    same("open again", other.ask("open", path, "w"), (True, []))
    same("lock", w.ask("lock", 0, "x", 0), (True, [b"true"]))
    t = time.monotonic()
    same("lock of another program", other.ask("lock", 0, "x", 200), (True, [b"false"]))
    same("it has waited", time.monotonic() - t >= 0.2, True)
    same("shared lock of another program", other.ask("lock", 0, "s", 0), (True, [b"false"]))
    other.send("lock", 0, "x", 5000)
    time.sleep(0.05)
    same("close", w.ask("close_last"), (True, []))
    same("lock after the other one has closed", other.answer(), (True, [b"true"]))
    other.end()
    same_end("read a folder", w.ask("open", folder, "r")[1], ": it is a folder")

    for op, ending in ("temp_file", ".x"), ("temp_folder", ""):
        a, b = (os.fsdecode(w.ask(op, *([ending] if ending else []))[1][0]) for _ in range(2))
        same(f"{op}: two names", a != b and os.path.exists(a) and os.path.exists(b) and a.endswith(ending), True)
        if not WINDOWS:
            same(f"{op}: permissions", stat.S_IMODE(os.stat(a).st_mode), 0o600 if ending else 0o700)
        for p in (a, b):
            (os.remove if ending else os.rmdir)(p)
    if os.path.exists("/dev/full"):
        same("a full disk", w.ask("append", "/dev/full", "x"), (False, "cannot write: the disk is full"))
    same("an empty name", w.ask("read", "")[1], "cannot open: the name is empty")
    same("a zero byte", w.ask("read", "a\0b")[1], "cannot open a\0b: a name cannot contain a zero byte")
    same_end("a long name", w.ask("read", "x" * 9000)[1], "xx: the name is too long")
    for _ in range(200):
        text = rng.choice(["", "/", "../"]) + "/".join(rng.choice(["a", "b.txt", ".c", "d.tar.gz", "e f"]) for _ in range(rng.randrange(1, 4)))
        p = pathlib.PurePosixPath(text)
        same(f"name of {text}", w.ask("name", text + rng.choice(["", "/"]), "z")[1][:3], [os.fsencode(x) for x in (p.name, str(p.parent), p.suffix)])
    return {("", True): steps}


SHOW = """import json, os, sys
a = sys.argv[1:]
data = sys.stdin.buffer.read() if a[0] == "stdin" else b""
sys.stderr.write("to the error output")
sys.stderr.flush()
print(json.dumps([a[1:], os.getcwd(), data.hex(), os.environ.get("HUZ_TRY")]))
sys.stdout.flush()
os._exit(len(a))
"""


def os_part(w, o, folder):
    rng = random.Random(o.seed)
    python, show = sys.executable, os.path.join(folder, "show.py")
    with open(show, "w") as f:
        f.write(SHOW)
    odd = ["", " ", "a b", '"', "\\", '\\"', "a\\", "a b\\", "a b\\\\", '"a b"', "$HOME", "*", "%PATH%", "^", "&", "|", "<x>", "'", "`id`", "ä", "日本", "\U0001f600", "a\nb", "\t", "--", "-x", ";", "!", "#", "x" * 3000]
    runs = 0
    for _ in range(20):
        args = [rng.choice(odd) + rng.choice(["", rng.choice(odd)]) for _ in range(rng.randrange(0, 12))]
        data = rng.choice([b"", b"text\n", rng.randbytes(1000), rng.randbytes(300000)])
        value = rng.choice(odd)
        inside = rng.choice(["", folder])
        same("set_env", w.ask("set_env", "HUZ_TRY", value), (True, []))
        ok, got = w.ask("run", data, -1, inside, python, show, "stdin", *args)
        runs += 1
        if not ok or len(got) != 3:
            fail(f"run {args}: {got}")
            continue
        seen = json.loads(got[1] or b"null")
        if not seen:
            fail(f"run {args}: no output, {got}")
            continue
        same("the arguments", seen[0], args)
        same("the folder", os.path.realpath(seen[1]), os.path.realpath(inside or os.getcwd()))
        same("the input", seen[2], data.hex())
        same("the variable", seen[3] or "", value)  # Windows does not tell an empty one from none
        same("code and error output", (got[0], got[2]), (str((len(args) + 1) & 255).encode(), b"to the error output"))
    same("remove_env", w.ask("remove_env", "HUZ_TRY"), (True, []))
    same("env", w.ask("env", "HUZ_TRY")[0], False)
    mine = {k: v for k, v in os.environ.items() if k and not k.startswith("=")}
    got = dict(os.fsdecode(x).split("=", 1) for x in w.ask("envs")[1])
    same("all variables", {k.upper() if WINDOWS else k: v for k, v in got.items()}, {k.upper() if WINDOWS else k: v for k, v in mine.items()})

    same("no such program", w.ask("run", "", -1, "", "no-such-program-here", "x"), (False, "cannot start no-such-program-here: there is no such file or folder"))
    same_end("no such folder", w.ask("run", "", -1, folder + "/no", python)[1], "/no: there is no such file or folder")
    same("not a program", w.ask("run", "", -1, "", show)[0], False)
    t = time.monotonic()
    same("too slow", w.ask("run", "", 300, "", python, "-c", "import time; print(1, flush=True); time.sleep(20)")[1][0], b"-1")
    same("it was stopped", 0.3 <= time.monotonic() - t < 10, True)
    big = rng.randbytes(3_000_000)
    ok, got = w.ask("run", big, -1, "", python, "-c", "import sys; d = sys.stdin.buffer.read(); sys.stdout.buffer.write(d); sys.stderr.buffer.write(d[:1000000])")
    same("a large input and output", ok and (got[0], got[1] == big, got[2] == big[:1000000]), (b"0", True, True))
    same("an input that nobody reads", w.ask("run", big, -1, "", python, "-c", "pass")[1][0], b"0")

    echo = "import sys\nfor l in sys.stdin: print('got', l.strip(), flush=True)\nsys.exit(9)"
    same("start", w.ask("start", "", python, "-c", echo), (True, []))
    for text in "one", "two":
        same("give", w.ask("give", 0, text + "\n"), (True, []))
        same("take", w.ask("take", 0, 1000)[1][1].split(), [b"got", text.encode()])
    same("wait for what still runs", w.ask("wait", 0, 50), (True, [b"-2"]))
    same("finish", w.ask("finish", 0), (True, []))
    same("take at the end", w.ask("take", 0, 1000), (True, [b"0", b""]))
    same("wait", [w.ask("wait", 0, -1) for _ in range(2)], [(True, [b"9"])] * 2)
    same("forget", w.ask("forget"), (True, []))
    for how, code in ("please", b"143"), ("now", b"137"):
        same("start", w.ask("start", "", python, "-c", "import time; time.sleep(20)"), (True, []))
        same("stop", w.ask("stop", 0, how), (True, []))
        same("wait after stop", w.ask("wait", 0, 9000), (True, [code]))
        same("give to what has ended", w.ask("give", 0, "x" * 200000)[0], False)
        same("forget", w.ask("forget"), (True, []))

    now = time.time_ns()
    v = [os.fsdecode(x) for x in w.ask("about")[1]]
    same("name", v[0], {"darwin": "macos", "linux": "linux", "win32": "windows"}[sys.platform])
    same("processor", v[1], {"arm64": "arm64", "aarch64": "arm64", "x86_64": "x64", "amd64": "x64"}.get(platform.machine().lower()))
    same("cores", int(v[2]), len(os.sched_getaffinity(0)) if hasattr(os, "sched_getaffinity") else os.cpu_count())
    same("pid", int(v[3]), w.p.pid)
    if hasattr(os, "sysconf") and "SC_PHYS_PAGES" in os.sysconf_names:
        same("memory", abs(int(v[4]) - os.sysconf("SC_PHYS_PAGES") * os.sysconf("SC_PAGE_SIZE")) < 1 << 20, True)
    same("computer", v[5].lower().split(".")[0], platform.node().lower().split(".")[0])
    same("program", os.path.exists(v[6]), True)
    same("home", os.path.realpath(v[7]), os.path.realpath(os.path.expanduser("~")))
    same("temp", os.path.realpath(v[8]), os.path.realpath(tempfile.gettempdir()))
    same("no terminal", v[11], "false")
    same("the time of day", now <= int(v[12]) + 20_000_000 and int(v[12]) <= time.time_ns() + 20_000_000, True)
    a, b = w.ask("random", 1000)[1][0], w.ask("random", 1000)[1][0]
    same("random bytes", len(a) == 1000 and a != b and len(set(a)) > 200, True)
    same("sleep", int(w.ask("sleep", 30)[1][0]) >= 30_000_000, True)
    same("enter", w.ask("enter", folder), (True, []))
    same("folder", os.path.realpath(os.fsdecode(w.ask("folder")[1][0])), os.path.realpath(folder))
    same("enter what is not there", w.ask("enter", "no")[1], "cannot go to no: there is no such file or folder")
    same("a path from there", w.ask("write", "here.txt", "x") and os.path.exists(os.path.join(folder, "here.txt")), True)
    return {("", True): runs}


def input_part(w, o, folder):
    rng = random.Random(o.seed)
    path, n = os.path.join(folder, "text"), 0
    for k in range(o.count // 4 + 3):
        if k < 3:  # lines that do not fit into what is read at once
            text = b"".join(rng.randbytes(rng.choice([0, 10, 200000, 600000])).replace(b"\n", b"") + rng.choice([b"\n", b"\r\n"]) for _ in range(20))
        else:
            text = bytes(rng.choice(b"ab\n\n\r\xc3\xa4 ") for _ in range(rng.choice([0, 1, 2, 3, 10, 100, 3000])))
        with open(path, "wb") as f:
            f.write(text)
        *lines, last = text.split(b"\n")
        lines = [l[:-1] if l.endswith(b"\r") else l for l in lines] + ([last] if last else [])
        for how in "next", "piece":
            n += 1
            ok, got = w.ask("lines", path, how)
            if not ok or got != [b"".join(l + b"\n" for l in lines), str(len(lines)).encode()]:
                fail(f"lines of a text of {len(text)} bytes by {how}: {str(got)[:200]}, text {text[:200]}")
    same_end("a file that is not there", w.ask("lines", path + "x", "next")[1], "x: there is no such file or folder")
    return {("", True): n}


def stop_part(w, o, folder):
    """Ctrl-C, which ends one wait, and then the program"""
    how = {"creationflags": subprocess.CREATE_NEW_PROCESS_GROUP} if WINDOWS else {}
    press = signal.CTRL_BREAK_EVENT if WINDOWS else signal.SIGINT
    a = Worker(w.p.args, **how)
    same("stopped", a.ask("stopped"), (True, [b"false"]))
    a.send("sleep", 20000)
    time.sleep(0.3)
    a.p.send_signal(press)
    same("sleep ends", int(a.answer()[1][0]) < 10_000_000_000, True)
    same("stopped", a.ask("stopped"), (True, [b"true"]))
    same("the next sleep is a whole one", int(a.ask("sleep", 50)[1][0]) >= 50_000_000, True)
    same("running programs still works", a.ask("run", "x", -1, "", sys.executable, "-c", "print(input())")[1][1].strip(), b"x")
    a.p.send_signal(press)
    same("the second one ends the program", a.p.wait(10) not in (0, None), True)
    for sent in [press] if WINDOWS else [signal.SIGINT, signal.SIGTERM]:
        b = Worker(w.p.args, **how)  # while it waits for input: then that is at its end
        same("stopped", b.ask("stopped"), (True, [b"false"]))
        time.sleep(0.1)
        b.p.send_signal(sent)
        same("the input ends", b.p.wait(10), 0)
    return {("", True): 3}


def main():
    ap = argparse.ArgumentParser(usage=__doc__)
    ap.add_argument("--compiler", default=os.path.join(HERE, "..", "..", "build", "huz" + (".exe" if WINDOWS else "")))
    ap.add_argument("--ways", default="run,native,llvm")
    ap.add_argument("--count", type=int, default=400)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("parts", nargs="*")
    o = ap.parse_args()
    o.compiler = os.path.abspath(o.compiler)
    parts = {"files": files_part, "parts": parts_part, "os": os_part, "input": input_part, "stop": stop_part}
    if not o.parts or "own" in o.parts:
        for name in LIBRARIES:
            p = subprocess.run([o.compiler, "test", os.path.join(HERE, "..", "..", "lib", name + ".huz")], capture_output=True, text=True)
            print(f"lib/{name}.huz: {(p.stdout.strip().splitlines() or ['no output'])[-1]}")
            if p.returncode:
                fail(f"huz test lib/{name}.huz: {p.stdout}{p.stderr}")
    with tempfile.TemporaryDirectory(prefix="huz-system-") as tmp:
        for way in o.ways.split(",") if o.parts != ["own"] else []:
            command = [o.compiler, "run", os.path.join(HERE, "worker.huz")]
            if way != "run":
                exe = os.path.join(tmp, "worker-" + way + (".exe" if WINDOWS else ""))
                subprocess.run([o.compiler, "build", *(["-O"] if way == "llvm" else []), command[2], "-o", exe], check=True)
                command = [started.known(exe)]
            for name, part in parts.items():
                if o.parts and name not in o.parts:
                    continue
                folder = os.path.join(tmp, way + "-" + name)
                os.mkdir(folder)
                before, t = len(failures), time.monotonic()
                w = Worker(command)
                counts = part(w, o, folder)
                w.end()
                done = f"{sum(n for (_, ok), n in counts.items() if ok)} worked, {sum(n for (_, ok), n in counts.items() if not ok)} failed in both"
                print(f"{way} {name}: {done}, {len(failures) - before} differences, {time.monotonic() - t:.1f} s")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
