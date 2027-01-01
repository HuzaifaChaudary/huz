#!/usr/bin/env python3
"""Prints the machine code of the heapsort's inner loops as the system's clang makes it from huz's code (last branch in
REFS): without the rule `picks` and with it."""
import os, pathlib, platform, re, subprocess, sys

root = (pathlib.Path.cwd().parent / f"huz-{os.environ['REFS'].split()[-1]}").resolve()
here = pathlib.Path(__file__).resolve().parent
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
X86 = platform.machine() in ("x86_64", "AMD64")
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name") or l.startswith("CPU part")] or [cpu])[0]
ver = subprocess.run(["clang", "--version"], capture_output=True, text=True).stdout.splitlines()[0]
print("RESULT", cpu, "|", ver, flush=True)
text = (here / os.environ.get("SORT", "picks_sort.huz")).read_text()
src = tmp / "a.huz"
src.write_text(text.replace("const COUNT = 50000", "const COUNT = 6000000").replace("const ROUNDS = 40", "const ROUNDS = 1"))
for way, env in (("without", {"HUZ_NO": "picks"}), ("with", {"HUZ_LLVM_PICKS": str(4 << 20)})):
    ll = tmp / f"{way}.ll"
    subprocess.run([root / "build" / "huz", "build", "-O", "--emit-ll", ll, src, "-o", tmp / f"{way}.bin"], check=True, env={**os.environ, "HUZ_CACHE": "", **env})
    subprocess.run(["clang", "-O3", "-march=native" if X86 else "-mcpu=native", "-w", "-x", "ir", "-S", ll, "-o", tmp / f"{way}.s"], check=True)
    lines = [re.sub(r"\s+", " ", l.split("//")[0].split(" #")[0]).strip() if not X86 else re.sub(r"\s+", " ", l.split("#")[0]).strip() for l in open(tmp / f"{way}.s")]
    lines = [l for l in lines if l and not l.startswith((".cfi", ".p2align", ".loc", ".file"))]
    pick = re.compile(r"\b(csel|csinc|cinc|cset|cmov\w+|set[gl]e?|fcsel)\b")
    hits = [i for i, l in enumerate(lines) if pick.search(l)]
    tune = sorted(set(re.findall(r'"tune-cpu"="[^"]*"', ll.read_text())))
    print(f"RESULT {way}: {len(hits)} choices without a jump at lines {hits[:12]} of {len(lines)} {tune}", flush=True)
    stores = [i for i, l in enumerate(lines) if re.search(r"^(str|movq) .*(lsl 3\]|,8\))$", l) or re.search(r"^str x\d+, \[x\d+, x\d+, lsl", l)]
    first = min(hits[:1] + stores[:1]) if hits or stores else 0
    body = lines[max(0, first - 30):first + 60]
    for k in range(0, len(body), 12):
        print("RESULT   " + " ; ".join(body[k:k + 12])[:390], flush=True)
