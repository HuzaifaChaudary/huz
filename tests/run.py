#!/usr/bin/env python3
"""Runs the huz test suite: python3 tests/run.py [options] [names...]

  tests/lang/NAME.huz     a program. NAME.out holds its standard output, NAME.code its exit code if
                          that is not 0, NAME.err its standard error if there is any, NAME.args its
                          arguments (one per line; {tmp} is a path for a new file) and NAME.in its
                          standard input. A file that another test uses needs none of them.
                          With NAME.cases the program runs once for each line `ARGUMENT: MESSAGE` and
                          must stop with exit code 101 and that message, after printing NAME.out.
                          NAME.checks holds the number of index tests that build -O leaves in it.
                          NAME.asks holds the number of places where build -O asks for memory early. Such a
                          place may lie outside its list, so LLVM must not be told that it lies inside.
                          NAME.cuts holds the number of functions that build -O cuts into their first tests
                          and the rest, and the number of values that all the rests get, with HUZ_NO=unroll,
                          so that both are the same on every processor. That build is run as well.
                          NAME.picks holds the number of choices between two neighbours of a list that build -O
                          makes without a jump, with HUZ_LLVM_PICKS=128, so that it is the same on every
                          processor and lists of 128 bytes are long ones, which keep the jump. That build is run
                          as well, and one in which a list is a long one from 4 MB on. In both, each choice
                          must have the fence that keeps the jump of long lists a jump.
                          NAME.pairs holds the number of loops of which build -O computes two rounds side by
                          side before they store, with HUZ_LLVM_PAIRS=1, so that it does on every processor.
                          That build is run as well.
                          NAME.twins holds the number of places at which build -O computes two neighbouring
                          fields together, with HUZ_LLVM_TWINS=1 and HUZ_LLVM_PAIRS=1, so that it is the same
                          on every processor. That build is run as well.
                          NAME.twos holds the number of loops that build -O tells LLVM to copy twice; it is
                          counted on Apple's processors only, where that rule is.
                          NAME.tables holds the number of loops of which build -O makes 16 or 32 rounds at
                          once around a look into a table: first for ARM processors, then for those of Intel
                          and AMD that have AVX2, which take smaller tables.
                          NAME.apart holds the number of lists of which build -O tells LLVM that they lie
                          apart from the other lists of their function. Each must be declared for one call of
                          that function. The program is also built and run with HUZ_LLVM_LINES=0: then a
                          wrong claim about two lists shows in what it prints.
  tests/lang/lib/, tests/errors/lib/   the same for files that may use what only huz's own library may.
  tests/errors/NAME.huz   a program with a mistake. It says which: # error: LINE: text of the message
  tests/check/NAME.huz    a file of `test` blocks for `huz test`; NAME.err holds the report

  --compiler PATH         the compiler, default build/huz
  --backend native|llvm|both   default: native
  --memory [PATH]         run the programs with the checking runtime (default build/debug/huz), which
                          reports leaks, double frees and writes to freed memory
  --under PROGRAM         start everything with this program, for example wine. Together with --target only what was built
  --target NAME           build the programs of tests/lang with `huz build --target NAME` and run them, which needs
                          the system of that name ("this" stands for the one here) or --under. With --backend llvm
                          they are built with -O. Nothing but these programs is tested
  --out FOLDER            together with --target: put the programs there and run nothing
  --built FOLDER          run the programs in such a folder: on the other system. Only this file, started.py and
                          tests/lang are needed there
  -j N                    processes at once, default 6

Names select tests: every test whose path contains one of them. Only failures are printed.
"""
import argparse, concurrent.futures, os, platform, re, shutil, subprocess, sys, tempfile, time

import started

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
UNDER = []  # see --under
CRASH = re.compile(r"Sanitizer|runtime error:|Assertion failed|huz-debug:")


def looks_up_vectors():
    """Has this processor what build -O needs to look up the bytes of a vector in a table (src/llvm_bytes.h)?"""
    if platform.machine() in ("arm64", "aarch64"):
        return True
    if sys.platform == "win32":
        import ctypes
        return bool(ctypes.windll.kernel32.IsProcessorFeaturePresent(40))  # PF_AVX2_INSTRUCTIONS_AVAILABLE
    try:
        return any(" avx2 " in line + " " for line in open("/proc/cpuinfo") if line.startswith("flags"))
    except OSError:
        return False


