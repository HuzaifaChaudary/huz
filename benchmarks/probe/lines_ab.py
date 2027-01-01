#!/usr/bin/env python3
"""Times PROGRAMS (with commas; default lu, jacobi, knapsack) many times in turn: built by huz (last branch in REFS) as it
is, without the rule `lines`, and by clang from C. Prints the median, the best and the quarter marks of each."""
import os, pathlib, platform, random, statistics, subprocess, sys, time

EXE = ".exe" if os.name == "nt" else ""
X86 = platform.machine() in ("x86_64", "AMD64")
root = (pathlib.Path.cwd().parent / f"huz-{os.environ['REFS'].split()[-1]}").resolve()
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name") or l.startswith("CPU part")] or [cpu])[0]
if sys.platform == "darwin":
    cpu = subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True).stdout.strip()
print("RESULT", cpu, platform.system(), flush=True)
names = [p for p in os.environ.get("PROGRAMS", "").replace(",", " ").split() if p != "all"] or ["lu", "jacobi", "knapsack"]
for name in names:
    prog, bins = root / "benchmarks" / "programs" / name, {}
    out = tmp / f"{name}-c{EXE}"
    subprocess.run(["clang", "-O3", "-march=native" if X86 else "-mcpu=native", prog / f"{name}.c", "-o", out] + ["-lm"] * (os.name != "nt"), check=True)
    bins["C"] = out
    for way, no in (("huz", ""), ("no lines", "lines")):
        out = tmp / f"{name}-{len(bins)}{EXE}"
        subprocess.run([root / "build" / ("huz" + EXE), "build", "-O", prog / f"{name}.huz", "-o", out], check=True, env={**os.environ, "HUZ_CACHE": "", "HUZ_NO": no})
        bins[way] = out
    t = {k: [] for k in bins}
    for i in range(41):
        for k in random.sample(list(bins), len(bins)):
            a = time.perf_counter()
            subprocess.run([bins[k]], capture_output=True)
            if i: t[k].append((time.perf_counter() - a) * 1e3)
    def row(v):
        q = statistics.quantiles(v, n=4)
        return f"{statistics.median(v):.1f} (best {min(v):.1f}, quarters {q[0]:.1f} {q[2]:.1f})"
    wins = sum(a < b for a, b in zip(t["huz"], t["no lines"]))
    print(f"RESULT {name}: " + "  ".join(f"{k} {row(v)}" for k, v in t.items()) + f"  | huz before no lines in {wins} of 40 rounds", flush=True)
