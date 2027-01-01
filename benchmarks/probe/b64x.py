#!/usr/bin/env python3
"""Times benchmarks/probe/b64x.c: a base64 encoder as a plain loop and on vectors (b64x.ll), on Intel and AMD."""
import os, pathlib, platform, subprocess, sys

HERE, WIN = pathlib.Path(__file__).resolve().parent, os.name == "nt"
if platform.machine() not in ("x86_64", "AMD64"):
    sys.exit(0)
os.makedirs("t", exist_ok=True)
out = pathlib.Path("t").resolve() / ("b64x.exe" if WIN else "b64x")
target = ["-target", "x86_64-w64-windows-gnu"] if WIN else []
subprocess.run(["clang", *target, "-O3", "-march=native", "-Wno-override-module", HERE / "b64x.c", HERE / "b64x.ll", "-o", out], check=True)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")] or [cpu])[0]
print("RESULT", cpu)
for _ in range(3):
    print(subprocess.run([out], capture_output=True, text=True, check=True).stdout, end="")
