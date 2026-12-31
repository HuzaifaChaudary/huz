"""Compare the math functions of huz with exact values.

    python3 tests/math/accuracy.py [--compiler build/huz] [--seed N] [--count N] [functions...]

Prints the largest error of each function in units in the last place, and where it is. 0.5 is the best a function
can do. Fails if one is larger than LIMIT, or if a build with -O gives other results than the instant one.
"""

import argparse
import math
import os
import random
import subprocess
import sys
import tempfile
from fractions import Fraction

import exact as X

HERE = os.path.dirname(os.path.abspath(__file__))
EXE = ".exe" if os.name == "nt" else ""
LIMIT = {"sin": 0.52, "cos": 0.52, "tan": 0.52, "exp": 0.52, "log": 0.52, "pow": 0.56, "atan2": 0.56, "fmod": 0}
HUGE = 1.7976931348623157e308


def near(rng, x):  # a few floats away
    return X.from_bits(max(0, X.bits(abs(x)) + rng.randrange(-3, 4))) * (1 if x > 0 else -1)


def any_float(rng, lo=-1074, hi=1023):
    return math.ldexp(rng.uniform(1, 2), rng.randint(lo, hi)) * rng.choice((-1, 1))


def angle(rng):
    k = rng.random()
    if k < 0.4:
        return rng.uniform(-10, 10)
    if k < 0.55:
        return near(rng, rng.randrange(1, 200000) * math.pi / 2)  # close to a zero
    if k < 0.65:
        return near(rng, rng.randrange(1, 2000) * math.pi / 256)  # where the table changes to the next entry
    if k < 0.8:
        return any_float(rng, -40, 40)
    return any_float(rng)


def fraction(x):
    return Fraction(x)


def exponent(rng):
    k = rng.random()
    if k < 0.5:
        return rng.uniform(-10, 10)
    if k < 0.7:
        return rng.uniform(-745.2, 709.79)
    if k < 0.8:
        return rng.uniform(-745.2, -708)
    if k < 0.9:
        return near(rng, (rng.randrange(-90000, 90000) + 0.5) * math.log(2) / 128)
    return any_float(rng, -70, 8)


def positive(rng):
    k = rng.random()
    if k < 0.3:
        return rng.uniform(0.5, 2)
    if k < 0.5:
        return 1 + any_float(rng, -53, -4)
    if k < 0.6:
        return near(rng, 1 + rng.randrange(-80, 96) / 256)
    return abs(any_float(rng))


def base_and_power(rng):
    while True:
        x = positive(rng)
        k = rng.random()
        l = math.log(x)
        if k < 0.3:
            y = rng.uniform(-10, 10)
        elif k < 0.4:
            y = float(rng.randrange(-60, 60)) / 2
        elif l:
            y = rng.uniform(-745, 709.7) / l
        else:
            continue
        if abs(y) < HUGE and -745.1 < y * l < 709.7:
            return x, y


def point(rng):
    k = rng.random()
    if k < 0.5:
        return rng.uniform(-10, 10), rng.uniform(-10, 10)
    if k < 0.7:
        x = any_float(rng, -20, 20)
        return near(rng, x * (rng.randrange(1, 128) / 128)), x
    if k < 0.8:
        return any_float(rng, -30, 30), any_float(rng, -30, 30)
    return any_float(rng), any_float(rng)


def dividend(rng):
    k = rng.random()
    if k < 0.4:
        return rng.uniform(-100, 100), rng.uniform(-10, 10)
    if k < 0.6:
        y = any_float(rng, -30, 30)
        return near(rng, y * rng.randrange(1, 1 << 53)), y  # close to a multiple
    if k < 0.8:
        return any_float(rng, 0, 60), any_float(rng, 0, 60)
    return any_float(rng), any_float(rng)


def fmod(x, y):
    a, b = Fraction(abs(x)), Fraction(abs(y))
    r = a % b
    v = r.numerator * (1 << 1100) // r.denominator
    return (v if x > 0 else -v), -1100


ONE, TWO = 1, 2
WHAT = {
    "sin": (ONE, angle, X.sin),
    "cos": (ONE, angle, X.cos),
    "tan": (ONE, angle, X.tan),
    "exp": (ONE, exponent, X.exp),
    "log": (ONE, positive, X.log),
    "pow": (TWO, base_and_power, X.pow),
    "atan2": (TWO, point, X.atan2),
    "fmod": (TWO, dividend, fmod),
}


def evaluate(program, tasks):
    text = "".join(f"{f} {X.bits(x)} {X.bits(y)}\n" for f, x, y in tasks)
    r = subprocess.run([program], input=text, capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"{program} failed: {r.stderr}")
    return [X.from_bits(int(v)) for v in r.stdout.split()]


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("functions", nargs="*", default=list(WHAT))
    p.add_argument("--compiler", default=os.path.join(HERE, "..", "..", "build", "huz" + EXE))
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--count", type=int, default=60000, help="how many values for each function")
    a = p.parse_args()
    failed = False
    with tempfile.TemporaryDirectory() as folder:
        programs = [os.path.join(folder, n) for n in ("instant" + EXE, "optimised" + EXE)]
        source = os.path.join(HERE, "eval.huz")
        subprocess.run([a.compiler, "build", source, "-o", programs[0]], check=True)
        subprocess.run([a.compiler, "build", "-O", source, "-o", programs[1]], check=True)
        for name in a.functions:
            rng = random.Random(f"{name} {a.seed}")
            count, make, true = WHAT[name]
            points = [make(rng) for _ in range(a.count)]
            if count == ONE:
                points = [(x, 0.0) for x in points]
            tasks = [(name, x, y) for x, y in points]
            got, again = evaluate(programs[0], tasks), evaluate(programs[1], tasks)
            worst, at = 0, None
            for g, h, (x, y) in zip(got, again, points):
                if X.bits(g) != X.bits(h):
                    print(f"{name}({x!r}, {y!r}): {g!r}, but {h!r} with -O")
                    failed = True
                    break
                e = X.ulps(g, true(x) if count == ONE else true(x, y)) if g == g else math.inf
                if e > worst:
                    worst, at = e, (x, y, g)
            text = ", ".join(repr(v) for v in at[:count]) if at else ""
            print(f"{name:6} {worst:.4f} ulp{f'  at {text} = {at[2]!r}' if at else ''}", flush=True)
            if worst > LIMIT[name]:
                print(f"{name:6} is allowed {LIMIT[name]}")
                failed = True
    sys.exit(failed)


if __name__ == "__main__":
    main()
