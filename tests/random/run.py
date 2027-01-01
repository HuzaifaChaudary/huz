#!/usr/bin/env python3
"""Compiles random programs in four ways and compares what they print with a model in Python.

  python3 tests/random/run.py [--compiler PATH] [--seed N] [--count N] [-j N] [--keep FOLDER]

Every file holds many tests: a bit of everything (gen.py), or mostly maps (maps.py), limits of numbers (ranges.py),
loops over lists (lists.py), lists of indexes (links.py), loops that jump about in lists (jumps.py), functions that call themselves (calls.py), bytes that go through
small tables (byteloops.py), loops that go on with one of two neighbours (picks.py), loops whose rounds compute a root before they store (pairs.py) or statements that change neighbouring fields (twins.py). The four ways are
the native back end and LLVM (-O), each
with all optimisations and with HUZ_NO=all; on Intel and AMD processors there is a fifth, see WAYS. Output, exit code, message and line must be the same. A
difference is made as small as possible and printed. The same seed and count give the same programs.
"""
import argparse, multiprocessing, os, platform, re, shutil, subprocess, sys, tempfile, time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import blocks, byteloops, calls, chains, gen, jumps, links, lists, maps, pairs, picks, ranges, rows, steps, twins

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PICKS = "-O, HUZ_LLVM_PICKS=128"
PAIRS = "-O, HUZ_LLVM_PAIRS=1"
TWINS = "-O, HUZ_LLVM_TWINS=1"
WAYS = {  # options and environment. One thread for LLVM, whose work is heavy; four for the native back end, to test that
    "native": ([], {"HUZ_JOBS": "4"}),
    "native, HUZ_NO=all": ([], {"HUZ_JOBS": "4", "HUZ_NO": "all"}),
    "-O": (["-O"], {"HUZ_JOBS": "1"}),
    "-O, HUZ_NO=all": (["-O"], {"HUZ_JOBS": "1", "HUZ_NO": "all"}),
    "-O, HUZ_LLVM_NESTS=1": (["-O"], {"HUZ_JOBS": "1", "HUZ_LLVM_NESTS": "1"}),  # more loop nests run in step
    "native, HUZ_NO=twice": ([], {"HUZ_JOBS": "4", "HUZ_NO": "twice"}),  # no search in a map is left out
    "native, HUZ_RANGES=check": ([], {"HUZ_JOBS": "4", "HUZ_RANGES": "check"}),  # with make CHECK=ir: the program tests what ranges.c has proved
    "native, HUZ_NO=ranges": ([], {"HUZ_JOBS": "4", "HUZ_NO": "ranges"}),
    "-O, HUZ_NO=ranges": (["-O"], {"HUZ_JOBS": "1", "HUZ_NO": "ranges"}),
    "-O, HUZ_RANGES=check": (["-O"], {"HUZ_JOBS": "1", "HUZ_RANGES": "check"}),  # what it knows about parameters and results too. With make CHECK=ir
    "-O, HUZ_NO=callers,sums,tiny,place,chains": (["-O"], {"HUZ_JOBS": "1", "HUZ_NO": "callers,sums,tiny,place,chains"}),
    "native, HUZ_EARLY=always": ([], {"HUZ_JOBS": "4", "HUZ_EARLY": "always"}),  # with make CHECK=ir: loops look ahead however short their lists are
    "-O, HUZ_EARLY=always": (["-O"], {"HUZ_JOBS": "1", "HUZ_EARLY": "always"}),
    "native, HUZ_EARLY=always, HUZ_RANGES=check": ([], {"HUZ_JOBS": "4", "HUZ_EARLY": "always", "HUZ_RANGES": "check"}),
    "-O, HUZ_EARLY=always, HUZ_RANGES=check": (["-O"], {"HUZ_JOBS": "1", "HUZ_EARLY": "always", "HUZ_RANGES": "check"}),
    "-O, HUZ_NO=unroll": (["-O"], {"HUZ_JOBS": "1", "HUZ_NO": "unroll"}),  # a function that calls itself is cut in two on every processor (llvm_ends.h)
    "-O, HUZ_NO=unroll, HUZ_RANGES=check": (["-O"], {"HUZ_JOBS": "1", "HUZ_NO": "unroll", "HUZ_RANGES": "check"}),
    "-O, HUZ_LLVM_LINES=1": (["-O"], {"HUZ_JOBS": "1", "HUZ_LLVM_LINES": "1"}),  # Intel, AMD and ARM: short loops line up their writes too (llvm_lines.h)
    "-O, HUZ_NO=unroll, HUZ_LLVM_ENDS=1": (["-O"], {"HUZ_JOBS": "1", "HUZ_NO": "unroll", "HUZ_LLVM_ENDS": "1"}),  # and what follows its calls is done again where a call is left out
    PICKS: (["-O"], {"HUZ_JOBS": "1", "HUZ_LLVM_PICKS": "128"}),  # on every processor: a choice between neighbours without a jump in lists under 128 bytes (llvm_picks.h)
    PAIRS: (["-O"], {"HUZ_JOBS": "1", "HUZ_LLVM_PAIRS": "1"}),  # on every processor: two rounds of a loop compute side by side (llvm_pairs.h)
    TWINS: (["-O"], {"HUZ_JOBS": "1", "HUZ_LLVM_TWINS": "1", "HUZ_LLVM_PAIRS": "1"}),  # on every processor: two neighbouring fields are computed together (llvm_twins.h), also in loops of pairs
}
MEMORY = 1 << 30
KINDS = {"mixed": gen.Gen, "maps": maps.Maps, "blocks": blocks.Blocks, "ranges": ranges.Ranges, "chains": chains.Chains, "rows": rows.Rows, "lists": lists.Lists, "steps": steps.Steps, "links": links.Links, "jumps": jumps.Jumps, "calls": calls.Calls, "bytes": byteloops.Bytes, "picks": picks.Picks, "pairs": pairs.Pairs, "twins": twins.Twins}