def read(path, default=None):
    if not os.path.exists(path):
        return default
    with open(path, "rb") as f:
        return f.read().decode("utf-8", "surrogateescape")


def run(cmd, cwd, stdin="", timeout=20, env=None, under=UNDER):
    """Returns (exit code, stdout, stderr); a hang gives the code None. env: settings on top of those of this process."""
    try:
        p = subprocess.run(under + cmd, cwd=cwd, input=stdin.encode("utf-8", "surrogateescape"), capture_output=True, timeout=timeout, env=dict(os.environ, **env) if env else None)
        return p.returncode, p.stdout.decode("utf-8", "surrogateescape"), p.stderr.decode("utf-8", "surrogateescape")
    except subprocess.TimeoutExpired:
        return None, "", ""


def differ(what, want, got):
    a, b = want.split("\n"), got.split("\n")
    for i in range(max(len(a), len(b))):
        x, y = a[i] if i < len(a) else "(no more lines)", b[i] if i < len(b) else "(no more lines)"
        if x != y:
            return f"{what} line {i + 1}\n    expected: {x[:300]}\n    got:      {y[:300]}"
    return f"{what} differs"


def program(o, name, backend, tmp):
    folder = os.path.join(HERE, "lang")
    base = os.path.join(folder, name)
    args = (read(base + ".args") or "").replace("{tmp}", os.path.join(tmp, f"file-{backend}-{name}")).splitlines()
    stdin = read(base + ".in", "")
    want_code = int(read(base + ".code", "0"))
    want_err = read(base + ".err", "")
    cases = read(base + ".cases")
    if not any(os.path.exists(base + e) for e in (".out", ".err", ".cases")):
        return f"there is no {name}.out"
    plain = name.replace("/", "-")
    exe = os.path.join(tmp, backend + "-" + plain + o.ending)
    starts = [("", [o.memory if backend == "memory" else o.compiler, "run", name + ".huz"])]
    if o.target:
        exe = os.path.join(o.out, plain + o.ending) if o.out else exe
        code, out, err = run([o.compiler, "build", "--target", o.target, name + ".huz", "-o", exe] + ["-O"] * (backend == "llvm"), folder, timeout=120, under=[])
        if code != 0 or err:
            return f"it does not compile (exit code {code})\n    " + err.strip()[:1500].replace("\n", "\n    ")
        if o.out:
            return None
        starts = [("", [started.known(exe)])]
    elif o.built:
        starts = [("", [started.known(os.path.join(o.built, plain + o.ending))])]
    elif backend == "llvm":
        code, out, err = run([o.compiler, "build", "-O", name + ".huz", "-o", exe], folder, timeout=60)
        if code != 0 or err:
            return f"it does not compile (exit code {code})\n    " + err.strip()[:1500].replace("\n", "\n    ")
        starts = [("", [started.known(exe)])]
        # The compiler's own code for it, before LLVM: an index test is a line with BOUND, a request for memory one with PREFETCH.
        for ending, word, what in ((".checks", "BOUND", "leaves {} index tests in it"), (".asks", "PREFETCH", "asks for memory early at {} places")):
            want = read(base + ending)
            if want is None:
                continue
            code, out, err = run([o.compiler, "build", "-O", "--emit-ir", name + ".huz", "-o", exe + ".none"], folder, timeout=60)
            left = len(re.findall(rf"^ +{word}\b", out, re.M))
            if code != 0 or left != int(want):
                return f"build -O {what.format(left)} instead of {int(want)}" if code == 0 else f"--emit-ir: exit code {code}"
            if ending == ".asks":  # a place asked for may lie outside its list, so LLVM must not hear that it is inside
                ll = exe + ".asks.ll"
                code, out, err = run([o.compiler, "build", "-O", "--emit-ll", ll, name + ".huz", "-o", exe + ".asks"], folder, timeout=60)
                parts = "".join(read(os.path.join(tmp, f)) for f in sorted(os.listdir(tmp)) if f == os.path.basename(ll) or f.startswith(os.path.basename(ll) + "."))
                asked = inside = 0
                for body in parts.split("\ndefine ")[1:]:
                    made = dict(re.findall(r"^  (%\d+) = (getelementptr [^\n]*)", body, re.M))
                    for at in re.findall(r"call void @llvm\.prefetch\.p0\(ptr (%\d+),", body):
                        under = re.search(r"ptr (%\d+),", made.get(at, ""))
                        asked += 1
                        inside += "inbounds" in made.get(at, "") or (under is not None and "inbounds" in made.get(under.group(1), ""))
                if code != 0 or not asked or inside:
                    return f"of {asked} places that build -O asks for early, LLVM is told that {inside} lie inside their list" if code == 0 else f"--emit-ll: exit code {code}"
        want = read(base + ".cuts")
        if want is not None:  # the rests are functions of their own in what LLVM gets
            ll, cut = exe + ".ll", os.path.join(tmp, backend + "-" + name + "-cut" + o.ending)
            code, out, err = run([o.compiler, "build", "-O", "--emit-ll", ll, name + ".huz", "-o", cut], folder, timeout=60, env={"HUZ_NO": "unroll"})
            parts = "".join(read(os.path.join(tmp, f)) for f in sorted(os.listdir(tmp)) if f == os.path.basename(ll) or f.startswith(os.path.basename(ll) + "."))  # a large program is built in parts
            rests = re.findall(r'^define (?!available_externally)[^\n]*\.rest(?:#\d+)?"\(([^\n]*)', parts, re.M)
            gets = sum(len([x for x in re.sub(r"\([^()]*\)", "", r).split(")")[0].split(",") if x.strip()]) for r in rests)
            if code != 0 or [len(rests), gets] != [int(x) for x in want.split()]:
                return f"build -O cuts {len(rests)} functions in two, whose rests get {gets} values, instead of {want.strip()}" if code == 0 else f"--emit-ll: exit code {code}"
            starts.append(("without unroll: ", [cut]))
        want = read(base + ".picks")
        if want is not None:
            for near in ("128", "4194304"):
                ll, picked = exe + f".picks{near}.ll", os.path.join(tmp, backend + "-" + name + "-picks" + near + o.ending)
                code, out, err = run([o.compiler, "build", "-O", "--emit-ll", ll, name + ".huz", "-o", picked], folder, timeout=60, env={"HUZ_LLVM_PICKS": near})
                parts = "".join(read(os.path.join(tmp, f)) for f in sorted(os.listdir(tmp)) if f == os.path.basename(ll) or f.startswith(os.path.basename(ll) + "."))
                picks = len(re.findall(r"^  ; a choice between two neighbours without a jump$", parts, re.M))
                if code != 0 or picks != int(want):
                    return f"build -O makes {picks} choices between neighbours without a jump instead of {int(want)}" if code == 0 else f"--emit-ll: exit code {code}"
                if len(re.findall(r"^  call void asm sideeffect ", parts, re.M)) != picks:
                    return "a choice between neighbours has no fence in front of the step that long lists take"
                starts.append((f"with picks in lists under {near} bytes: ", [picked]))
        want = read(base + ".pairs")
        if want is not None:
            ll, paired = exe + ".pairs.ll", os.path.join(tmp, backend + "-" + name + "-paired" + o.ending)
            code, out, err = run([o.compiler, "build", "-O", "--emit-ll", ll, name + ".huz", "-o", paired], folder, timeout=60, env={"HUZ_LLVM_PAIRS": "1"})
            parts = "".join(read(os.path.join(tmp, f)) for f in sorted(os.listdir(tmp)) if f == os.path.basename(ll) or f.startswith(os.path.basename(ll) + "."))
            pairs = len(re.findall(r"^  ; two rounds of a loop side by side$", parts, re.M))
            if code != 0 or pairs != int(want):
                return f"build -O computes two rounds side by side in {pairs} loops instead of {int(want)}" if code == 0 else f"--emit-ll: exit code {code}"
            starts.append(("with two rounds side by side: ", [paired]))
        want = read(base + ".twins")
        if want is not None:
            ll, twinned = exe + ".twins.ll", os.path.join(tmp, backend + "-" + name + "-twinned" + o.ending)
            code, out, err = run([o.compiler, "build", "-O", "--emit-ll", ll, name + ".huz", "-o", twinned], folder, timeout=60,
                                 env={"HUZ_LLVM_TWINS": "1", "HUZ_LLVM_PAIRS": "1"})
            parts = "".join(read(os.path.join(tmp, f)) for f in sorted(os.listdir(tmp)) if f == os.path.basename(ll) or f.startswith(os.path.basename(ll) + "."))
            twins = len(re.findall(r"^  ; two fields side by side$", parts, re.M))
            if code != 0 or twins != int(want):
                return f"build -O computes two fields together at {twins} places instead of {int(want)}" if code == 0 else f"--emit-ll: exit code {code}"
            starts.append(("with two fields together: ", [twinned]))
        want = read(base + ".twos")
        if want is not None and sys.platform == "darwin" and platform.machine() == "arm64":
            ll = exe + ".twos.ll"
            code, out, err = run([o.compiler, "build", "-O", "--emit-ll", ll, name + ".huz", "-o", exe + ".twos"], folder, timeout=60)
            parts = "".join(read(os.path.join(tmp, f)) for f in sorted(os.listdir(tmp)) if f == os.path.basename(ll) or f.startswith(os.path.basename(ll) + "."))
            twos = len(re.findall(r"^!\d+ = distinct !\{!\d+, !16\}$", parts, re.M))
            if code != 0 or twos != int(want):
                return f"build -O tells LLVM to copy {twos} loops twice instead of {int(want)}" if code == 0 else f"--emit-ll: exit code {code}"
        want = read(base + ".tables")
        if want is not None and looks_up_vectors():
            ll = exe + ".tables.ll"
            code, out, err = run([o.compiler, "build", "-O", "--emit-ll", ll, name + ".huz", "-o", exe + ".tables"], folder, timeout=60)
            parts = "".join(read(os.path.join(tmp, f)) for f in sorted(os.listdir(tmp)) if f == os.path.basename(ll) or f.startswith(os.path.basename(ll) + "."))
            loops = len(re.findall(r"^  ; \d+ rounds of a loop at once: bytes and tables$", parts, re.M))
            want = int(want.split()[platform.machine() not in ("arm64", "aarch64")])
            if code != 0 or loops != want:
                return f"build -O makes many rounds at once of {loops} loops with tables instead of {want}" if code == 0 else f"--emit-ll: exit code {code}"
        want = read(base + ".apart")
        if want is not None:  # the claims are the front end's: counted without the rules of llvm.c, so on every processor the same
            ll, lined = exe + ".apart.ll", os.path.join(tmp, backend + "-" + name + "-lined" + o.ending)
            code, out, err = run([o.compiler, "build", "-O", "--emit-ll", ll, name + ".huz", "-o", exe + ".apart"], folder, timeout=60, env={"HUZ_NO": "all"})
            parts = "".join(read(os.path.join(tmp, f)) for f in sorted(os.listdir(tmp)) if f == os.path.basename(ll) or f.startswith(os.path.basename(ll) + "."))
            scopes = len(re.findall(r"^!\d+ = distinct !\{!\d+, !12\}$", parts, re.M))
            said = len(re.findall(r"^  call void @llvm\.experimental\.noalias\.scope\.decl\(metadata !\d+\)$", parts, re.M))
            if code != 0:
                return f"--emit-ll: exit code {code}"
            if scopes != int(want):
                return f"build -O holds {scopes} lists apart from the other lists of their function instead of {int(want)}"
            if said != scopes:
                return f"build -O holds {scopes} lists apart, but declares only {said} of them for one call of their function"
            code, out, err = run([o.compiler, "build", "-O", name + ".huz", "-o", lined], folder, timeout=60, env={"HUZ_LLVM_LINES": "0"})
            if code != 0 or err:
                return f"with HUZ_LLVM_LINES=0 it does not compile (exit code {code})\n    " + err.strip()[:1500].replace("\n", "\n    ")
            starts.append(("with HUZ_LLVM_LINES=0: ", [lined]))
    problems = []
    for what, start in starts:
        if cases is None:
            p = outcome(base, run(start + args, folder, stdin), want_code, want_err)
            if p:
                problems.append(what + p)
            continue
        for line in cases.splitlines():
            arg, message = line.split(": ", 1)
            result = run(start + [arg], folder, stdin)
            p = outcome(base, result, 101, f"huz: {message}\n")
            if p:
                problems.append(f"{what}case {arg}: {p}")
                if result[0] in (1, None) or len(problems) == 10:
                    break
    return "\n  ".join(problems) or None


