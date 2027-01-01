#!/usr/bin/env python3
"""Prints what huz (last branch in REFS) and C make of PROGRAMS on this machine: LLVM code and machine code."""
import os, pathlib, platform, re, subprocess, sys

EXE = ".exe" if os.name == "nt" else ""
X86 = platform.machine() in ("x86_64", "AMD64")
ref = os.environ["REFS"].split()[-1]
root = (pathlib.Path.cwd().parent / f"huz-{ref}").resolve()
huz = root / "build" / ("huz" + EXE)
tmp = pathlib.Path("t").resolve()
import shutil
DUMPER = shutil.which("llvm-objdump") or shutil.which("objdump") or "objdump"
print("DUMP| dumper", DUMPER, flush=True)
os.makedirs(tmp, exist_ok=True)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")] or [cpu])[0]
print("DUMP| cpu", cpu, flush=True)
for n in os.environ["PROGRAMS"].split(","):
    source = root / "benchmarks" / "programs" / n
    for tag, env in (("huz", {}), ("huz-none", {"HUZ_NO": "all"})):
        ll, out = tmp / f"{n}-{tag}.ll", tmp / f"{n}-{tag}{EXE}"
        subprocess.run([huz, "build", "-O", "--emit-ll", ll, source / f"{n}.huz", "-o", out], check=True, env={**os.environ, "HUZ_CACHE": "", **env})
        for p in sorted(tmp.glob(f"{n}-{tag}.ll*")):
            for line in p.read_text().splitlines():
                print(f"DUMP| {n} {tag} ll| {line}")
        d = subprocess.run([DUMPER, "-d", "--no-show-raw-insn", out], capture_output=True, text=True).stdout
        for line in d.splitlines():
            print(f"DUMP| {n} {tag} asm| {line}")
    out = tmp / f"{n}-C{EXE}"
    subprocess.run(["clang", "-O3", "-march=native" if X86 else "-mcpu=native", source / f"{n}.c", "-o", out] + ["-lm"] * (os.name != "nt"), check=True)
    d = subprocess.run([DUMPER, "-d", "--no-show-raw-insn", out], capture_output=True, text=True).stdout
    for line in d.splitlines():
        print(f"DUMP| {n} C asm| {line}")
    if n == "queens":  # and the shapes of benchmarks/probe/queens_var.c
        for v in (3, 4, 6):
            out = tmp / f"qv{v}{EXE}"
            subprocess.run(["clang", "-O3", "-march=native" if X86 else "-mcpu=native", f"-DV={v}", pathlib.Path(__file__).resolve().parent / "queens_var.c", "-o", out], check=True)
            d = subprocess.run([DUMPER, "-d", "--no-show-raw-insn", out], capture_output=True, text=True).stdout
            for line in d.splitlines():
                print(f"DUMP| {n} c{v} asm| {line}")
    sys.stdout.flush()
