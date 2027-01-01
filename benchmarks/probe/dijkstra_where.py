#!/usr/bin/env python3
"""Times the dijkstra benchmark built in several ways and prints where the small loops of its search lie: for each
loop the address of its first instruction modulo 64 and its length in bytes."""
import os, pathlib, platform, random, re, shutil, statistics, subprocess, sys, time

HERE, EXE = pathlib.Path(__file__).resolve().parent, ".exe" if os.name == "nt" else ""
X86 = platform.machine() in ("x86_64", "AMD64")
root = (pathlib.Path.cwd().parent / f"huz-{os.environ['REFS'].split()[-1]}").resolve()
prog = root / "benchmarks" / "programs" / "dijkstra"
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")] or [cpu])[0]
print("RESULT", cpu, platform.system(), flush=True)
DUMPER = shutil.which("llvm-objdump") or shutil.which("objdump") or "objdump"
bins = {}


def c(name, source, *flags):
    out = tmp / f"c-{len(bins)}{EXE}"
    if subprocess.run(["clang", "-O3", "-march=native", *flags, source, "-o", out], capture_output=True).returncode == 0: bins[name] = out


def huz(name, args=None):
    out = tmp / f"h-{len(bins)}{EXE}"
    e = {**os.environ, "HUZ_CACHE": ""}
    if args: e["HUZ_LLVM_ARGS"] = args
    if subprocess.run([root / "build" / ("huz" + EXE), "build", "-O", prog / "dijkstra.huz", "-o", out], capture_output=True, env=e).returncode == 0: bins[name] = out


def loops(path):
    """The small loops around the instruction that takes the cell out of a heap entry (and 0xFFFFF)."""
    text = subprocess.run([DUMPER, "-d", "--no-show-raw-insn", path], capture_output=True, text=True).stdout
    ins = []
    for line in text.splitlines():
        m = re.match(r"\s*([0-9a-f]+):\s+(\S+)\s*(.*)", line)
        if m: ins.append((int(m.group(1), 16), m.group(2), m.group(3)))
    at = [i for i, (a, op, rest) in enumerate(ins) if op.startswith("and") and "0xfffff," in rest.replace(" ", "")]
    if not at: return "?"
    centre, found = ins[at[0]][0], []
    for i, (a, op, rest) in enumerate(ins[:-1]):
        if abs(a - centre) > 0x500 or not op.startswith("j"): continue
        m = re.match(r"(?:0x)?([0-9a-f]+)", rest)
        if m and 0 < a - int(m.group(1), 16) < 160:
            start = int(m.group(1), 16)
            found.append((start, ins[i + 1][0] - start))
    return " ".join(f"{s % 64}+{n}" + ("" if s % 64 + n <= 64 else "x") for s, n in sorted(set(found)))


c("C", prog / "dijkstra.c")
c("C loops32", prog / "dijkstra.c", "-falign-loops=32")
c("C loops64", prog / "dijkstra.c", "-falign-loops=64")
c("C funcs32", prog / "dijkstra.c", "-falign-functions=32")
c("C funcs64", prog / "dijkstra.c", "-falign-functions=64")
c("C locals", HERE / "dijkstra_l.c")
c("C locals loops32", HERE / "dijkstra_l.c", "-falign-loops=32")
c("C parts", HERE / "dijkstra_t.c")
huz("huz")
huz("huz inner32", "-mllvm -x86-experimental-pref-innermost-loop-alignment=5")
huz("huz inner64", "-mllvm -x86-experimental-pref-innermost-loop-alignment=6")
huz("huz loops32", "-mllvm -align-loops=32")
huz("huz loops64", "-mllvm -align-loops=64")
huz("huz all32", "-mllvm -align-all-nofallthru-blocks=5")
huz("huz all16", "-mllvm -align-all-nofallthru-blocks=4")
t = {k: [] for k in bins}
for r in range(16):
    for k in random.sample(list(bins), len(bins)):
        a = time.perf_counter()
        subprocess.run([bins[k]], capture_output=True)
        if r: t[k].append((time.perf_counter() - a) * 1e3)
for k, v in t.items():
    print(f"RESULT {k:17s} {statistics.median(v):6.1f} ({min(v):.1f})  {loops(bins[k])}", flush=True)
