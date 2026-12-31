"""Random huz programs, each with a model in Python that says what it must print.

Gen(seed, count) holds `count` tests test0, test1, ... Every test calls a random function with random
arguments and prints everything there is to see. The same tree of statements is written out twice: as
huz, and as Python that computes the same values with the rules of docs/language.md. So the model finds
mistakes of the front end too, not only differences between two ways to compile.

The programs are correct by construction: types, ownership, borrowing, ranges of numbers (kept with
interval arithmetic, so that only a few of them stop with an error), sizes of lists, running time.
"""
import ctypes
import functools
import math
import os
import random
import re
import signal
import struct
import time
import warnings
from fractions import Fraction

warnings.filterwarnings("ignore", category=SyntaxWarning)  # the texts of the model hold "1 is 1" and the like

# ---------------------------------------------------------------- the model: what the operations do
OVERFLOW, DIVISION, SHIFT = "integer overflow", "division by zero", "shift count out of range"
CAST, INDEX, NONE = "number does not fit the target type", "index out of range", "value is none"


class Stop(Exception):
    """The program stops with this error."""

    def __init__(self, text, line):
        self.text, self.line = text, line


class R:
    """A `!` name: a place inside another value. Variables are lists of one element, so both use [0]."""
    __slots__ = ("o", "k")

    def __init__(self, o, k):
        self.o, self.k = o, k

    def __getitem__(self, _):
        return self.o[self.k]

    def __setitem__(self, _, v):
        self.o[self.k] = v


def int_ops(name, bits, signed):
    lo, hi, mask = (-(1 << bits - 1), (1 << bits - 1) - 1, (1 << bits) - 1) if signed else (0, (1 << bits) - 1, (1 << bits) - 1)

    def check(v, line):
        if lo <= v <= hi:
            return v
        raise Stop(OVERFLOW, line)

    def wrap(v):
        return ((v - lo) & mask) + lo

    def convert(v, line):
        if isinstance(v, float):
            if v != v or v in (math.inf, -math.inf):
                raise Stop(CAST, line)
            v = int(v)
        if lo <= v <= hi:
            return v
        raise Stop(CAST, line)

    def div(a, b, line):
        if b == 0:
            raise Stop(DIVISION, line)
        q = abs(a) // abs(b)
        return check(-q if (a < 0) != (b < 0) else q, line)

    def shl(a, n, line):
        if 0 <= n < bits:
            return wrap(a << n)
        raise Stop(SHIFT, line)

    def shr(a, n, line):
        if 0 <= n < bits:
            return a >> n
        raise Stop(SHIFT, line)

    return {"k_" + name: check, "w_" + name: wrap, "c_" + name: convert, "div_" + name: div, "shl_" + name: shl, "shr_" + name: shr}


def rem(a, b, line, lo=1):
    if b == 0:
        raise Stop(DIVISION, line)
    if b == -1 and a == lo:
        raise Stop(OVERFLOW, line)  # like the division
    r = abs(a) % abs(b)
    return -r if a < 0 else r


def to_f32(x):
    try:
        return struct.unpack("f", struct.pack("f", x))[0]
    except OverflowError:
        return math.copysign(math.inf, x)


def fma32(a, b, c):
    exact = Fraction(a) * Fraction(b) + Fraction(c)
    if exact == 0:
        return math.fma(a, b, c)
    m, e = abs(exact), 0
    while m >= 1 << 24:
        m /= 2
        e += 1
    while m < 1 << 23 and e > -149:
        m *= 2
        e -= 1
    n = round(m)  # to even
    v = math.ldexp(n, e)
    return to_f32(-v if exact < 0 else v)


def fdiv(a, b):
    if b == 0:
        return math.nan if a == 0 or a != a else math.copysign(math.inf, a) * math.copysign(1.0, b)
    return a / b


def whole(f, x):
    return math.copysign(float(f(x)), x)


def fmod(a, b):
    return math.nan if b == 0 else math.fmod(a, b)


def float_text(v, single=False):
    """The fewest digits that give v again; from 1e16 on and below 0.0001 with an exponent."""
    if v != v:
        return "nan"
    if v in (math.inf, -math.inf):
        return "inf" if v > 0 else "-inf"
    s = repr(v)
    if single and v:
        for p in range(1, 10):
            m, e = f"{abs(v):.{p - 1}e}".split("e")
            near = [Fraction(int(m.replace(".", "")) + i) * Fraction(10) ** (int(e) - p + 1) for i in (0, -1, 1)]
            near = [x for x in near if to_f32(float(x)) == abs(v)]
            if near:
                s = repr(math.copysign(float(min(near, key=lambda x: abs(x - Fraction(abs(v))))), v))
                break
    m, _, e = s.partition("e")
    return m + ("" if e or "." in m else ".0") + ("e" + e if e else "")


def text(v, t, inside=False):
    k = t.k
    if k == "int":
        return str(v)
    if k == "str":
        return f'"{v}"' if inside else v
    if k == "bool":
        return "true" if v else "false"
    if k == "float":
        return float_text(v, t.name == "f32")
    if k == "opt":
        return "none" if v is None else text(v, t.el, inside)
    if k == "box":
        return text(v[0], t.el, inside)
    if k == "list":
        return "[" + ", ".join(text(x, t.el, True) for x in v) + "]"
    if k == "tup":
        return "(" + ", ".join(text(x, p, True) for x, p in zip(v, t.parts)) + ")"
    if k == "rec":
        return t.name + "(" + ", ".join(f"{n}: {text(x, p, True)}" for x, p, n in zip(v, t.parts, t.names)) + ")"
    if k == "kind":
        name, parts = t.cases[v[0]]
        return name + ("(" + ", ".join(text(x, p, True) for x, p in zip(v[1:], parts)) + ")" if parts else "")
    raise AssertionError(k)


def cp(v):
    return [cp(x) for x in v] if isinstance(v, list) else dict((k, cp(x)) for k, x in v.items()) if isinstance(v, dict) else v


def at(xs, i, line):
    if 0 <= i < len(xs):
        return xs[i]
    raise Stop(INDEX, line)


def ix(xs, i, line, more=0):
    if 0 <= i < len(xs) + more:
        return i
    raise Stop(INDEX, line)


def cut(s, n, line):
    if n < 0:
        raise Stop("negative length", line)
    return s[:n]


def byte(s, i, line):
    return ord(at(s, i, line))


def part(s, a, b, line):
    b = len(s) if b is None else b
    if 0 <= a <= b <= len(s):
        return s[a:b]
    raise Stop(INDEX, line)


def must(v, line):
    if v is None:
        raise Stop(NONE, line)
    return v


def to_int(s):
    d = s[1:] if s[:1] in ("-", "+") else s
    if not d or not all("0" <= c <= "9" for c in d):
        return None
    v = int(s)
    return v if -(1 << 63) <= v < 1 << 63 else None


def to_u64(s):
    d = s[1:] if s[:1] == "+" else s
    if not d or not all("0" <= c <= "9" for c in d):
        return None
    return int(s) if int(s) < 1 << 64 else None


def to_f64(s):
    return float(s) if re.fullmatch(r"[+-]?([0-9]+\.?[0-9]*|\.[0-9]+)([eE][+-]?[0-9]+)?", s) else None


def bits(v):
    return struct.unpack("Q", struct.pack("d", v))[0]


def from_bits(v):
    return struct.unpack("d", struct.pack("Q", v))[0]


def clz(v, n):  # in a type of n bits
    return n - (v & (1 << n) - 1).bit_length()


def ctz(v, n):
    v &= (1 << n) - 1
    return (v & -v).bit_length() - 1 if v else n


def popcount(v, n):
    return (v & (1 << n) - 1).bit_count()


def order(a, b, t):
    """Negative, 0 or positive: the first difference decides."""
    if t.k == "opt":
        return order(a, b, t.el) if a is not None and b is not None else (a is not None) - (b is not None)
    if t.k == "list":
        for x, y in zip(a, b):
            if x != y:
                return order(x, y, t.el)
        return len(a) - len(b)
    if t.k in ("tup", "rec"):
        return next((order(x, y, p) for x, y, p in zip(a, b, t.parts) if x != y), 0)
    if t.k == "box":
        return order(a[0], b[0], t.el)
    return (a > b) - (a < b)


def arrange(xs, t):
    xs.sort(key=functools.cmp_to_key(lambda a, b: order(a, b, t)))


# Functions of the program that many places use: with the model's text for each.
LIB = {
    "short_": ["fun short_(s: str) str = copy s[..min(s.len, 60)]"],
    "either_": ["fun either_[T](c: bool, own a: T, own b: T) T", "  if c: ret a", "  ret b"],
    "twice_": ["fun twice_[T](x: T) [T] = [copy x, copy x]"],
    "count_": ["fun count_[T](xs: [T], x: T) int", "  n := 0", "  for y in xs", "    if y == x: n += 1", "  ret n"],
    "from_text_": ['fun from_text_(n: u64) u64 = must("{n}".to_u64())'],
    "biggest_": ["fun biggest_[T](xs: [T]) T?", "  if xs.len == 0: ret none", "  at := 0", "  for i, x in xs", "    if x > xs[at]: at = i", "  ret copy xs[at]"],
}


def either_(c, a, b):
    return a if c else b


def biggest_(xs, t):
    m = None
    for i, x in enumerate(xs):
        if m is None or order(x, xs[m], t) > 0:
            m = i
    return None if m is None else cp(xs[m])


def lines(s):
    parts = s.split("\n")
    last = parts.pop()
    return [p[:-1] if p[-1:] == "\r" else p for p in parts] + [last] * (last != "")


def find(s, t):
    i = s.find(t)
    return None if i < 0 else i


def index(xs, v):
    return xs.index(v) if v in xs else None


def aslist(s):
    return [ord(c) for c in s]


def entry(m, k, empty):
    if k not in m:
        m[k] = empty
    return k


def swap(a, i, b, j):
    a[i], b[j] = b[j], a[i]


def isum(xs, lo, hi):
    t = 0
    for x in xs:
        t += x
        if not lo <= t <= hi:
            raise Stop(OVERFLOW, 0)  # the line belongs to the prelude
    return t


BLANK = "".join(map(chr, range(33)))


def steps(a, b, by, rev):
    r = range(a, b, by)
    return reversed(r) if rev else r


def new_model():
    g = {k: v for k, v in globals().items() if not k.startswith("_")}
    for t in INTS:
        g.update(int_ops(t.name, t.bits, t.signed))
    return g


# ---------------------------------------------------------------- types
class Ty:
    __slots__ = ("k", "name", "el", "key", "parts", "names", "cases", "lo", "hi", "bits", "signed", "pod")

    def __init__(self, k, name, el=None, key=None, parts=None, names=None, cases=None, pod=True):
        self.k, self.name, self.el, self.key, self.parts, self.names, self.cases, self.pod = k, name, el, key, parts, names, cases, pod


def int_type(name, bits, signed):
    t = Ty("int", name)
    t.bits, t.signed = bits, signed
    t.lo, t.hi = (-(1 << bits - 1), (1 << bits - 1) - 1) if signed else (0, (1 << bits) - 1)
    return t


INTS = [int_type(n, b, s) for n, b, s in (("int", 64, True), ("i8", 8, True), ("i16", 16, True), ("i32", 32, True),
                                          ("u8", 8, False), ("u16", 16, False), ("u32", 32, False), ("u64", 64, False))]
INT, I8, I16, I32, U8, U16, U32, U64 = INTS
F64, F32, BOOL, STR = Ty("float", "f64"), Ty("float", "f32"), Ty("bool", "bool"), Ty("str", "str", pod=False)
_made = {}


def made(k, name, **kw):
    if name not in _made:
        _made[name] = Ty(k, name, **kw)
    return _made[name]


def ls(t): return made("list", f"[{t.name}]", el=t, pod=False)
def opt(t): return made("opt", f"{t.name}?", el=t, pod=t.pod)
def box(t): return made("box", f"^{t.name}", el=t, pod=False)
def tup(*p): return made("tup", "(" + ", ".join(t.name for t in p) + ")", parts=p, pod=all(t.pod for t in p))
def mp(k, v): return made("map", f"{{{k.name}: {v.name}}}", key=k, el=v, pod=False)


def ordered(t):  # has < and the model can do it: no floats, because of nan
    return t.k in ("int", "bool", "str") or t.k in ("list", "opt", "box") and ordered(t.el) or t.k in ("tup", "rec") and all(ordered(p) for p in t.parts)


def nominal(t):  # the range of whole numbers stored in fields, elements, parameters and results
    return (-100, 100) if t.signed else (0, 100)


# ---------------------------------------------------------------- the tree of a program
LINE, TEXT = "\x0e", "\x0f"  # in the Python text: number and text of the line in the huz file
KEY, PLACE = "\x02", "\x03"   # before a part that is a place: "container, key" and "container[key]"
AT = "\x04"                    # around a line number that counts from the first function
MARK, END = "\\n@@", 999999    # comes before the number of a test in the output, and the number at the end of the program


class E:
    """An expression: huz and Python text with places \\x10, \\x11, ... for its parts."""
    __slots__ = ("t", "hz", "py", "kids", "p", "lo", "hi", "known", "open", "fresh", "prod", "ml", "big", "cont", "key", "root", "var", "lends")

    def __init__(self, t, hz, py, kids=(), p=12, lo=None, hi=None, known=None, open=False, fresh=True, ml=0, big=False):
        self.t, self.hz, self.py, self.kids, self.p, self.lo, self.hi = t, hz, py, list(kids), p, lo, hi
        self.known, self.open, self.fresh, self.ml, self.big = known, open, fresh, ml, big
        self.prod = False       # a product of floats
        self.cont = self.key = None  # Python: the place is cont[key]
        self.root = self.var = None  # the variable it is part of; var if it is all of it
        self.lends = ()         # the parts whose value this may be, so that it borrows from them


def slot(i):
    return chr(0x10 + i if i < 16 else 0xE000 + i)


def fill(s, kids, py):
    """Put the parts into a template. A part is (tree, weakest operator that needs no parentheses)."""
    for i, (k, p) in enumerate(kids):
        c = slot(i)
        if c not in s:
            continue
        if KEY + c in s:  # the place itself: container, key
            s = s.replace(KEY + c, fill(k.cont + ", " + k.key, k.kids, True))
        if PLACE + c in s:
            s = s.replace(PLACE + c, fill(f"{k.cont}[{k.key}]", k.kids, True))
        if c in s:
            u = fill(k.py if py else k.hz, k.kids, py)
            s = s.replace(c, u if py or k.p >= p else f"({u})")
    return s


def out(n, py):
    return fill(n.py if py else n.hz, n.kids, py)


class Part:
    """One line of huz with what belongs to it: Python lines before, a Python header, a block."""
    __slots__ = ("hz", "pre", "head", "inner", "body", "sub", "off", "kids", "inline")

    def __init__(self, hz, pre=(), head=None, inner=(), body=None, sub=0, kids=(), inline=False):
        self.hz, self.pre, self.head, self.inner, self.body, self.sub, self.kids, self.inline = hz, list(pre), head, list(inner), body, sub, list(kids), inline
        self.off = False


class St:
    """A statement. why: "end" leaves the block, "step" moves a loop on (only the whole loop can be left out).
    spare: something simple to put in its place. off: 0 as it is, 1 the spare one if there is any, 2 nothing."""
    __slots__ = ("parts", "off", "why", "spare")

    def __init__(self, *parts, why="", spare=None):
        self.parts, self.off, self.why, self.spare = list(parts), 0, why, spare

    def drop(self):
        self.off = 1 if not self.off and self.spare else 2


def line(hz, *py, kids=(), spare=None):
    return St(Part(hz, py, kids=kids), spare=spare)


class Var:
    def __init__(self, hz, py, t, mode="own", lo=None, hi=None, ml=0, known=None, depth=0):
        self.hz, self.py, self.t, self.mode, self.lo, self.hi, self.ml, self.known, self.depth = hz, py, t, mode, lo, hi, ml, known, depth
        self.frozen = self.fixed = 0  # borrowed right now; its length must stay right now
        self.dead = self.big = False
        self.roots = ()               # the variables that this name borrows from
        self.below = None             # a loop counter: (list, a, b): self + d is inside the list if a <= d <= b


class Fn:
    def __init__(self, name):
        self.name, self.params, self.ret, self.lo, self.hi, self.cost, self.body, self.style = name, [], None, None, None, 1, [], ""


# ---------------------------------------------------------------- the generator
WORDS = ["", "", "a", "b", "ab", "#", ".", "x,y", "1,2,3", "12", "-7", "hello", "two words", " x ", "a,b,,c", "l1\\nl2\\n", "abcabcabc", "The end", "0123456789abcdef", "a longer piece of text, with 40 bytes...."]
FLOATS = ["1.5e3", "1e22", "0.1", "3.", ".5", ".", "", "inf", "nan", "-0.0", "1e400", "-1e400", "4.9e-324", "1e-400", "2e-324", "3e-324", "1_000", "1e", "1e+", "--1", " 1",
          "+1.5", "1E5", "1.5e+3", "1.5e-3", "9007199254740993", "123456789012345678901234567890", "0.000000000000000000000000000001", "1.7976931348623157e308", "1.7976931348623159e308",
          "2.2250738585072014e-308", "00.5", "5.e3", "12345.678901234567", "8.5e-5", "0.0001", "9999999999999998", "1e16", "123456789012345.6", "7.0e-10", "1.1754943508222875e-38"]
SMALL = [0, 0, 0, 1, 1, 1, 2, 2, 3, 4, 5, 7, 8, 9, 10, 13, 15, 16, 31, 32, 50, 64, 99, 100]


