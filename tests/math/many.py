#!/usr/bin/env python3
"""Compare the math functions of huz with the C library's at millions of points, to find errors at rare arguments.

    python3 tests/math/many.py [--compiler build/huz] [--seed N] [--count N] [functions...]

Where the two differ by more than a function of the C library may be wrong, exact arithmetic decides (exact.py).
accuracy.py measures the errors themselves, at fewer points.
"""
import argparse
import concurrent.futures
import math
import os
import subprocess
import sys
import tempfile

import exact as X
from accuracy import LIMIT

HERE = os.path.dirname(os.path.abspath(__file__))
FAR = {"tan": 2, "fmod": 0}  # floats apart, for others 1
SAMPLE = 3000  # at most so many differences are checked


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("functions", nargs="*", default=list(LIMIT))
    p.add_argument("--compiler", default=os.path.join(HERE, "..", "..", "build", "huz"))
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--count", type=int, default=2000000, help="how many points for each function")
    p.add_argument("-j", type=int, default=2, help="functions at once; each takes two processes")
    a = p.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        ours, theirs = os.path.join(folder, "ours"), os.path.join(folder, "theirs")
        subprocess.run([a.compiler, "build", "-O", os.path.join(HERE, "many.huz"), "-o", ours], check=True)
        subprocess.run(["clang", "-O2", "-o", theirs, os.path.join(HERE, "many.c"), "-lm"], check=True)

        def compare(name):
            task = [name, str(a.seed), str(a.count)]
            one = subprocess.Popen([ours, *task], stdout=subprocess.PIPE)
            two = subprocess.run([theirs, *task, str(FAR.get(name, 1))], stdin=one.stdout, capture_output=True, text=True)
            one.stdout.close()
            *rows, last = two.stdout.splitlines()
            _, seen, _, same = last.split()
            if one.wait() or int(seen) != a.count:
                return False, f"{name:6} FAILED after {seen} results"
            worst, text = 0, ""
            for row in rows[:SAMPLE]:
                x, y, got = (X.from_bits(int(v)) for v in row.split())
                e = error(name, x, y, got)
                if e > worst:
                    worst, text = e, f": {name}({x!r}, {y!r}) = {got!r}"
            ok = worst <= LIMIT[name]
            return ok, f"{name:6} {int(same) / a.count:8.3%} equal, {len(rows)} far apart, there at most {worst:.4f} ulp{'' if ok else text}"

        with concurrent.futures.ThreadPoolExecutor(a.j) as pool:
            good = True
            for ok, text in pool.map(compare, a.functions):
                print(text, flush=True)
                good &= ok
    sys.exit(not good)


def error(name, x, y, got):
    used = (x, y) if name in ("pow", "atan2", "fmod") else (x,)
    if name == "fmod" or not all(map(math.isfinite, used)) or math.isnan(got):
        return math.inf  # special values and remainders are exact in both
    if name == "pow":
        return X.ulps(got, X.pow(abs(x), y)) if x > 0 else X.ulps(abs(got), X.pow(abs(x), y))
    if name == "atan2":
        return X.ulps(got, X.atan2(x, y))
    return X.ulps(got, getattr(X, name)(x))


if __name__ == "__main__":
    main()
