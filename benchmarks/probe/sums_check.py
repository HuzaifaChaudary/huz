#!/usr/bin/env python3
"""Builds benchmarks/probe/sums.huz in many ways with the last branch in REFS and prints where the outputs differ."""
import os, pathlib, platform, re, subprocess, sys

HERE, WIN = pathlib.Path(__file__).resolve().parent, os.name == "nt"
ref = os.environ["REFS"].split()[-1]
root = (pathlib.Path.cwd().parent / f"huz-{ref}").resolve()
huz, exe = root / "build" / ("huz.exe" if WIN else "huz"), ".exe" if WIN else ""
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
names = re.findall(r"^  X\((\w+)\)", (root / "src" / "llvm.c").read_text(), re.M)
print("RESULT", platform.processor() or platform.machine(), len(names), "rules", flush=True)


def build(tag, flags, **env):
    out = tmp / (tag + exe)
    r = subprocess.run([str(huz), "build", *flags, str(HERE / "sums.huz"), "-o", str(out)], capture_output=True, text=True, env={**os.environ, "HUZ_CACHE": "", **env})
    if r.returncode: return "build failed: " + (r.stdout + r.stderr).strip()[-200:]
    r = subprocess.run([str(out)], capture_output=True, text=True)
    return r.stdout.strip() + (f" [exit {r.returncode}]" if r.returncode else "")


want = build("native", [])
for line in want.splitlines(): print("RESULT native", line, flush=True)
for tag, env in [("O", {}), ("none", {"HUZ_NO": "all"})] + [(n, {"HUZ_NO": n}) for n in names]:
    got = build("o-" + tag, ["-O"], **env)
    bad = [l for l, w in zip(got.splitlines(), want.splitlines()) if l != w] or ([] if got == want else [got[-200:]])
    print("RESULT -O", tag, "same" if not bad else "DIFFERENT: " + " / ".join(bad), flush=True)
