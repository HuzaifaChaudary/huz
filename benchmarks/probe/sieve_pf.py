#!/usr/bin/env python3
"""The sieve benchmark in C, as it is and with an early ask for the memory of a write some rounds ahead (only where the
step is 64 bytes or more; for writing or for reading), and huz (last branch in REFS) as it is."""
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
c = (root / "benchmarks" / "programs" / "sieve" / "sieve.c").read_text()
old = "      for (uint64_t j = i * i; j <= n; j += i) composite[j] = 1;\n"
assert old in c
sources = {"C": c}
for k, w in ((4, 1), (8, 1), (16, 1), (32, 1), (8, 0), (16, 0)):
    new = f"      if (i < 64) {{\n  {old}      }} else\n        for (uint64_t j = i * i; j <= n; j += i) {{ __builtin_prefetch(composite + j + {k} * i, {w}, 3); composite[j] = 1; }}\n"
    sources[f"{k}{'w' if w else 'r'}"] = c.replace(old, new)
bins, said = {}, {}
for k, text in sources.items():
    src, out = tmp / f"s{len(bins)}.c", tmp / f"s{len(bins)}{EXE}"
    src.write_text(text)
    subprocess.run(["clang", "-O3", "-march=native" if X86 else "-mcpu=native", src, "-o", out], check=True)
    bins[k] = out
out = tmp / f"huz{EXE}"
subprocess.run([root / "build" / ("huz" + EXE), "build", "-O", root / "benchmarks" / "programs" / "sieve" / "sieve.huz", "-o", out], check=True, env={**os.environ, "HUZ_CACHE": ""})
bins["huz"] = out
t = {k: [] for k in bins}
for i in range(16):
    for k in random.sample(list(bins), len(bins)):
        s = time.perf_counter()
        said[k] = subprocess.run([bins[k]], capture_output=True, text=True).stdout.split()
        if i: t[k].append((time.perf_counter() - s) * 1e3)
same = len({tuple(v[-4:]) for v in said.values()}) == 1
m = {k: statistics.median(v) for k, v in t.items()}
print("RESULT sieve ms: " + " | ".join(f"{k} {m[k]:.0f}" + ("" if k == "C" else f" ({m[k] / m['C']:.2f})") for k in bins) + f" | answers {'equal' if same else 'DIFFER'}", flush=True)
