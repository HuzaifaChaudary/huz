#!/usr/bin/env python3
"""Times some programs built by several builds of huz and by C, all in one go on one machine.

usage: python3 benchmarks/variants.py ROUNDS PROGRAM,... LABEL=PATH-OF-HUZ...
"""
import os, pathlib, platform, random, statistics, subprocess, sys, time

HERE, EXE = pathlib.Path(__file__).resolve().parent, ".exe" if os.name == "nt" else ""
X86 = platform.machine() in ("x86_64", "AMD64")
rounds, names = int(sys.argv[1]), sys.argv[2].split(",")
huz = dict(a.split("=", 1) for a in sys.argv[3:])
if names == ["all"]:
    names = sorted(p.name for p in (HERE / "programs").iterdir() if p.is_dir())
os.makedirs("t", exist_ok=True)
bins = {}
for n in names:
    source = HERE / "programs" / n
    for k, h in huz.items():
        out = pathlib.Path("t").resolve() / f"{n}-{k}{EXE}"
        subprocess.run([h, "build", "-O", source / f"{n}.huz", "-o", out], check=True, env={**os.environ, "HUZ_CACHE": ""})
        bins[n, k] = out
    out = pathlib.Path("t").resolve() / f"{n}-C{EXE}"
    subprocess.run(["clang", "-O3", "-march=native" if X86 else "-mcpu=native", source / f"{n}.c", "-o", out] + ["-lm"] * (os.name != "nt"), check=True)
    bins[n, "C"] = out
t = {b: [] for b in bins}
for r in range(rounds + 1):
    for b in random.sample(list(bins), len(bins)):
        a = time.perf_counter()
        p = subprocess.run([bins[b]], capture_output=True)
        a = (time.perf_counter() - a) * 1e3
        if p.stdout.replace(b"\r\n", b"\n") != (HERE / "programs" / b[0] / "expected.txt").read_bytes().replace(b"\r\n", b"\n"):
            sys.exit(f"wrong output: {b} exit {p.returncode} {p.stdout[:200]!r} {p.stderr[:300]!r}")
        if r:
            t[b].append(a)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")] or [cpu])[0]
if sys.platform == "darwin":
    cpu = subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True).stdout.strip()
ks = [*huz, "C"]
print("RESULT", cpu)
print("RESULT %-11s" % "", *("%9s" % k for k in ks))
for n in names:
    print("RESULT %-11s" % n, *("%9.1f" % statistics.median(t[n, k]) for k in ks))
print("RESULT best of the rounds")
for n in names:
    print("RESULT %-11s" % n, *("%9.1f" % min(t[n, k]) for k in ks))
