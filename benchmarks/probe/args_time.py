#!/usr/bin/env python3
"""Times the benchmark programs (PROGRAMS, or all) built by huz with loops placed at other addresses, and by clang
from C. Needs a compiler that reads HUZ_LLVM_ARGS (last branch in REFS)."""
import os, pathlib, platform, random, statistics, subprocess, sys, time

EXE = ".exe" if os.name == "nt" else ""
X86 = platform.machine() in ("x86_64", "AMD64")
root = (pathlib.Path.cwd().parent / f"huz-{os.environ['REFS'].split()[-1]}").resolve()
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")] or [cpu])[0]
print("RESULT", cpu, platform.system(), flush=True)
WAYS = {
    "huz": None,
    "inner32": "-mllvm -x86-experimental-pref-innermost-loop-alignment=5",
    "inner64": "-mllvm -x86-experimental-pref-innermost-loop-alignment=6",
    "loops32": "-mllvm -align-loops=32",
    "loops64": "-mllvm -align-loops=64",
}
names = [p for p in os.environ.get("PROGRAMS", "").split() if p != "all"] or sorted(p.name for p in (root / "benchmarks" / "programs").iterdir() if p.is_dir())
rounds = int(os.environ.get("ROUNDS") or 9)
for name in names:
    prog = root / "benchmarks" / "programs" / name
    bins = {}
    out = tmp / f"{name}-c{EXE}"
    if subprocess.run(["clang", "-O3", "-march=native" if X86 else "-mcpu=native", prog / f"{name}.c", "-o", out, "-lm"] if os.name != "nt" else
                      ["clang", "-O3", "-march=native", prog / f"{name}.c", "-o", out], capture_output=True).returncode == 0: bins["C"] = out
    for way, args in WAYS.items():
        out = tmp / f"{name}-{way}{EXE}"
        e = {**os.environ, "HUZ_CACHE": ""}
        if args: e["HUZ_LLVM_ARGS"] = args
        if subprocess.run([root / "build" / ("huz" + EXE), "build", "-O", prog / f"{name}.huz", "-o", out], capture_output=True, env=e).returncode == 0: bins[way] = out
    t = {k: [] for k in bins}
    for r in range(rounds + 1):
        for k in random.sample(list(bins), len(bins)):
            a = time.perf_counter()
            subprocess.run([bins[k]], capture_output=True, cwd=prog)
            if r: t[k].append((time.perf_counter() - a) * 1e3)
    base = statistics.median(t["huz"])
    print(f"RESULT {name}:", "  ".join(f"{k} {statistics.median(v):.1f}" + ("" if k in ("C", "huz") else f" ({(statistics.median(v) / base - 1) * 100:+.1f}%)") for k, v in t.items()), flush=True)