def outcome(base, result, want_code, want_err):
    code, out, err = result
    if code is None:
        return "it hangs"
    if CRASH.search(err):
        return err.strip()[:1500].replace("\n", "\n    ")
    if out != read(base + ".out", ""):
        more = f"\n    exit code {code}, standard error: {err.strip()[:300]}" if code != want_code or err != want_err else ""
        return differ("output", read(base + ".out", ""), out) + more
    if err != want_err:
        return differ("standard error", want_err, err)
    if code != want_code:
        return f"exit code {code} instead of {want_code}"


def mistake(o, name):
    folder = os.path.join(HERE, "errors")
    text = read(os.path.join(folder, name + ".huz"))
    m = re.search(r"# error: (?:(\S+\.huz):)?(\d+): (.*)", text)
    if not m:
        return "the file does not say which error it expects"
    code, out, err = run([o.compiler, "check", name + ".huz"], folder)
    if code is None:
        return "the compiler hangs"
    if CRASH.search(err) or code not in (0, 1):
        return f"the compiler crashes (exit code {code})\n    " + err.strip()[:1500].replace("\n", "\n    ")
    first = err.split("\n")[0]
    where = f"{m[1] or name + '.huz'}:{m[2]}:"
    if code == 0:
        return f"the compiler accepts it, but should say in line {m[2]}: {m[3]}"
    if not first.startswith(where) or m[3].strip() not in first:
        return f"wrong message\n    expected: {where} ... {m[3]}\n    got:      {first}"


