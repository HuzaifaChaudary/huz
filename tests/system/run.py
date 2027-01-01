#!/usr/bin/env python3
"""Compares huz's libraries for the system with Python: python3 tests/system/run.py [options] [parts...]

worker.huz is a program that does what it is asked for with lib/files.huz, lib/os.huz and lib/input.huz. This script asks
for the same that it does itself with Python, and compares what comes back, what is on the disk afterwards, and the reasons
of failures. Nothing leaves this computer: every file is in a folder for temporary files.

  parts             files os input stop, default: all
  --compiler PATH   default build/huz
  --ways a,b        how worker.huz runs: run (inside the compiler), native (huz build), llvm (huz build -O). Default run,native
  --count N         random steps with files, default 400
  --seed N          default 1
"""
import argparse, errno, os, platform, random, shutil, signal, stat, subprocess, sys, tempfile, time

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
failures = []


def fail(text):
    failures.append(text)
    print("FAILED", text[:1500])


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
        os.chmod(path[0], a[1])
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
            if op == "copy" and (os.path.realpath(f"{b}/{args[1]}") + "/").startswith(os.path.realpath(f"{b}/{args[0]}") + "/"):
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
            if want[1] and not got.endswith(": " + want[1]) and op != "make":  # Python tries in another order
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


def main():
    ap = argparse.ArgumentParser(usage=__doc__)
    ap.add_argument("--compiler", default=os.path.join(HERE, "..", "..", "build", "huz" + (".exe" if WINDOWS else "")))
    ap.add_argument("--ways", default="run,native")
    ap.add_argument("--count", type=int, default=400)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("parts", nargs="*")
    o = ap.parse_args()
    o.compiler = os.path.abspath(o.compiler)
    parts = {"files": files_part}
    with tempfile.TemporaryDirectory(prefix="huz-system-") as tmp:
        for way in o.ways.split(","):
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
                before, t = len(failures), time.time()
                w = Worker(command)
                counts = part(w, o, folder)
                w.end()
                done = f"{sum(n for (_, ok), n in counts.items() if ok)} worked, {sum(n for (_, ok), n in counts.items() if not ok)} failed in both"
                print(f"{way} {name}: {done}, {len(failures) - before} differences, {time.time() - t:.1f} s")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