class Gen:
    per = 1      # so many tests for each function
    seconds = 2  # for each test in the model

    def __init__(self, seed, count):
        self.r = random.Random(seed)
        self.seed, self.count = seed, count
        self.model = new_model()
        self.fns, self.tests, self.shows, self.helpers, self.path_cache, self.nid, self.consts = [], [], {}, {}, {}, 0, []
        self.make_types()
        self.consts = []
        for i in range(self.r.randrange(4, 9)):
            t = self.pick([INT, INT, INT, U8, I32, U64, F64, F32, BOOL, STR, STR])
            e = self.literal(t)
            self.consts.append((f"K{i}", t, e))
        for i in range(count):
            if i % self.per == 0:
                self.fns.append(self.function(i // self.per))
            self.tests.append(self.test(i))

    # ---- small helpers
    def chance(self, p): return self.r.random() < p
    def pick(self, xs): return xs[self.r.randrange(len(xs))]

    def choose(self, table):  # [(weight, function)]: the first that finds something to do
        table = list(table)
        while table:
            x = self.r.random() * sum(w for w, _ in table)
            for i, (w, f) in enumerate(table):
                x -= w
                if x < 0 or i == len(table) - 1:
                    break
            v = f()
            if v is not None:
                return v
            table.pop(i)
        return None

    def name(self, t):
        self.nid += 1
        letter = {"int": "n", "float": "d", "bool": "b", "str": "s", "list": "xs", "map": "m", "opt": "o", "tup": "t", "rec": "r", "kind": "k", "box": "x"}[t.k]
        return f"{letter}{self.nid}"

    def make_types(self):
        r = self.r
        _made.clear()
        self.recs, self.kinds, self.tables = [], [], []  # tables: records with a map, only used by maps.py
        for i in range(7):
            n = r.randrange(1, 6)
            parts = [self.any_type(1) for _ in range(n)]
            t = Ty("rec", f"Rec{i}", parts=parts, names=[f"{'abcdefg'[j]}{i}" for j in range(n)], pod=all(p.pod for p in parts))
            self.recs.append(t)
            cases = [(f"C{i}{'abcdefg'[j]}", [self.any_type(1) for _ in range(r.choice([0, 1, 1, 2, 3]))]) for j in range(r.randrange(2, 7))]
            self.kinds.append(Ty("kind", f"Kind{i}", cases=cases, pod=all(p.pod for _, ps in cases for p in ps)))
        self.pool = [ls(INT), ls(INT), ls(U8), ls(I32), ls(F64), ls(STR), ls(STR), ls(BOOL), opt(INT), opt(STR), ls(ls(INT)), box(INT)]
        self.pool += [self.compound(2) for _ in range(14)]
        self.tid = {}

    def scalar(self):
        return self.choose([(50, lambda: self.pick([INT, INT, INT] + INTS)), (10, lambda: BOOL), (10, lambda: self.pick([F64, F64, F32]))])

    def compound(self, d):
        r = self.r
        return self.choose([
            (5, lambda: ls(self.any_type(d - 1))),
            (3, lambda: opt(self.pick([self.scalar(), STR, self.pick(self.recs) if self.recs else INT, tup(self.scalar(), STR)]))),
            (3, lambda: tup(*[self.any_type(0) for _ in range(r.randrange(2, 4))])),
            (3, lambda: self.pick(self.recs) if self.recs else None),
            (3, lambda: self.pick(self.kinds) if self.kinds else None),
            (1, lambda: box(self.pick([INT, U8, STR, ls(INT)]))),
        ])

    def any_type(self, d):
        if d > 0 and self.chance(.35):
            return self.compound(d)
        return STR if self.chance(.25) else self.scalar()

    def var_type(self):
        return self.choose([(45, self.scalar), (14, lambda: STR), (41, lambda: self.pick(self.pool + self.recs + self.kinds))])

    def printable(self, t):  # maps are not: their order is not defined
        return t.k != "map" and t not in self.tables

    def ty(self, t):  # the type in the Python text
        if id(t) not in self.tid:
            n = f"T_{len(self.tid)}"
            self.tid[id(t)] = n
            self.model[n] = t
        return self.tid[id(t)]

    # ---- expressions
    def mk(self, t, hz, py, kids, p, lo=None, hi=None, open=None, **kw):
        """A new expression; None if the compiler could see that it always stops with an error."""
        es = [k for k, _ in kids]
        e = E(t, hz, py, kids, p, lo, hi, **kw)
        e.open = all(k.open for k in es) if open is None else open
        if es and t.k in ("int", "float", "bool") and all(k.known is not None for k in es):
            try:
                s = py
                for i, k in enumerate(es):
                    s = s.replace(slot(i), f"({k.known!r})")
                e.known = eval(s.replace(LINE, "0"), self.model)
            except Stop:
                return None
            if t.k == "int":
                e.lo = e.hi = e.known
        return e

    def lit(self, t, v):
        if t.k == "int":
            hz = str(v) if self.chance(.95) or abs(v) > 1 << 40 else ("-" if v < 0 else "") + self.pick([hex, bin])(abs(v))
            if t is U8 and 97 <= v <= 122 and self.chance(.5):
                hz = f"'{chr(v)}'"
                return E(t, hz, str(v), lo=v, hi=v, known=v)
            return E(t, hz, f"({v})", p=12 if v >= 0 else 11, lo=v, hi=v, known=v, open=True)
        if t.k == "float":
            w = to_f32(v) if t is F32 else v
            return E(t, float_text(v), f"({w!r})", p=12 if v >= 0 else 11, lo=v, hi=v, known=w, open=True)
        if t.k == "bool":
            return E(t, "true" if v else "false", str(v), known=v)
        s = v.encode().decode("unicode_escape")
        return E(STR, '"' + v + '"', repr(s), ml=len(s))

    def literal(self, t):
        r = self.r
        if self.chance(.05):
            cs = [c for c in self.consts if c[1] is t]
            if cs:
                n, _, e = self.pick(cs)
                return E(t, n, e.py, lo=e.lo, hi=e.hi, known=e.known, ml=e.ml)
        if t.k == "int":
            c = r.random()
            if c < .03:
                return self.lit(t, self.pick([t.hi, t.lo, t.hi - 1, t.lo + 1, t.hi // 2, t.hi // 2 + 1]))
            v = self.pick(SMALL)
            return self.lit(t, -v if t.signed and c < .25 else v)
        if t.k == "float":
            v = self.pick([0.0, 1.0, 2.0, 0.5, 0.25, 1.5, 3.0, 10.0, 0.1, 0.3, 2.7, 100.0, 1e-3, 7.0])
            return self.lit(t, -v if self.chance(.2) else v)
        if t.k == "bool":
            return self.lit(t, self.chance(.5))
        return self.lit(t, self.pick(WORDS))

    def closed(self, e):  # give an open literal its type, where the place does not
        if e.open and e.t not in (INT, F64):
            return E(e.t, e.t.name + "(\x10)", "\x10", [(e, -9)], lo=e.lo, hi=e.hi, known=e.known)
        return e

    def visible(self):
        seen, vs = set(), []
        for v in reversed(self.scope):
            if v.hz not in seen:
                seen.add(v.hz)
                if not v.dead:
                    vs.append(v)
        return vs

    def paths(self, t, want, d=3):  # ways from a value of type t down to parts of type want
        key = (t.name, want.name, d)
        if key not in self.path_cache:
            ps = [()] if t is want else []
            if d:
                steps_ = [(("f", i), p) for i, p in enumerate(t.parts)] if t.k in ("tup", "rec") else [(("e",), t.el)] if t.k == "list" else [(("b",), t.el)] if t.k == "box" else []
                for s, p in steps_:
                    ps += [(s,) + q for q in self.paths(p, want, d - 1)]
            self.path_cache[key] = ps
        return self.path_cache[key]

    def whole(self, v):
        e = E(v.t, v.hz, v.py + "[0]", lo=v.lo, hi=v.hi, known=v.known, fresh=False, ml=v.ml, big=v.big)
        e.cont, e.key, e.root, e.var = v.py, "0", v, v
        if v.t.k in ("int", "float", "bool", "str"):
            e.fresh = True
        return e

    def step(self, e, s, d):
        t = e.t
        if s[0] == "f":
            hz, p, key = ("\x10." + (t.names[s[1]] if t.k == "rec" else str(s[1]))), t.parts[s[1]], str(s[1])
            q = E(p, hz, f"\x10[{key}]", [(e, 12)], fresh=False)
        elif s[0] == "b":
            q = E(t.el, "\x10.it", "\x10[0]", [(e, 12)], fresh=False)
            key, p = "0", t.el
        else:
            i = self.index_for(e, d)
            if i is None:
                return None
            p, key = t.el, f"ix(\x10, \x11, {LINE})"
            q = E(p, "\x10[\x11]", f"at(\x10, \x11, {LINE})", [(e, 12), (i, -9)], fresh=False)
        q.cont, q.key, q.root = "\x10", key, e.root
        if p.k == "int":
            q.lo, q.hi = nominal(p)
        if p.k == "float":
            q.lo, q.hi = -1e6, 1e6
        if p.k in ("int", "float", "bool", "str"):
            q.fresh = True
        return q

    def index_for(self, e, d):
        """An index that is inside e (nearly always)."""
        r, v = self.r, e.var
        found = [c for c in self.visible() if c.below and v is not None and c.below[0] is v]
        if found and self.chance(.8):
            c = self.pick(found)
            _, a, b = c.below
            lo, hi = a - self.chance(.02), b + self.chance(.02)
            k = r.randrange(lo, hi + 1) if self.chance(.5) else 0
            w = self.whole(c)
            return w if k == 0 else E(c.t, f"\x10 {'+' if k > 0 else '-'} {abs(k)}", f"(\x10 + {k})", [(w, 9)], p=9)
        n = e.ml
        if n == 0:
            if not self.chance(.03):
                return None
            n = 2
        if self.chance(.5):
            k = r.randrange(n)
            return self.lit(INT, k) if self.chance(.98) else self.lit(INT, n + 3)
        t = self.pick([INT, INT, INT, U8, I32, U64])
        i = self.num(t, d - 1)
        return self.fit(i, 0, n - 1)

    def place(self, t, d, mut=False, elements=True):
        """A variable of type t, or a part of one. mut: one that may change now."""
        found = []
        for v in self.visible():
            if mut and (v.mode in ("borrow", "iter") or v.frozen):
                continue
            for p in self.paths(v.t, t):
                if elements or ("e",) not in p:
                    found.append((v, p))
        if not found:
            return None
        direct = [f for f in found if not f[1]]
        v, p = self.pick(direct) if direct and self.chance(.6) else self.pick(found)
        e = self.whole(v)
        for s in p:
            e = self.step(e, s, d)
            if e is None:
                return None
        self.touched.append(v)
        return e

    def fit(self, e, lo, hi):
        """Bring a whole number into a range."""
        t = e.t
        if e.lo >= lo and e.hi <= hi:
            return e
        e = self.closed(e)
        n = hi + 1
        table = []
        if e.lo >= 0 and lo <= 0 and 0 < hi < t.hi:
            table.append((4, lambda: self.mk(t, f"\x10 % {n}", f"rem(\x10, {n}, {LINE})", [(e, 10)], 10, 0, min(hi, e.hi), open=e.open)))
            if n & hi == 0:
                table.append((4, lambda: self.mk(t, f"\x10 & {hi}", f"(\x10 & {hi})", [(e, 7)], 7, 0, hi, open=e.open)))
        if t.signed and lo <= -hi and 0 < hi < t.hi:
            table.append((4, lambda: self.mk(t, f"\x10 % {n}", f"rem(\x10, {n}, {LINE})", [(e, 10)], 10, -hi, hi, open=e.open)))
        if t.signed and lo == 0 and 0 < hi < t.hi and e.lo < 0:
            table.append((3, lambda: self.mk(t, f"abs(\x10 % {n})", f"abs(rem(\x10, {n}, {LINE}))", [(e, 10)], 12, 0, hi, open=e.open)))
            if n & hi == 0:
                table.append((3, lambda: self.mk(t, f"\x10 & {hi}", f"(\x10 & {hi})", [(e, 7)], 7, 0, hi, open=e.open)))
        if lo >= t.lo and hi <= t.hi:
            table.append((2, lambda: self.mk(t, f"min(max(\x10, {lo}), {hi})", f"min(max(\x10, {lo}), {hi})", [(e, -9)], 12, max(lo, min(e.lo, hi)), min(hi, max(e.hi, lo)), open=e.open)))
        q = self.choose(table) if table else None
        return q if q is not None else self.lit(t, min(max(0, lo), hi))

    def num(self, t, d):
        """A whole number of type t."""
        r = self.r
        if d <= 0 or self.chance(.2):
            return self.leaf(t, d)
        q = self.choose([
            (40, lambda: self.arith(t, d)),
            (5, lambda: self.unary(t, d)),
            (5, lambda: self.minmax(t, d)),
            (7, lambda: self.convert(t, d)),
            (9, lambda: self.if_value(t, d, lambda: self.num(t, d - 1))),
            (6, lambda: self.measure(t, d)),
            (7, lambda: self.call(t, d)),
            (5, lambda: self.unwrap(t, d)),
            (4, lambda: self.bit_work(t, d)),
            (12, lambda: self.leaf(t, d)),
        ])
        return q

    def bit_work(self, t, d):
        if t is INT:
            u = self.pick(INTS)
            a = self.closed(self.num(u, d - 1))
            f = self.pick(["popcount", "clz", "ctz"])
            return self.mk(INT, f"{f}(\x10)", f"{f}(\x10, {u.bits})", [(a, -9)], 12, 0, u.bits, open=False)
        if t is U64:
            c = self.r.randrange(4)
            if c == 0:
                a, b = self.num(U64, d - 1), self.num(U64, d - 1)
                return self.mk(U64, "mulhi(\x10, \x11)", "(\x10 * \x11 >> 64)", [(a, -9), (b, -9)], 12, 0, max(0, a.hi * b.hi >> 64), open=False)
            if c == 1:
                a = self.fit(self.num(INT, d - 1), -1000000, 1000000)
                return self.mk(U64, "bits(f64(\x10))", "bits(float(\x10))", [(a, -9)], 12, 0, U64.hi, open=False)
            if c == 2:
                return self.mk(U64, "bits(\x10)", "bits(\x10)", [(self.lit(F64, self.pick([0.0, 1.0, -1.0, 0.1, 1e300, -2.5])), -9)], 12, 0, U64.hi, open=False)
            a = self.num(U64, d - 1)
            return self.mk(U64, "from_text_(\x10)", "\x10", [(a, -9)], 12, a.lo, a.hi, open=False)
        return None

    def leaf(self, t, d):
        e = self.place(t, d) if self.chance(.75) else None
        return e if e is not None else self.literal(t)

    def arith(self, t, d):
        r = self.r
        op = self.pick("+ + + - - - * * / % & | ^ << >>".split())
        a = self.num(t, d - 1)
        clamp = lambda x: min(max(x, t.lo), t.hi)
        if op in "+-*":
            b = self.num(t, d - 1)
            if op == "+":
                lo, hi = a.lo + b.lo, a.hi + b.hi
            elif op == "-":
                lo, hi = a.lo - b.hi, a.hi - b.lo
            else:
                c = [x * y for x in (a.lo, a.hi) for y in (b.lo, b.hi)]
                lo, hi = min(c), max(c)
            p = 10 if op == "*" else 9
            if self.chance(.04) or ((lo < t.lo or hi > t.hi) and not self.chance(.05)):
                if a.open and b.open:
                    a = self.closed(a)
                inside = t.lo <= lo and hi <= t.hi
                return self.mk(t, f"\x10 {op}% \x11", f"w_{t.name}(\x10 {op} \x11)", [(a, p), (b, p + 1)], p, lo if inside else t.lo, hi if inside else t.hi)
            return self.mk(t, f"\x10 {op} \x11", f"k_{t.name}(\x10 {op} \x11, {LINE})", [(a, p), (b, p + 1)], p, clamp(lo), clamp(hi))
        if op in "/%":
            if self.chance(.65):
                b = self.lit(t, self.pick([1, 2, 2, 3, 4, 5, 7, 8, 10, 16, 100] + ([-1, -2, -3, -10] if t.signed else [])))
            else:
                b = self.num(t, d - 1)
                if b.lo <= 0 <= b.hi and not self.chance(.04):
                    b = self.fit(b, 0, 9)
                    b = self.mk(t, "\x10 + 1", f"k_{t.name}(\x10 + 1, {LINE})", [(b, 9)], 9, 1, b.hi + 1)
                    if b is None:
                        return None
            m = max(abs(a.lo), abs(a.hi))
            if op == "/":
                lo, hi = (-m if a.lo < 0 or b.lo < 0 else 0), m
                if a.lo == t.lo and t.signed and b.lo <= -1 <= b.hi and not self.chance(.05):
                    return None
                return self.mk(t, "\x10 / \x11", f"div_{t.name}(\x10, \x11, {LINE})", [(a, 10), (b, 11)], 10, clamp(lo), clamp(hi))
            k = min(m, max(abs(b.lo), abs(b.hi)) - 1)
            return self.mk(t, "\x10 % \x11", f"rem(\x10, \x11, {LINE}, {t.lo})", [(a, 10), (b, 11)], 10, -k if a.lo < 0 else 0, max(k, 0))
        if op in "&|^":
            b = self.num(t, d - 1)
            p = {"&": 7, "^": 6, "|": 5}[op]
            if a.lo >= 0 and b.lo >= 0:
                lo, hi = 0, min(a.hi, b.hi) if op == "&" else (1 << max(a.hi, b.hi).bit_length()) - 1
            else:
                k = max(max(abs(x), abs(x + 1)).bit_length() for x in (a.lo, a.hi, b.lo, b.hi))
                lo, hi = max(t.lo, -(1 << k)), min(t.hi, (1 << k) - 1)
            return self.mk(t, f"\x10 {op} \x11", f"(\x10 {op} \x11)", [(a, p), (b, p + 1)], p, lo, hi)
        a = self.closed(a)
        n = self.lit(t, r.randrange(0, min(t.bits, 9))) if self.chance(.7) else self.fit(self.num(t, d - 1), 0, t.bits - 1)
        if self.chance(.01):
            n = self.num(t, d - 1)
        if op == "<<":
            hi = a.hi << min(max(n.hi, 0), 64)
            ok = a.lo >= 0 and hi <= t.hi and n.lo >= 0
            return self.mk(t, "\x10 << \x11", f"shl_{t.name}(\x10, \x11, {LINE})", [(a, 8), (n, 9)], 8, 0 if ok else t.lo, hi if ok else t.hi)
        return self.mk(t, "\x10 >> \x11", f"shr_{t.name}(\x10, \x11, {LINE})", [(a, 8), (n, 9)], 8, min(a.lo, 0) if a.lo < 0 else 0, max(a.hi, 0))

    def unary(self, t, d):
        a = self.num(t, d - 1)
        if t.signed and self.chance(.7):
            if a.lo == t.lo and not self.chance(.1):
                return None
            return self.mk(t, "-\x10", f"k_{t.name}(-\x10, {LINE})", [(a, 12)], 11, -a.hi, min(t.hi, -a.lo))
        a = self.closed(a)
        if t.signed:
            return self.mk(t, "~\x10", "(~\x10)", [(a, 11)], 11, ~a.hi, ~a.lo)
        return self.mk(t, "~\x10", f"({t.hi} - \x10)", [(a, 11)], 11, t.hi - a.hi, t.hi - a.lo)

    def minmax(self, t, d):
        if t.signed and self.chance(.3):
            a = self.num(t, d - 1)
            if a.lo == t.lo and not self.chance(.1):
                return None
            a = self.closed(a)
            return self.mk(t, "abs(\x10)", f"k_{t.name}(abs(\x10), {LINE})", [(a, -9)], 12, 0, min(t.hi, max(abs(a.lo), abs(a.hi))))
        f = self.pick(["min", "max"])
        es = [self.closed(self.num(t, d - 1)) for _ in range(self.pick([2, 2, 3]))]
        g = min if f == "min" else max
        args = ", ".join(slot(i) for i in range(len(es)))
        return self.mk(t, f"{f}({args})", f"{f}({args})", [(e, -9) for e in es], 12, g(e.lo for e in es), g(e.hi for e in es))

    def convert(self, t, d):
        if self.chance(.12):  # from a float
            a = self.closed(self.flt(F64, d - 1))
            lim = min(100, t.hi)
            low = -lim if t.signed else 0
            return self.mk(t, f"{t.name}(min(max(\x10, {low}.0), {lim}.0))", f"c_{t.name}(min(max(\x10, {low}.0), {lim}.0), {LINE})", [(a, -9)], 12, low, lim, open=False)
        u = self.pick(INTS)
        a = self.closed(self.num(u, d - 1))
        if a.lo < t.lo or a.hi > t.hi:
            if self.chance(.5):
                return self.mk(t, f"{t.name}%(\x10)", f"w_{t.name}(\x10)", [(a, -9)], 12, t.lo, t.hi, open=False)
            if not self.chance(.05):
                a = self.closed(self.fit(a, max(t.lo, -100 if u.signed else 0), 100))
        return self.mk(t, f"{t.name}(\x10)", f"c_{t.name}(\x10, {LINE})", [(a, -9)], 12, max(t.lo, a.lo), min(t.hi, a.hi), open=False)

    def measure(self, t, d):  # numbers about texts and lists
        if t is U8 and self.chance(.8):
            s = self.place(STR, d)
            if s is None:
                return None
            i = self.index_for(s, d)
            if i is None:
                return None
            return self.mk(U8, "\x10[\x11]", f"byte(\x10, \x11, {LINE})", [(s, 12), (i, -9)], 12, 0, 127, open=False)
        if t is not INT:
            return None
        c = self.r.random()
        if c < .1:
            vs = [v for v in self.visible() if v.t.k == "list" and v.t.el.k != "float"]
            if not vs:
                return None
            v = self.pick(vs)
            self.touched.append(v)
            x = self.look(v.t.el, d - 1)
            return x and self.mk(INT, "count_(\x10, \x11)", "\x10.count(\x11)", [(self.whole(v), -9), (x, -9)], 12, 0, 100000, open=False)
        if c < .35:
            s = self.place(STR, d)
        else:
            vs = [v for v in self.visible() if v.t.k in ("list", "map")]
            s = self.whole(self.pick(vs)) if vs else None
        if s is None:
            return None
        if s.t.k == "list" and s.t.el.k == "int" and self.chance(.3):
            return self.mk(INT, "int(\x10.sum())", f"c_int(isum(\x10, {s.t.el.lo}, {s.t.el.hi}), {LINE})", [(s, 12)], 12, -200000, 200000, open=False) if s.t.el in (INT, I32, U32, U64) else None
        if s.t.k == "str" and self.chance(.3):
            w = self.literal(STR)
            return self.mk(INT, "(\x10.find(\x11) or -1)", "(lambda i_: -1 if i_ is None else i_)(find(\x10, \x11))", [(s, 12), (w, -9)], 12, -1, 100000, open=False)
        return self.mk(INT, "\x10.len", "len(\x10)", [(s, 12)], 12, s.ml, 100000, open=False)

    def unwrap(self, t, d):  # a value out of an optional
        o = self.opt_look(opt(t), d) if t.k in ("int", "float", "bool", "str") else None
        if o is None:
            if t is INT:
                s = self.txt(d - 1)
                return self.mk(INT, "(\x10.to_int() or -1)", "(lambda i_: -1 if i_ is None else i_)(to_int(\x10))", [(s, 12)], 12, INT.lo, INT.hi, open=False) if self.chance(.3) else None
            if t is U64 and self.chance(.5):
                return self.mk(U64, "(\x10.to_u64() or 5)", "(lambda i_: 5 if i_ is None else i_)(to_u64(\x10))", [(self.txt(d - 1), 12)], 12, 0, U64.hi, open=False)
            return None
        if self.chance(.05):
            q = self.mk(t, "must(\x10)", f"must(\x10, {LINE})", [(o, -9)], 12, *(nominal(t) if t.k == "int" else (-1e6, 1e6)), open=False)
            q.lends = (0,)
            return q
        e = self.literal(t)
        lo, hi = (min(nominal(t)[0], e.lo), max(nominal(t)[1], e.hi)) if t.k == "int" else (-1e6, 1e6)
        q = self.mk(t, "(\x10 or \x11)", "(lambda o_: \x11 if o_ is None else o_)(\x10)", [(o, 1), (e, 1)], 12, lo, hi, open=False)
        if q:
            q.lends = (0, 1)
        return q

    def opt_look(self, t, d):  # an optional to look at
        def element():
            vs = [v for v in self.visible() if v.t.k == "map" and v.t.el is t.el]
            if not vs:
                return None
            m = self.whole(self.pick(vs))
            k = self.key(m.t.key, d - 1)
            self.touched.append(m.var)
            return E(t, "\x10[\x11]", "\x10.get(\x11)", [(m, 12), (k, -9)], fresh=False)

        def end():
            vs = [v for v in self.visible() if v.t.k == "list" and v.t.el is t.el]
            if not vs:
                return None
            m = self.whole(self.pick(vs))
            self.touched.append(m.var)
            f = self.pick(["first", "last"])
            i = 0 if f == "first" else -1
            return E(t, f"\x10.{f}()", f"(lambda l_: l_[{i}] if l_ else None)(\x10)", [(m, 12)], fresh=False)
        return self.choose([(5, lambda: self.place(t, d)), (3, element), (2, end)])

    def key(self, t, d):
        if t is STR:
            return self.lit(STR, self.pick(["", "a", "b", "ab", "key", "a key of more than 16 bytes", "a key of more than 16 bytez"])) if self.chance(.6) else self.txt(d)
        return self.fit(self.num(t, d), *((-20, 20) if t.signed else (0, 20)))

    def if_value(self, t, d, arm, fresh=True):
        c = self.boo(d - 1)
        self.in_arm += 1  # a variable may not move away in one arm only
        a, b = arm(), arm()
        self.in_arm -= 1
        if a is None or b is None:
            return None
        a, b = self.closed(a), self.closed(b)  # without a hint from the place, open numbers would become int
        kids = [(c, 0), (a, 0), (b, -1)]
        lo = hi = None
        if t.k in ("int", "float"):
            lo, hi = min(a.lo, b.lo), max(a.hi, b.hi)
        e = self.mk(t, "if \x10 then \x11 else \x12", "(\x11 if \x10 else \x12)", kids, -1, lo, hi, open=False)
        if e:
            e.ml, e.big, e.lends = min(a.ml, b.ml), a.big or b.big, (1, 2)
        return e

    def boo(self, d):
        r = self.r
        if d <= 0:
            return self.leaf(BOOL, d)

        def compare():
            t = self.pick([INT, INT, INT] + INTS)
            a, b = self.num(t, d - 1), self.num(t, d - 1)
            op = self.pick(["==", "!=", "<", "<=", ">", ">="])
            if a.open and b.open:
                a = self.closed(a)
            return self.mk(BOOL, f"\x10 {op} \x11", f"(\x10 {op} \x11)", [(a, 4), (b, 4)], 3, open=False)

        def floats():
            t = self.pick([F64, F64, F32])
            a, b = self.flt(t, d - 1), self.flt(t, d - 1)
            op = self.pick(["==", "!=", "<", "<=", ">", ">="])
            if a.open and b.open:
                a = self.closed(a)
            return self.mk(BOOL, f"\x10 {op} \x11", f"(\x10 {op} \x11)", [(a, 4), (b, 4)], 3, open=False)

        def texts():
            a, b = self.txt(d - 1), self.txt(d - 1)
            op = self.pick(["==", "==", "!=", "<", ">="])
            return self.mk(BOOL, f"\x10 {op} \x11", f"(\x10 {op} \x11)", [(a, 4), (b, 4)], 3, open=False)

        def logic():
            op = self.pick(["and", "or"])
            p = 1 if op == "and" else 0
            a, b = self.boo(d - 1), self.boo(d - 1)
            return self.mk(BOOL, f"\x10 {op} \x11", f"(\x10 {op} \x11)", [(a, p), (b, p + 1)], p)

        def within():
            t = self.pick([INT, INT, U8, I32, U64])
            x = self.closed(self.num(t, d - 1))
            a = self.fit(self.num(t, 0), 0, 50)
            b = self.fit(self.num(t, 0), 0, 100)
            incl = self.chance(.4)
            return self.mk(BOOL, f"\x10 in \x11..{'=' * incl}\x12", f"(lambda x_: \x11 <= x_ and x_ <{'=' * incl} \x12)(\x10)", [(x, 5), (a, 5), (b, 5)], 3, open=False)

        def same():  # compound values
            vs = [v for v in self.visible() if v.t.k in ("list", "rec", "tup", "kind", "opt")]
            if not vs:
                return None
            a = self.whole(self.pick(vs))
            self.touched.append(a.var)
            b = self.place(a.t, d) if self.chance(.5) else self.val(a.t, d - 1)
            if b is None or b.open:
                return None
            op = self.pick(["==", "!="] + ["<", "<=", ">", ">="] * ordered(a.t))
            if op[0] in "<>":
                return self.mk(BOOL, f"\x10 {op} \x11", f"(order(\x10, \x11, {self.ty(a.t)}) {op} 0)", [(a, 4), (b, 4)], 3, open=False)
            return self.mk(BOOL, f"\x10 {op} \x11", f"(\x10 {op} \x11)", [(a, 4), (b, 4)], 3, open=False)

        def none():
            vs = [v for v in self.visible() if v.t.k == "opt"]
            if not vs:
                return None
            a = self.whole(self.pick(vs))
            self.touched.append(a.var)
            neg = self.chance(.5)
            return self.mk(BOOL, f"\x10 {'!=' if neg else '=='} none", f"(\x10 is {'not ' if neg else ''}None)", [(a, 4)], 3, open=False)

        def contains():
            vs = [v for v in self.visible() if (v.t.k == "list" and v.t.el.k in ("int", "str", "bool")) or v.t.k in ("map", "str")]
            if not vs:
                return None
            a = self.whole(self.pick(vs))
            self.touched.append(a.var)
            if a.t.k == "str":
                x = self.lit(STR, self.pick(["a", "b", "ab", ",", " ", "xy", "12"]))
                f = self.pick(["in", "starts", "ends"])
                if f == "in":
                    return self.mk(BOOL, "\x11 in \x10", "(\x11 in \x10)", [(a, 5), (x, 5)], 3, open=False)
                return self.mk(BOOL, f"\x10.{f}(\x11)", f"\x10.{f}with(\x11)", [(a, 12), (x, -9)], 12, open=False)
            x = self.key(a.t.key, d - 1) if a.t.k == "map" else self.closed(self.num(a.t.el, d - 1)) if a.t.el.k == "int" else self.leaf(a.t.el, 0)
            return self.mk(BOOL, "\x11 in \x10", "(\x11 in \x10)", [(a, 5), (x, 5)], 3, open=False)

        q = self.choose([
            (30, compare), (5, floats), (8, texts), (14, logic), (6, within), (5, same), (4, none), (6, contains),
            (6, lambda: self.mk(BOOL, "not \x10", "(not \x10)", [(self.boo(d - 1), 2)], 2)),
            (5, lambda: self.call(BOOL, d)),
            (3, lambda: self.if_value(BOOL, d, lambda: self.boo(d - 1))),
            (8, lambda: self.leaf(BOOL, d)),
        ])
        return q

    def flt(self, t, d):
        single = t is F32
        rd = "to_f32(" if single else "("
        if d <= 0 or self.chance(.25):
            return self.leaf(t, d)
        big = 1e6

        def bounded(e):
            if -big <= e.lo and e.hi <= big:
                return e
            return self.mk(t, "min(max(\x10, -1000.0), 1000.0)", "min(max(\x10, -1000.0), 1000.0)", [(self.closed(e), -9)], 12, -1000.0, 1000.0, open=False)

        def arith():
            op = self.pick("+ + - - * * / %".split())
            a, b = self.flt(t, d - 1), self.flt(t, d - 1)
            if op in "/%":
                b = self.lit(t, self.pick([1.0, 2.0, 3.0, 0.5, 10.0, 7.0, 0.1]))
            if a.open and b.open:
                a = self.closed(a)
            if op in "/%":
                f, m = ("fdiv", 10) if op == "/" else ("fmod", 1)
                q = max(abs(a.lo), abs(a.hi)) * m
                e = self.mk(t, f"\x10 {op} \x11", f"{rd}{f}(\x10, \x11))", [(a, 10), (b, 11)], 10, -q, q)
                return bounded(e) if e else None
            c = [x * y for x in (a.lo, a.hi) for y in (b.lo, b.hi)] if op == "*" else [a.lo + b.lo, a.hi + b.hi] if op == "+" else [a.lo - b.hi, a.hi - b.lo]
            lo, hi = min(c), max(c)
            if op == "*":
                e = self.mk(t, "\x10 * \x11", f"{rd}\x10 * \x11)", [(a, 10), (b, 11)], 10, lo, hi)
                if e:
                    e.prod = True
                return bounded(e) if e else None
            f = "fma32" if single else "math.fma"
            sign = "" if op == "+" else "-"
            if b.prod:  # one rounding for a sum with a product
                (x, _), (y, _) = b.kids
                e = self.mk(t, f"\x10 {op} \x11 * \x12", f"{f}({sign}\x11, \x12, \x10)", [(a, 9), (x, 10), (y, 11)], 9, lo, hi)
            elif a.prod:
                (x, _), (y, _) = a.kids
                e = self.mk(t, f"\x10 * \x11 {op} \x12", f"{f}(\x10, \x11, {sign}\x12)", [(x, 10), (y, 11), (b, 10)], 9, lo, hi)
            else:
                e = self.mk(t, f"\x10 {op} \x11", f"{rd}\x10 {op} \x11)", [(a, 9), (b, 10)], 9, lo, hi)
            return bounded(e) if e else None

        def other():
            f = self.pick(["-", "abs", "sqrt", "floor", "ceil", "trunc"])
            a = self.closed(self.flt(t, d - 1))
            m = max(abs(a.lo), abs(a.hi)) + 1
            if f == "-":
                return self.mk(t, "-\x10", "(-\x10)", [(a, 12)], 11, -a.hi, -a.lo)
            if f == "sqrt":
                return self.mk(t, "sqrt(abs(\x10))", f"{rd}math.sqrt(abs(\x10)))", [(a, -9)], 12, 0.0, m)
            py = {"abs": "abs(\x10)", "floor": "whole(math.floor, \x10)", "ceil": "whole(math.ceil, \x10)", "trunc": "whole(math.trunc, \x10)"}[f]
            return self.mk(t, f"{f}(\x10)", py, [(a, -9)], 12, 0.0 if f == "abs" else -m, m)

        def convert():
            if self.chance(.3):
                u = F32 if t is F64 else F64
                a = self.closed(self.flt(u, d - 1))
                return self.mk(t, f"{t.name}(\x10)", f"{rd}\x10)", [(a, -9)], 12, a.lo, a.hi, open=False)
            u = self.pick([INT, INT, U8, I32, U16])
            a = self.closed(self.fit(self.num(u, d - 1), -1000 if u.signed and u is not I8 else 0, 1000 if u.bits > 8 else 100))
            return self.mk(t, f"{t.name}(\x10)", "float(\x10)", [(a, -9)], 12, float(a.lo), float(a.hi), open=False)

        return self.choose([(40, arith), (10, other), (12, convert), (8, lambda: self.if_value(t, d, lambda: self.flt(t, d - 1))),
                            (6, lambda: self.call(t, d)), (4, lambda: self.unwrap(t, d)), (15, lambda: self.leaf(t, d))])

    def shown(self, e):  # text of any value, as in "{e}"
        return f"text({{}}, {self.ty(e.t)})"

    def piece(self, d):
        """A value inside "{...}": (huz, Python, expression)."""
        def value():
            t = self.pick([INT, INT, INT, STR, BOOL, F64] + INTS)
            e = self.look(t, d - 1)
            return e

        def variable():
            vs = [v for v in self.visible() if self.printable(v.t) and not v.big]
            if not vs:
                return None
            v = self.pick(vs)
            self.touched.append(v)
            return self.whole(v)

        def number():
            if self.chance(.3):
                a = self.lit(STR, self.pick(FLOATS))
                return E(opt(F64), "\x10.to_f64()", "to_f64(\x10)", [(a, 12)])
            e = self.num(self.pick([U64, INT]), 0)
            m = self.pick(["1.0", "0.1", "1e-7", "1e-200", "3.3", "1e280"])
            a = E(F64, f"f64(\x10) * {m}", f"(float(\x10) * {float(m)!r})", [(e, -9)], p=10)
            return self.pick([a, E(F32, "f32(\x10)", "to_f32(\x10)", [(a, -9)]), E(BOOL, '(must("{\x10}".to_f64()) == \x10)', "True", [(a, -9)])])
        return self.choose([(10, value), (12, variable), (1, number)])

    def interp(self, d):
        n = self.r.randrange(1, 4) if self.chance(.92) else self.r.randrange(4, 10)
        hz, py, kids = "", [], []
        for i in range(n):
            w = self.pick(["", " ", ",", "-", "a", "n=", ": "])
            hz += w
            py.append(repr(w))
            e = self.piece(d)
            if '"' in out(e, False):  # no text inside the braces of a text
                e = self.lit(INT, 1)
            c = slot(len(kids))
            if e.t is F64 and self.chance(.4):
                k = self.r.randrange(0, 4)
                hz += "{" + c + f":.{k}" + "}"
                py.append(f"('%.{k}f' % {c})")
            else:
                hz += "{" + c + "}"
                py.append(f"text({c}, {self.ty(e.t)})")
            kids.append((e, -9))
        return E(STR, '"' + hz + '"', "(" + " + ".join(py) + ")", kids, big=any(k.big for k, _ in kids))

    def txt(self, d):
        """A text to look at."""
        if d <= 0 or self.chance(.3):
            e = self.place(STR, d) if self.chance(.7) else None
            return e if e is not None else self.literal(STR)
        return self.new_text(d) if self.chance(.7) else self.place(STR, d) or self.literal(STR)

    def new_text(self, d):
        """A text of its own."""
        def plus():
            a, b = self.txt(d - 1), self.txt(d - 1)
            return E(STR, "\x10 + \x11", "(\x10 + \x11)", [(a, 9), (b, 10)], p=9, big=a.big or b.big, ml=a.ml + b.ml)

        def changed():
            a = self.txt(d - 1)
            f = self.pick(["upper", "lower", "trim"])
            return E(STR, f"\x10.{f}()", f"\x10.{ {'trim': 'strip'}.get(f, f)}({'BLANK' if f == 'trim' else ''})", [(a, 12)], big=a.big)

        def repeated():
            a, n = self.lit(STR, self.pick(["a", "xy", "-", " ", "abc"])), self.fit(self.num(INT, d - 1), 0, 20)
            return E(STR, "\x10.repeat(\x11)", "(\x10 * \x11)", [(a, 12), (n, -9)])

        def joined():
            a = self.place(ls(STR), d)
            w = self.lit(STR, self.pick(["", ",", ", "]))
            return a and E(STR, "\x10.join(\x11)", "\x11.join(\x10)", [(a, 12), (w, -9)], big=True)

        def cut():
            a = self.place(STR, d)
            if a is None:
                return None
            n = a.ml
            i = self.r.randrange(0, n + 1)
            j = self.r.randrange(i, n + 1) + self.chance(.01) * 5
            form = self.r.randrange(3)
            if form == 0:
                return E(STR, f"copy \x10[{i}..{j}]", f"part(\x10, {i}, {j}, {LINE})", [(a, 12)], p=11, big=a.big)
            if form == 1:
                return E(STR, f"copy \x10[{i}..]", f"part(\x10, {i}, None, {LINE})", [(a, 12)], p=11, big=a.big)
            return E(STR, f"copy \x10[..{j}]", f"part(\x10, 0, {j}, {LINE})", [(a, 12)], p=11, big=a.big)

        def copied():
            a = self.place(STR, d)
            return a and E(STR, "copy \x10", "\x10", [(a, 11)], p=11, big=a.big, ml=a.ml)
        return self.choose([(12, lambda: self.interp(d)), (8, plus), (4, changed), (3, repeated), (2, joined), (4, cut), (6, copied),
                            (3, lambda: self.if_value(STR, d, lambda: self.new_text(d - 1))), (5, lambda: self.call(STR, d)),
                            (5, lambda: self.literal(STR)), (3, lambda: self.moved(STR))])

    def short(self, e):
        """Where it may run many times, a text made of other texts gets a limit, or it doubles in every round."""
        def grows(e):
            return e.root is not None and not e.t.pod or e.big or any(grows(k) for k, _ in e.kids)
        if e is None or not (self.mult > 1 or self.lasting) or e.hz == "\x10" or e.root is not None or not grows(e):
            return e
        return E(STR, "short_(\x10)", "\x10[:60]", [(e, -9)], ml=min(e.ml, 60))

    def moved(self, t):  # a whole variable that is not used again
        vs = [v for v in self.visible() if v.t is t and v.mode == "own" and not v.frozen and v.depth == len(self.loops) and v not in self.touched and not v.fixed]
        if not vs or t.pod or self.no_moves or self.in_arm:
            return None
        v = self.pick(vs)
        v.dead = True
        self.touched.append(v)
        e = self.whole(v)
        e.fresh = True
        return e

    def look(self, t, d):
        """Any expression whose value is only looked at."""
        if t.k in ("list", "tup", "rec", "opt", "kind", "str", "box") and d > 0 and self.chance(.04):
            a, b = self.val(t, d - 1, True), self.val(t, d - 1, True)
            if a is not None and b is not None and not any(e.hz in ("[]", "none") for e in (a, b)):
                return E(t, "either_(\x10, \x11, \x12)", "either_(\x10, \x11, \x12)", [(self.boo(1), -9), (self.closed(a), -9), (self.closed(b), -9)], big=a.big or b.big)
        if t.k == "int":
            return self.closed(self.num(t, d))
        if t.k == "float":
            return self.closed(self.flt(t, d))
        if t.k == "bool":
            return self.boo(d)
        if t.k == "str":
            return self.txt(d)
        e = self.place(t, d) if self.chance(.7) else None
        return e if e is not None else self.val(t, d)

    def stored(self, t, d, typed=True):  # an element or field: numbers stay in their nominal range
        e = self.val(t, d, typed)
        return self.fit(e, *nominal(t)) if t.k == "int" else e

    def val(self, t, d, typed=False):
        """A value of its own, to be stored. typed: the place says which type it has."""
        k = t.k
        if d < -1:
            return self.basic(t, typed)
        if k == "int":
            if typed and d > 0 and self.chance(.06):  # bare numbers that take the type of the place
                a, b = self.literal(t), self.literal(t)
                return self.mk(t, "if \x10 then \x11 else \x12", "(\x11 if \x10 else \x12)", [(self.boo(d - 1), 0), (a, 0), (b, -1)], -1, min(a.lo, b.lo), max(a.hi, b.hi), open=False)
            return self.num(t, d) if typed else self.closed(self.num(t, d))
        if k == "float":
            return self.flt(t, d) if typed else self.closed(self.flt(t, d))
        if k == "bool":
            return self.boo(d)
        if k == "str":
            return self.short(self.new_text(d))

        def copied():
            e = self.place(t, d)
            if e is None:
                return None
            if t.pod and self.chance(.8):
                return E(t, "\x10", "cp(\x10)", [(e, 12)], ml=e.ml)
            return E(t, "copy \x10", "cp(\x10)", [(e, 11)], p=11, ml=e.ml)

        def either():
            e = self.if_value(t, d, lambda: self.val(t, d - 1, False))
            return e
        made_ = {"list": self.new_list, "opt": self.new_opt, "tup": self.new_tup, "rec": self.new_rec, "kind": self.new_kind, "box": self.new_box}[k]
        e = self.choose([(12, lambda: made_(t, d, typed)), (4, copied), (2, lambda: self.moved(t)), (3, lambda: self.call(t, d)),
                         (2, either if d > 0 else lambda: None)])
        return e if e is not None else self.basic(t, typed)

    def basic(self, t, typed):
        """The simplest value of its own."""
        k = t.k
        if k == "map":
            return E(t, "{}", "{}")
        if k == "int":
            e = self.lit(t, self.pick([0, 1, 7]))
        elif k in ("float", "bool", "str"):
            e = self.literal(t)
        elif k == "list":
            return E(t, "[]", "[]") if typed else E(t, "[\x10]", "[\x10]", [(self.basic(t.el, False), -1)], ml=1)
        elif k == "opt":
            return E(t, "none", "None") if typed else E(t, f"some_{self.tag(t)}(\x10)", "\x10", [(self.basic(t.el, True), -9)])
        elif k == "box":
            return E(t, "box \x10", "[\x10]", [(self.basic(t.el, False), 11)], p=11)
        elif k == "kind":
            i = min(range(len(t.cases)), key=lambda i: len(t.cases[i][1]))
            es = [(self.basic(p, True), -1) for p in t.cases[i][1]]
            args = ", ".join(slot(j) for j in range(len(es)))
            return E(t, t.cases[i][0] + (f"({args})" if es else ""), f"[{i}, {args}]", es)
        elif k == "rec":
            es = [(self.basic(p, True), -1) for p in t.parts]
            args = ", ".join(slot(j) for j in range(len(es)))
            return E(t, f"{t.name}({args})", f"[{args}]", es)
        else:
            es = [self.basic(p, typed or p.k == "opt") for p in t.parts]
            if not typed and any(p.k == "opt" for p in t.parts):
                return self.typed_value(t, es)
            args = ", ".join(slot(j) for j in range(len(es)))
            return E(t, f"({args})", f"[{args}]", [(e, -1) for e in es])
        return e if typed else self.closed(e)

    def spare(self, t, lo=None, hi=None, ml=0):
        """The simplest value that a variable with these limits can have."""
        if t.k == "int":
            return self.lit(t, min(max(0, lo), hi))
        if t.k == "str" and ml:
            return self.lit(STR, "x" * ml)
        if t.k == "list" and ml:
            return E(t, "[" + ", ".join("\x10" for _ in range(ml)) + "]", "[" + ", ".join("\x10" for _ in range(ml)) + "]", [(self.basic(t.el, True), -1)], ml=ml)
        return self.basic(t, True)

    def spare_let(self, v):
        return Part(f"{v.hz}: {v.t.name} = \x10", [f"{v.py} = [\x10]"], kids=[(self.spare(v.t, v.lo, v.hi, v.ml), -1)])

    def spare_ret(self):
        return Part("ret \x10", ["return \x10"], kids=[(self.spare(self.fn.ret, self.fn.lo, self.fn.hi), -1)])

    def new_list(self, t, d, typed, n=None):
        r, el = self.r, t.el
        if n is None:
            n = self.pick([0, 1, 2, 3, 3, 3, 5, 8, 8])

        def literal():
            if n == 0:
                return E(t, "[]", "[]") if typed else None
            es = [self.stored(el, min(d - 1, 1), typed) for _ in range(n)]
            if not typed:
                if any(e.open for e in es) and el not in (INT, F64):
                    es = [self.closed(e) for e in es]
            args = ", ".join(slot(i) for i in range(n))
            return E(t, f"[{args}]", f"[{args}]", [(e, -1) for e in es], ml=n)

        def filled():
            m = max(n, self.pick([0, 0, 0, 10, 40]))
            if el.k in ("list", "box", "kind", "map") or m == 0:
                return None
            e = self.stored(el, 0, typed)
            e = e if typed else self.closed(e)
            if el.k in ("opt", "rec", "tup") and e.open:
                return None
            c = self.lit(INT, m)
            return E(t, "[\x10: \x11]", "[cp(v_) for v_ in [\x10] * \x11]", [(e, -1), (c, -1)], ml=m)

        def comprehension():
            if d <= 0 or el.k == "map":
                return None
            return self.choose([(10, over_range), (6, over_list), (1, over_text)])

        def element(m, vs):  # with some names bound for each element
            keep = self.no_moves
            self.no_moves = True
            self.mult *= max(m, 1)
            self.loops.append(False)
            self.scope += vs
            e = self.stored(el, min(d - 1, 2)) if typed else self.closed(self.stored(el, min(d - 1, 2), False))
            c = self.boo(1) if self.chance(.25) else None
            del self.scope[len(self.scope) - len(vs):]
            self.loops.pop()
            self.mult //= max(m, 1)
            self.no_moves = keep
            return e, c

        def over_range():
            m = max(n, self.pick([0, 0, 0, 1, 10, 40]))
            it = self.pick([INT, INT, INT] + INTS)
            by, rev, incl = self.pick([1, 1, 1, 1, 2, 3, 7]), self.chance(.2), self.chance(.2)
            low = self.pick([0, 0, 0, 0, 1, 3] + [-2] * it.signed)
            if self.chance(.1):
                low = self.pick([it.lo, it.hi - m * by + (not incl) - 1])  # at the ends of the type
            high = low + m * by - incl
            if m == 0 and self.chance(.5):
                high -= 1
            if self.mult * m > 1500 or not (it.lo <= low <= it.hi and it.lo <= high <= it.hi):
                return None
            v = Var("i", f"i{self.fresh_id()}", it, "iter", low, max(low, high - (not incl)), depth=len(self.loops) + 1)
            v.hz = self.pick(["i", v.py])
            e, c = element(m, [v])
            lo, hi = self.lit(it, low), self.lit(it, high)
            if self.chance(.2) and m:  # an end that the compiler does not know
                x = self.closed(self.fit(self.num(it, 1), min(low, high), high)) if low <= high else hi
                hi, m = x, 0
            lo = self.closed(lo) if self.chance(.7) or not hi.open or typed else lo
            if lo.open and hi.open and it is not INT:
                lo = self.closed(lo)
            kids = [(e, 0), (lo, 5), (hi, 5)] + ([(c, 0)] if c else [])
            step = f" by {by}" if by > 1 else ""
            return E(t, f"[\x10 for {v.hz} in {'rev ' * rev}\x11..{'=' * incl}\x12{step}{' if ' + chr(19) if c else ''}]",
                     f"[\x10 for {v.py} in ([i_] for i_ in steps(\x11, \x12 + {int(incl)}, {by}, {rev})){' if ' + chr(19) if c else ''}]", kids, ml=0 if c else m)

        def over_list():
            vs = [v for v in self.visible() if v.t.k == "list" and not v.big and v.mode != "iter"]
            if not vs or self.mult * 60 > 1500:
                return None
            v = self.pick(vs)
            xs = self.whole(v)
            self.touched.append(v)
            x, lenders = self.borrowed(v.t.el, xs)
            x.mode, x.hz = "iter", x.py
            i = Var(f"i{self.fresh_id()}", "", INT, "iter", 0, 100000, depth=len(self.loops) + 1) if self.chance(.3) else None
            if i:
                i.py = i.hz
            e, c = self.lend(lenders or [v], lambda: element(60, [i, x] if i else [x]))
            kids = [(e, 0), (xs, 5)] + ([(c, 0)] if c else [])
            cond = f" if {chr(18)}" if c else ""
            names, each = (f"{i.hz}, {x.hz}", f"for {i.py}, {x.py} in (([i_], [x_]) for i_, x_ in enumerate(\x11))") if i else (x.hz, f"for {x.py} in ([x_] for x_ in \x11)")
            return E(t, f"[\x10 for {names} in \x11{cond}]", f"[\x10 {each}{cond}]", kids)

        def over_text():
            a = self.place(STR, d)
            if a is None or self.mult > 20 or a.big:
                return None
            v = Var(f"c{self.fresh_id()}", "", U8, "iter", 0, 127, depth=len(self.loops) + 1)
            v.py = v.hz
            e, c = element(30, [v])
            cond = f" if {chr(18)}" if c else ""
            return E(t, f"[\x10 for {v.hz} in \x11{cond}]", f"[\x10 for {v.py} in ([ord(x_)] for x_ in \x11){cond}]", [(e, 0), (a, 5)] + ([(c, 0)] if c else []))

        def other():
            if n:
                return None
            if el is STR:
                a = self.place(STR, d) or self.literal(STR)
                if self.chance(.7):
                    s = self.pick([",", ",", " ", "ab", ", "])
                    return E(t, f'\x10.split("{s}")', f"\x10.split({s!r})", [(a, 12)], ml=0)
                return E(t, "\x10.lines()", "lines(\x10)", [(a, 12)])
            if el is U8 and typed != "small":
                a = self.place(STR, d)
                return a and E(t, "copy \x10.bytes()", "aslist(\x10)", [(a, 12)], p=11)
            return None

        def twice():
            e = self.look(el, d - 1) if n == 2 and el.k not in ("int", "float") else None
            if e is None or e.open or e.hz in ("[]", "none"):
                return None
            return E(t, "twice_(\x10)", "[cp(v_) for v_ in [\x10] * 2]", [(e, -9)], ml=2)
        return self.choose([(16, literal), (6, filled), (12, comprehension), (6, other), (1, twice)])

    def new_opt(self, t, d, typed):
        if typed and self.chance(.3):
            return E(t, "none", "None")
        if not typed:  # only a value that already is optional
            if self.chance(.5):
                return self.taken(t, d)
            e = self.stored(t.el, d - 1)
            return E(t, f"some_{self.tag(t)}(\x10)", "\x10", [(e, -9)])
        if self.chance(.1) and ordered(t.el):
            vs = [v for v in self.visible() if v.t.k == "list" and v.t.el is t.el]
            if vs:
                v = self.pick(vs)
                self.touched.append(v)
                return E(t, "biggest_(\x10)", f"biggest_(\x10, {self.ty(t.el)})", [(self.whole(v), -9)])
        return self.taken(t, d) if self.chance(.2) else self.stored(t.el, d - 1)

    def tag(self, t):  # a name for a helper that makes a T? of a T
        self.helpers.setdefault(t.name, (len(self.helpers), t))
        return str(self.helpers[t.name][0])

    def taken(self, t, d):  # pop() and remove(key)
        vs = [v for v in self.visible() if v.t.k in ("list", "map") and v.t.el is t.el and self.free(v)]
        if not vs or self.no_moves:
            return None
        v = self.pick(vs)
        if v in self.touched or (v.t.k == "list" and v.ml):
            return None
        self.touched.append(v)
        m = self.whole(v)
        if v.t.k == "list":
            return E(t, "\x10.pop()", "(\x10.pop() if \x10 else None)", [(m, 12)])
        return E(t, "\x10.remove(\x11)", "\x10.pop(\x11, None)", [(m, 12), (self.key(v.t.key, 0), -9)])

    def new_tup(self, t, d, typed):
        es = [self.stored(p, d - 1, typed) for p in t.parts]
        if not typed:
            es = [self.closed(e) for e in es]
            if any(e.hz in ("none", "[]") or p.k == "opt" and e.t is not p for e, p in zip(es, t.parts)):
                return self.typed_value(t, es)
        args = ", ".join(slot(i) for i in range(len(es)))
        return E(t, f"({args})", f"[{args}]", [(e, -1) for e in es])

    def typed_value(self, t, es):
        self.tag(t)
        args = ", ".join(slot(i) for i in range(len(es)))
        return E(t, f"some_{self.tag(t)}({args})", f"[{args}]", [(e, -9) for e in es])

    def new_rec(self, t, d, typed):
        es = [self.stored(p, min(d - 1, 1)) for p in t.parts]
        named = self.r.randrange(len(es) + 1) if self.chance(.2) else len(es)
        args = ", ".join((f"{t.names[i]}: " if i >= named else "") + slot(i) for i in range(len(es)))
        plain = ", ".join(slot(i) for i in range(len(es)))
        return E(t, f"{t.name}({args})", f"[{plain}]", [(e, -1) for e in es])

    def new_kind(self, t, d, typed):
        i = self.r.randrange(len(t.cases))
        name, parts = t.cases[i]
        es = [self.stored(p, min(d - 1, 1)) for p in parts]
        args = ", ".join(slot(j) for j in range(len(es)))
        return E(t, name + (f"({args})" if es else ""), f"[{i}, {args}]" if es else f"[{i}]", [(e, -1) for e in es])

    def new_box(self, t, d, typed):
        e = self.stored(t.el, d - 1, typed)
        e = e if typed else self.closed(e)
        if e.hz == "[]":
            return None
        return E(t, "box \x10", "[\x10]", [(e, 11)], p=11)

    # ---- calls
    def call(self, t, d, want=None):
        """A call of an earlier function that gives a t (None: nothing)."""
        if self.again and t is self.fn.ret and self.mult == 1 and self.chance(.6):
            n = self.fn.params[0][0]
            if n in self.visible():
                self.again -= 1
                a = self.whole(n)
                a = E(n.t, f"\x10 - {self.pick([1, 1, 1, 2])}", "", [(a, 9)], p=9) if n.hi < 30 or self.chance(.5) else E(n.t, "\x10 / 2", "", [(a, 10)], p=10)
                a.py = "\x10 // 2" if a.p == 10 else f"k_{n.t.name}({a.hz}, {LINE})"
                return self.call_to(self.fn, d, a)
        if self.quiet or d < 0:
            return None
        fs = [f for f in self.fns if f.ret is t and self.cost + self.mult * f.cost <= self.max_cost]
        if want:
            fs = [f for f in fs if want(f)]
        if not fs:
            return None
        return self.call_to(self.pick(fs[-12:]), d)

    def call_to(self, f, d, first=None):
        t = f.ret
        kids, hz, py = [], [], []
        start = len(self.touched)
        for j, (p, dflt) in enumerate(f.params):
            c = slot(len(kids))
            if first is not None and not kids:
                kids.append((first, -1))
                hz.append(c)
                py.append(f"[{c}]")
                continue
            if p.mode == "mut":
                e = self.mut_arg(p, start)
                if e is None:
                    return None
                kids.append((e, 12))
                hz.append(f"{c}!")
                py.append(f"R({KEY}{c})")
                continue
            if dflt and self.chance(.5):
                if any(m.mode == "mut" or not dd for m, dd in f.params[j + 1:]):
                    pass
                else:
                    break
            if p.mode == "own":
                e = self.val(p.t, d - 1, True)
            else:
                e = self.look(p.t, d - 1) if self.chance(.8) or p.t.k in ("int", "float") else self.val(p.t, d - 1, True)
            e = self.meet(e, p, d)
            kids.append((e, -1))
            hz.append(c)
            py.append(f"[{c}]")
        for (p, _), (e, _) in zip(f.params, kids):  # a variable that changes is not used in another argument
            if p.mode == "mut" and not p.t.pod and sum(len(re.findall(rf"\b{e.hz}\b", out(k, False))) for k, _ in kids) > 1:
                return None
        self.cost += self.mult * f.cost
        args = ", ".join(hz)
        n = len(kids)
        first = kids and f.params[0][0].mode != "mut" and kids[0][0].p >= 12 and not kids[0][0].open and not kids[0][0].hz.startswith(("[", "\"", "{", "'", "(")) and f.params[0][0].t.k in ("rec", "kind", "list") and kids[0][0].hz != "none"
        if first and self.chance(.3):
            hz_ = f"{hz[0]}.{f.name}({', '.join(hz[1:])})"
            kids[0] = (kids[0][0], 12)
        else:
            hz_ = f"{f.name}({args})"
        pad = [f"[{out(dd, True)}]" for m, dd in f.params[n:]]
        e = E(t, hz_, f"{f.name}({', '.join(py + pad)})", kids, lo=f.lo, hi=f.hi)
        if t is not None and t.k in ("list", "str"):
            e.big = True
        return e

    def free(self, v):
        return v.mode not in ("borrow", "iter") and not v.frozen and not v.fixed

    def mut_arg(self, p, start):
        vs = [v for v in self.visible() if v.t is p.t and self.free(v) and v not in self.touched and (v.ml, v.lo, v.hi) == (p.ml, p.lo, p.hi) and v.big == p.big]
        if not vs or self.no_moves:
            return None
        v = self.pick(vs)
        self.touched.append(v)
        v.known = None
        return self.whole(v)

    def meet(self, e, p, d):  # what a parameter asks for
        if p.t.k == "int":
            return self.fit(e, p.lo, p.hi)
        if p.ml and e.ml < p.ml:
            return self.new_list(p.t, 1, True, p.ml) if p.t.k == "list" else self.lit(STR, "hello world")
        return e

    # ---- statements
    def fresh_id(self):
        self.nid += 1
        return self.nid

    def declare(self, t, mode="own", **kw):
        n = self.name(t)
        v = Var(n, n, t, mode, depth=len(self.loops), **kw)
        if self.chance(.04):  # hide an outer name
            vs = [w for w in self.visible() if w.depth < len(self.loops) and w not in self.block_vars and not w.frozen and w.mode != "iter"]
            if vs:
                v.hz = self.pick(vs).hz
        return v

    def add(self, v):
        self.scope.append(v)
        self.block_vars.append(v)

    def new_stmt(self):
        self.touched = []
        self.cost += self.mult

    def block(self, n, more=(), end=None):
        """A block of about n statements with some names bound before."""
        keep, outer = len(self.scope), self.block_vars
        self.block_vars = []
        for v in more:
            self.add(v)
        body = self.statements(n)
        if end:
            body += end()
        del self.scope[keep:]
        while self.leases and self.leases[-1][0] >= keep:
            self.leases.pop()[1].frozen -= 1
        self.block_vars = outer
        return body

    def statements(self, n):
        body = []
        for _ in range(max(n, 1)):
            for _ in range(8):
                self.new_stmt()
                deads = [v for v in self.scope if v.dead]
                s = self.statement()
                if s:
                    body += s if isinstance(s, list) else [s]
                    break
                for v in self.scope:  # nothing came of it
                    v.dead = v in deads
            if body and body[-1].why == "end":
                break
        return body

    def statement(self):
        deep = len(self.loops) + self.nest
        big = 1 if deep < 3 else .15 if deep < 5 else 0
        if self.tiny:
            return self.choose([(10, self.s_let), (8, self.s_assign), (8, self.s_compound), (1, self.s_say), (8 * big, self.s_if), (3, self.s_exit),
                                (2, self.s_if_let), (4, self.s_pick_value), (3, self.s_method), (2, self.s_call)])
        return self.choose([
            (18, self.s_let), (14, self.s_assign), (12, self.s_compound), (8, self.s_say),
            (14 * big, self.s_if), (7 * big, self.s_if_let), (3, self.s_let_else), (9 * big, self.s_for), (5 * big, self.s_while),
            (8 * big, self.s_pick), (6, self.s_pick_value), (9, self.s_method), (6, self.s_call), (4, self.s_borrow), (4, self.s_swap),
            (3, self.s_exit), (1, self.s_check), (3, self.s_hand_over),
        ])

    def bind_new(self, t, e, typed):
        """A new variable for the value e: (variable, huz text of the left side)."""
        v = self.declare(t)
        if t.k == "int":
            r = [c for c in ((0, 9), (0, 100), (-100, 100), (0, 1000), (-1000, 1000), (0, 1000000), (-1000000, 1000000), (t.lo, t.hi)) if t.lo <= c[0] and c[1] <= t.hi and c[0] <= e.lo and e.hi <= c[1]]
            v.lo, v.hi = r[0] if r and self.chance(.6) else self.pick(r) if r else (t.lo, t.hi)
        elif t.k == "float":
            v.lo, v.hi = -1e6, 1e6
        elif t.k in ("list", "str"):
            v.ml = e.ml if t.k == "str" else e.ml if e.ml in (3, 8, 10, 40) else 0
            v.big = e.big
        v.known = e.known
        return v

    def s_let(self):
        t = self.var_type()
        typed = self.chance(.35)
        m = self.chance(.12)
        if m:
            return self.s_map()
        e = self.val(t, 3, typed)
        if e is None:
            return None
        if t.k == "opt" and not typed and e.t is not t:
            typed = True
        v = self.bind_new(t, e, typed)
        self.add(v)
        return line(f"{v.hz}{': ' + t.name if typed else ''} {'' if typed else ':'}= \x10", f"{v.py} = [\x10]", kids=[(e, -1)], spare=self.spare_let(v))

    def s_map(self):
        t = mp(self.pick([INT, INT, STR, U8, I32, U64]), self.pick([INT, INT, U8, STR, F64, BOOL, ls(INT)]))
        v = self.declare(t)
        n = self.pick([0, 1, 2, 3])
        keys = [self.lit(STR, w) for w in self.r.sample(["", "a", "b", "ab", "key"], n)] if t.key is STR else [self.lit(t.key, k) for k in self.r.sample(range(0, 20), n)]
        kids = []
        for k in keys:
            kids += [(k, -1), (self.stored(t.el, 1), -1)]
        self.add(v)
        items = ", ".join(f"{slot(2 * i)}: {slot(2 * i + 1)}" for i in range(n))
        return line(f"{v.hz}: {t.name} = {{{items}}}", f"{v.py} = [{{{items}}}]", kids=kids, spare=self.spare_let(v))

    def target(self, t=None):
        """A place that may change now: a variable or a part of one."""
        vs = [v for v in self.visible() if self.free(v) or (v.mode not in ("borrow", "iter") and not v.frozen and v.fixed)]
        vs = [v for v in vs if v.t.k != "map"]
        if not vs:
            return None
        v = self.pick(vs)
        self.touched.append(v)
        e = self.whole(v)
        while e.t.k in ("rec", "tup", "list", "box") and self.chance(.6):
            s = ("e",) if e.t.k == "list" else ("b",) if e.t.k == "box" else ("f", self.r.randrange(len(e.t.parts)))
            q = self.step(e, s, 2)
            if q is None:
                break
            e = q
        if e.var is not None and v.fixed and e.t.k in ("list", "str"):
            return None
        return e

    def limits(self, e):  # what may be stored in a place
        if e.t.k != "int":
            return None
        return (e.var.lo, e.var.hi) if e.var is not None else nominal(e.t)

    def s_assign(self):
        e = self.target()
        if e is None:
            return None
        t = e.t
        v = e.var
        if t is STR and v is not None and not v.ml and self.chance(.15):  # s = "{s}..."
            self.touched.append(v)
            q = self.interp(2)
            q.hz, q.py = q.hz[0] + "{" + slot(len(q.kids)) + "}" + q.hz[1:], "(" + slot(len(q.kids)) + " + " + q.py[1:]
            q.kids.append((self.whole(v), -9))
            q = self.short(q)
            v.known = None
            return line("\x10 = \x11", "v_ = \x11", f"{PLACE}\x10 = v_", kids=[(e, 12), (q, -1)])
        q = self.val(t, 3, True) if t.k != "list" or not e.ml else self.new_list(t, 1, True, e.ml)
        if q is None or v is not None and q.var is v:
            return None
        if t.k == "int":
            q = self.fit(q, *self.limits(e))
        if t.k in ("list", "str") and v is not None:
            if q.ml < v.ml:
                q = self.lit(STR, "hello world, hello") if t.k == "str" else self.new_list(t, 0, True, v.ml)
                if q.ml < v.ml:
                    return None
            if q.big and not v.big:
                return None
        if v is None and q.big:
            return None
        if v is not None:
            v.known = None
            v.dead = False
        return line("\x10 = \x11", f"v_ = \x11", f"{PLACE}\x10 = v_", kids=[(e, 12), (q, -1)])

    def s_compound(self):
        e = self.target()
        if e is None:
            return None
        t, v = e.t, e.var
        if t.k == "int":
            lo, hi = self.limits(e)
            op = self.pick("+ + + + - - * / % & | ^ << >>".split())
            wrap = False
            q = self.num(t, 2)
            room = lambda x, k: max(1, k // max(1, self.mult))
            if op in "+-":
                wrap = lo == t.lo and hi == t.hi and self.chance(.5)
                if not wrap:  # as much as the range has room for, over all rounds of the loops around it
                    m = max(1, (hi - lo) // 4 // max(1, self.mult))
                    q = self.fit(q, 0, m) if not t.signed or self.chance(.7) else self.fit(q, -m, m)
                    if v is not None and not self.chance(.03):
                        return [line(f"\x10 {op}= \x11", f"v_ = \x11", *aug(op, t), kids=[(e, 12), (q, -1)]), self.pull_back(e, lo, hi)]
            elif op == "*":
                wrap = lo == t.lo and hi == t.hi
                if not wrap:
                    return None
            elif op in "/%":
                q = self.lit(t, self.pick([1, 2, 3, 5, 7, 10]))
            elif op in "&|^":
                if lo == 0:
                    q = self.fit(q, 0, (1 << (hi + 1).bit_length() - 1) - 1)
                    if op != "&" and (hi + 1) & hi:
                        return None
                elif (lo, hi) != (t.lo, t.hi):
                    return None
            else:
                q = self.lit(t, self.r.randrange(0, 5))
                if op == "<<" and (lo, hi) != (t.lo, t.hi):
                    return None
            if v is not None:
                v.known = None
            o = op + ("%" if wrap else "")
            return line(f"\x10 {o}= \x11", "v_ = \x11", *aug(op, t, wrap), kids=[(e, 12), (q, -1)])
        if t.k == "float":
            op = self.pick("+ + - *".split())
            q = self.flt(t, 2) if op != "*" else self.lit(t, self.pick([0.5, 1.0, -1.0, 0.25]))
            if v is not None:
                v.known = None
            if self.mult > 1 and op != "*":
                q = self.closed(q)
                q = self.mk(t, "min(max(\x10, -100.0), 100.0)", "min(max(\x10, -100.0), 100.0)", [(q, -9)], 12, -100.0, 100.0, open=False)
            f = "to_f32" if t is F32 else ""
            return line(f"\x10 {op}= \x11", "v_ = \x11", f"c_, k_ = {KEY}\x10", f"c_[k_] = {f}(c_[k_] {op} v_)", kids=[(e, 12), (q, -1)])
        if t.k == "str":
            q = self.txt(2)
            if v is None and (self.mult > 1 or q.big):
                return None
            if v is not None:
                if (self.mult > 1 or q.big) and not v.big:
                    return None
                if q.big and self.mult > 1:
                    return None
                if q.ml > 200:
                    return None
            if out(q, False).count(e.root.hz):  # not s += s
                return None
            return line("\x10 += \x11", f"c_, k_ = {KEY}\x10", "v_ = \x11", "c_[k_] = c_[k_] + v_", kids=[(e, 12), (q, 9)])
        return None

    def pull_back(self, e, lo, hi):
        """After x += y: keep x inside its range."""
        t = e.t
        c = self.chance
        if lo == 0 and c(.5):
            cond = E(BOOL, f"\x10 > {hi}", f"(\x10 > {hi})", [(e, 4)], p=3)
        else:
            cond = E(BOOL, f"\x10 > {hi} or \x10 < {lo}", f"(\x10 > {hi} or \x10 < {lo})", [(e, 4)], p=0) if lo > t.lo else E(BOOL, f"\x10 > {hi}", f"(\x10 > {hi})", [(e, 4)], p=3)
        v = self.lit(t, self.pick([lo, hi, 0]))
        return St(Part("if \x10", (), "if \x10:", (), [line("\x10 = \x11", f"{PLACE}\x10 = \x11", kids=[(e, 12), (v, -1)])], kids=[(cond, 0)], inline=True))

    def s_say(self):
        if self.mult > 200:
            return None
        verb = self.pick(["say", "say", "put"])
        nl = "'\\n'" if verb == "say" else "''"
        if self.chance(.35):
            t = self.var_type()
            e = self.look(t, 2)
            if e is None or e.t.k == "map":
                return None
            e = self.closed(e)
            if e.hz in ("[]", "none") or e.t is not t or e.known is not None and t.k == "float":
                return None
            return line(f"{verb} \x10", f"out_.append(text(\x10, {self.ty(e.t)}) + {nl})", kids=[(e, -1)])
        e = self.interp(2)
        return line(f"{verb} \x10", f"out_.append(\x10 + {nl})", kids=[(e, -1)])

    def arms(self, makers):
        """Blocks of which one runs: what is moved in one of them is moved after all of them."""
        start = [v for v in self.scope if v.dead]
        gone, res = set(), []
        known = {id(v): v.known for v in self.scope}
        for m in makers:
            for v in self.scope:
                v.dead = v in start
                v.known = known.get(id(v))
            res.append(m())
            gone |= {id(v) for v in self.scope if v.dead}
        for v in self.scope:
            v.dead = id(v) in gone
            v.known = None
        return res

    def small(self):
        return self.pick([1, 1, 2, 2, 3])

    def s_if(self):
        if self.chance(.3):
            return self.s_if_set()
        c = self.boo(3)
        conds = [c] + [self.boo(2) for _ in range(self.pick([0, 0, 1, 2]))]
        has_else = self.chance(.5)
        self.nest += 1
        blocks = self.arms([lambda: self.block(self.small()) for _ in range(len(conds) + has_else)])
        self.nest -= 1
        return self.if_parts(conds, blocks)

    def if_parts(self, conds, blocks):
        parts = []
        for i, b in enumerate(blocks):
            if i < len(conds):
                w = "if" if i == 0 else "elif"
                parts.append(Part(f"{w} \x10", (), f"{w} \x10:", (), b, kids=[(conds[i], 0)], inline=self.chance(.3)))
            else:
                parts.append(Part("else", (), "else:", (), b, inline=self.chance(.3)))
        return St(*parts)

    def s_if_set(self):
        """The same variables set in some arms and not in others, often to the same constants."""
        vs = [v for v in self.visible() if v.t.k in ("int", "bool", "str", "opt", "float") and v.mode not in ("borrow", "iter") and not v.frozen and not v.big]
        if not vs:
            return None
        targets = [self.pick(vs) for _ in range(self.pick([1, 1, 2, 3]))]
        consts = {}
        for v in targets:
            if v.t.k == "int":
                consts[id(v)] = [self.lit(v.t, x) for x in {min(max(self.pick([0, 1, 2]), v.lo), v.hi), min(max(self.pick([0, 1, 5, 9]), v.lo), v.hi)}]
            elif v.t.k == "bool":
                consts[id(v)] = [self.lit(BOOL, True), self.lit(BOOL, False)]
            elif v.t.k == "str":
                consts[id(v)] = [self.lit(STR, w) for w in ("", "a", "abc") if v.ml == 0]
            elif v.t.k == "float":
                consts[id(v)] = [self.lit(v.t, 0.0), self.lit(v.t, 1.5)]
            else:
                consts[id(v)] = [E(v.t, "none", "None")]

        def arm():
            b = []
            for v in targets:
                if self.chance(.6):
                    self.touched = [v]
                    e = self.pick(consts[id(v)]) if consts[id(v)] and self.chance(.7) else None
                    if e is None:
                        e = self.val(v.t, 2, True)
                        if e is None or e.big or e.ml < v.ml:
                            continue
                        if v.t.k == "int":
                            e = self.fit(e, v.lo, v.hi)
                    v.dead, v.known = False, None
                    b.append(line(f"{v.hz} = \x10", f"{v.py}[0] = \x10", kids=[(e, -1)]))
            if not b or self.chance(.2):
                self.new_stmt()
                s = self.s_compound() or self.s_say()
                b += s if isinstance(s, list) else [s] if s else []
            return b or [line("_ := 0", "pass")]
        if self.chance(.35):  # as a pick
            t = self.pick([INT, U8, I32])
            n = self.closed(self.num(t, 2))
            k = self.pick([2, 3, 4, 5])
            keys = self.r.sample(range(0, 10), k)
            blocks = self.arms([arm for _ in range(k + 1)])
            parts = [Part("pick \x10", ["p_ = \x10"], kids=[(n, 0)])]
            for i, b in enumerate(blocks):
                parts.append(Part(f"{keys[i]}" if i < k else "_", (), f"{'el' if i else ''}if p_ == {keys[i]}:" if i < k else "else:", (), b, sub=1, inline=self.chance(.5)))
            return St(*parts)
        n = self.pick([1, 2, 2, 3])
        conds = [self.boo(2) for _ in range(n)]
        blocks = self.arms([arm for _ in range(n + self.chance(.6))])
        return self.if_parts(conds, blocks)

    def borrowed(self, t, e, mut=False):
        """A name for the value inside e. If it borrows, its owner may not change while the name lives."""
        v = self.declare(t, "alias" if mut else "own" if t.pod else "borrow")
        if t.k == "int":
            v.lo, v.hi = nominal(t)
        if t.k == "float":
            v.lo, v.hi = -1e6, 1e6
        if t.k in ("str", "list"):
            v.big = e.big
        vs = self.owners(e) if mut or not t.pod else []
        v.roots = {w for u in vs for w in (u, *u.roots)}
        return v, vs

    def lend(self, vs, f):
        """f() while something looks at vs: they do not change, and neither do names for parts of them."""
        vs = self.with_names(vs)
        for v in vs:
            v.frozen += 1
        r = f()
        for v in vs:
            v.frozen -= 1
        return r

    def with_names(self, vs):
        return list(vs) + [w for w in self.scope if any(v in vs for v in w.roots) and w not in vs]

    def lease(self, v):  # lent until the end of the block
        for w in self.with_names([v]):
            w.frozen += 1
            self.leases.append((len(self.scope), w))

    def s_if_let(self):
        t = opt(self.pick([INT, INT, STR, U8, F64, BOOL])) if self.chance(.5) else self.pick([p for p in self.pool if p.k == "opt"])
        mut = self.chance(.35)
        if mut:
            e = self.place_opt(t)
        elif self.chance(.6):
            e = self.opt_look(t, 2)
        else:
            e = self.val(t, 2, False)
        if e is None:
            return None
        inner = t.el
        v, lenders = self.borrowed(inner, e, mut)
        if not mut and not inner.pod:
            v.mode = "borrow"
        self.nest += 1
        has_else = self.chance(.5)
        blocks = self.arms([lambda: self.lend(lenders, lambda: self.block(self.small(), [v]))] + [lambda: self.block(self.small())] * has_else)
        self.nest -= 1
        tmp = f"q{self.fresh_id()}"
        if mut:
            pre = [f"c{tmp}, k{tmp} = " + (f"{KEY}\x10" if e.key else "\x10")]
            inside = [f"{v.py} = R(c{tmp}, k{tmp})"]
            head = f"if c{tmp}[k{tmp}] is not None:" if e.key else f"if k{tmp} is not None:"
        else:
            pre = [f"{tmp} = \x10"]
            inside = [f"{v.py} = [cp({tmp})]" if inner.pod else f"{v.py} = [{tmp}]"]
            head = f"if {tmp} is not None:"
        parts = [Part(f"if {v.hz}{'!' if mut else ''} := \x10", pre, head, inside, blocks[0], kids=[(e, 0)], inline=self.chance(.3))]
        if has_else:
            parts.append(Part("else", (), "else:", (), blocks[1]))
        return St(*parts)

    def owners(self, e):  # the variables that a value may belong to, none if it is new
        if e.root is not None:
            return [e.root]
        kids = [e.kids[i][0] for i in e.lends] if e.lends else [] if e.fresh and e.hz != "\x10" else [k for k, _ in e.kids]
        return [v for k in kids for v in self.owners(k)]

    def place_opt(self, t):  # an optional to change in place
        def entry_():
            vs = [v for v in self.visible() if v.t.k == "map" and v.t.el is t.el and self.free(v)]
            if not vs:
                return None
            m = self.whole(self.pick(vs))
            k = self.key(m.t.key, 1)
            e = E(t, "\x10[\x11]", "", [(m, 12), (k, -9)], fresh=False)
            e.root = m.var
            e.py = "(\x10, (lambda k_: k_ if k_ in \x10 else None)(\x11))"
            return e

        def end():
            vs = [v for v in self.visible() if v.t.k == "list" and v.t.el is t.el and v.mode not in ("borrow", "iter") and not v.frozen]
            if not vs:
                return None
            m = self.whole(self.pick(vs))
            f = self.pick(["first", "last"])
            e = E(t, f"\x10.{f}()", f"(\x10, ({'0' if f == 'first' else 'len(' + chr(16) + ') - 1'}) if \x10 else None)", [(m, 12)], fresh=False)
            e.root = m.var
            return e

        def direct():
            e = self.place(t, 1, True)
            return e
        return self.choose([(5, direct), (3, entry_), (3, end)])

    def s_let_else(self):
        t = opt(self.pick([INT, INT, STR, U8]))
        e = self.opt_look(t, 2) if self.chance(.5) else self.val(t, 2, False)
        if e is None:
            return None
        inner = t.el
        leave = self.leave()
        if leave is None:
            return None
        if not inner.pod and self.owners(e):
            return None
        v = self.declare(inner)
        if inner.k == "int":
            v.lo, v.hi = nominal(inner)
        v.big = inner.k == "str"
        self.add(v)
        hz, py, kids = leave
        kids = [(e, 1)] + [(k, p) for k, p in kids]
        shift = str.maketrans({slot(i): chr(17 + i) for i in range(12)})
        return St(Part(f"{v.hz} := \x10 else {hz.translate(shift)}", [f"v_ = \x10", f"if v_ is None: {py.translate(shift)}", f"{v.py} = [v_]"], kids=kids))

    def leave(self):
        """ret, break or continue: (huz, Python, parts)."""
        if self.loops and self.chance(.7):
            lp = self.loops[-1]
            w = self.pick([x for x in ("break", "continue") if x != "continue" or lp])
            return w, w, []
        if self.fn.ret is None:
            return "ret", "return", []
        save = self.touched
        keep = self.no_moves
        self.no_moves = True
        e = self.result(1)
        self.no_moves = keep
        self.touched = save
        return ("ret \x10", "return \x10", [(e, -1)]) if e is not None else None

    def result(self, d):
        f = self.fn
        e = self.val(f.ret, d, True)
        if e is None:
            return None
        if f.ret.k == "int":
            e = self.fit(e, f.lo, f.hi)
        return e

    def s_exit(self):
        if self.chance(.04):  # stop the program
            if self.chance(.5):
                e = self.short(self.interp(1)) if self.mult > 1 else self.interp(1)
                st = line("panic(\x10)", f"raise Stop(\x10, {LINE})", kids=[(e, -9)])
            else:
                n = self.pick([0, 1, 2, 7, 101, 255])
                st = line(f"exit({n})", f"raise Stop({n}, '')")
            return St(Part("if \x10", (), "if \x10:", (), [st], kids=[(self.boo(2), 0)], inline=True))
        l = self.leave()
        if l is None:
            return None
        hz, py, kids = l
        c = self.boo(2)
        st = St(Part(hz, [py], kids=kids), why="end")
        return St(Part("if \x10", (), "if \x10:", (), [st], kids=[(c, 0)], inline=True))

    def s_check(self):
        c = self.boo(2)
        if self.chance(.8):  # one that holds
            c = E(BOOL, "\x10 or true", "(\x10 or True)", [(c, 0)], p=0)
        if self.chance(.5):
            return line("check \x10", f"if not \x10: raise Stop('check failed: ' + {TEXT}, {LINE})", kids=[(c, 0)])
        m = self.lit(STR, "it does not hold")
        return line("check \x10, \x11", f"if not \x10: raise Stop(\x11, {LINE})", kids=[(c, 0), (m, -1)])

    def s_borrow(self):
        """A name for a part of something, or a slice."""
        t = self.pick([p for p in self.pool + self.recs + self.kinds if not p.pod] + [STR])
        if self.chance(.4) and t.k in ("list", "str"):
            e = self.place(t, 2)
            if e is None or e.root is None:
                return None
            n = e.ml
            i = self.r.randrange(0, n + 1)
            j = self.r.randrange(i, n + 1)
            f = "part"
            v = self.declare(t, "borrow", ml=j - i)
            v.big = e.big
            self.lease(e.root)
            v.roots = {e.root, *e.root.roots}
            self.add(v)
            return line(f"{v.hz} := \x10[{i}..{j}]", f"{v.py} = [{f}(\x10, {i}, {j}, {LINE})]", kids=[(e, 12)])
        e = self.place(t, 2)
        if e is None or e.var is not None or e.root is None:
            return None
        v = self.declare(t, "borrow", ml=e.ml)
        v.big = e.big
        self.lease(e.root)
        v.roots = {e.root, *e.root.roots}
        self.add(v)
        return line(f"{v.hz} := \x10", f"{v.py} = [\x10]", kids=[(e, 12)])

    def s_swap(self):
        vs = [v for v in self.visible() if self.free(v) and v.t.k != "map"]
        pairs = [(a, b) for a in vs for b in vs if a is not b and a.t is b.t and (a.lo, a.hi, a.ml, a.big) == (b.lo, b.hi, b.ml, b.big)]
        if pairs and self.chance(.5):
            a, b = self.pick(pairs)
            a.known = b.known = None
            if self.chance(.5) and (a.t.pod or a.mode != "alias" and b.mode != "alias"):
                return line(f"{a.hz}, {b.hz} = {b.hz}, {a.hz}", f"{a.py}[0], {b.py}[0] = {b.py}[0], {a.py}[0]")
            return line(f"swap({a.hz}!, {b.hz}!)", f"{a.py}[0], {b.py}[0] = {b.py}[0], {a.py}[0]")
        lists = [v for v in self.visible() if v.t.k == "list" and v.mode not in ("borrow", "iter") and not v.frozen]
        if not lists:
            return None
        v = self.pick(lists)
        self.touched.append(v)
        w = self.whole(v)
        self.no_moves = self.quiet = True
        i, j = self.index_for(w, 1), self.index_for(w, 1)
        self.no_moves = self.quiet = False
        if i is None or j is None:
            return None
        if v.t.el.pod and self.chance(.6):
            return line("\x10[\x11], \x10[\x12] = \x10[\x12], \x10[\x11]", f"a_, b_ = at(\x10, \x12, {LINE}), at(\x10, \x11, {LINE})",
                        f"\x10[ix(\x10, \x11, {LINE})] = cp(a_)", f"\x10[ix(\x10, \x12, {LINE})] = cp(b_)", kids=[(w, 12), (i, -9), (j, -9)])
        i, j = self.as_int(i), self.as_int(j)
        return line("\x10.swap(\x11, \x12)", f"swap(\x10, ix(\x10, \x11, {LINE}), \x10, ix(\x10, \x12, {LINE}))", kids=[(w, 12), (i, -9), (j, -9)])

    def as_int(self, e):
        return e if e.t is INT else E(INT, "int(\x10)", "\x10", [(e, -9)], lo=e.lo, hi=e.hi, known=e.known)

    def s_method(self):
        vs = [v for v in self.visible() if v.t.k in ("list", "map", "str") and self.free(v)]
        if not vs:
            return None
        v = self.pick(vs)
        self.touched.append(v)
        w = self.whole(v)
        k = v.t.k
        if k == "str":
            f = self.pick(["push", "push", "pop", "clear", "truncate"])
            if v.ml and f != "push" or not v.big and self.mult > 1:
                return None
            if f == "push":
                c = self.lit(U8, self.r.randrange(97, 123))
                return line("\x10.push(\x11)", f"{v.py}[0] += chr(\x11)", kids=[(w, 12), (c, -9)])
            if f == "pop":
                return line("\x10.pop()", f"{v.py}[0] = \x10[:-1]", kids=[(w, 12)])
            if f == "clear":
                return line("\x10.clear()", f"{v.py}[0] = ''", kids=[(w, 12)])
            n = self.fit(self.num(INT, 1), 0, 20)
            return line("\x10.truncate(\x11)", f"{v.py}[0] = cut(\x10, \x11, {LINE})", kids=[(w, 12), (n, -9)])
        if k == "map":
            f = self.pick(["set", "set", "set", "add", "add", "remove", "clear"])
            key = self.key(v.t.key, 1)
            el = v.t.el
            if f == "set":
                e = self.stored(el, 2)
                return line("\x10[\x11] = \x12", "v_ = \x12", "\x10[\x11] = v_", kids=[(w, 12), (key, -9), (e, -1)])
            if f == "remove":
                return line("\x10.remove(\x11)", "\x10.pop(\x11, None)", kids=[(w, 12), (key, -9)])
            if f == "clear":
                return line("\x10.clear()", "\x10.clear()", kids=[(w, 12)]) if self.chance(.3) else None
            if el.k == "list":
                e = self.stored(el.el, 1)
                return line("\x10[\x11].push(\x12)", "v_ = \x12", "\x10[entry(\x10, \x11, [])].append(v_)", kids=[(w, 12), (key, -9), (e, -1)])
            if el.k == "str" and self.mult <= 20:
                e = self.literal(STR)
                return line("\x10[\x11] += \x12", "\x10[entry(\x10, \x11, '')] += \x12", kids=[(w, 12), (key, -9), (e, 9)])
            if el.k == "int" and self.mult <= 50 and el is not U8:
                e = self.fit(self.num(el, 1), 0, 9)
                return line("\x10[\x11] += \x12", "v_ = \x12", f"\x10[entry(\x10, \x11, 0)] = k_{el.name}(\x10[\x11] + v_, {LINE})", kids=[(w, 12), (key, -9), (e, -1)]) if False else None
            return None
        el = v.t.el
        room = self.mult <= 300
        if self.chance(.04):
            n = self.pick([0, 1, 5, 40, 300])
            return line(f"\x10.reserve({n})", "pass", kids=[(w, 12)])
        f = self.pick(["push"] * 5 + ["pop", "pop", "insert", "remove", "clear", "truncate", "reverse", "sort", "append", "fill"])
        ml = v.ml
        if f == "push":
            return line("\x10.push(\x11)", "v_ = \x11", "\x10.append(v_)", kids=[(w, 12), (self.stored(el, 2), -1)]) if room else None
        if f == "reverse":
            return line("\x10.reverse()", "\x10.reverse()", kids=[(w, 12)])
        if f == "sort":
            return line("\x10.sort()", f"arrange(\x10, {self.ty(el)})", kids=[(w, 12)]) if ordered(el) else None
        if f == "fill":
            if not el.pod or el.k == "opt":
                return None
            return line("\x10.fill(\x11)", "v_ = \x11", "\x10[:] = [cp(v_) for _ in \x10]", kids=[(w, 12), (self.stored(el, 1), -1)])
        if f == "insert" and room:
            i = self.fit(self.num(INT, 1), 0, ml)
            return line("\x10.insert(\x11, \x12)", f"i_ = ix(\x10, \x11, {LINE}, 1)", "\x10.insert(i_, \x12)", kids=[(w, 12), (i, -9), (self.stored(el, 1), -1)])
        if f == "append" and room and self.mult == 1:
            o = self.place(v.t, 1)
            if o is None or o.root is v or o.big:
                return None
            return line("\x10.append(\x11)", "\x10.extend(cp(\x11))", kids=[(w, 12), (o, -9)])
        cond = E(BOOL, f"\x10.len > {ml}", f"(len(\x10) > {ml})", [(w, 12)], p=3)
        if f == "pop":
            body = line("\x10.pop()", "if \x10: \x10.pop()", kids=[(w, 12)])
        elif f == "remove":
            i = self.lit(INT, self.r.randrange(0, ml + 1))
            body = line("\x10.remove(\x11)", f"\x10.pop(ix(\x10, \x11, {LINE}))", kids=[(w, 12), (i, -9)])
        elif f == "truncate":
            n = self.lit(INT, ml + self.pick([0, 1, 5]))
            return line("\x10.truncate(\x11)", "del \x10[\x11:]", kids=[(w, 12), (n, -9)])
        elif f == "clear" and ml == 0:
            return line("\x10.clear()", "\x10.clear()", kids=[(w, 12)])
        else:
            return None
        return St(Part("if \x10", (), "if \x10:", (), [body], kids=[(cond, 0)], inline=True))

    def s_call(self):
        """A call for what it changes. Variables for ! parameters are made if none fits."""
        fs = [f for f in self.fns if self.cost + self.mult * f.cost <= self.max_cost]
        if not fs:
            return None
        f = self.pick(fs[-15:])
        made_ = []
        for p, _ in f.params:
            if p.mode == "mut":
                s = self.variable_for(p)
                if s is None:
                    return None
                made_.append(s)
        self.touched = []
        t = f.ret
        e = self.call(t, 2, lambda g: g is f)
        if e is None:
            return made_ or None
        if t is None:
            return made_ + [line("\x10", "\x10", kids=[(e, -1)])]
        if self.chance(.2):
            return made_ + [line("_ := \x10", "\x10", kids=[(e, -1)])]
        v = self.bind_new(t, e, False)
        v.known = None
        if t.k == "opt" and False:
            return None
        self.add(v)
        return made_ + [line(f"{v.hz} := \x10", f"{v.py} = [\x10]", kids=[(e, -1)], spare=self.spare_let(v))]

    def variable_for(self, p):
        t = p.t
        self.touched = []
        if t.k == "list":
            e = self.new_list(t, 1, True, p.ml) if p.ml else self.val(t, 1, True)
        else:
            e = self.val(t, 1, True)
        if e is None:
            return None
        if t.k == "int":
            e = self.fit(e, p.lo, p.hi)
        v = self.declare(t, lo=p.lo, hi=p.hi, ml=p.ml)
        v.hz = v.py
        v.big = p.big
        self.add(v)
        return line(f"{v.hz}: {t.name} = \x10", f"{v.py} = [\x10]", kids=[(e, -1)], spare=self.spare_let(v))

    def s_hand_over(self):
        """xs.push(s), then s gets a new value: a move inside a loop."""
        lists = [v for v in self.visible() if v.t.k == "list" and not v.t.el.pod and self.free(v)]
        self.r.shuffle(lists)
        for xs in lists:
            vs = [v for v in self.visible() if v.t is xs.t.el and v.mode == "own" and not v.frozen and not v.fixed and not v.ml and v is not xs and not v.big]
            if vs and self.mult <= 100:
                v = self.pick(vs)
                self.touched = [v, xs]
                keep = self.no_moves
                self.no_moves = v.dead = True
                e = self.val(v.t, 1, True)
                self.no_moves, v.dead = keep, False
                if e is None or e.big:
                    return None
                a = line(f"{xs.hz}.push({v.hz})", f"{xs.py}[0].append({v.py}[0])")
                return [a, line(f"{v.hz} = \x10", f"{v.py}[0] = \x10", kids=[(e, -1)], spare=Part(f"{v.hz} = \x10", [f"{v.py}[0] = \x10"], kids=[(self.spare(v.t, v.lo, v.hi), -1)]))]
        return None

    # ---- loops
    def loop(self, n, more, can_continue=True, extra=None, fixed=()):
        self.loops.append(can_continue)
        self.mult *= max(n, 1)
        for v in fixed:
            v.fixed += 1
        keep = self.no_moves
        body = self.block(self.pick([1, 2, 2, 3, 4]), more, extra)
        self.no_moves = keep
        for v in fixed:
            v.fixed -= 1
        self.mult //= max(n, 1)
        self.loops.pop()
        for v in self.scope:
            v.known = None
        return body

    def rounds(self):
        ns = [n for n in (0, 1, 2, 3, 4, 5, 7, 8, 9, 12, 16, 17, 20, 33, 64, 100) if self.mult * max(n, 1) <= 700]
        return self.pick(ns) if ns else None

    def s_for(self):
        for v in self.scope:  # a value known before the loop may change in it
            v.known = None
        return self.choose([(9, self.for_range), (6, self.for_places), (8, self.for_list), (3, self.for_text), (3, self.for_parts), (2, self.for_map)])

    def for_range(self):
        n = self.rounds()
        if n is None:
            return None
        t = self.pick([INT, INT, INT, INT] + INTS)
        by = self.pick([1, 1, 1, 1, 2, 3, 5])
        rev, incl = self.chance(.25), self.chance(.2)
        a = self.pick([0, 0, 0, 1, 2, 5] + ([-3, -10] if t.signed else []))
        if self.chance(.04) and t.bits <= 32:
            a = t.hi - n * by - incl  # up to the limit of the type
        b = a + n * by - incl
        if b > t.hi or b < t.lo or a < t.lo:
            return None
        lo, hi = self.lit(t, a), self.lit(t, b)
        kids = [(self.closed(lo) if t is not INT else lo, 5), (hi, 5)]
        vs = [v for v in self.visible() if v.t is t and v.lo is not None and v.lo >= 0 and v.hi <= max(100, n)]
        limit = n
        if vs and self.chance(.4) and self.mult * vs[0].hi <= 700:
            v = self.pick(vs)
            if self.mult * v.hi <= 700:
                kids[1] = (self.whole(v), 5)
                limit, b = v.hi, v.hi
        elif t is INT and self.chance(.1):
            hi2 = self.fit(self.num(INT, 2), 0, 60)
            if self.mult * 60 <= 700:
                kids[1] = (hi2, 5)
                limit, b = 60, 60
        i = Var(self.name(t), "", t, "iter", a, max(a, b), depth=len(self.loops) + 1)
        i.py = i.hz
        body = self.loop(limit, [i])
        step = f" by {by}" if by != 1 else ""
        return St(Part(f"for {i.hz} in {'rev ' * rev}\x10..{'=' * incl}\x11{step}", (), f"for i_ in steps(\x10, \x11 + {int(incl)}, {by}, {rev}):", [f"{i.py} = [i_]"], body, kids=kids, inline=self.chance(.3)))

    def for_places(self):
        """for i in a..xs.len - b, with xs[i + d] inside."""
        vs = [v for v in self.visible() if v.t.k == "list" and not v.big and v.mode != "iter" and self.mult * 60 <= 5000]
        if not vs:
            return None
        xs = self.pick(vs)
        if self.mult > 20:
            return None
        a, b = self.pick([0, 0, 0, 1, 2]), self.pick([0, 0, 0, 1, 2])
        rev, by = self.chance(.25), self.pick([1, 1, 1, 2, 3])
        t = INT
        i = Var(self.name(t), "", t, "iter", 0, 1000, depth=len(self.loops) + 1)
        i.py = i.hz
        i.below = (xs, -a, b)
        w = self.whole(xs)
        self.touched.append(xs)
        end = f"\x10.len{f' - {b}' if b else ''}"
        body = self.loop(40, [i], fixed=[xs])
        return St(Part(f"for {i.hz} in {'rev ' * rev}{a}..{end}{f' by {by}' if by != 1 else ''}", (), f"for i_ in steps({a}, len(\x10) - {b}, {by}, {rev}):", [f"{i.py} = [i_]"], body, kids=[(w, 12)], inline=self.chance(.3)))

    def for_list(self):
        vs = [v for v in self.visible() if v.t.k == "list" and not v.big]
        if not vs or self.mult > 20:
            return None
        xs = self.pick(vs)
        self.touched.append(xs)
        w = self.whole(xs)
        t = xs.t.el
        mut = self.chance(.4) and xs.mode not in ("borrow", "iter") and not xs.frozen
        idx = self.chance(.4)
        x = Var(self.name(t), "", t, "alias" if mut else "borrow", *(nominal(t) if t.k == "int" else (-1e6, 1e6) if t.k == "float" else (None, None)), depth=len(self.loops) + 1)
        x.py = x.hz
        x.roots = {xs, *xs.roots} if mut or not t.pod else ()
        more = [x]
        i = None
        if idx:
            i = Var(self.name(INT), "", INT, "iter", 0, 1000, depth=len(self.loops) + 1)
            i.py = i.hz
            i.below = (xs, 0, 0)
            more.append(i)
        body = self.lend([xs], lambda: self.loop(40, more, fixed=[xs]))
        tmp = f"l{self.fresh_id()}"
        inner = [f"{x.py} = R({tmp}, i_)" if mut else f"{x.py} = [{tmp}[i_]]"] + ([f"{i.py} = [i_]"] if i else [])
        return St(Part(f"for {i.hz + ', ' if i else ''}{x.hz}{'!' if mut else ''} in \x10", [f"{tmp} = \x10"], f"for i_ in range(len({tmp})):", inner, body, kids=[(w, 12)], inline=self.chance(.3)))

    def for_text(self):
        if self.mult > 20:
            return None
        s = self.place(STR, 1) if self.chance(.7) else self.literal(STR)
        if s is None or s.big:
            return None
        c = Var(self.name(INT), "", U8, "borrow", 0, 127, depth=len(self.loops) + 1)
        c.py = c.hz
        body = self.lend(self.owners(s), lambda: self.loop(40, [c]))
        return St(Part(f"for {c.hz} in \x10", (), "for i_ in \x10:", [f"{c.py} = [ord(i_)]"], body, kids=[(s, 12)], inline=self.chance(.3)))

    def for_parts(self):
        if self.mult > 20:
            return None
        s = self.txt(1)
        if s.big or s.p < 12:
            return None
        roots = self.owners(s)
        idx = self.chance(.3)
        p = Var(self.name(STR), "", STR, "borrow", depth=len(self.loops) + 1)
        p.py = p.hz
        more = [p]
        i = None
        if idx:
            i = Var(self.name(INT), "", INT, "iter", 0, 1000, depth=len(self.loops) + 1)
            i.py = i.hz
            more.append(i)
        body = self.lend(roots, lambda: self.loop(30, more))
        hz, py = self.pick([('.split(",")', ".split(',')"), ('.split(" ")', ".split(' ')"), (".lines()", None), ('.split("ab")', ".split('ab')")])
        src = f"\x10{py}" if py else "lines(\x10)"
        return St(Part(f"for {i.hz + ', ' if i else ''}{p.hz} in \x10{hz}", (), f"for i_, p_ in enumerate({src}):", [f"{p.py} = [p_]"] + ([f"{i.py} = [i_]"] if i else []), body, kids=[(s, 12)], inline=self.chance(.3)))

    def for_map(self):
        """The order is not defined, so the body only adds up."""
        vs = [v for v in self.visible() if v.t.k == "map" and v.t.el.k in ("int", "str", "list")]
        ts = [v for v in self.visible() if v.t is INT and self.free(v) and (v.lo, v.hi) == (INT.lo, INT.hi)]
        if not vs or self.mult > 100:
            return None
        m = self.pick(vs)
        if m.t.key is U64 or m.t.el is U64 or m.t.key.k == "tup":
            return None
        pre = []
        if ts:
            t = self.pick(ts)
        else:
            t = self.declare(INT, lo=INT.lo, hi=INT.hi)
            t.hz = t.py
            self.add(t)
            pre = [line(f"{t.hz} := 0", f"{t.py} = [0]")]
        t.known = None
        k, x = self.name(m.t.key), self.name(m.t.el)
        w = self.whole(m)
        a = f"int({k})" if m.t.key.k == "int" else f"{k}.len"
        b = f"int({x})" if m.t.el.k == "int" else f"{x}.len"
        return pre + [St(Part(f"for {k}, {x} in \x10", (), "for k_, x_ in \x10.items():", (), [line(f"{t.hz} +%= {a} *% 31 +% {b}", f"{t.py}[0] = w_int({t.py}[0] + {'k_' if m.t.key.k == 'int' else 'len(k_)'} * 31 + {'x_' if m.t.el.k == 'int' else 'len(x_)'})")], kids=[(w, 12)], inline=True))]

    def s_while(self):
        for v in self.scope:
            v.known = None
        n = self.rounds()
        if n is None:
            return None
        kind = self.r.randrange(4)
        if kind == 3:
            return self.while_pop()
        t = self.pick([INT, INT, INT, U8, I32, U32, U64])
        c = self.declare(t, "iter", lo=0, hi=n)
        c.hz = c.py
        c.depth = len(self.loops)
        first = line(f"{c.hz}: {t.name} = 0" if t is not INT else f"{c.hz} := 0", f"{c.py} = [0]")
        self.add(c)
        up = lambda: [St(Part(f"{c.hz} += 1", [f"{c.py}[0] += 1"]), why="step")]
        cond = E(BOOL, f"{c.hz} < {n}", f"({c.py}[0] < {n})", p=3)
        if kind == 0:  # counts at the end: no continue, or it would never end
            body = self.loop(n, [], False, up)
            if self.chance(.3):
                self.no_moves = self.quiet = True
                q = self.boo(1)
                self.no_moves = self.quiet = False
                cond = E(BOOL, "\x10 and \x11", "(\x10 and \x11)", [(cond, 1), (q, 2)], p=1)
            return [first, St(Part("while \x10", (), "while \x10:", (), body, kids=[(cond, 0)]))]
        if kind == 1:  # counts first
            body = up() + self.loop(n, [])
            return [first, St(Part("while \x10", (), "while \x10:", (), body, kids=[(cond, 0)]))]
        stop = St(Part("if \x10", (), "if \x10:", (), [St(Part("break", ["break"]), why="end")], kids=[(E(BOOL, f"{c.hz} > {n}", f"({c.py}[0] > {n})", p=3), 0)], inline=True), why="step")
        body = up() + [stop] + self.loop(n + 1, [])
        return [first, St(Part("while true", (), "while True:", (), body))]

    def while_pop(self):
        vs = [v for v in self.visible() if v.t.k == "list" and self.free(v) and not v.ml and not v.big and v.depth == len(self.loops)]
        if not vs or self.mult > 20:
            return None
        xs = self.pick(vs)
        el = xs.t.el
        x = Var(self.name(el), "", el, "own", *(nominal(el) if el.k == "int" else (-1e6, 1e6) if el.k == "float" else (None, None)), depth=len(self.loops) + 1)
        x.py = x.hz
        body = self.loop(40, [x], fixed=[xs])
        w = self.whole(xs)
        return St(Part(f"while {x.hz} := \x10.pop()", (), "while \x10:", [f"{x.py} = [\x10.pop()]"], body, kids=[(w, 12)]))

    # ---- pick
    def s_pick(self):
        return self.choose([(6, self.pick_kind), (4, self.pick_number), (2, self.pick_text), (3, self.pick_opt)])

    def pick_kind(self):
        t = self.pick(self.kinds)
        mut = self.chance(.4)
        e = self.place(t, 1, mut)
        if e is None:
            if mut or self.chance(.5):
                return None
            e = self.call(t, 1)
            if e is None:
                return None
        roots = self.owners(e)
        order = list(range(len(t.cases)))
        self.r.shuffle(order)
        rest = self.r.randrange(1, len(order)) if self.chance(.3) else len(order)
        guard = self.chance(.2)
        makers, heads = [], []
        tmp = f"p{self.fresh_id()}"

        def arm(i, guarded):
            name, parts = t.cases[i]
            vs, hz, inner = [], [], []
            for j, p in enumerate(parts):
                if self.chance(.1):
                    hz.append("_")
                    continue
                v, _ = self.borrowed(p, E(p, "", ""), mut)
                v.hz, v.roots = v.py, {w for u in roots for w in (u, *u.roots)} if mut or not p.pod else ()
                if not mut and not p.pod:
                    v.mode = "borrow"
                vs.append(v)
                hz.append(v.hz + "!" * mut)
                inner.append(f"{v.py} = R({tmp}, {j + 1})" if mut else f"{v.py} = [cp({tmp}[{j + 1}])]" if p.pod else f"{v.py} = [{tmp}[{j + 1}]]")
            text_ = name + (f"({', '.join(hz)})" if parts else "")
            head = f"{tmp}[0] == {i}"
            kids = []
            if guarded:
                keep = len(self.scope)
                self.scope += vs
                g = self.boo(2)
                del self.scope[keep:]
                kids = [(g, 0)]
                text_ += " if \x10"
                for x in inner:
                    a, b = x.split(" = ", 1)
                    head += f" and (({a} := {b}) is not None)"
                head += " and \x10"
                inner = []
            heads.append((text_, head, inner, kids))
            return lambda: self.lend(roots, lambda: self.block(self.small(), vs))
        if guard:
            makers.append(arm(order[0], True))
        for i in order[:rest]:
            makers.append(arm(i, False))
        if rest < len(order):
            heads.append(("_", None, [], []))
            makers.append(lambda: self.lend(roots, lambda: self.block(self.small())))
        self.nest += 1
        blocks = self.arms(makers)
        self.nest -= 1
        parts = [Part("pick \x10", [f"{tmp} = \x10"], kids=[(e, 0)])]
        for n, ((hz, head, inner, kids), b) in enumerate(zip(heads, blocks)):
            parts.append(Part(hz, (), f"{'el' if n else ''}if {head}:" if head else "else:" if n else "if True:", inner, b, sub=1, kids=kids, inline=self.chance(.4)))
        return St(*parts)

    def number_arms(self, t, n):
        """Patterns of numbers: [(huz, Python condition on p_)], the last one catches the rest."""
        res = []
        for _ in range(n):
            k = self.r.randrange(5)
            a = self.r.randrange(-3 if t.signed else 0, 12)
            if k < 2:
                res.append((str(a), "{p} == %d" % a))
            elif k == 2:
                b = a + self.r.randrange(1, 9)
                res.append((f"{a} | {b}", "{p} in (%d, %d)" % (a, b)))
            elif k == 3:
                b = a + self.r.randrange(1, 20)
                res.append((f"{a}..{b}", "%d <= {p} < %d" % (a, b)))
            else:
                b = a + self.r.randrange(0, 20)
                res.append((f"{a}..={b} | 77", "(%d <= {p} <= %d or {p} == 77)" % (a, b)))
        return res

    def pick_number(self):
        t = self.pick([INT, INT, U8, I32, I8])
        e = self.closed(self.num(t, 2))
        n = self.pick([1, 2, 3, 5])
        arms = self.number_arms(t, n)
        return self.pick_plain(e, arms)

    def pick_text(self):
        e = self.txt(2)
        ws = self.r.sample(["", "a", "b", "ab", "abc", "12", "x,y", "hello"], self.pick([1, 2, 3, 4]))
        return self.lend(self.owners(e), lambda: self.pick_plain(e, [(f'"{w}"', "{p} == " + repr(w)) for w in ws]))

    def pick_plain(self, e, arms):
        tmp = f"p{self.fresh_id()}"
        guards = [self.boo(2) if self.chance(.12) else None for _ in arms]
        self.nest += 1
        blocks = self.arms([lambda: self.block(self.small())] * (len(arms) + 1))
        self.nest -= 1
        parts = [Part("pick \x10", [f"{tmp} = \x10"], kids=[(e, 0)])]
        for i, ((hz, cond), g) in enumerate(zip(arms, guards)):
            cond = "(" + cond.replace("{p}", tmp) + ")"
            parts.append(Part(hz + (" if \x10" if g else ""), (), f"{'el' if i else ''}if {cond}{' and ' + chr(16) if g else ''}:", (), blocks[i], sub=1, kids=[(g, 0)] if g else [], inline=self.chance(.5)))
        parts.append(Part("_", (), "else:", (), blocks[-1], sub=1, inline=self.chance(.5)))
        return St(*parts)

    def pick_opt(self):
        t = opt(self.pick([INT, INT, STR, U8]))
        e = self.opt_look(t, 1)
        if e is None:
            return None
        tmp = f"p{self.fresh_id()}"
        v, roots = self.borrowed(t.el, e)
        if not t.pod:
            v.mode = "borrow"
        self.nest += 1
        blocks = self.arms([lambda: self.lend(roots, lambda: self.block(self.small())), lambda: self.lend(roots, lambda: self.block(self.small(), [v]))])
        self.nest -= 1
        a = Part("none", (), f"if {tmp} is None:", (), blocks[0], sub=1, inline=self.chance(.5))
        b = Part(v.hz, (), f"if {tmp} is not None:", [f"{v.py} = [{tmp}]"], blocks[1], sub=1, inline=self.chance(.5))
        if self.chance(.5):
            a, b = b, a
        b.head = "else:" if b.head.startswith("if") else b.head
        return St(Part("pick \x10", [f"{tmp} = \x10"], kids=[(e, 0)]), a, b)

    def s_pick_value(self):
        """x := pick ... or x = pick ..."""
        t = self.pick([INT, INT, INT, U8, I32, STR, STR, BOOL, F64] + self.pool[:4])
        setting = None
        if self.chance(.4):
            vs = [v for v in self.visible() if v.t is t and self.free(v) and not v.ml and not v.big]
            setting = self.pick(vs) if vs else None
        if setting is not None:
            self.touched.append(setting)
        ut = self.pick([INT, INT, U8, I32])
        e = self.closed(self.num(ut, 2))
        n = self.pick([1, 2, 3, 4])
        arms = self.number_arms(ut, n) + [("_", None)]
        typed = setting is not None or self.chance(.5)
        lo, hi = (setting.lo, setting.hi) if setting is not None else nominal(t) if t.k == "int" else (None, None)
        vals = []
        keep = self.no_moves
        self.no_moves = True
        for _ in arms:
            q = self.val(t, 2, typed)
            if q is None or q.big:
                self.no_moves = keep
                return None
            if t.k == "int":
                q = self.fit(q, lo, hi)
            vals.append(q if typed else self.closed(q))
        self.no_moves = keep
        tmp = f"p{self.fresh_id()}"
        if setting is not None:
            v = setting
            v.known = None
            head = f"{v.hz} = pick \x10"
            v.dead = False
        else:
            v = self.declare(t, lo=lo, hi=hi)
            if t.k == "float":
                v.lo, v.hi = -1e6, 1e6
            v.hz = v.py
            head = f"{v.hz}{': ' + t.name if typed else ''} {'' if typed else ':'}= pick \x10"
        parts = [Part(head, [f"{tmp} = \x10"], kids=[(e, 0)])]
        for i, ((hz, cond), q) in enumerate(zip(arms, vals)):
            hd = "(" + cond.replace("{p}", tmp) + ")" if cond else None
            parts.append(Part(hz + ": \x10", (), f"{'el' if i else ''}if {hd}:" if hd else "else:", [f"v_ = \x10"], None, sub=1, kids=[(q, -1)]))
        st = St(*parts)
        after = St(Part("", [f"{v.py}[0] = v_" if setting is not None else f"{v.py} = [v_]"]))
        if setting is None:
            self.add(v)
            st.spare = self.spare_let(v)
        st.why = "value"
        st.parts.append(after.parts[0])
        return st

    # ---- functions
    def begin(self, fn, max_cost):
        self.fn, self.max_cost = fn, max_cost
        self.scope, self.block_vars, self.loops, self.leases, self.touched = [], [], [], [], []
        self.mult, self.cost, self.nest, self.in_arm, self.no_moves, self.quiet = 1, 1, 0, 0, False, False
        self.lasting = self.tiny = False  # lasting: it changes something of its caller. tiny: no loops
        self.again = 0                    # so many calls of itself are allowed

    def small_function(self, i):
        """One that is copied into the functions that call it, or that calls itself."""
        r = self.r
        f = Fn(f"fn{i}")
        self.begin(f, 60)
        self.tiny = True
        f.ret = self.pick([INT, INT, INT, INT, U8, I32, U64, F64, BOOL, STR, tup(INT, INT), opt(INT), None])
        fan = self.pick([0, 0, 0, 1, 2, 2, 3]) if f.ret else 0
        types = []
        if fan:
            types.append((self.pick([INT, INT, INT, I32, U8]), "borrow", 0, self.pick([0, [5, 20, 50], [3, 6, 9], [2, 4, 5]][fan])))
        for _ in range(r.randrange(not fan, 4)):
            t = self.pick([INT, INT, INT, U8, I32, U64, F64, BOOL, STR, ls(INT), ls(U8), opt(INT), self.pick(self.recs), self.pick(self.kinds)])
            types.append((t, self.pick(["borrow", "borrow", "borrow", "mut", "own"]), *(nominal(t) if t.k == "int" else (-1e6, 1e6) if t.k == "float" else (None, None))))
        for t, mode, lo, hi in types:
            v = Var(self.name(t), "", t, mode, lo, hi)
            v.py = v.hz
            f.params.append((v, None))
            self.scope.append(v)
        self.lasting = any(v.mode == "mut" and not v.t.pod for v, _ in f.params)
        t = f.ret
        if t is not None and t.k == "int":
            f.lo, f.hi = nominal(t)
        elif t is not None and t.k == "float":
            f.lo, f.hi = -1e6, 1e6
        value = lambda d: self.result(d) or self.result(0)
        if fan:
            self.new_stmt()
            n = f.params[0][0]
            f.body.append(St(Part(f"if {n.hz} < {self.pick([1, 2])}: ret \x10", (), None, kids=[]), why=""))
            st = f.body[-1].parts[0]
            st.kids = [(value(1), -1)]
            st.pre = [f"if {n.py}[0] < {st.hz.split('< ')[1][0]}: return \x10"]
            self.again = fan
        f.body += self.statements(r.randrange(1, 4)) if t is None or self.chance(.4) else []
        if t is not None and not (f.body and f.body[-1].why == "end"):
            self.new_stmt()
            f.body.append(St(Part("ret \x10", ["return \x10"], kids=[(value(3), -1)]), why="end", spare=self.spare_ret()))
        f.cost = self.cost + 1
        if fan:
            deep = f.params[0][0].hi
            f.cost *= [0, deep, 1 << deep, 3 ** deep][fan]
        elif self.chance(.2):
            f.style = " inline"
        return f

    def function(self, i):
        if self.chance(.3):
            return self.small_function(i)
        r = self.r
        f = Fn(f"fn{i}")
        self.begin(f, 6000)
        t = None if self.chance(.12) else self.var_type()
        f.ret = t
        if t is not None and t.k == "int":
            f.lo, f.hi = nominal(t) if self.chance(.8) else (t.lo, t.hi)
        elif t is not None and t.k == "float":
            f.lo, f.hi = -1e6, 1e6
        for _ in range(r.randrange(0, 5)):
            p = self.var_type()
            mode = self.pick(["borrow", "borrow", "borrow", "mut", "own"])
            v = Var(self.name(p), "", p, mode)
            v.py = v.hz
            if p.k == "int":
                v.lo, v.hi = self.pick([nominal(p), nominal(p), (0, 9)])
            elif p.k == "float":
                v.lo, v.hi = -1e6, 1e6
            elif p.k == "list":
                v.ml = self.pick([0, 0, 3, 8])
            f.params.append((v, None))
            self.scope.append(v)
        self.lasting = any(v.mode == "mut" and not v.t.pod for v, _ in f.params)
        if f.params and self.chance(.2):  # default values, from the right
            for j in range(len(f.params) - 1, -1, -1):
                v = f.params[j][0]
                if v.mode == "mut" or v.t.k not in ("int", "bool", "str", "float") or not self.chance(.6):
                    break
                e = self.literal(v.t)
                if v.t.k == "int":
                    e = self.lit(v.t, min(max(e.known, v.lo), v.hi))
                f.params[j] = (v, e)
        if t is not None and self.chance(.12) and all(v.mode != "mut" for v, _ in f.params):
            f.style = "value"  # fun f(...) T = e
            self.new_stmt()
            e = self.result(4)
            if e is None:
                e = self.result(0)
            f.body = [St(Part("", ["return \x10"], kids=[(e, -1)]), spare=Part("", ["return \x10"], kids=[(self.spare(t, f.lo, f.hi), -1)]))]
        else:
            f.body = self.statements(r.choice([3, 5, 8, 12]))
            if not (f.body and f.body[-1].why == "end"):
                self.new_stmt()
                if self.chance(.8):
                    f.body += self.show_all()
                if t is not None:
                    self.new_stmt()
                    e = self.result(2)
                    if e is None:
                        e = self.result(0)
                    f.body.append(St(Part("ret \x10", ["return \x10"], kids=[(e, -1)]), why="end", spare=self.spare_ret()))
        f.style += " inline" if self.chance(.1) else ""
        f.cost = self.cost + 1
        return f

    def show_all(self):
        """Print what the variables hold."""
        res = []
        vs = [v for v in self.visible() if self.printable(v.t)]
        self.r.shuffle(vs)
        for k in range(0, min(len(vs), 8), 4):
            some = vs[k:k + 4]
            hz = " ".join("{" + slot(i) + "}" for i in range(len(some)))
            py = " + ' ' + ".join(f"text({slot(i)}, {self.ty(v.t)})" for i, v in enumerate(some))
            res.append(line(f'say "{hz}"', f"out_.append({py} + '\\n')", kids=[(self.whole(v), -9) for v in some]))
        for m in [v for v in self.visible() if v.t.k == "map"][:2]:
            self.shows.setdefault(m.t.name, (len(self.shows), m.t))
            n = self.shows[m.t.name][0]
            res.append(line(f"say show{n}({m.hz})", f"out_.append(show{n}([{m.py}[0]]) + '\\n')"))
        return res

    def test(self, i):
        f = self.fns[i]
        t = Fn(f"test{i}")
        self.begin(t, 20000)
        for _ in range(2):
            self.new_stmt()
            made_ = []
            for p, _ in f.params:
                if p.mode == "mut":
                    s = self.variable_for(p)
                    if s:
                        made_.append(s)
            self.new_stmt()
            e = self.call(f.ret, 2, lambda g: g is f)
            t.body += made_
            if e is None:
                continue
            if f.ret is None:
                t.body.append(line("\x10", "\x10", kids=[(e, -1)]))
            else:
                t.body.append(line("say \x10", f"out_.append(text(\x10, {self.ty(f.ret)}) + '\\n')", kids=[(e, -1)]))
            if self.scope:
                t.body += self.show_all()
        if not t.body:
            t.body = [line('say "nothing"', "out_.append('nothing\\n')")]
        return t


def aug(op, t, wrap=False):
    n = t.name
    py = {"/": f"div_{n}(c_[k_], v_, {LINE})", "%": f"rem(c_[k_], v_, {LINE}, {t.lo})", "<<": f"shl_{n}(c_[k_], v_, {LINE})", ">>": f"shr_{n}(c_[k_], v_, {LINE})"}.get(op)
    if py is None:
        py = f"c_[k_] {op} v_" if op in "&|^" else f"w_{n}(c_[k_] {op} v_)" if wrap else f"k_{n}(c_[k_] {op} v_, {LINE})"
    return [f"c_, k_ = {KEY}\x10", f"c_[k_] = {py}"]


# ---------------------------------------------------------------- writing it out
class Writer:
    def __init__(self):
        self.hz, self.py = [], []
        self.at = {}  # line: the innermost statement that can be left out

    def block(self, sts, d, pd, around=None):
        sts = [s for s in sts if s.off < 1 + (s.spare is not None)]
        for st in sts:
            for p in [st.spare] if st.off else st.parts:
                if not p.off:
                    self.part(p, d, pd, around if st.why == "step" else st)
        if not sts:
            self.hz.append("  " * d + "_ := 0")
            self.py.append(" " * pd + "pass")

    def part(self, p, d, pd, st):
        body = p.body and [s for s in p.body if s.off < 1 + (s.spare is not None)]
        hz, one = fill(p.hz, p.kids, False), None
        if p.hz:
            if body and p.inline and len(body) == 1 and not body[0].off and len(body[0].parts) == 1 and body[0].parts[0].body is body[0].parts[0].head is None:
                one = body[0].parts[0]
                hz += ": " + fill(one.hz, one.kids, False)
            self.hz.append("  " * (d + p.sub) + hz)
            self.at[len(self.hz)] = st
        n = f"{AT}{len(self.hz)}{AT}"

        def py(s, kids, more=0):
            self.py.append(" " * (pd + more) + fill(s, kids, True).replace(LINE, n).replace(TEXT, repr(hz)))
        for s in p.pre:
            py(s, p.kids)
        if p.head:
            py(p.head, p.kids)
            for s in p.inner:
                py(s, p.kids, 1)
            if one:
                for s in one.pre:
                    py(s, one.kids, 1)
            elif body is not None:
                self.block(body, d + p.sub + 1, pd + 1, st)

    def function(self, f):
        ps = []
        for v, value in f.params:
            ps.append(f"{'own ' * (v.mode == 'own')}{v.hz}{'!' * (v.mode == 'mut')}: {v.t.name}" + (f" = {out(value, False)}" if value else ""))
        head = f"{'inline ' * ('inline' in f.style)}fun {f.name}({', '.join(ps)})" + (f" {f.ret.name}" if f.ret else "")
        self.py.append(f"def {f.name}({', '.join(v.py for v, _ in f.params)}):")
        if "value" in f.style:
            st = f.body[0]
            p = st.spare if st.off else st.parts[0]
            self.hz.append(head + " = " + fill(chr(16), p.kids, False))
            self.py.append(" " + fill(p.pre[0], p.kids, True).replace(LINE, f"{AT}{len(self.hz)}{AT}"))
            self.at[len(self.hz)] = st
        else:
            self.hz.append(head)
            self.block(f.body, 1, 1)


def source(g, only=None, skip=()):
    """The huz text and the Python text of a program, or of some of its tests with what they need. The tests in skip do not run."""
    w = Writer()
    tests = range(g.count) if only is None else only
    for f in g.fns if only is None else needed(g, [g.tests[i] for i in only]):
        w.function(f)
    for i in tests:
        w.function(g.tests[i])
    hz, py = [], w.py
    used = "\n".join(w.hz)
    for i, t in g.helpers.values():
        if only is None or f"some_{i}(" in used:
            ps = t.parts if t.k == "tup" else [t.el]
            hz.append(f"fun some_{i}({', '.join('own ' * (not p.pod) + f'v{j}: {p.name}' for j, p in enumerate(ps))}) {t.name} = " + (f"({', '.join(f'v{j}' for j in range(len(ps)))})" if t.k == "tup" else "v0"))
    for i, t in g.shows.values():
        if only is None or f"show{i}(" in used:
            hz += [f"fun show{i}(m: {t.name}) str", "  ks := m.keys()", "  ks.sort()", '  out := ""', '  for k in ks: out += "{k}={must(m[k])};"', "  ret out"]
            py += [f"def show{i}(m):", f" return ''.join(text(k, {g.ty(t.key)}) + '=' + text(m[0][k], {g.ty(t.el)}) + ';' for k in sorted(m[0]))"]
    for n, body in LIB.items():
        if only is None or n + "(" in used:
            hz += body
    types, used = [], used + "\n".join(hz)
    for t in sorted(g.recs + g.tables + g.kinds, key=lambda t: -int(t.name[-1]) * 2 + (t.k == "rec")):  # a type only holds earlier ones
        if only is None or re.search(rf"\b{t.name}\b" + (f"|\\bC{t.name[-1]}[a-g]\\b" if t.k == "kind" else ""), used):
            one = decl(t)
            types.append(one)
            used += "\n".join(one)
    consts = [f"const {n}: {t.name} = {e.hz}" for n, t, e in g.consts if only is None or re.search(rf"\b{n}\b", used)]
    hz = consts + [x for one in reversed(types) for x in one] + hz
    end = ["fun run(i: int)", "  pick i"] + [f"    {i}: test{i}()" for i in tests if i not in skip] + ['    _: say "no such test"', "first := 0",
           "if args().len > 0: first = args()[0].to_int() or 0", f"for i in first..{tests[-1] + 1}", f'  say "{MARK}{{i}}"', "  run(i)"]
    if only is not None:
        end = [x for i in only for x in (f'say "{MARK}{i}"', f"test{i}()")]
    end.append(f'say "{MARK}{END}"')
    # The lines in the Python text count from the first function; now the declarations come before them.
    for i, x in enumerate(py):
        if AT in x:
            py[i] = re.sub(f"{AT}(\\d+){AT}", lambda m: str(int(m[1]) + len(hz)), x)
    return "\n".join(hz + w.hz + end) + "\n", "\n".join(py) + "\n", {n + len(hz): st for n, st in w.at.items()}


def decl(t):
    if t.k == "kind":
        return [f"kind {t.name}"] + [f"  {n}" + (f"({', '.join(p.name for p in ps)})" if ps else "") for n, ps in t.cases]
    if len(t.parts) % 2:
        return [f"rec {t.name}({', '.join(f'{n}: {p.name}' for n, p in zip(t.names, t.parts))})"]
    return [f"rec {t.name}"] + [f"  {n}: {p.name}" for n, p in zip(t.names, t.parts)]


def needed(g, todo):
    names, todo = set(), list(todo)
    while todo:
        w = Writer()
        w.function(todo.pop())
        for m in re.findall(r"\bfn(\d+)\(", "\n".join(w.py)):
            if int(m) not in names:
                names.add(int(m))
                todo.append(g.fns[int(m)])
    return [g.fns[i] for i in sorted(names)]


class Usage(ctypes.Structure):  # struct rusage_info_v0
    _fields_ = [("uuid", ctypes.c_uint8 * 16)] + [(n, ctypes.c_uint64) for n in "user system idle wakes pageins wired resident footprint start exit".split()]


def footprint(pid):  # bytes of memory in use, swapped ones too
    u = Usage()
    try:
        return u.footprint if ctypes.CDLL("/usr/lib/libproc.dylib").proc_pid_rusage(pid, 0, ctypes.byref(u)) == 0 else 0
    except OSError:
        return 0


class TooSlow(Exception):
    pass


def expect(g, py, tests, seconds=2):
    """Run the model: for each test (text it prints, error that stops it or None). None: it takes too long or too much memory."""
    m = dict(g.model)
    exec(compile(py, "model", "exec"), m)
    end = 0

    def look(*_):
        if time.time() > end or footprint(os.getpid()) > 3 << 30:
            raise TooSlow
    signal.signal(signal.SIGALRM, look)
    signal.setitimer(signal.ITIMER_REAL, .05, .05)
    res = {}
    try:
        for i in tests:
            m["out_"] = o = []
            end, stop = time.time() + seconds, None
            try:
                m[f"test{i}"]()
            except Stop as e:
                stop = (e.text, e.line)
            except TooSlow:
                res[i] = None
                continue
            res[i] = ("".join(o), stop)
    finally:
        signal.setitimer(signal.ITIMER_REAL, 0)
    return res


if __name__ == "__main__":
    import sys
    g = Gen(int(sys.argv[1]), int(sys.argv[2]))
    print(source(g)[1 if "--model" in sys.argv else 0], end="")
