#!/usr/bin/env python3
"""Times the shapes of benchmarks/probe/queens_var.c, and queens built by huz (last branch in REFS)."""
import os, pathlib, platform, random, statistics, subprocess, sys, time

HERE, EXE = pathlib.Path(__file__).resolve().parent, ".exe" if os.name == "nt" else ""
X86 = platform.machine() in ("x86_64", "AMD64")
refs = os.environ["REFS"].split()
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")] or [cpu])[0]
    parts = sorted({l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("CPU part")})
    cpu += " part " + ",".join(parts) if parts else ""
if sys.platform == "darwin":
    cpu = subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True).stdout.strip()
print("RESULT", cpu, flush=True)
bins = {}
for v in range(7):
    bins[f"c{v}"] = tmp / f"q{v}{EXE}"
    subprocess.run(["clang", "-O3", "-march=native" if X86 else "-mcpu=native", f"-DV={v}", HERE / "queens_var.c", "-o", bins[f"c{v}"]], check=True)
for ref in refs:
    root = (pathlib.Path.cwd().parent / f"huz-{ref}").resolve()
    source = root / "benchmarks" / "programs" / "queens" / "queens.huz"
    for tag, env in ((ref, {}), (ref + "-ends", {"HUZ_NO": "ends"})):
        if tag.endswith("-ends") and ref != refs[0]: continue
        bins[tag] = tmp / f"{tag}{EXE}"
        subprocess.run([root / "build" / ("huz" + EXE), "build", "-O", source, "-o", bins[tag]], check=True, env={**os.environ, "HUZ_CACHE": "", **env})
t = {k: [] for k in bins}
for r in range(int(os.environ.get("ROUNDS") or 7) + 1):
    for k in random.sample(list(bins), len(bins)):
        a = time.perf_counter()
        p = subprocess.run([bins[k]], capture_output=True)
        a = (time.perf_counter() - a) * 1e3
        if b"365596" not in p.stdout: print("RESULT wrong output:", k, p.stdout[:60], flush=True)
        if r: t[k].append(a)
print("RESULT", "  ".join(f"{k} {statistics.median(t[k]):.1f}" for k in bins), flush=True)
