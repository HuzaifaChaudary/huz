#!/usr/bin/env python3
"""Checks and times the rule for bytes and tables (src/llvm_bytes.h) of the last branch in REFS, on this machine."""
import os, pathlib, platform, re, subprocess, sys

HERE, WIN = pathlib.Path(__file__).resolve().parent, os.name == "nt"
ref = os.environ["REFS"].split()[-1]
root = (pathlib.Path.cwd().parent / f"huz-{ref}").resolve()
huz = root / "build" / ("huz.exe" if WIN else "huz")
tmp = pathlib.Path("t").resolve()
os.makedirs(tmp, exist_ok=True)
cpu = platform.processor() or platform.machine()
if os.path.exists("/proc/cpuinfo"):
    cpu = ([l.split(":")[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")] or [cpu])[0]
print("RESULT", cpu, flush=True)


def sh(cmd, cwd=None, timeout=1200, **env):
    try:
        r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, env={**os.environ, **env}, cwd=cwd, timeout=timeout)
        return r.returncode, (r.stdout + r.stderr).strip()
    except subprocess.TimeoutExpired:
        return -1, "timeout"


def tail(text, n=3):
    return " | ".join(l[:240] for l in text.splitlines()[-n:])


code, out = sh([sys.executable, "tests/run.py", "--compiler", huz, "--backend", "llvm", "byte_tables"], cwd=root)
print("RESULT test", code, tail(out), flush=True)
exe = ".exe" if WIN else ""
code, out = sh([huz, "build", "-O", "--emit-ll", tmp / "enc.ll", HERE / "bytes_enc.huz", "-o", tmp / ("new" + exe)], HUZ_CACHE="")
text = "".join(p.read_text() for p in sorted(tmp.glob("enc.ll*")))
print("RESULT build", code, tail(out), "loops:", re.findall(r"; (\d+) rounds of a loop at once: bytes", text),
      "pshufb:", text.count("call <32 x i8> @llvm.x86.avx2.pshuf.b"), "tbl:", len(re.findall(r"call <16 x i8> @llvm.aarch64.neon.tbl", text)), flush=True)
code, out = sh([huz, "build", "-O", HERE / "bytes_enc.huz", "-o", tmp / ("old" + exe)], HUZ_CACHE="", HUZ_NO="bytes")
print("RESULT build old", code, tail(out), flush=True)
for _ in range(3):
    for name in ("new", "old"):
        print("RESULT", name, tail(sh([tmp / (name + exe)])[1]), flush=True)
code, out = sh([sys.executable, "tests/random/run.py", "--compiler", huz, "--only", "bytes", "--seed", "4242", "--count", "1500",
                "--size", "30", "-j", "4", "--ways", "023"], cwd=root)
print("RESULT random", code, tail(out, 6), flush=True)