def unit(o, name):
    folder = os.path.join(HERE, "check")
    base = os.path.join(folder, name)
    code, out, err = run([o.compiler, "test", name + ".huz"], folder)
    err = re.sub(r"\(([0-9.]+ ms|as before, nothing has changed)\)", "(ms)", err)  # the second time it is not run again
    if code is None:
        return "it hangs"
    if out != read(base + ".out", ""):
        return differ("output", read(base + ".out", ""), out)
    if err != read(base + ".err", ""):
        return differ("standard error", read(base + ".err", ""), err)
    if code != int(read(base + ".code", "0")):
        return f"exit code {code}"


def rebuilds(o, backend, tmp):
    """`huz build` does nothing if nothing changed. Everything that matters must count as a change."""
    folder = os.path.join(tmp, "rebuild-" + backend)
    os.makedirs(os.path.join(folder, "sub"))
    main, used, exe = (os.path.join(folder, f) for f in ("main.huz", "used.huz", "exe" + o.ending))

    def save(path, text):
        with open(path, "w", newline="\n") as f:
            f.write(text)

    def damage():
        with open(exe, "r+b") as f:
            f.truncate(os.path.getsize(exe) - 1)

    one, opt = "use used\nsay value()\nsay [1, 2][value()]\n", "-O" if backend == "llvm" else ""
    library = "use used, roman\nsay roman.format(value())\nsay [1, 2][value()]\n"
    save(main, one)
    save(used, "fun value() int = 7\n")
    # what happened; how; options; is a new executable needed; what it prints, if that is looked at (the first start is slow)
    steps = [
        ("the first time", None, opt, True, None),
        ("nothing changed", None, opt, False, None),
        ("the main file changed", lambda: save(main, one.replace("say value()", "say value() + 1")), opt, True, None),
        ("only the size stayed", lambda: save(main, one.replace("say value()", "say value() + 2")), opt, True, "9"),
        ("changed back", lambda: save(main, one), opt, True, None),
        ("the used file changed", lambda: save(used, "fun value() int = 8\n"), opt, True, "8"),
        ("touched only", lambda: os.utime(main, (1, 1)), opt, False, None),
        ("the output is damaged", damage, opt, True, None),
        ("the output cannot be executed", lambda: os.chmod(exe, 0o644), opt, True, None),
        ("the output is another file", lambda: save(exe, "hello"), opt, True, None),
        ("the file has another path", None, opt + " ../main.huz", True, "8"),
        ("the path is as before", None, opt, True, None),
    ]
    steps += [
        ("a file of the library", lambda: save(main, library), opt, True, "VIII"),
        ("the library stayed", None, opt, False, None),
        ("a file has the name of one in the library", lambda: save(os.path.join(folder, "roman.huz"), 'fun format(n: int) str = "mine"\n'), opt, True, "mine"),
        ("the file is gone", lambda: os.unlink(os.path.join(folder, "roman.huz")), opt, True, "VIII"),
    ]
    if o.ending:  # Windows has no such permission
        steps = [s for s in steps if s[0] != "the output cannot be executed"]
    there = opt + " --target linux-arm64"
    steps += [
        ("for a named system", None, there, True, None),
        ("for the same one again", None, there, False, None),
        ("damaged", damage, there, True, None),
        ("for another system", None, opt + " --target linux-x64", True, None),
        ("for this one again", None, opt, True, None),
    ]
    if opt:
        steps += [("another option", None, "-O --portable", True, None), ("not optimised", None, "", True, None), ("optimised again", None, "-O", True, None)]
    for what, change, options, new, prints in steps:
        if change:
            change()
        old = os.stat(exe) if os.path.exists(exe) else None
        path = "main.huz" if "main" not in options else ""
        cmd = [o.compiler, "build", *options.split(), "-o", exe] + ([path] if path else [])
        code, _, err = run(cmd, folder if path else os.path.join(folder, "sub"), timeout=60)
        if code != 0:
            return f"{what}: exit code {code}, {err.strip()}"
        now = os.stat(exe)
        if new != (old is None or (old.st_ino, old.st_mtime_ns) != (now.st_ino, now.st_mtime_ns)):
            return f"{what}: the executable was {'not ' if new else ''}written again"
        if prints:
            got = run([exe], folder)
            want = (101, prints + "\n", f"huz: index out of range at {'' if path else '../'}main.huz:3\n")
            if got != want:
                return f"{what}: got {got}, expected {want}"


