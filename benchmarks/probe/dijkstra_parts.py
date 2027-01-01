#!/usr/bin/env python3
"""Times the three parts of the dijkstra benchmark (filling the lists, the search, the sum), huz against C, and the
whole programs."""
import os, pathlib, platform, statistics, subprocess, sys, time

HERE, EXE = pathlib.Path(__file__).resolve().parent, ".exe" if os.name == "nt" else ""
X86 = platform.machine() in ("x86_64", "AMD64")
root = (pathlib.Path.cwd().parent / f"huz-{os.environ['REFS'].split()[-1]}").resolve()
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")] or [cpu])[0]
if sys.platform == "darwin":
    cpu = subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True).stdout.strip()
print("RESULT", cpu, platform.system(), flush=True)
bins = {"huz": tmp / f"d-huz{EXE}", "C": tmp / f"d-c{EXE}"}
subprocess.run([root / "build" / ("huz" + EXE), "build", "-O", HERE / "dijkstra_t.huz", "-o", bins["huz"]], check=True, env={**os.environ, "HUZ_CACHE": ""})
subprocess.run(["clang", "-O3", "-march=native" if X86 else "-mcpu=native", HERE / "dijkstra_t.c", "-o", bins["C"]], check=True)
parts, whole = {k: [] for k in bins}, {k: [] for k in bins}
for r in range(15):
    for k in bins:
        a = time.perf_counter()
        out = subprocess.run([bins[k]], capture_output=True, text=True).stdout
        whole[k].append((time.perf_counter() - a) * 1e3)
        parts[k].append([int(x) / 1000 for x in out.split("parts ")[1].split()[:3]])
for k in bins:
    med = [statistics.median(p[i] for p in parts[k]) for i in range(3)]
    print(f"RESULT {k}: whole {statistics.median(whole[k]):.1f} ms; lists {med[0]:.1f}, search {med[1]:.1f}, sum {med[2]:.2f}; rest {statistics.median(whole[k]) - sum(med):.1f}", flush=True)
