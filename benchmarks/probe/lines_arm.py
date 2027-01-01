#!/usr/bin/env python3
"""Times PROGRAMS built by each branch in REFS, and by the last one with the rule `lines` off and with other sizes
of a line and other limits, against C. Prints medians and best times in ms."""
import os, pathlib, platform, random, statistics, subprocess, sys, time

EXE = ".exe" if os.name == "nt" else ""
X86 = platform.machine() in ("x86_64", "AMD64")
refs = os.environ["REFS"].split()
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    info = open("/proc/cpuinfo").read().splitlines()
    cpu = ([l.split(":")[1].strip() for l in info if l.startswith("model name")] or [cpu])[0]
    parts = sorted({l.split(":")[1].strip() for l in info if l.startswith("CPU part")})
    cpu += " part " + ",".join(parts) if parts else ""
if sys.platform == "darwin":
    cpu = subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True).stdout.strip()
print("RESULT", cpu, flush=True)
last = refs[-1]
ways = [(r, r, {}) for r in refs] + [("off", last, {"HUZ_NO": "lines"})]
ways += [(f"line{n}", last, {"HUZ_LLVM_LINE": str(n)}) for n in ((16, 32) if X86 else (32, 64))]
ways += [(f"least{n}", last, {"HUZ_LLVM_LINES": str(n)}) for n in (1536, 24576)]
for p in os.environ["PROGRAMS"].split(","):
    bins = {}
    for name, ref, env in ways:
        root = (pathlib.Path.cwd().parent / f"huz-{ref}").resolve()
        source = root / "benchmarks" / "programs" / p
        if not (source / f"{p}.huz").exists(): source = pathlib.Path("benchmarks/programs").resolve() / p
        bins[name] = tmp / f"{p}-{name}{EXE}"
        subprocess.run([root / "build" / ("huz" + EXE), "build", "-O", f"{p}.huz", "-o", bins[name]], check=True, cwd=source,
                       env={**os.environ, "HUZ_CACHE": "", **env})
    bins["C"] = tmp / f"{p}-C{EXE}"
    subprocess.run(["clang", "-O3", "-march=native" if X86 else "-mcpu=native", f"{p}.c", "-o", bins["C"]] + ["-lm"] * (os.name != "nt"),
                   check=True, cwd=source)
    t = {k: [] for k in bins}
    for r in range(int(os.environ.get("ROUNDS") or 7) + 1):
        for k in random.sample(list(bins), len(bins)):
            a = time.perf_counter()
            subprocess.run([bins[k]], capture_output=True, cwd=source)
            if r: t[k].append((time.perf_counter() - a) * 1e3)
    print(f"RESULT {p}:", " ".join(f"{k} {statistics.median(v):.1f}/{min(v):.1f}" for k, v in t.items()), flush=True)