def systems(o, backend, tmp):
    """`huz build --target` makes a file of the right kind, for the right processor, for everything that `huz targets` lists."""
    folder = os.path.join(tmp, "systems-" + backend)
    os.makedirs(folder)
    with open(os.path.join(folder, "one.huz"), "w") as f:
        f.write('say "{2 + 3}"\n')
    elf = (b"\x7fELF", 18, {"arm64": 183, "x64": 62, "riscv64": 243})
    kinds = {
        "linux": elf,
        "android": elf,
        "macos": (b"\xcf\xfa\xed\xfe", 4, {"arm64": 0x100000C, "x64": 0x1000007}),
        "windows": (b"MZ", None, {"arm64": 0xAA64, "x64": 0x8664}),
    }
    opt, here = ["-O"] if backend == "llvm" else [], []
    listed = run([o.compiler, "targets"], folder)[1].splitlines()
    for line in listed:
        name = line.split()[0]
        system, processor = name.split("-")
        exe = os.path.join(folder, name + (".exe" if system == "windows" else ""))  # huz adds the ending
        code, out, err = run([o.compiler, "build", "--target", name, "one.huz", "-o", name, *opt], folder, timeout=60)
        if name == "linux-riscv64" and re.search("need.? (a clang that knows|clang 16)", err):
            continue  # the only one that always takes clang, and not every clang knows the processor
        if code or out or err:
            return f"{name}: exit code {code}, {(out + err).strip()[:500]}"
        with open(exe, "rb") as f:
            b = f.read()
        magic, at, number = kinds[system]
        at = at or int.from_bytes(b[60:64], "little") + 4
        if not b.startswith(magic) or int.from_bytes(b[at : at + (4 if system == "macos" else 2)], "little") != number[processor]:
            return f"{name}: the file is not a program of that system and processor"
        if len(b) > (36000 if system == "macos" else 22000):
            return f"{name}: {len(b)} bytes. Is there more of the runtime in it than it uses?"
        if line.endswith("(this system)"):
            here.append(run([exe], folder))
        elif run([o.compiler, "run", "--target", name, "one.huz"], folder) != (1, "", "huz: only programs for this system can be started here; use `huz build --target`\n"):
            return f"huz run --target {name} says something else"
    if here != [(0, "5\n", "")]:
        return f"the one for this system: {here}"
    got = run([o.compiler, "build", "--target", "moon", "one.huz"], folder)
    if got[0] in (0, None) or got[1] or got[2] != "huz: there is no target moon; `huz targets` lists them\n":
        return f"an unknown name: {got}"


