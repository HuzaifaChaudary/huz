#!/usr/bin/env python3
"""Times a program that prints one letter: built by huz (first branch in REFS) in three ways, and by clang from C."""
import os, pathlib, platform, statistics, subprocess, sys, time

EXE = ".exe" if os.name == "nt" else ""
X86 = platform.machine() in ("x86_64", "AMD64")
root = (pathlib.Path.cwd().parent / f"huz-{os.environ['REFS'].split()[0]}").resolve()
huz = root / "build" / ("huz" + EXE)
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")] or [cpu])[0]
print("RESULT", cpu, platform.system(), flush=True)
(tmp / "e.huz").write_text('say "x"\n')
(tmp / "e.c").write_text('#include <stdio.h>\nint main(void) { puts("x"); }\n')
bins = {"huz -O": tmp / f"e-o{EXE}", "huz": tmp / f"e-n{EXE}", "C": tmp / f"e-c{EXE}", "C static": tmp / f"e-s{EXE}"}
subprocess.run([huz, "build", "-O", tmp / "e.huz", "-o", bins["huz -O"]], check=True, env={**os.environ, "HUZ_CACHE": ""})
subprocess.run([huz, "build", tmp / "e.huz", "-o", bins["huz"]], check=True, env={**os.environ, "HUZ_CACHE": ""})
subprocess.run(["clang", "-O3", tmp / "e.c", "-o", bins["C"]], check=True)
if subprocess.run(["clang", "-O3", "-static", tmp / "e.c", "-o", bins["C static"]], capture_output=True).returncode: del bins["C static"]
t = {k: [] for k in bins}
for r in range(400):
    for k in bins:
        a = time.perf_counter()
        subprocess.run([bins[k]], stdout=subprocess.DEVNULL)
        t[k].append((time.perf_counter() - a) * 1e3)
print("RESULT ms, best and median:", "  ".join(f"{k} {min(v):.3f} {statistics.median(v):.3f}" for k, v in t.items()), flush=True)
print("RESULT bytes:", "  ".join(f"{k} {os.path.getsize(b)}" for k, b in bins.items()), flush=True)
