#!/usr/bin/env python3
"""The dijkstra benchmark in C with three ways to choose the smaller child in the heap: with a jump (as the benchmark
has it), without one, and without one where the compiler is told that the choice cannot be foreseen."""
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
c = (root / "benchmarks" / "programs" / "dijkstra" / "dijkstra.c").read_text()
old = "    if (down + 1 < count && heap[down + 1] < heap[down]) down++;\n"
assert old in c
two = "    int64_t two = down + 1 < count ? down + 1 : down;\n"
sources = {
    "jump": c,
    "no jump": c.replace(old, two + "    down = heap[two] < heap[down] ? two : down;\n"),
    "no jump, told": c.replace(old, two + "    down = __builtin_unpredictable(heap[two] < heap[down]) ? two : down;\n"),
}
bins = {}
for k, text in sources.items():
    src, out = tmp / f"d{len(bins)}.c", tmp / f"d{len(bins)}{EXE}"
    src.write_text(text)
    subprocess.run(["clang", "-O3", "-march=native" if X86 else "-mcpu=native", src, "-o", out], check=True)
    bins[k] = out
out = tmp / f"huz{EXE}"
subprocess.run([root / "build" / ("huz" + EXE), "build", "-O", root / "benchmarks" / "programs" / "dijkstra" / "dijkstra.huz", "-o", out], check=True, env={**os.environ, "HUZ_CACHE": ""})
bins["huz"] = out
t = {k: [] for k in bins}
for i in range(21):
    for k in random.sample(list(bins), len(bins)):
        a = time.perf_counter()
        subprocess.run([bins[k]], capture_output=True)
        if i: t[k].append((time.perf_counter() - a) * 1e3)
print("RESULT " + "  ".join(f"{k} {statistics.median(v):.1f} (best {min(v):.1f})" for k, v in t.items()), flush=True)