def names_in(folder):
    path = os.path.join(HERE, folder)
    names = [f[:-4] for f in sorted(os.listdir(path)) if f.endswith(".huz")] if os.path.isdir(path) else []
    used = set()
    for n in names:
        for line in re.findall(r"^use (.*)$", read(os.path.join(path, n + ".huz")), re.M):
            used.update(re.findall(r"\w+", line))
    lib = ["lib/" + n for n in names_in(folder + "/lib")] if not folder.endswith("/lib") else []
    return [n for n in names if n not in used] + lib


def main():
    ap = argparse.ArgumentParser(usage=__doc__)
    ap.add_argument("names", nargs="*")
    ap.add_argument("--compiler", default=os.path.join(ROOT, "build", "huz"))
    ap.add_argument("--backend", choices=["native", "llvm", "both"], default="native")
    ap.add_argument("--memory", nargs="?", const=os.path.join(ROOT, "build", "debug", "huz"))
    ap.add_argument("--under", metavar="PROGRAM")
    ap.add_argument("--target", metavar="NAME")
    ap.add_argument("--out", metavar="FOLDER")
    ap.add_argument("--built", metavar="FOLDER")
    ap.add_argument("-j", type=int, default=6)
    o = ap.parse_args()
    if o.under:
        UNDER.append(o.under)
    if os.name == "nt" and not o.compiler.endswith(".exe"):
        o.compiler += ".exe"
    o.compiler = os.path.abspath(o.compiler)
    os.environ["HUZ_LLVM_VERIFY"] = "1"  # LLVM checks what it gets, and huz may not fall back to the slower way to call clang
    o.ending = ".exe" if o.compiler.endswith(".exe") else ""  # of executables
    if o.target == "this":
        o.target = re.search(r"^(\S+).*\(this system\)$", run([o.compiler, "targets"], HERE)[1], re.M)[1]
    if o.target:
        o.ending = ".exe" if o.target.startswith("windows") else ""
    if o.out:
        o.out = os.path.abspath(o.out)
        os.makedirs(o.out, exist_ok=True)
    if o.built:
        o.built = os.path.abspath(o.built)
        o.ending = ".exe" if any(f.endswith(".exe") for f in os.listdir(o.built)) else ""
    if o.memory:
        os.environ["HUZ_EARLY"] = "always"  # the checking compiler then lets every loop that can look ahead do so (ahead.c)
        o.memory = os.path.abspath(o.memory + (".exe" if os.name == "nt" and not o.memory.endswith(".exe") else ""))
    backends = ["memory"] if o.memory else ["native", "llvm"] if o.backend == "both" else [o.backend]
    tmp = tempfile.mkdtemp(prefix="huz-tests-")
    jobs = []
    for n in names_in("lang"):
        jobs += [(f"lang/{n} ({b})", program, (o, n, b, tmp)) for b in backends]
    if not o.memory and not o.target and not o.built:
        jobs += [(f"rebuild ({b})", rebuilds, (o, b, tmp)) for b in backends]
        jobs += [(f"systems ({b})", systems, (o, b, tmp)) for b in backends]
        jobs += [(f"errors/{n}", mistake, (o, n)) for n in names_in("errors")]
        if "native" in backends:
            jobs += [(f"check/{n}", unit, (o, n)) for n in names_in("check")]
    if o.names:
        jobs = [j for j in jobs if any(n in j[0] for n in o.names)]
    t0, bad = time.time(), 0
    with concurrent.futures.ThreadPoolExecutor(o.j) as pool:
        for (label, _, _), problem in zip(jobs, pool.map(lambda j: j[1](*j[2]), jobs)):
            if problem:
                bad += 1
                print(f"FAIL {label}: {problem}")
    shutil.rmtree(tmp, ignore_errors=True)
    print(f"{len(jobs) - bad} of {len(jobs)} tests passed in {time.time() - t0:.1f} s")
    return 1 if bad or not jobs else 0


if __name__ == "__main__":
    sys.exit(main())
