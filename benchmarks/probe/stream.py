#!/usr/bin/env python3
"""Times benchmarks/probe/stream.c in its three modes for three sizes of plate: python3 benchmarks/probe/stream.py"""
import os, pathlib, platform, random, statistics, subprocess, sys, time

HERE, EXE = pathlib.Path(__file__).resolve().parent, ".exe" if os.name == "nt" else ""
if platform.machine() not in ("x86_64", "AMD64"):
    sys.exit(0)
SIZES, MODES, ROUNDS = {300: 3200, 600: 800, 1200: 200, 2400: 50}, (0, 1, 2), 9
os.makedirs("t", exist_ok=True)
bins, said = {}, {}
for side, steps in SIZES.items():
    for mode in MODES:
        out = pathlib.Path("t").resolve() / f"stream-{side}-{mode}{EXE}"
        flags = [f"-DMODE={mode}", f"-DSIDE={side}", f"-DSTEPS={steps}"]
        subprocess.run(["clang", "-O3", "-march=native", *flags, HERE / "stream.c", "-o", out], check=True)
        bins[side, mode] = out
t = {b: [] for b in bins}
for r in range(ROUNDS + 1):
    for b in random.sample(list(bins), len(bins)):
        a = time.perf_counter()
        p = subprocess.run([bins[b]], capture_output=True, check=True)
        a = (time.perf_counter() - a) * 1e3
        if said.setdefault(b[0], p.stdout) != p.stdout:
            sys.exit(f"the modes disagree: {b} {p.stdout!r} {said[b[0]]!r}")
        if r:
            t[b].append(a)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")] or [cpu])[0]
print("RESULT", cpu)
print("RESULT %-11s" % "side", *("%9s" % f"mode{m}" for m in MODES))
for side in SIZES:
    print("RESULT %-11d" % side, *("%9.1f" % statistics.median(t[side, m]) for m in MODES))
