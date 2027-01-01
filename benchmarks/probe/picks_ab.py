#!/usr/bin/env python3
"""Times programs with heaps built by huz (last branch in REFS) without the rule `picks` and with it, and by clang from
C where there is a C version: the dijkstra benchmark, a heapsort of four kinds of numbers, and a queue of times."""
import os, pathlib, platform, random, re, statistics, subprocess, sys, time

EXE = ".exe" if os.name == "nt" else ""
X86 = platform.machine() in ("x86_64", "AMD64")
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
CC = ["clang", "-O3", "-march=native" if X86 else "-mcpu=native"]
sort_huz, sort_c = (here / "picks_sort.huz").read_text(), here / "picks_sort.c"
bench = root / "benchmarks" / "programs" / "dijkstra"
jobs = [("dijkstra", (bench / "dijkstra.huz").read_text(), [bench / "dijkstra.c"])]
for kind, word in enumerate(("random", "all equal", "sorted", "four values")):
    jobs.append((f"heapsort {word}", sort_huz.replace("const KIND = 0", f"const KIND = {kind}"), [sort_c, "-DCOUNT=50000", "-DROUNDS=40", f"-DKIND={kind}"]))
big = sort_huz.replace("const COUNT = 50000", "const COUNT = 2000000").replace("const ROUNDS = 40", "const ROUNDS = 1")
jobs.append(("heapsort of 2 million", big, [sort_c, "-DCOUNT=2000000", "-DROUNDS=1", "-DKIND=0"]))
jobs.append(("queue of times", (here / "picks_queue.huz").read_text(), None))
for n, (name, text, c) in enumerate(jobs):
    src, bins = tmp / f"p{n}.huz", {}
    src.write_text(text)
    for way, env in (("without", {"HUZ_NO": "picks"}), ("with", {"HUZ_LLVM_PICKS": str(4 << 20)})):
        out = tmp / f"p{n}-{len(bins)}{EXE}"
        subprocess.run([root / "build" / ("huz" + EXE), "build", "-O", src, "-o", out], check=True, env={**os.environ, "HUZ_CACHE": "", **env})
        bins[way] = out
    if c:
        out = tmp / f"p{n}-c{EXE}"
        subprocess.run(CC + c + ["-o", out], check=True)
        bins["C"] = out
    said = {k: re.sub(r"\s+", " ", subprocess.run([b], capture_output=True, text=True).stdout).strip() for k, b in bins.items()}
    same = len(set(said.values())) == 1
    t = {k: [] for k in bins}
    for i in range(16):
        for k in random.sample(list(bins), len(bins)):
            a = time.perf_counter()
            subprocess.run([bins[k]], capture_output=True)
            if i: t[k].append((time.perf_counter() - a) * 1e3)
    m = {k: statistics.median(v) for k, v in t.items()}
    print(f"RESULT {name}: " + "  ".join(f"{k} {v:.1f}" for k, v in m.items()) + f"  | with/without {m['with'] / m['without']:.2f}" + ("" if same else f"  DIFFERENT OUTPUT {said}"), flush=True)
