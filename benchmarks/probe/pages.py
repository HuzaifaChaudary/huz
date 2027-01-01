#!/usr/bin/env python3
"""Linux: a heapsort of 2 and of 6 million numbers, built by huz (last branch in REFS) and by clang, with pages of
2 MB and without: huz as it is, huz in a process that may not have large pages, C with malloc, and C that asks for
large pages as huz does. Wall time, and the time the program and the system spent."""
import os, pathlib, platform, random, resource, statistics, subprocess, sys, time

if not sys.platform.startswith("linux"):
    print("RESULT skipped: only for Linux", flush=True)
    sys.exit(0)
root = (pathlib.Path.cwd().parent / f"huz-{os.environ['REFS'].split()[-1]}").resolve()
here = pathlib.Path(__file__).resolve().parent
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
X86 = platform.machine() in ("x86_64", "AMD64")
CC = ["clang", "-O3", "-march=native" if X86 else "-mcpu=native"]
cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name") or l.startswith("CPU part")] or ["?"])[0]
sets = " ".join(f"{k}={open('/sys/kernel/mm/transparent_hugepage/' + k).read().strip()}" for k in ("enabled", "defrag"))
print("RESULT", cpu, "| page", os.sysconf("SC_PAGESIZE"), "|", sets, flush=True)
(tmp / "no.c").write_text("""#include <sys/prctl.h>
#include <unistd.h>
int main(int argc, char **argv) { (void)argc; prctl(PR_SET_THP_DISABLE, 1, 0, 0, 0); execv(argv[1], argv + 1); return 127; }
""")
subprocess.run(CC + [tmp / "no.c", "-o", tmp / "no"], check=True)
c = (here / "picks_sort.c").read_text()
old = "  int64_t *a = malloc(COUNT * sizeof *a);\n"
assert old in c
c = "#include <sys/mman.h>\n" + c.replace(old, """#ifdef LARGE
  int64_t *a = mmap(0, COUNT * sizeof *a, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  madvise(a, COUNT * sizeof *a, MADV_HUGEPAGE);
#else
""" + old + "#endif\n")
(tmp / "sort.c").write_text(c)
text = (here / "picks_sort.huz").read_text()
for count in (2000000, 6000000):
    src = tmp / f"p{count}.huz"
    src.write_text(text.replace("const COUNT = 50000", f"const COUNT = {count}").replace("const ROUNDS = 40", "const ROUNDS = 1"))
    subprocess.run([root / "build" / "huz", "build", "-O", src, "-o", tmp / f"p{count}"], check=True, env={**os.environ, "HUZ_CACHE": "", "HUZ_NO": "picks"})
    for name, more in (("c", []), ("cl", ["-DLARGE"])):
        subprocess.run(CC + more + [f"-DCOUNT={count}", "-DROUNDS=1", "-DKIND=0", tmp / "sort.c", "-o", tmp / f"{name}{count}"], check=True)
    ways = {"huz": [tmp / f"p{count}"], "huz no large": [tmp / "no", tmp / f"p{count}"], "C": [tmp / f"c{count}"], "C large": [tmp / f"cl{count}"]}
    t = {k: [] for k in ways}
    for i in range(8):
        for k in random.sample(list(ways), len(ways)):
            r0, a = resource.getrusage(resource.RUSAGE_CHILDREN), time.perf_counter()
            subprocess.run(ways[k], capture_output=True)
            wall, r1 = (time.perf_counter() - a) * 1e3, resource.getrusage(resource.RUSAGE_CHILDREN)
            if i: t[k].append((wall, (r1.ru_utime - r0.ru_utime) * 1e3, (r1.ru_stime - r0.ru_stime) * 1e3))
    print(f"RESULT {count * 8 // 1000000} MB: " + " | ".join(
        f"{k} {statistics.median(x[0] for x in v):.0f} (program {statistics.median(x[1] for x in v):.0f}, system {statistics.median(x[2] for x in v):.0f})"
        for k, v in t.items()), flush=True)
