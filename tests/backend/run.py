#!/usr/bin/env python3
"""Tests the instant back end (src/a64.c, src/native.c): python3 tests/backend/run.py [--count N] [steps...]

  ops     every instruction with every type on edge values and random operands, against a reference evaluator
          (ir_test.h), with all registers, with few and with none
  whole   whole modules: calls, traps, the files that native.c writes
  numbers text of floats and back, against the C library; --count says how many, default 300000
  fuzz    random functions, against the same evaluator; --count says how many, default 2000
  speed   not a test: how long the back end needs per instruction. Only runs if it is named

It uses the object files of `make`, so build the compiler first.
"""
import argparse, concurrent.futures, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
OBJECTS = [os.path.join(ROOT, "build", f"{name}.o") for name in ("ir", "ir_check", "a64", "native", "rt")]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("steps", nargs="*", metavar="STEP", help="ops, whole, fuzz, numbers or speed")
    parser.add_argument("--count", type=int)
    parser.add_argument("--seed", type=int, default=1)
    o = parser.parse_args()
    out = os.path.join(ROOT, "build", "backend-tests")
    os.makedirs(out, exist_ok=True)

    def step(name):
        exe = os.path.join(out, name)
        command = ["clang", "-std=gnu17", "-O2", "-Wno-initializer-overrides", "-o", exe, os.path.join(HERE, f"{name}.c")]
        command += OBJECTS[-1:] if name == "numbers" else OBJECTS
        p = subprocess.run(command, capture_output=True, text=True)
        if p.returncode == 0:
            default = {"fuzz": 2000, "numbers": 300000}.get(name)
            args = [str(o.seed), str(o.count or default)] if default else []
            p = subprocess.run([exe, *args], cwd=out, capture_output=True, text=True)
        print(f"{'FAIL' if p.returncode else 'ok  '} {(p.stdout + p.stderr).strip()}", flush=True)
        return p.returncode == 0

    with concurrent.futures.ThreadPoolExecutor(3) as pool:
        sys.exit(not all(list(pool.map(step, o.steps or ["ops", "whole", "fuzz", "numbers"]))))


main()
