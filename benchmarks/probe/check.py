#!/usr/bin/env python3
"""Runs the tests of each branch in REFS with its own compiler: the language tests, and random programs where the
random runner works (not on Windows)."""
import os, pathlib, platform, subprocess, sys

EXE = ".exe" if os.name == "nt" else ""
print("RESULT", platform.processor() or platform.machine(), platform.system(), flush=True)
for ref in os.environ["REFS"].split():
    root = (pathlib.Path.cwd().parent / f"huz-{ref}").resolve()
    huz = str(root / "build" / ("huz" + EXE))

    def run(name, *args, env=None):
        p = subprocess.run([sys.executable, *args], cwd=root, capture_output=True, text=True, env={**os.environ, **(env or {})})
        last = (p.stdout.strip().splitlines() or ["(nothing)"])[-1]
        print(f"RESULT {ref} {name}: exit {p.returncode}: {last[:150]}", flush=True)
        if p.returncode:
            for line in (p.stdout + p.stderr).splitlines()[-30:]:
                print("     |", line[:200], flush=True)

    run("tests", "tests/run.py", "--compiler", huz, "--backend", "both", "-j", "4")
    run("tests, every self-call cut", "tests/run.py", "--compiler", huz, "--backend", "llvm", "-j", "4", env={"HUZ_NO": "unroll", "HUZ_LLVM_ENDS": "1"})
    if os.name != "nt":
        ways = "".join(sorted(set("0123h") | ({"i"} if "HUZ_LLVM_ENDS" in (root / "tests/random/run.py").read_text() else set())))
        run("random", "tests/random/run.py", "--compiler", huz, "--seed", "8100", "--count", "900", "--size", "12", "-j", "4", "--ways", ways)
        run("random calls", "tests/random/run.py", "--compiler", huz, "--seed", "8200", "--count", "600", "--size", "12", "-j", "4", "--ways", "2f" + ways[-1], "--only", "calls")
        run("random bytes", "tests/random/run.py", "--compiler", huz, "--seed", "8300", "--count", "400", "--size", "12", "-j", "4", "--ways", "23h", "--only", "bytes")
