#!/usr/bin/env python3
"""Times the dijkstra benchmark in several shapes on one machine: C and huz as they are, with loops placed at other
addresses, C with its heap in local values, and both with their parts timed."""
import os, pathlib, platform, random, statistics, subprocess, sys, time

HERE, EXE = pathlib.Path(__file__).resolve().parent, ".exe" if os.name == "nt" else ""
X86 = platform.machine() in ("x86_64", "AMD64")
root = (pathlib.Path.cwd().parent / f"huz-{os.environ['REFS'].split()[-1]}").resolve()
prog = root / "benchmarks" / "programs" / "dijkstra"
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")] or [cpu])[0]
if sys.platform == "darwin":
    cpu = subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True).stdout.strip()
print("RESULT", cpu, platform.system(), flush=True)
NATIVE = "-march=native" if X86 else "-mcpu=native"
bins = {}


def c(name, source, *flags):
    out = tmp / f"c-{len(bins)}{EXE}"
    if subprocess.run(["clang", "-O3", NATIVE, *flags, source, "-o", out], capture_output=True).returncode == 0: bins[name] = out


def huz(name, source, args=None, **env):
    out = tmp / f"h-{len(bins)}{EXE}"
    e = {**os.environ, "HUZ_CACHE": "", **env}
    if args is not None: e["HUZ_LLVM_ARGS"] = args
    if subprocess.run([root / "build" / ("huz" + EXE), "build", "-O", source, "-o", out], capture_output=True, env=e).returncode == 0: bins[name] = out


c("C", prog / "dijkstra.c")
c("C loops32", prog / "dijkstra.c", "-falign-loops=32")
c("C loops64", prog / "dijkstra.c", "-falign-loops=64")
c("C funcs64", prog / "dijkstra.c", "-falign-functions=64")
c("C locals", HERE / "dijkstra_l.c")
c("C parts", HERE / "dijkstra_t.c")
huz("huz", prog / "dijkstra.huz")
huz("huz plain", prog / "dijkstra.huz", " ")
huz("huz loops32", prog / "dijkstra.huz", "-mllvm -align-loops=32")
huz("huz loops64", prog / "dijkstra.huz", "-mllvm -align-loops=64")
huz("huz all32", prog / "dijkstra.huz", "-mllvm -align-all-nofallthru-blocks=5")
huz("huz none", prog / "dijkstra.huz", HUZ_NO="all")
huz("huz parts", HERE / "dijkstra_t.huz")
t = {k: [] for k in bins}
for r in range(16):
    for k in random.sample(list(bins), len(bins)):
        a = time.perf_counter()
        subprocess.run([bins[k]], capture_output=True)
        if r: t[k].append((time.perf_counter() - a) * 1e3)
print("RESULT median (best):", "  ".join(f"{k} {statistics.median(v):.1f} ({min(v):.1f})" for k, v in t.items()), flush=True)
