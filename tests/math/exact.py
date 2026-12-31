"""Elementary functions to more than 150 bits, with nothing but Python's whole numbers.

A real number is a pair (m, e) and stands for m * 2**e. The functions take floats, which are exact, and are
the judge in accuracy.py and the source of the tables that tables.py makes.
"""

import math
from fractions import Fraction
import struct
from functools import lru_cache

P = 256  # bits after the point in the fixed-point numbers below


def bits(x):
    return struct.unpack("<Q", struct.pack("<d", x))[0]


def from_bits(b):
    return struct.unpack("<d", struct.pack("<Q", b))[0]


def split(x):
    """x = m * 2**e with a whole m."""
    m, e = math.frexp(x)
    return int(m * (1 << 53)), e - 53


def shift(m, n):
    """m * 2**n, rounded down."""
    return m << n if n >= 0 else m >> -n


def fixed(v, p=P):
    return shift(v[0], v[1] + p)


def to_float(v):
    """The nearest float to m * 2**e, ties to even, also below 2**-1022."""
    m, e = v
    if m == 0:
        return 0.0
    a, sign = (m, 1.0) if m > 0 else (-m, -1.0)
    drop = max(a.bit_length() - 53, -1074 - e)
    if drop > 0:
        q = a >> drop
        rest = a - (q << drop)
        half = 1 << (drop - 1)
        q += rest > half or (rest == half and q & 1)
        a, e = q, e + drop
    if a.bit_length() + e > 1024:
        return sign * math.inf
    return sign * math.ldexp(a, e)


def ulps(got, v):
    """How far the float `got` is from v, in units in the last place of v."""
    m, e = v
    if math.isinf(got):
        sign = 1 if got > 0 else -1
        if Fraction(sign * m) * Fraction(2) ** e >= (1 << 1024) - (1 << 970):
            return 0.0  # the closest float is infinite too
        got_m, got_e = sign, 1024
    else:
        got_m, got_e = split(got)
    unit = max(abs(m).bit_length() + e - 53, -1074)  # as an exponent
    if unit > 971:
        unit = 971
    base = min(e, got_e, unit)
    d = (got_m << (got_e - base)) - (m << (e - base))
    d = abs(d)
    s = unit - base
    drop = max(d.bit_length() - 60, 0)
    return math.ldexp(d >> drop, drop - s)


