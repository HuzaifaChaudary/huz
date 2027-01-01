#!/usr/bin/env python3
"""Makes a failing random program small: python3 tests/llvm/shrink.py DIR SEED CASE [nests|jams|random|signs]

DIR holds what tests/llvm/run.py built: ops_gen, ops_harness.o, ir.o. Prints the instructions that are left.
"""
import os, subprocess, sys

folder, seed, case, kind = sys.argv[1], sys.argv[2], int(sys.argv[3]), (sys.argv + ["nests"])[4]
env = {**os.environ, "HUZ_CACHE": "", "HUZ_JOBS": "1", "HUZ_LLVM_NESTS": "1", "HUZ_TEST_" + kind.upper(): f"{seed} {case + 1} {case}"}
one = os.path.join(folder, "shrink")
LIBS = [] if sys.platform == "darwin" else ["-lm", "-lpthread"]


def show(cut):
    return subprocess.run([f"{folder}/ops_gen"], env={**env, "HUZ_TEST_CUT": " ".join(map(str, sorted(cut)))}, capture_output=True, text=True).stdout


def fails(cut):
    for f in os.listdir(folder):
        if f.startswith("shrink."):
            os.remove(os.path.join(folder, f))
    e = {**env, "HUZ_TEST_CUT": " ".join(map(str, sorted(cut)))}
    if subprocess.run([f"{folder}/ops_gen", one], env=e, capture_output=True).returncode:
        return False
    objects = [os.path.join(folder, f) for f in os.listdir(folder) if f.startswith("shrink.") and f.endswith(".o")]
    subprocess.run(["clang", *objects, f"{folder}/{os.environ.get('HARNESS', 'ops_harness.o')}", f"{folder}/ir.o", "-o", one + ".run", *LIBS], check=True)
    try:
        return subprocess.run([one + ".run", *(["10", "7"] if kind in ("nests", "jams") else ["100"])], env=e, capture_output=True, timeout=20).returncode == 1
    except subprocess.TimeoutExpired:
        return False


left, cut = [int(x) for x in show([]).splitlines()[0].split()], set()
if not fails(cut):
    sys.exit("it does not fail")
size = max(1, len(left) // 2)
while True:
    i, any_gone = 0, False
    while i < len(left):
        group = left[i:i + size]
        if fails(cut | set(group)):
            cut |= set(group)
            del left[i:i + size]
            any_gone = True
        else:
            i += size
    if size == 1 and not any_gone:
        break
    size = max(1, size // 2)
print("HUZ_TEST_CUT=" + repr(" ".join(map(str, sorted(cut)))))
print("\n".join(show(cut).splitlines()[1:]))
