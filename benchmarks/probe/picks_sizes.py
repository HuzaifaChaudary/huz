#!/usr/bin/env python3
"""A heapsort of random numbers for several sizes of the list, built by huz (last branch in REFS) without the rule
`picks` and with it, where a list counts as long from 1, 2 or 4 MB on, or never (all): the time without the rule,
and the other times as parts of it."""
import os, pathlib, platform, random, statistics, subprocess, sys, time

EXE = ".exe" if os.name == "nt" else ""
root = (pathlib.Path.cwd().parent / f"huz-{os.environ['REFS'].split()[-1]}").resolve()
here = pathlib.Path(__file__).resolve().parent
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name") or l.startswith("CPU part")] or [cpu])[0]
if sys.platform == "darwin":
    cpu = subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True).stdout.strip()
print("RESULT", cpu, platform.system(), flush=True)
text = (here / os.environ.get("SORT", "picks_sort.huz")).read_text()
row = []
for n, (count, rounds) in enumerate(((12500, 160), (50000, 40), (100000, 20), (200000, 10), (400000, 5), (800000, 3), (2000000, 1), (6000000, 1))):
    src, bins = tmp / f"s{n}.huz", {}
    src.write_text(text.replace("const COUNT = 50000", f"const COUNT = {count}").replace("const ROUNDS = 40", f"const ROUNDS = {rounds}"))
    for way, env in (("without", {"HUZ_NO": "picks"}), ("1 MB", {"HUZ_LLVM_PICKS": str(1 << 20)}), ("2 MB", {"HUZ_LLVM_PICKS": str(2 << 20)}),
                     ("4 MB", {"HUZ_LLVM_PICKS": str(4 << 20)}), ("all", {"HUZ_LLVM_PICKS": str((1 << 31) - 1)})):
        out = tmp / f"s{n}-{len(bins)}{EXE}"
        subprocess.run([root / "build" / ("huz" + EXE), "build", "-O", src, "-o", out], check=True, env={**os.environ, "HUZ_CACHE": "", **env})
        bins[way] = out
    t = {k: [] for k in bins}
    for i in range(12):
        for k in random.sample(list(bins), len(bins)):
            a = time.perf_counter()
            subprocess.run([bins[k]], capture_output=True)
            if i: t[k].append((time.perf_counter() - a) * 1e3)
    m = {k: statistics.median(v) for k, v in t.items()}
    row.append(f"{count * 8 // 1000} KB {m['without']:.0f}: " + " ".join(f"{m[k] / m['without']:.2f}" for k in ("1 MB", "2 MB", "4 MB", "all")))
print("RESULT " + " | ".join(row), flush=True)
