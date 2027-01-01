#!/usr/bin/env python3
"""Checks the rule that lines up writes (src/llvm_lines.h): every branch in REFS against the tests of the last one."""
import os, pathlib, platform, re, subprocess, sys

HERE, WIN = pathlib.Path(__file__).resolve().parent, os.name == "nt"
refs = os.environ["REFS"].split()
exe = ".exe" if WIN else ""
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)


def root(ref): return (pathlib.Path.cwd().parent / f"huz-{ref}").resolve()
def huz(ref): return root(ref) / "build" / ("huz" + exe)


def sh(cmd, cwd=None, timeout=1500, **env):
    try:
        r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, env={**os.environ, **env}, cwd=cwd, timeout=timeout)
        return r.returncode, (r.stdout + r.stderr).strip()
    except subprocess.TimeoutExpired:
        return -1, "timeout"


def tail(text, n=3): return " | ".join(l[:260] for l in text.splitlines()[-n:])


last = root(refs[-1])
print("RESULT", platform.processor() or platform.machine(), flush=True)
want = (last / "tests" / "lang" / "long_fills.out").read_text().split()
for ref in refs:
    out = tmp / (f"fills-{ref}" + exe)
    code, text = sh([huz(ref), "build", "-O", last / "tests" / "lang" / "long_fills.huz", "-o", out], HUZ_CACHE="")
    got = sh([out])[1].split() if code == 0 else [text[-200:]]
    bad = [f"{i}: {g} not {w}" for i, (g, w) in enumerate(zip(got, want)) if g != w]
    print("RESULT long_fills", ref, "same" if got == want else f"DIFFERENT in {len(bad)} numbers, first {bad[:2]}", flush=True)
for name in ("sums.huz",):
    a = tmp / ("sums-n" + exe); b = tmp / ("sums-o" + exe)
    sh([huz(refs[-1]), "build", HERE / name, "-o", a], HUZ_CACHE=""); sh([huz(refs[-1]), "build", "-O", HERE / name, "-o", b], HUZ_CACHE="")
    print("RESULT sums", refs[-1], "same" if sh([a])[1] == sh([b])[1] and sh([a])[0] == 0 else "DIFFERENT", tail(sh([b])[1], 1), flush=True)
code, out = sh([sys.executable, "tests/run.py", "--compiler", huz(refs[-1]), "--backend", "llvm", "byte_tables", "long_fills"], cwd=last)
print("RESULT tests", code, tail(out), flush=True)
if WIN: sys.exit(0)
code, out = sh([sys.executable, "tests/random/run.py", "--compiler", huz(refs[-1]), "--seed", "777", "--count", "1200", "-j", "4"], cwd=last)
print("RESULT random", code, tail(out, 2), flush=True)
code, out = sh([sys.executable, "tests/random/run.py", "--compiler", huz(refs[-1]), "--seed", "778", "--count", "900", "--only", "bytes", "--size", "30", "-j", "4"], cwd=last)
print("RESULT random bytes", code, tail(out, 2), flush=True)
# The mistake back in: do the random programs see it now?
p = last / "src" / "llvm_lines.h"
s = p.read_text()
assert s.count(" || !line_again(L)) return false;") == 1
p.write_text(s.replace(" || !line_again(L)) return false;", ") return false;"))
code, out = sh(["make", "-s", "-C", last, "-j4"])
print("RESULT rebuild", code, tail(out, 2), flush=True)
code, out = sh([sys.executable, "tests/random/run.py", "--compiler", huz(refs[-1]), "--seed", "777", "--count", "1200", "-j", "4", "--ways", "2h"], cwd=last)
print("RESULT random with the mistake", code, tail(out, 1), flush=True)