# ---------------------------------------------------------------- constants
def _arctan_inv(n, p):
    """atan(1 / n) with p bits."""
    t = (1 << p) // n
    total, k, n2 = t, 1, n * n
    while t:
        t //= n2
        k += 2
        total += -(t // k) if k & 2 else t // k
    return total


@lru_cache(None)
def pi(p=P):
    q = p + 32
    return (16 * _arctan_inv(5, q) - 4 * _arctan_inv(239, q)) >> 32


@lru_cache(None)
def ln2(p=P):
    q = p + 32  # 2 * atanh(1 / 3)
    t = (2 << q) // 3
    total, k = t, 1
    while t:
        t //= 9
        k += 2
        total += t // k
    return total >> 32


# ---------------------------------------------------------------- fixed point
def _exp_small(r, p):
    """e**r for |r| < 1, all with p bits."""
    q = p + 24
    r = r << 24 >> 10  # e**r = (e**(r / 1024))**1024
    total = t = 1 << q
    k = 1
    while t:
        t = (t * r >> q) // k
        if t == -1:
            break
        total += t
        k += 1
    for _ in range(10):
        total = total * total >> q
    return total >> 24


def exp_fixed(x):
    """e**(x / 2**P) as (m, e)."""
    l2 = ln2()
    k = (2 * x + l2) // (2 * l2)
    q = P + 40  # x may be large: a more exact logarithm of 2
    r = ((x << 40) - k * ln2(q)) >> 40
    return _exp_small(r, P), k - P


def _sincos_small(r, p):
    """sin and cos of r, |r| < 1, with p bits."""
    q = p + 16
    r <<= 16
    r2 = r * r >> q
    s = t = r
    k = 1
    while t and t != -1:
        t = -(t * r2 >> q) // ((k + 1) * (k + 2))
        s += t
        k += 2
    c = t = 1 << q
    k = 0
    while t and t != -1:
        t = -(t * r2 >> q) // ((k + 1) * (k + 2))
        c += t
        k += 2
    return s >> 16, c >> 16


def sincos_fixed(m, e):
    """sin and cos of m * 2**e, with about 2 * P bits after the point."""
    p = 2 * P
    q = p + max(0, abs(m).bit_length() + e) + 8
    x = shift(m, e + q)
    half = pi(q) >> 1
    n = (2 * x + half) // (2 * half)
    r = (x - n * half) >> (q - p)
    s, c = _sincos_small(r, p)
    for _ in range(n & 3):
        s, c = c, -s
    return s, c


# ---------------------------------------------------------------- the functions
def sin(x):
    m, e = split(x)
    if abs(x) < 2**-100:  # x - x**3 / 6
        return (m << 256) - (m > 0), e - 256
    return sincos_fixed(m, e)[0], -2 * P


def cos(x):
    return sincos_fixed(*split(x))[1], -2 * P


def quotient(a, b, p=200):
    """a / b with at least p bits."""
    (m, e), (n, f) = a, b
    s = max(0, p + abs(n).bit_length() - abs(m).bit_length())
    return (m << s) // n, e - f - s


def tan(x):
    m, e = split(x)
    if abs(x) < 2**-100:
        return (m << 256) + (1 if m > 0 else -1), e - 256
    s, c = sincos_fixed(m, e)
    return quotient((s, 0), (c, 0))


def exp(x):
    m, e = split(x)
    if abs(x) < 2**-200:
        return (1 << 300) + (1 if m > 0 else -1), -300
    return exp_fixed(shift(m, e + P))


def log(x):
    m, e = split(x)
    guess = math.log(x)
    if guess == 0:
        return 0, 0
    g = fixed(split(guess), P)
    t, f = exp_fixed(-g)  # x * e**-guess = 1 + d with a tiny d
    d = shift(m * t, e + f + P) - (1 << P)
    d2 = d * d >> P
    d3 = d2 * d >> P
    return g + d - d2 // 2 + d3 // 3 - (d3 * d >> P) // 4, -P


def pow(x, y):  # x > 0
    m, e = split(y)
    l, f = log(x)
    return exp_fixed(shift(l * m, e + f + P))


def atan2(y, x):
    (m, e), (n, f) = split(y), split(x)
    guess = math.atan2(y, x)
    if x > 0 and abs(guess) < 2**-60:  # t - t**3 / 3
        t, g = quotient((m, e), (n, f), 300)
        cube = shift(t * t * t, 2 * g)
        return t - cube // 3, g
    s, c = sincos_fixed(*split(guess))
    base = min(e, f)
    m, n = m << (e - base), n << (f - base)
    d = ((m * c - n * s) << P) // (n * c + m * s)
    return fixed(split(guess), P) + d - ((d * d >> P) * d >> P) // 3, -P


def check():
    import random

    rng = random.Random(1)
    for _ in range(2000):
        x, y = rng.uniform(-20, 20), rng.uniform(-20, 20)
        a = abs(x) + 0.01
        for got, v in (
            (math.sin(x), sin(x)),
            (math.cos(x), cos(x)),
            (math.tan(x), tan(x)),
            (math.exp(x), exp(x)),
            (math.log(a), log(a)),
            (math.pow(a, y), pow(a, y)),
            (math.atan2(y, x), atan2(y, x)),
        ):
            assert ulps(got, v) < 4, (x, y, got, to_float(v))


if __name__ == "__main__":
    check()
    print("agrees with the C library to 4 ulp")
