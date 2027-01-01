#!/usr/bin/env python3
"""The sieve benchmark built by huz (last branch in REFS, which reads HUZ_FAR_ROUNDS, HUZ_FAR_BYTES and HUZ_FAR_WRITE)
with several settings of the rule for far steps: how many rounds ahead it asks, from which step in bytes on, and
whether it asks for reading (r) or for writing (w). And without the rule, and C."""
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
prog = root / "benchmarks" / "programs" / "sieve"
bins, said = {}, {}
out = tmp / f"c{EXE}"
subprocess.run(["clang", "-O3", "-march=native" if X86 else "-mcpu=native", prog / "sieve.c", "-o", out], check=True)
bins["C"] = out
ways = [("96/128r", {}), ("off", {"HUZ_NO": "ahead"})]
for rounds, size, w in ((96, 128, 1), (16, 128, 1), (16, 64, 1), (32, 64, 1), (96, 64, 1), (8, 64, 1), (16, 64, 0), (32, 64, 0)):
    ways.append((f"{rounds}/{size}{'w' if w else 'r'}", {"HUZ_FAR_ROUNDS": str(rounds), "HUZ_FAR_BYTES": str(size), **({"HUZ_FAR_WRITE": "1"} if w else {})}))
for name, env in ways:
    out = tmp / f"h{len(bins)}{EXE}"
    subprocess.run([root / "build" / ("huz" + EXE), "build", "-O", prog / "sieve.huz", "-o", out], check=True, env={**os.environ, "HUZ_CACHE": "", **env})
    bins[name] = out
t = {k: [] for k in bins}
for i in range(16):
    for k in random.sample(list(bins), len(bins)):
        s = time.perf_counter()
        said[k] = subprocess.run([bins[k]], capture_output=True, text=True).stdout.split()
        if i: t[k].append((time.perf_counter() - s) * 1e3)
same = len({tuple(v[-4:]) for v in said.values()}) == 1
m = {k: statistics.median(v) for k, v in t.items()}
base = m["96/128r"]
print(f"RESULT sieve: C {m['C']:.0f} ms, huz now {base:.0f} | " + " | ".join(f"{k} {m[k] / base:.2f}" for k in bins if k not in ("C", "96/128r")) + f" | answers {'equal' if same else 'DIFFER'}", flush=True)