def sh(cmd, folder, more=None, timeout=60, cpu=20, output=20):
    """Exit code, output, errors. A program that has gone mad is stopped before it hurts the machine:
    cpu: seconds of processor time, output: megabytes."""
    env = dict(os.environ, HUZ_CACHE="", **(more or {}))
    limits = f'ulimit -t {cpu}; ulimit -f {output * 2048}; exec "$0" "$@"'
    with tempfile.TemporaryFile() as o, tempfile.TemporaryFile() as e:
        p = subprocess.Popen(["/bin/sh", "-c", limits, *cmd], cwd=folder, env=env, stdin=subprocess.DEVNULL, stdout=o, stderr=e)
        end, why = time.time() + timeout, None
        while why is None:
            try:
                why = p.wait(0.1)
            except subprocess.TimeoutExpired:
                if time.time() > end or gen.footprint(p.pid) > MEMORY:
                    why = "it hangs" if time.time() > end else "it takes too much memory"
                    p.kill()
                    p.wait()
        o.seek(0)
        e.seek(0)
        return why, o.read().decode("latin-1"), e.read(100000).decode("latin-1")


def outcome(code, out, err, name):
    """What a run says: [(test, its output)] and the error (message, line) that ended it, or None."""
    parts = re.split(r"\n@@(\d+)\n", out)
    end = parts[-2:] == [str(gen.END), ""]
    if end:
        del parts[-2:]
    m = re.fullmatch(r"huz: (.*) at (" + re.escape(name) + r"|prelude):(\d+)\n", err, re.S)
    stop = None if end and code == 0 else (m[1], int(m[3]) if m[2] == name else 0) if m and code == 101 else (code, err.strip()[:300])
    return [(int(parts[k]), parts[k + 1]) for k in range(1, len(parts), 2)], stop


def run(exe, folder, name, count):
    """Every test's (output, error): the program starts again behind a test that stopped it."""
    res, i = {}, 0
    while i < count:
        done, stop = outcome(*sh([os.path.join(folder, exe), str(i)], folder), name)
        res.update((t, (text, None)) for t, text in done)
        if not stop:
            break
        t = done[-1][0] if done else i
        res[t] = (res.get(t, ("",))[0], stop)
        i = t + 1
    return res


