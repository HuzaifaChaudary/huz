#!/usr/bin/env python3
"""Times PROGRAMS built by the last branch in REFS with each of its rules switched off in turn, and by C."""
import filecmp, os, pathlib, platform, random, re, statistics, subprocess, sys, time

HERE, EXE = pathlib.Path(__file__).resolve().parent.parent, ".exe" if os.name == "nt" else ""
X86 = platform.machine() in ("x86_64", "AMD64")
ref = os.environ["REFS"].split()[-1]
root = (pathlib.Path.cwd().parent / f"huz-{ref}").resolve()
huz = root / "build" / ("huz" + EXE)
rules = re.findall(r"^  X\((\w+)\)", (root / "src" / "llvm.c").read_text(), re.M) + re.findall(r"^  X\((\w+)\)", (root / "src" / "main.c").read_text(), re.M)
rounds, names = int(os.environ.get("ROUNDS") or 7), os.environ["PROGRAMS"].split(",")
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")] or [cpu])[0]
    parts = sorted({l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("CPU part")})
    cpu += " part " + ",".join(parts) if parts else ""
if sys.platform == "darwin":
    cpu = subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True).stdout.strip()
print("RESULT", cpu, flush=True)
for n in names:
    source, bins = root / "benchmarks" / "programs" / n, {}
    out = tmp / f"{n}-C{EXE}"
    subprocess.run(["clang", "-O3", "-march=native" if X86 else "-mcpu=native", source / f"{n}.c", "-o", out] + ["-lm"] * (os.name != "nt"), check=True)
    bins["C"] = out
    for k in ["all", "none", *rules, *(["anyline"] if X86 else [])]:
        out = tmp / f"{n}-{k}{EXE}"
        env = {**os.environ, "HUZ_CACHE": "", **({"HUZ_NO": "all" if k == "none" else k} if k not in ("all", "anyline") else {})}
        if k == "anyline": env["HUZ_LLVM_LINES"] = "1"  # loops of any length start their writes at a 64-byte line
        r = subprocess.run([huz, "build", "-O", source / f"{n}.huz", "-o", out], env=env, capture_output=True, text=True)
        if r.returncode:
            continue  # not a rule of build -O
        if k == "all" or not filecmp.cmp(out, bins["all"], shallow=False):
            bins[k] = out
    t = {k: [] for k in bins}
    want = (source / "expected.txt").read_bytes().replace(b"\r\n", b"\n")
    for r in range(rounds + 1):
        for k in random.sample(list(bins), len(bins)):
            a = time.perf_counter()
            p = subprocess.run([bins[k]], capture_output=True)
            a = (time.perf_counter() - a) * 1e3
            if p.stdout.replace(b"\r\n", b"\n") != want:
                print("RESULT wrong output:", n, k, p.returncode, flush=True)
            if r:
                t[k].append(a)
    base = statistics.median(t["all"])
    print(f"RESULT {n}: C {statistics.median(t['C']):.1f} (best {min(t['C']):.1f}), huz {base:.1f} (best {min(t['all']):.1f}); without a rule:",
          ", ".join(f"{k} {statistics.median(t[k]):.1f}" for k in bins if k not in ("C", "all")), flush=True)
