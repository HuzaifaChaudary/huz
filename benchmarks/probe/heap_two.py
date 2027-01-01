#!/usr/bin/env python3
"""The dijkstra benchmark in C with three ways to go down the heap: one level a round with a jump (as the benchmark
has it), one level without a jump, and two levels a round without a jump (children and grandchildren are loaded
together). And huz (last branch in REFS) as it is."""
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
c = (root / "benchmarks" / "programs" / "dijkstra" / "dijkstra.c").read_text()
a, b = c.index("static int64_t take(void) {"), c.index("static void relax")
HEAD = """static int64_t take(void) {
  int64_t top = heap[0], v = heap[--count], i = 0;
  if (!count) return top;
  int64_t *h = heap;
  const int64_t n = count;
"""
ONE = """  for (;;) {
    int64_t down = 2 * i + 1;
    if (down >= n) break;
    int64_t two = down + 1 < n ? down + 1 : down;
    down = h[two] < h[down] ? two : down;
    if (h[down] >= v) break;
    h[i] = h[down], i = down;
  }
done:
  h[i] = v;
  return top;
}

"""
TWO = """  while (4 * i + 6 < n) {
    const int64_t *g = h + 4 * i + 3;
    int64_t l = h[2 * i + 1], r = h[2 * i + 2], g0 = g[0], g1 = g[1], g2 = g[2], g3 = g[3];
    int64_t wl = g1 < g0, wr = g3 < g2, xl = wl ? g1 : g0, xr = wr ? g3 : g2;
    int64_t right = r < l, x1 = right ? r : l, x2 = right ? xr : xl;
    int64_t c1 = 2 * i + 1 + right, c2 = 4 * i + 3 + 2 * right + (right ? wr : wl);
    if (x1 >= v) goto done;
    h[i] = x1;
    i = c1;
    if (x2 >= v) goto done;
    h[c1] = x2;
    i = c2;
  }
"""
sources = {"jump": c, "one": c[:a] + HEAD + ONE + c[b:], "two": c[:a] + HEAD + TWO + ONE + c[b:]}
bins, said = {}, {}
for k, text in sources.items():
    src, out = tmp / f"d{len(bins)}.c", tmp / f"d{len(bins)}{EXE}"
    src.write_text(text)
    subprocess.run(["clang", "-O3", "-march=native" if X86 else "-mcpu=native", src, "-o", out], check=True)
    bins[k] = out
out = tmp / f"huz{EXE}"
subprocess.run([root / "build" / ("huz" + EXE), "build", "-O", root / "benchmarks" / "programs" / "dijkstra" / "dijkstra.huz", "-o", out], check=True, env={**os.environ, "HUZ_CACHE": ""})
bins["huz"] = out
t = {k: [] for k in bins}
for i in range(25):
    for k in random.sample(list(bins), len(bins)):
        s = time.perf_counter()
        said[k] = subprocess.run([bins[k]], capture_output=True, text=True).stdout.split()
        if i: t[k].append((time.perf_counter() - s) * 1e3)
same = len({tuple(v[-6:]) for v in said.values()}) == 1
m = {k: statistics.median(v) for k, v in t.items()}
print("RESULT dijkstra ms: " + " | ".join(f"{k} {m[k]:.1f} (best {min(t[k]):.1f})" for k in bins) + f" | two/jump {m['two'] / m['jump']:.2f} | answers {'equal' if same else 'DIFFER ' + str(said)}", flush=True)