class Bench:
    """One program: writes it, compiles it, runs it."""

    def __init__(self, o, folder, name):
        self.o, self.folder, self.name = o, folder, name

    def write(self, hz):
        with open(os.path.join(self.folder, self.name), "w") as f:
            f.write(hz)

    def refused(self):
        code, out, err = sh([self.o.compiler, "check", self.name], self.folder)
        return None if code == 0 else err or f"the compiler ends with {code}"

    def build(self, way):
        flags, env = WAYS[way]
        exe = self.name[:-4] + "." + str(list(WAYS).index(way))
        code, out, err = sh([self.o.compiler, "build", *flags, self.name, "-o", exe], self.folder, env, 300, 200, 200)
        return exe if code == 0 else None, err or str(code)


def accept(g, b, only=None):
    """Statements that the compiler refuses are taken out; returns the first messages."""
    messages = []
    for _ in range(40):
        hz, py, at = gen.source(g, only)
        b.write(hz)
        err = b.refused()
        if err is None:
            return hz, py, messages
        errors = re.findall(r"^\S+?:(\d+):\d+: error: (.*)$", err, re.M)
        if not errors:
            return None, err, messages
        for n, text in errors:
            st = at.get(int(n))
            messages.append((text, hz.split("\n")[int(n) - 1].strip(), int(n), hz))
            if st is None:
                return None, err, messages
            st.drop()
    return None, err, messages


def one_file(job):
    kind, seed, tests, o = job
    folder = tempfile.mkdtemp(prefix="huz-random-", dir=o.tmp)
    try:
        return f"{kind} {seed}", *test_file(kind, seed, tests, o, folder)
    finally:
        shutil.rmtree(folder, ignore_errors=True)


def test_file(kind, seed, tests, o, folder):
    """Returns (problems, messages of the compiler about refused statements, number of tests that stop)."""
    g = KINDS[kind](seed, tests)
    g.kind = kind
    b = Bench(o, folder, f"r{seed}.huz")
    hz, py, messages = accept(g, b)
    if hz is None:
        return [f"{kind} {seed}: the compiler refuses the program: {py[:600]}"], messages, 0
    try:
        want = gen.expect(g, py, range(tests), g.seconds)
    except Exception as e:  # a mistake in the generator
        return [f"{kind} {seed}: the model fails: {type(e).__name__}: {e}"], messages, 0
    slow = [i for i in want if want[i] is None]
    if slow:
        b.write(gen.source(g, skip=slow)[0])
    bad, problems = {}, []
    for way in o.ways + [PICKS] * (kind == "picks" and PICKS not in o.ways) + [PAIRS] * (kind == "pairs" and PAIRS not in o.ways) + [TWINS] * (kind in ("twins", "pairs") and TWINS not in o.ways):  # these kinds are always tried with their rule
        exe, err = b.build(way)
        if exe is None:
            problems.append(f"{kind} {seed}: huz build fails ({way}): {err[:1500]}")
            continue
        got = run(exe, folder, b.name, tests)
        for i in range(tests):
            if got.get(i) != want[i] and i not in slow:
                bad.setdefault(i, []).append(way)
    for i in list(bad)[:o.show]:
        problems.append(Shrinker(g, b, i, bad[i], want, o).report())
    if len(bad) > o.show:
        problems.append(f"{kind} {seed}: {len(bad)} tests differ: " + ", ".join(map(str, sorted(bad)[:40])))
    return problems, messages, sum(1 for w in want.values() if w and w[1])


# ---------------------------------------------------------------- making a difference small
def statements(sts):  # every (list, index) of a statement that can be left out, outer ones first
    for i, st in enumerate(sts):
        if st.why != "step":
            yield sts, i
        if not st.off:
            for p in st.parts:
                if p.body and not p.off:
                    yield from statements(p.body)


def expressions(kids):
    for i, (k, p) in enumerate(kids):
        yield kids, i
        yield from expressions(k.kids)


