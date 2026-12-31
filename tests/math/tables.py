"""Make the tables and coefficients at the end of src/math_*.huz.

    python3 tests/math/tables.py            write them into the files
    python3 tests/math/tables.py --check    fail if the files hold something else

Everything is computed from the functions in exact.py. A line that starts with "# ----" separates the tables
from the code above them.
"""

import math
import os
import sys
from fractions import Fraction

import exact as X

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "src")
P = X.P
ONE = 1 << P


def nearest(v):
    """The float next to a fraction."""
    v = Fraction(v)
    return X.to_float(((v.numerator << 1200) // v.denominator, -1200)) if v else 0.0


def pair(v):
    """v as the sum of two floats."""
    hi = nearest(v)
    return hi, nearest(v - Fraction(hi))


def cut(v, bits):
    """v rounded to a multiple of 2**-bits."""
    return Fraction(round(v * (1 << bits)), 1 << bits)


def real(v):
    return Fraction(v[0]) * Fraction(2) ** v[1]


PI = Fraction(X.pi(1400), 1 << 1400)
LN2 = Fraction(X.ln2(1400), 1 << 1400)


def sincos(a):  # of a fraction
    s, c = X.sincos_fixed(round(a * (1 << 400)), -400)
    return Fraction(s, 1 << 2 * P), Fraction(c, 1 << 2 * P)


def expm1(a):
    return real(X.exp_fixed(round(a * ONE))) - 1


def atan(a):
    m, e = X.atan2(float(a), 1.0)
    assert Fraction(float(a)) == a
    return Fraction(m) * Fraction(2) ** e


# ---------------------------------------------------------------- polynomials
def interpolate(xs, ys):
    """Coefficients of the polynomial through the points, lowest first."""
    n = len(xs)
    d = list(ys)
    for j in range(1, n):
        for i in range(n - 1, j - 1, -1):
            d[i] = (d[i] - d[i - 1]) / (xs[i] - xs[i - j])
    c = [d[-1]]
    for i in range(n - 2, -1, -1):
        c = [d[i] - xs[i] * c[0]] + [c[k - 1] - xs[i] * c[k] for k in range(1, len(c))] + [c[-1]]
    return c


def nodes(lo, hi, n):  # the zeros of the Chebyshev polynomial: close to the best possible error everywhere
    return [
        Fraction(lo + hi) / 2 + Fraction(hi - lo) / 2 * Fraction(math.cos(math.pi * (2 * i + 1) / (2 * n)))
        for i in range(n)
    ]


def fit(g, lo, hi, degree, first=()):
    """Floats c with c[0] + c[1] * u + ... close to g(u) for u in lo..hi; the first ones may be given."""
    c = list(first)
    xs = nodes(lo, hi, degree + 1 - len(c))
    ys = []
    for u in xs:
        v = g(u)
        for k in c:
            v = (v - Fraction(k)) / u
        ys.append(cut(v, 400))
    return c + [nearest(v) for v in interpolate(xs, ys)]


def worst(g, c, lo, hi, n=200):
    """The largest difference between g and the polynomial."""
    w = Fraction(0)
    for i in range(n + 1):
        u = lo + (hi - lo) * Fraction(i, n) + Fraction(1, 10**9)
        w = max(w, abs(g(u) - sum(Fraction(k) * u**j for j, k in enumerate(c))))
    return math.log2(float(w))


# ---------------------------------------------------------------- output
def number(v):
    s = repr(v)
    if "." not in s and "e" not in s:
        s += ".0"
    if "e" in s and "." not in s:
        s = s.replace("e", ".0e")
    return s


def const(name, v, note=""):
    return f"const {name} = {number(v) if isinstance(v, float) else v}{note and '  # ' + note}\n"


def table(name, kind, values, note=""):
    out, line = f"{'# ' + note + chr(10) if note else ''}const {name}: [{kind}] = [\n", " "
    for i, v in enumerate(values):
        t = " " + (number(v) if isinstance(v, float) else hex(v)) + ("," if i + 1 < len(values) else "")
        if len(line) + len(t) > 116:
            out += line + "\n"
            line = " "
        line += t
    return out + line + "\n]\n"


def trig():
    n = 128  # steps in half a turn
    step = PI / n
    r = step / 2
    s1, s2 = Fraction(nearest(step)), Fraction(0)
    s2 = Fraction(nearest(step - s1))
    s3 = nearest(step - s1 - s2)
    sines = lambda u: (sincos(root(u))[0] / root(u) - 1) / u
    cosines = lambda u: (sincos(root(u))[1] - 1) / u
    s = fit(sines, 0, r * r, 2)
    c = fit(cosines, 0, r * r, 2, first=[-0.5])
    say("sin", worst(sines, s, 0, r * r) + 2 * math.log2(r), "cos", worst(cosines, c, 0, r * r) + 2 * math.log2(r))
    out = const("STEPS", nearest(n / PI), "steps in one radian; a step is pi / 128")
    out += const("STEP1", float(s1), "STEP1 + STEP2 + STEP3 is a step")
    out += const("STEP2", float(s2)) + const("STEP3", s3)
    out += const("TURN1", pair(2 * PI)[0]) + const("TURN2", pair(2 * PI)[1])
    for k, v in zip(("S3", "S5", "S7"), s):
        out += const(k, v)
    for k, v in zip(("C4", "C6"), c[1:]):
        out += const(k, v)
    t = []
    for i in range(2 * n):
        v = sincos(step * i)[0] if i % n else Fraction(0)
        if i % (n // 2) == 0:
            v = Fraction(round(v))
        t += pair(v)
    out += table("SINES", "f64", t, "sin(i * pi / 128) as the sum of two numbers")
    # x / (2 * pi) needs the bits of 1 / (2 * pi) from the first one that matters for x
    inv = int((1 << 1280) / (2 * PI))
    out += table("INV", "u64", [0] + [inv >> (1280 - 64 * (k + 1)) & (1 << 64) - 1 for k in range(20)],
                 "64 zeros and then the first 1280 bits of 1 / (2 * pi)")
    return out


def root(u):  # of a fraction, to 200 bits
    return Fraction(math.isqrt(int(u * (1 << 600))), 1 << 300)


def exps():
    n = 128
    r = LN2 / n / 2
    g = lambda u: (expm1(u) - u) / u / u
    e = fit(g, -r, r, 3)
    say("exp", worst(g, e, -r, r) + 2 * math.log2(r))
    l1 = Fraction(nearest(LN2 / n))
    out = const("PARTS", nearest(n / LN2), "steps of the table of powers in one unit")
    out += const("PART1", float(l1), "PART1 + PART2 is a step, ln(2) / 128") + const("PART2", nearest(LN2 / n - l1))
    for k, v in zip(("E2", "E3", "E4", "E5"), e):
        out += const(k, v)
    tb, tl = [], []
    for i in range(n):
        v = expm1(LN2 * i / n) + 1 if i else Fraction(1)
        hi = nearest(v)
        tb.append(X.bits(hi) - (i << 45) & (1 << 64) - 1)
        tl.append(nearest(v / Fraction(hi) - 1))
    out += table("POWERS", "u64", tb, "the bits of 2 ** (i / 128), less i << 45")
    out += table("TAILS", "f64", tl, "what is missing in POWERS, as a part of it")
    # Logarithms: 128 intervals, 1 lies where two of them meet, and both have the reciprocal 1.
    t, lo, hi = [], Fraction(0), Fraction(0)
    for i in range(n):
        a = Fraction(11, 16) + Fraction(i, 256) if i < 80 else 1 + Fraction(i - 80, 128)
        b = a + (Fraction(1, 256) if i < 80 else Fraction(1, 128))
        inv = cut(2 / (a + b), 7 if i < 80 else 8)
        if i in (79, 80):
            inv = Fraction(1)
        lo, hi = min(lo, a * inv - 1), max(hi, b * inv - 1)
        assert -Fraction(1, 128) <= a * inv - 1 and b * inv - 1 <= Fraction(1, 128)  # so x * inv - 1 is exact
        v = Fraction(X.log(float(1 / inv))[0], ONE) if float(1 / inv) == 1 / inv else -log_of(inv)
        h = cut(v, 42)
        t += [float(inv), float(h), nearest(v - h)]
    g = lambda u: (log_of(1 + u) - u + u * u / 2) / u**3
    l = fit(g, lo, hi, 6)
    say("log", worst(g, l, lo, hi) + 2 * math.log2(hi), "r in", float(lo), float(hi))
    h = cut(LN2, 42)
    out += const("LN2H", float(h), "LN2H + LN2L is ln(2), and LN2H has 42 bits") + const("LN2L", nearest(LN2 - h))
    for k, v in enumerate(l):
        out += const(f"L{k + 3}", v)
    out += table("LOGS", "f64", t, "c, -ln(c) to 42 bits and its rest, where c is about 1 / x")
    return out


def log_of(a):
    """The logarithm of a fraction near 1, exact to about 2**-250."""
    t = (a - 1) / (a + 1)
    m = round(t * (1 << 300))
    total, k, m2 = 0, 1, m * m >> 300
    while m and m != -1:
        total += m // k
        m = m * m2 >> 300
        k += 2
    return Fraction(2 * total, 1 << 300)


def atans():
    n = 64
    r = Fraction(1, 2 * n)
    t, bad = [], -999
    for i in range(n + 1):
        c = Fraction(i, n)
        base, slope = atan(c), 1 / (1 + c * c)
        def g(u):
            d = u / (1 + c * (c + u))  # atan(c + u) = atan(c) + atan(d)
            return (series(d) - slope * u) / u / u
        a = fit(g, -r, r, 6)
        if i == 0:
            a = [0.0 if k % 2 == 0 else v for k, v in enumerate(a)]
        bad = max(bad, worst(g, a, -r, r, 40) + (math.log2(r) if i == 0 else 2 * math.log2(r) - math.log2(max(c - r, r))))
        t += [*pair(base), *pair(slope), *a]
    say("atan", bad)
    out = const("HALF1", pair(PI / 2)[0], "pi / 2") + const("HALF2", pair(PI / 2)[1])
    out += table("ATANS", "f64", t, "atan(i / 64) in two parts, its slope in two parts, 7 further coefficients")
    return out


def series(d):  # atan of a small fraction
    m = round(d * (1 << 300))
    total, k, m2 = 0, 1, m * m >> 300
    while m and m != -1:
        total += m // k if k % 4 == 1 else -(m // k)
        m = m * m2 >> 300
        k += 2
    return Fraction(total, 1 << 300)


def say(*a):
    if "-v" in sys.argv:
        print(*a)


def main():
    stale = []
    for name, make in (("trig", trig), ("exp", exps), ("atan", atans)):
        path = os.path.join(SRC, f"math_{name}.huz")
        text = open(path).read()
        at = text.index("# ----")
        at = text.index("\n", at) + 1
        new = text[:at] + make()
        if new != text:
            stale.append(name)
            if "--check" not in sys.argv:
                open(path, "w").write(new)
    if stale and "--check" in sys.argv:
        sys.exit("not what tests/math/tables.py makes: " + ", ".join(f"src/math_{n}.huz" for n in stale))


if __name__ == "__main__":
    main()
