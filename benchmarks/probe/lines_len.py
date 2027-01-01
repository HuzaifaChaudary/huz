#!/usr/bin/env python3
"""Times lines_len.huz and some programs with several settings of HUZ_LLVM_LINES, built by the last branch in REFS."""
import os, pathlib, platform, random, statistics, subprocess, sys, time

HERE, EXE = pathlib.Path(__file__).resolve().parent, ".exe" if os.name == "nt" else ""
ref = os.environ["REFS"].split()[-1]
root = (pathlib.Path.cwd().parent / f"huz-{ref}").resolve()
huz = root / "build" / ("huz" + EXE)
KS = ["65536", "16384", "4096", "1024", "1"]
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")] or [cpu])[0]
print("RESULT", cpu, flush=True)


def build(source, k, name):
    out = tmp / f"{name}-{k}{EXE}"
    subprocess.run([huz, "build", "-O", source, "-o", out], check=True, env={**os.environ, "HUZ_CACHE": "", "HUZ_LLVM_LINES": k})
    return out


bins = {k: build(HERE / "lines_len.huz", k, "len") for k in KS}
rows = {}
for r in range(2):
    for k in KS:
        for line in subprocess.run([bins[k]], capture_output=True, text=True).stdout.splitlines():
            name, a, b = line.replace(":", "").split()
            old = rows.setdefault(name, {}).get(k, (1 << 60, 1 << 60))
            rows[name][k] = (min(old[0], int(a)), min(old[1], int(b)))
print("RESULT ps for a number, 256 KB / 8 MB; settings", " ".join(KS), flush=True)
for name, by in rows.items():
    print(f"RESULT {name:>5}", "  ".join(f"{by[k][0]:4}/{by[k][1]:4}" for k in KS), flush=True)
rounds = int(os.environ.get("ROUNDS") or 7)
for n in os.environ["PROGRAMS"].split(","):
    source = root / "benchmarks" / "programs" / n
    bins = {k: build(source / f"{n}.huz", k, n) for k in KS}
    out = tmp / f"{n}-C{EXE}"
    subprocess.run(["clang", "-O3", "-march=native", source / f"{n}.c", "-o", out] + ["-lm"] * (os.name != "nt"), check=True)
    bins["C"] = out
    t = {k: [] for k in bins}
    want = (source / "expected.txt").read_bytes().replace(b"\r\n", b"\n")
    for r in range(rounds + 1):
        for k in random.sample(list(bins), len(bins)):
            a = time.perf_counter()
            p = subprocess.run([bins[k]], capture_output=True)
            a = (time.perf_counter() - a) * 1e3
            if p.stdout.replace(b"\r\n", b"\n") != want: print("RESULT wrong output:", n, k, flush=True)
            if r: t[k].append(a)
    print(f"RESULT {n}:", "  ".join(f"{k} {statistics.median(t[k]):.1f}" for k in bins), flush=True)