class Shrinker:
    """Makes the program around a test that differs as small as it gets in o.time seconds."""

    def __init__(self, g, b, i, ways, want, o):
        self.g, self.i, self.ways, self.o = g, i, ways, o
        self.b = Bench(o, b.folder, f"small{i}.huz")
        self.end, self.seen, self.last = time.time() + o.time, {}, None
        self.tests = [i]
        if self.differs() or not o.time:
            return
        self.tests = [t for t in range(i) if want[t] and not want[t][1]] + [i]  # it depends on what ran before
        if not self.differs():
            self.tests = None

    def late(self):
        return time.time() > self.end

    def differs(self):
        try:
            hz, py, _ = gen.source(self.g, self.tests)
        except TypeError:
            return None  # a plain value where only a place can be
        if hz not in self.seen:
            self.seen[hz] = r = self.compare(hz, py)
            if r:
                self.last = (hz, *r)
        return self.seen[hz]

    def compare(self, hz, py):
        self.b.write(hz)
        if self.b.refused():
            return None
        try:
            want = gen.expect(self.g, py, self.tests, 3)
        except Exception:
            return None  # what is left makes no sense to the model
        if any(want[t] is None or want[t][1] for t in self.tests if t != self.i) or want[self.i] is None:
            return None
        want = want[self.i]
        exe, err = self.b.build(self.ways[0])
        if exe is None:
            return None
        code, out, err = sh([os.path.join(self.b.folder, exe)], self.b.folder, timeout=5, cpu=1, output=1)
        done, stop = outcome(code, out, err, self.b.name)
        got = (dict(done).get(self.i), stop)
        return (want, got) if got != want else None

    def report(self):
        if self.tests is None or not self.last:
            return f"{self.g.kind} {self.g.seed}, test {self.i} differs only in the whole program: {', '.join(self.ways)}"
        while not self.late():
            before = self.last
            self.drop_tests()
            self.drop_statements()
            self.unwrap()
            self.simplify()
            if self.last is before:
                break
        hz, want, got = self.last
        if self.o.keep:
            with open(os.path.join(self.o.keep, f"{self.g.kind}{self.g.seed}-{self.i}.huz"), "w") as f:
                f.write(hz)
        return (f"{self.g.kind} {self.g.seed}, test {self.i}: {', '.join(self.ways)}\n" + "".join("    " + x + "\n" for x in hz.split("\n"))
                + f"  must print  {show(want)}\n  but prints  {show(got)}")

    def fns(self):
        ts = [self.g.tests[i] for i in self.tests]
        return gen.needed(self.g, ts) + ts

    def drop_tests(self):
        size = len(self.tests) // 2
        while size and not self.late():
            for k in range(len(self.tests) - 1 - size, -1, -size):
                keep = self.tests
                self.tests = keep[:max(k, 0)] + keep[k + size:]
                if not self.differs():
                    self.tests = keep
            size = min(size // 2, len(self.tests) - 1)

    def drop_statements(self):
        size = None
        while not self.late():
            todo = [x for f in self.fns() for x in statements(f.body) if x[0][x[1]].off < 1 + bool(x[0][x[1]].spare)]
            size = min(size, len(todo)) if size else len(todo)
            for k in range(len(todo) - size, -size, -size):
                some = [sts[j] for sts, j in todo[max(k, 0):k + size]]
                keep = [st.off for st in some]
                for off in (2, 1):
                    for st, was in zip(some, keep):
                        st.off = max(was, off if st.spare else 2)
                    if self.late() or [st.off for st in some] == keep or self.differs():
                        break
                else:
                    for st, was in zip(some, keep):
                        st.off = was
                if self.late():
                    for st, was in zip(some, keep):
                        st.off = was
                    return
            if size <= 1:
                return
            size //= 2

    def unwrap(self):
        """Blocks in place of the statement around them; without single arms."""
        for f in self.fns():
            for sts, k in list(statements(f.body)):
                if k >= len(sts) or sts[k].off or self.late():
                    continue
                st = sts[k]
                for p in [p for p in st.parts if p.body and not p.off]:
                    keep = sts[:]
                    sts[k:k + 1] = p.body
                    if self.differs():
                        break
                    sts[:] = keep
                    p.off = True
                    if not self.differs():
                        p.off = False

    def simplify(self):
        """Parts of expressions, or plain values, in place of them."""
        for f in self.fns():
            for sts, k in list(statements(f.body)):
                if k >= len(sts) or sts[k].off:
                    continue
                for p in sts[k].parts:
                    for kids, j in list(expressions(p.kids)):
                        if self.late():
                            return
                        if j < len(kids):
                            self.replace(kids, j)

    def replace(self, kids, j):
        old, prec = kids[j]
        parts = [q for q, _ in old.kids if q.t is old.t][:4]
        for new in parts + (plain(self.g, old) if old.kids or old.root else []):
            kids[j] = (new, prec)
            if self.differs():
                return self.replace(kids, j) if new in parts else None
        kids[j] = (old, prec)


def plain(g, e):
    k = e.t.k if e.t else ""
    vs = {"int": [0, 1, 2], "bool": [False, True], "float": [0.0, 1.0], "str": ["", "a"]}.get(k)
    return [g.lit(e.t, v) for v in vs] if vs else [g.basic(e.t, True)] if k else []


def show(r):
    if r is None or r[0] is None:
        return "nothing" + (f" and ends with {r[1]}" if r else "")
    return repr(r[0])[:600] + (f" and stops: {r[1][0]} (line {r[1][1]})" if r[1] else "")


def main():
    ap = argparse.ArgumentParser(usage=__doc__)
    ap.add_argument("--compiler", default=os.path.join(ROOT, "build", "huz"))
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--count", type=int, default=1200, help="how many functions")
    ap.add_argument("--size", type=int, default=200, help="functions in a file; a fifth of that for maps, whose functions are long")
    ap.add_argument("--only", choices=KINDS, help="one kind of programs; without it, a mix of most of them")
    ap.add_argument("-j", type=int, default=3)
    ap.add_argument("--ways", default="0123h" if platform.machine() in ("x86_64", "AMD64", "arm64", "aarch64") else "0123", help="digits, then letters: which ways of WAYS above")
    ap.add_argument("--show", type=int, default=2, help="how many differences of a file to make small")
    ap.add_argument("--time", type=int, default=60, help="seconds for making one difference small")
    ap.add_argument("--keep", help="a folder for the small programs")
    ap.add_argument("--refused", action="store_true", help="show the statements that the compiler refused")
    o = ap.parse_args()
    o.compiler = os.path.abspath(o.compiler)
    o.ways = [list(WAYS)[int(c, 36)] for c in o.ways]
    if o.keep:
        o.keep = os.path.abspath(o.keep)
        os.makedirs(o.keep, exist_ok=True)
    jobs, left = [], o.count
    while left > 0:
        i = len(jobs)
        kind = o.only or ("pairs" if i % 16 == 13 else "twins" if i % 16 == 5 else "maps" if i % 4 == 3 else "ranges" if i % 4 == 1 else "bytes" if i % 16 == 12 else "lists" if i % 8 == 4 else "links" if i % 8 == 6 else "jumps" if i % 8 == 2 else "calls" if i % 16 == 8 else "picks" if i % 16 == 0 and i else "mixed")
        n = min(left, max(1, o.size // 5) if kind == "maps" else o.size)
        jobs.append((kind, o.seed + i, n, o))
        left -= n
    o.tmp = tempfile.mkdtemp(prefix="huz-random-")
    t0, bad, refused, stops = time.time(), 0, {}, 0
    try:
        with multiprocessing.Pool(min(o.j, len(jobs))) as pool:
            for seed, problems, messages, stopped in pool.imap_unordered(one_file, jobs):
                for p in problems:
                    bad += 1
                    print(p, flush=True)
                stops += stopped
                for text, src, n, hz in messages:
                    refused.setdefault(re.sub(r"\b[a-z]+\d+\b", "NAME", text), []).append((seed, n, src))
    finally:
        shutil.rmtree(o.tmp, ignore_errors=True)
    n = sum(len(v) for v in refused.values())
    if o.refused:
        for text, places in sorted(refused.items(), key=lambda kv: -len(kv[1])):
            print(f"{len(places):4} x {text}")
            for seed, line, src in places[:4]:
                print(f"         {seed} line {line}: {src[:200]}")
    print(f"random: {sum(j[2] for j in jobs)} functions from seed {o.seed} compared in {len(o.ways)} ways, {stops} of them stop with an error, "
          f"{bad} differences, {n} statements refused, {time.time() - t0:.1f} s")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
