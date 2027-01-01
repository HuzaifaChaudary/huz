#!/usr/bin/env python3
"""Times the benchmark programs (PROGRAMS with commas, or all) built by each branch in REFS, and by clang from C."""
import os, pathlib, platform, random, statistics, subprocess, sys, time

EXE = ".exe" if os.name == "nt" else ""
X86 = platform.machine() in ("x86_64", "AMD64")
refs = os.environ["REFS"].split()
roots = {r: (pathlib.Path.cwd().parent / f"huz-{r}").resolve() for r in refs}
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")] or [cpu])[0]
if sys.platform == "darwin":
    cpu = subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True).stdout.strip()
print("RESULT", cpu, platform.system(), flush=True)
first = roots[refs[0]] / "benchmarks" / "programs"
names = [p for p in os.environ.get("PROGRAMS", "").replace(",", " ").split() if p != "all"] or sorted(p.name for p in first.iterdir() if p.is_dir())
rounds = int(os.environ.get("ROUNDS") or 9)
for name in names:
    prog, bins = first / name, {}
    out = tmp / f"{name}-c{EXE}"
    if subprocess.run(["clang", "-O3", "-march=native" if X86 else "-mcpu=native", prog / f"{name}.c", "-o", out] + ["-lm"] * (os.name != "nt"), capture_output=True).returncode == 0:
        bins["C"] = out
    for r in refs:
        out = tmp / f"{name}-{r}{EXE}"
        if subprocess.run([roots[r] / "build" / ("huz" + EXE), "build", "-O", prog / f"{name}.huz", "-o", out], capture_output=True, env={**os.environ, "HUZ_CACHE": ""}).returncode == 0:
            bins[r] = out
    t = {k: [] for k in bins}
    for i in range(rounds + 1):
        for k in random.sample(list(bins), len(bins)):
            a = time.perf_counter()
            subprocess.run([bins[k]], capture_output=True)
            if i: t[k].append((time.perf_counter() - a) * 1e3)
    base = statistics.median(t[refs[0]])
    print(f"RESULT {name}:", "  ".join(f"{k} {statistics.median(v):.1f}" + ("" if k in ("C", refs[0]) else f" ({(statistics.median(v) / base - 1) * 100:+.1f}%)") for k, v in t.items()), flush=True)
