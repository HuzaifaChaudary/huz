"""What works of the huz for Intel processors on Windows on ARM, which imitates one. Lines with RESULT are the answer."""
import collections, os, pathlib, platform, re, subprocess, sys

root = pathlib.Path(__file__).resolve().parent.parent
huz = str(root / "build/huz.exe")
print("RESULT", platform.machine(), platform.version(), flush=True)


def show(name, args, n=6, env=None):
    p = subprocess.run(args, cwd=root, capture_output=True, text=True, errors="replace", env={**os.environ, **(env or {})})
    print(f"RESULT == {name}: exit {p.returncode & 0xFFFFFFFF:#x}", flush=True)
    for line in (p.stdout + p.stderr).splitlines()[:n]:
        print("RESULT    |", line[:170], flush=True)
    return p


(root / "bad.huz").write_text("say x\n")
(root / "stop.huz").write_text('let xs = [1, 2]\nsay xs[args().len + 5]\n')
(root / "jump.c").write_text("""#include <setjmp.h>
#include <stdio.h>
static jmp_buf jb;
__attribute__((noinline)) static void deep(int n) { if (n) deep(n - 1); else longjmp(jb, 7); puts("no"); }
int main(void) { int r = setjmp(jb); printf("setjmp gives %d\\n", r); if (!r) deep(3); return 0; }
""")
CC = ["clang", "-target", "x86_64-w64-windows-gnu"]
for flags in ([], ["-D__USE_MINGW_SETJMP_NON_SEH"]):
    for opt in ("-O0", "-O2"):
        if subprocess.run([*CC, opt, *flags, "jump.c", "-o", "jump.exe", "-static"], cwd=root).returncode == 0:
            show(f"longjmp in C {opt} {flags}", [str(root / "jump.exe")])
show("huz check with a mistake", [huz, "check", "bad.huz"])
show("huz run with a wrong index", [huz, "run", "stop.huz"])
show("huz run hello", [huz, "run", "examples/hello.huz"])
p = subprocess.run([sys.executable, "tests/run.py", "-j", "4"], cwd=root, capture_output=True, text=True, errors="replace")
out = p.stdout + p.stderr
print("RESULT native tests:", (p.stdout.strip().splitlines() or ["nothing"])[-1], flush=True)
print("RESULT codes:", collections.Counter(re.findall(r"exit code -?\d+", out)).most_common(6), flush=True)
print("RESULT kinds:", collections.Counter(x.split("/")[0] for x in re.findall(r"FAIL (\S+)", out)).most_common(12), flush=True)
fails = re.findall(r"FAIL [^\n]*(?:\n    [^\n]*){0,2}", out)
for f in [x for x in fails if x.startswith("FAIL lang")][:12]:
    print("RESULT    |", f.replace("\n", " ")[:200], flush=True)
