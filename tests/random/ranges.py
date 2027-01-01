"""Random programs with computed indexes and counters, for run.py --only ranges.

src/ranges.c proves that checks can never fail and removes them. What it reasons about is written down here
as small pieces of correct code: a binary search, two pointers, a heap, a ring, a sliding window, ... Some of
their numbers, operators, names and types are then changed at random, so that most programs lie next to
something that can be proved, and many of them go wrong in some round. Between the pieces and in them are
statements that are random altogether.
"""
import re

from gen import *

NEGATIVE = "negative length"
OPS = {"*": 10, "*%": 10, "/": 10, "%": 10, "+": 9, "-": 9, "+%": 9, "-%": 9, "<<": 8, ">>": 8, "&": 7, "^": 6, "|": 5}
TOKEN = re.compile(r"\s*(\d+|[A-Za-z_]\w*%(?=\()|[A-Za-z_]\w*|\+%|-%|\*%|<<|>>|<=|>=|==|!=|\.\.=?|:=|[-+*/%&|^~<>()\[\],.])")


class X:
    """An expression: kind, operator or name or number, parts, type."""
    __slots__ = ("k", "v", "a", "t")

    def __init__(self, k, v=None, a=(), t=None):
        self.k, self.v, self.a, self.t = k, v, list(a), t

    def copy(self):
        return X(self.k, self.v, [x.copy() for x in self.a], self.t)


def untyped(x):
    """Only numbers: nothing in it says which type they have, so huz takes int."""
    if x.k == "bin" and x.v in ("<<", ">>"):  # the count has a type of its own
        return untyped(x.a[0])
    if x.k == "if":  # so does the condition
        return untyped(x.a[1]) and untyped(x.a[2])
    return x.k == "num" or x.k != "conv" and bool(x.a) and all(isinstance(y, X) and untyped(y) for y in x.a)


def plain(x):
    """Arithmetic on numbers alone: the compiler does it without the limits of the type, only the result has to fit."""
    return x.k == "num" or (x.k == "neg" or x.k == "bin" and x.v in ("+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>")) and all(map(plain, x.a))


OPEN = int_type("open", 64, True)


def as_int(x):
    """The same with that type, if it has none; for an index, a conversion or a comparison."""
    if not untyped(x):
        return x
    return X(x.k, x.v, [as_int(y) for y in x.a], OPEN)


def in_int(v, line):  # huz computes with constants exactly, and what is too large for int is a u64: not modelled
    if not INT.lo <= v <= INT.hi:
        raise TooSlow
    return v


OPEN_MODEL = {"k_open": in_int, "w_open": lambda v: in_int(v, 0), "shl_open": lambda a, b, line: in_int(a << b if 0 <= b < 64 else 1 << 64, line)}


class S:
    """A statement: kind, name or operator, expressions, blocks."""
    __slots__ = ("k", "v", "e", "b", "t")

    def __init__(self, k, v=None, e=(), b=(), t=None):
        self.k, self.v, self.e, self.b, self.t = k, v, list(e), list(b), t


# ---------------------------------------------------------------- the pieces
# xs: a list to read, ys: one that may change, n: a small size, k: a number of type T, x: an element. {a // b}: one of them.
# <> swaps two elements. T: the type of indexes, E: the type of the elements. A name with ! after it is new and stays.
PIECES = ["""
lo: T = 0
hi: T = T(xs.len)
while lo < hi
  mid := {lo + (hi - lo) / 2 // (lo + hi) / 2 // lo + (hi - lo >> 1) // lo + hi >> 1 // half_(lo, hi)}
  if xs[mid] < x: lo = mid + 1
  else: hi = mid
total += int(lo)
""", """
lo := 0
hi := xs.len - 1
found! := -1
while lo <= hi
  mid := {lo + (hi - lo) / 2 // (lo + hi) / 2 // (lo + hi) >> 1}
  if xs[mid] == x
    found = mid
    break
  if xs[mid] < x: lo = mid + 1
  else: hi = mid - 1
""", """
i := 0
j := ys.len - 1
while i < j
  ys[i] <> ys[j]
  i += 1
  j -= 1
""", """
if ys.len == 0: ret 0
i: T = 0
j: T = T(ys.len - 1)
while i < j
  if ys[i] > ys[j]: ys[i] <> ys[j]
  {i += 1 // j -= 1}
""", """
i := 0
j := xs.len - 1
while i < j
  d := int(xs[i]) - int(xs[j])
  if d == 0: break
  if d < 0: i += 1
  else: j -= 1
total += i * 100 + j
""", """
i: T = k
while true
  c := {2 * i + 1 // i * 2 + 1 // (i << 1) + 1 // (i << 1) | 1}
  if c >= T(ys.len): break
  if c + 1 < T(ys.len) and ys[c + 1] > ys[c]: c += 1
  if ys[i] >= ys[c]: break
  ys[i] <> ys[c]
  i = c
""", """
i := ys.len - 1
while i > 0
  p := {(i - 1) / 2 // (i - 1) >> 1}
  if ys[p] >= ys[i]: break
  ys[i] <> ys[p]
  i = p
""", """
ys.push(x)
i := ys.len - 1
while i > 0 and ys[(i - 1) / 2] > ys[i]
  ys[i] <> ys[(i - 1) / 2]
  i = (i - 1) / 2
""", """
last := ys.len - 1
if last >= 0
  ys[0] <> ys[last]
  ys.truncate(last)
  i := 0
  while 2 * i + 1 < ys.len
    c := 2 * i + 1
    if c + 1 < ys.len and ys[c + 1] < ys[c]: c += 1
    if ys[c] >= ys[i]: break
    ys[c] <> ys[i]
    i = c
""", """
for i in rev 0..ys.len / 2
  j := i
  while 2 * j + 1 < ys.len
    c := 2 * j + 1
    if c + 1 < ys.len and ys[c] < ys[c + 1]: c += 1
    if ys[j] >= ys[c]: break
    ys[j] <> ys[c]
    j = c
""", """
buf! := [0: 8]
head: T = 0
count: T = 0
for v in xs
  buf[(head + count) {% 8 // & 7}] = int(v)
  if count < 8: count += 1
  else: head = (head + 1) {% 8 // & 7}
for i in 0..count: total +%= buf[(head + i) % 8] *% 3
""", """
size := {max(n, 1) // 8 // 5}
ring! := [0: size]
at := 0
for i in 0..20
  ring[at] += i
  at += 1
  if at == size: at = 0
""", """
if n == 0 or n > ys.len: ret 1
at := 0
for i in 0..30
  at = (at + 3) % n
  ys[at] = ys[n - 1 - at]
""", """
l := 0
sum := 0
best! := 0
for r in 0..xs.len
  sum += int(xs[r])
  while sum > 20 and l <= r
    sum -= int(xs[l])
    l += 1
  best = max(best, r - l + 1)
""", """
i := 0
j := ys.len - 1
if j >= 0
  p := ys[ys.len / 2]
  while i <= j
    while ys[i] < p: i += 1
    while ys[j] > p: j -= 1
    if i <= j
      ys[i] <> ys[j]
      i += 1
      j -= 1
total += i - j
""", """
if ys.len > 1
  p := ys[ys.len - 1]
  s := 0
  for i in 0..ys.len - 1
    if ys[i] < p
      ys[i] <> ys[s]
      s += 1
  ys[s] <> ys[ys.len - 1]
""", """
for i in 1..ys.len
  v := ys[i]
  j := i
  while j > 0 and ys[j - 1] > v
    ys[j] = ys[j - 1]
    j -= 1
  ys[j] = v
""", """
gap := ys.len / 2
while gap > 0
  for i in gap..ys.len
    v := ys[i]
    j := i
    while j >= gap and ys[j - gap] > v
      ys[j] = ys[j - gap]
      j -= gap
    ys[j] = v
  gap /= 2
""", """
for i in 0..ys.len
  m := i
  for j in i + 1..ys.len
    if ys[j] < ys[m]: m = j
  if m != i: ys[i] <> ys[m]
""", """
out!: [E] = []
i, j: T = 0
while i < T(xs.len) and j < T(ys.len)
  if xs[i] <= ys[j]
    out.push(xs[i])
    i += 1
  else
    out.push(ys[j])
    j += 1
while i < T(xs.len)
  out.push(xs[i])
  i += 1
while j < T(ys.len)
  out.push(ys[j])
  j += 1
total +%= out.len
""", """
st! := [0]
while st.len > 0
  t := st[st.len - 1]
  st.truncate(st.len - 1)
  if t < xs.len
    total +%= int(xs[t])
    st.push(2 * t + 1)
    st.push(2 * t + 2)
""", """
st! := [0]
while st.len > 0
  t := st.pop() or 0
  if t < n
    if st.len > 0: st[st.len - 1] = t + 1
    st.push(t * 2 + 1)
""", """
i: T = T(xs.len)
while i > 0
  i -= 1
  total +%= int(xs[i])
""", """
i: T = T(xs.len)
while {i != 0 // i > 0}
  total = total +% int(xs[i - 1])
  i -= {1 // 2}
""", """
for i in 0..xs.len
  for j in {i + 1..xs.len // 0..i // i..xs.len // i..=xs.len - 1}
    if xs[i] == xs[j]: total += i * j
""", """
w := {n // 4 // max(n, 1)}
h := {5 // n + 1}
grid! := [0: w * h]
for y in 0..h
  for z in 0..w: grid[y * w + z] = y - z
for y in 1..h - 1
  for z in 1..w - 1
    total +%= grid[y * w + z - 1] + grid[(y + 1) * w + z] - grid[y * w - w + z]
""", """
i := 0
while i < s.len
  while i < s.len and s[i] == ' ': i += 1
  a := i
  while i < s.len and s[i] != ' ': i += 1
  if a < i
    w := s[a..i]
    total +%= w.len * 7 + int(w[w.len - 1])
""", """
i := 0
v: u64 = 0
while i < s.len and s[i] in '0'..='9'
  v = v *% 10 +% u64(s[i] - '0')
  i += 1
total +%= int%(v)
""", """
m: u64 = u64%(n *% 2654435769)
while m != 0
  b := ctz(m)
  total += b
  m &= m - 1
""", """
ps! := [0: n + 1]
for i in 0..n: ps[i + 1] = ps[i] + i % 3
for i in 0..n
  for j in i..n: total +%= ps[j + 1] - ps[i]
""", """
prime! := [true: n]
i := 2
while i * i < n
  if prime[i]
    j := i * i
    while j < n
      prime[j] = false
      j += i
  i += 1
for p in 2..n
  if prime[p]: total += p
""", """
tab! := [0: 16]
for v in xs
  h: T = T(u64%(int(v) *% 40503) {& 15 // % 16})
  left := 16
  while tab[h] != 0 and tab[h] != int(v) and left > 0
    h = (h + 1) & 15
    left -= 1
  tab[h] = int(v)
""", """
digits! := [0: 10]
v := abs(n) *% 7919
while v > 0
  digits[v % 10] += 1
  v /= 10
""", """
a := abs(n) + 12
b := {18 // xs.len + 1}
while b != 0
  a, b = b, a % b
total += a
""", """
counts! := [0: 32]
for v in xs: counts[{int(v) & 31 // abs(int(v) % 32) // int(v) & 15}] += 1
at := 0
for c in 0..32
  for _ in 0..counts[c]
    if at < ys.len: ys[at] = E%(c)
    at += 1
""", """
i := 0
while i < xs.len
  j := i + 1
  while j < xs.len and xs[j] == xs[i]: j += 1
  total += (j - i) * i
  i = j
""", """
r := {abs(n) // 3}
m := ys.len
if m > 0
  for i in 0..m: total +%= int(ys[(i + r) % m]) *% (i + 1)
""", """
best! := [0: n + 1]
for v in xs
  c := abs(int(v) % 9) + 1
  for w in rev c..=n: best[w] = max(best[w], best[w - c] + c * 2)
""", """
up! := [i for i in 0..n]
for i in 1..n: up[i] = {i / 2 // i - 1 // i & (i - 1) // max(i - 3, 0)}
for i in 0..n
  r := i
  while up[r] != r: r = up[r]
  total += r
""", """
cur! := [0: n + 2]
next! := [0: n + 2]
if n >= 0: cur[(n + 2) / 2] = 1
for _ in 0..6
  for i in 1..cur.len - 1: next[i] = cur[i - 1] ^ cur[i + 1]
  cur <> next
""", """
last: T = T(xs.len) {- 1 // -% 1}
i: T = 0
while i < last
  if xs[i] <= xs[i + 1]: total += 1
  i += 1
""", """
i := {min(max(n, 0), xs.len - 1) // max(min(n, xs.len - 1), 0)}
if xs.len > 0: total +%= int(xs[i])
total += i
""", """
d := {2 // n % 3 // 1}
for i in rev d..ys.len: ys[i] = ys[i - d]
for i in 0..min(d, ys.len): ys[i] = x
""", """
h: u32 = 2166136261
for i in 0..xs.len
  h = (h ^ u32%(xs[i])) *% 16777619
  h = h << 5 | h >> 27
total +%= int(h % 1000)
if ys.len > 0: ys[h % u32(ys.len)] = x
""", """
v := u64%(n *% 1234567)
shift: u64 = 0
back: u64 = 0
bytes!: [u8] = []
while v >= 128
  bytes.push(u8(v & 127 | 128))
  v >>= 7
bytes.push(u8(v))
for b in bytes
  back |= u64(b & 127) << shift
  shift += 7
total +%= int%(back)
""", """
i := 0
while i < ys.len
  if int(ys[i]) % 2 == 0
    ys[i] = ys[ys.len - 1]
    ys.truncate(ys.len - 1)
  else: i += 1
""", """
i: T = T(ys.len)
while true
  if i == 0: break
  i -= 1
  if ys[i] == x: break
total += int(i)
""", """
fail! := [0: xs.len]
q := 0
for i in 1..xs.len
  while q > 0 and xs[i] != xs[q]: q = fail[q - 1]
  if xs[i] == xs[q]: q += 1
  fail[i] = q
total += q
""", """
c: {u8 // i8} = {0 // 120}
rounds := 0
while true
  rounds += 1
  if c == {255 // 127 // 9}: break
  c += 1
total += rounds
""", """
a := {k // T(3)}
b := {k // T(250 % 128)}
total +%= int%({(a & b) + ((a ^ b) >> 1) // if a > b then a - b else b - a // max(a, b) - min(a, b) // a / 2 + b / 2 + (a & b & 1)})
""", """
q := n / {7 // max(xs.len, 1)}
r := n - q * {7 // max(xs.len, 1)}
if r >= 0 and r < xs.len: total +%= int(xs[r])
total += q
""", """
r := u64(abs(n)) & 63
v := {0x9e3779b97f4a7c15 // u64(1) << r}
v = v << r | v >> (64 - r & 63)
total +%= int%(v)
""", """
i := 0
for v in xs
  if v > x
    if i < ys.len
      ys[i] = v
      i += 1
total += i
""", """
a := {n / 3 // xs.len / 2 // max(n, 0)}
b := {min(a + 4, xs.len) // xs.len - a // xs.len}
p := xs[a..b]
for i in 0..p.len: total +%= int(p[i]) *% (a + i)
if p.len > 0: total +%= int(p[p.len - 1])
""", """
i := 0
while i + 3 < xs.len
  p := xs[i..i + 4]
  total +%= int(p[0]) + int(p[3])
  i += {4 // 2}
""", """
seen := 0
found! := false
for i in 0..xs.len
  for j in 0..ys.len
    if xs[i] == ys[j]
      found = true
      break
    seen += 1
  if found: break
total += seen
""", """
i, j: T = 0
while i < T(xs.len)
  if xs[i] > x
    j = i
    i += 2
    continue
  i += 1
if xs.len > 0: total +%= int(xs[j])
""", """
v := k
steps! := 0
while v > 1
  v = if v & 1 == 0 then v / 2 else v / 3 + 1
  steps += 1
""", """
lo: T = 0
hi: T = k
if hi > 100: hi = 100
while lo + 1 < hi
  m := (lo + hi) / 2
  if m * m <= {50 // 90}: lo = m
  else: hi = m
total += int(lo) * 10 + int(hi)
""", """
out!: [u8] = []
v := abs(n) *% 31
while true
  out.push(u8('0' + u8(v % 10)))
  v /= 10
  if v == 0: break
i := 0
j := out.len
while i < j
  j -= 1
  out[i] <> out[j]
  i += 1
""", """
a: i32 = i32(n) * 1000
b: i16 = i16(a % 30000)
c: u16 = u16(b & 0x7fff)
d: i8 = i8%(b)
total += int(a) + int(b) + int(c) + int(d)
if int(c) % 100 < xs.len: total +%= int(xs[c % 100])
"""]


class Parser:
    def __init__(self, text, types):
        self.ts, self.i, self.types = TOKEN.findall(text), 0, types
        assert "".join(self.ts) == re.sub(r"\s", "", re.sub(r"'(.)'", lambda m: str(ord(m[1])), text)) or True

    def see(self, *ops):
        if self.i < len(self.ts) and self.ts[self.i] in ops:
            self.i += 1
            return self.ts[self.i - 1]
        return None

    def need(self, op):
        assert self.see(op), (op, self.ts, self.i)

    def expr(self):
        if self.see("if"):
            c = self.logic(0)
            self.need("then")
            a = self.expr()
            self.need("else")
            return X("if", None, [c, a, self.expr()])
        return self.logic(0)

    def logic(self, p):
        if p == 2:
            return X("not", None, [self.logic(2)]) if self.see("not") else self.compare()
        a = self.logic(p + 1)
        while self.see(("or", "and")[p]):
            a = X(("or", "and")[p], None, [a, self.logic(p + 1)])
        return a

    def compare(self):
        a = self.arith(5)
        if op := self.see("==", "!=", "<", "<=", ">", ">="):
            return X("cmp", op, [a, self.arith(5)])
        if self.see("in"):
            b = self.arith(5)
            op = self.see("..", "..=")
            return X("in", op == "..=", [a, b, self.arith(5)])
        return a

    def arith(self, p):
        if p == 11:
            return self.unary()
        a = self.arith(p + 1)
        while self.i < len(self.ts) and OPS.get(self.ts[self.i]) == p:
            self.i += 1
            op = self.ts[self.i - 1]
            a = X("bin", op, [a, self.arith(p + 1)])
        return a

    def unary(self):
        if self.see("-"):
            a = self.unary()
            if a.k == "num":
                a.v = -a.v
                return a
            return X("neg", None, [a])
        if self.see("~"):
            return X("inv", None, [self.unary()])
        t = self.ts[self.i]
        self.i += 1
        if t == "(":
            a = self.expr()
            self.need(")")
        elif t.isdigit():
            a = X("num", int(t))
        elif t in ("true", "false"):
            a = X("bool", t == "true")
        elif self.see("("):
            ps = [self.expr()]
            while self.see(","):
                ps.append(self.expr())
            self.need(")")
            name = t.rstrip("%")
            a = X("conv", (self.types[name], t[-1] == "%"), ps) if name in self.types else X("fn", t, ps)
        else:
            a = X("var", t)
        while True:
            if self.see("["):
                i = self.expr()
                if self.see(".."):
                    a = X("part", None, [a, i, self.expr()])
                else:
                    a = X("at", None, [a, i])
                self.need("]")
            elif self.see("."):
                f = self.ts[self.i]
                self.i += 1
                if f == "len":
                    a = X("len", None, [a])
                else:
                    self.need("(")
                    ps = [] if self.see(")") else [self.expr()]
                    if ps:
                        self.need(")")
                    a = X("do", f, [a] + ps)
            else:
                return a


def parse(text, types):
    """Lines with their depth, then statements."""
    rows = [(len(l) - len(l.lstrip()), l.strip()) for l in text.strip("\n").split("\n")]

    def block(i, d):
        body = []
        while i < len(rows) and rows[i][0] == d:
            i = one(i, d, body)
        assert i == len(rows) or rows[i][0] < d, rows[i]
        return body, i

    def inner(i, d, rest):  # behind the colon, or the lines below
        if rest:
            body = []
            simple(rest, body)
            return body, i + 1
        return block(i + 1, rows[i + 1][0])

    def split(s):  # "head: rest", but not a type
        m = re.match(r"^((?:if|elif|while|for)\b.*?|else)(?::\s+(.*))?$", s)
        return m[1], m[2]

    def one(i, d, body):
        s = rows[i][1]
        word = s.split(" ")[0].rstrip(":")
        if word in ("if", "elif", "else"):
            head, rest = split(s)
            b, i = inner(i, d, rest)
            c = [] if word == "else" else [Parser(head[len(word):], types).expr()]
            if word == "if":
                body.append(S("if", None, c, [b]))
            else:
                last = body[-1]
                last.e += c
                last.b.append(b)
            return i
        if word == "while":
            head, rest = split(s)
            b, i = inner(i, d, rest)
            body.append(S("while", None, [Parser(head[5:], types).expr()], [b]))
            return i
        if word == "for":
            head, rest = split(s)
            b, i = inner(i, d, rest)
            m = re.match(r"for (\w+) in (.*)$", head)
            if ".." not in m[2]:
                body.append(S("each", m[1], [X("var", m[2])], [b]))
                return i
            rev = m[2].startswith("rev ")
            p = Parser(m[2][4 * rev:], types)
            lo = p.arith(5)
            incl = p.see("..", "..=") == "..="
            body.append(S("for", m[1], [lo, p.arith(5)], [b], (rev, incl, 1)))
            return i
        simple(s, body)
        return i + 1

    def simple(s, body):
        if s in ("break", "continue"):
            body.append(S(s))
        elif s.startswith("ret "):
            body.append(S("ret", None, [Parser(s[4:], types).expr()]))
        elif s.startswith("if "):
            m = re.match(r"^if (.*?): (.*)$", s)
            b = []
            simple(m[2], b)
            body.append(S("if", None, [Parser(m[1], types).expr()], [b]))
        elif " <> " in s:
            a, b = s.split(" <> ")
            body.append(S("swap", None, [Parser(a, types).expr(), Parser(b, types).expr()]))
        elif m := re.match(r"^(\w+)!?: (\S+) = (.*)$", s):
            body.append(S("let", m[1], [Parser(m[3], types).expr() if m[3] != "[]" else X("empty")], t=types.get(m[2]) or ls(types[m[2][1:-1]])))
        elif m := re.match(r"^(\w+), (\w+): (\S+) = (.*)$", s):
            for n in (m[1], m[2]):
                body.append(S("let", n, [Parser(m[4], types).expr()], t=types[m[3]]))
        elif m := re.match(r"^(\w+)(!?) := \[(.*): (.*)\]$", s):
            body.append(S("list", m[1], [Parser(m[3], types).expr(), Parser(m[4], types).expr()], t=bool(m[2])))
        elif m := re.match(r"^(\w+)(!?) := \[i for i in 0\.\.(.*)\]$", s):
            body.append(S("upto", m[1], [Parser(m[3], types).expr()], t=bool(m[2])))
        elif m := re.match(r"^(\w+)(!?) := \[(\w+)\]$", s):
            body.append(S("single", m[1], [Parser(m[3], types).expr()], t=bool(m[2])))
        elif m := re.match(r"^(\w+)(!?) := (.*)$", s):
            body.append(S("let", m[1], [Parser(m[3], types).expr()]))
        elif m := re.match(r"^(\w+), (\w+) = (.*), (.*)$", s):
            body.append(S("both", (m[1], m[2]), [Parser(m[3], types).expr(), Parser(m[4], types).expr()]))
        elif m := re.match(r"^(.*?) (\+%|-%|\*%|<<|>>|[-+*/%&|^]?)= (.*)$", s):
            body.append(S("set", m[2], [Parser(m[1], types).expr(), Parser(m[3], types).expr()]))
        else:
            body.append(S("do", None, [Parser(s, types).expr()]))
    body, i = block(0, 0)
    assert i == len(rows)
    return body


# ---------------------------------------------------------------- the generator
class Ranges(Gen):
    per = 3        # so many tests for each function
    seconds = .3   # for each test in the model

    def __init__(self, seed, count):
        super().__init__(seed, count)
        self.consts = []
        self.model.update({**int_ops('open', 64, True), **OPEN_MODEL})
        self.model.update(sized=sized, upto=upto, shorten=shorten, half_=lambda a, b, line: a + div2(b - a))

    def make_types(self):
        self.recs, self.kinds, self.tables, self.tid = [], [], [], {}

    # ---- types
    def natural(self, x):
        """The type of an expression, None if it is made of numbers alone."""
        k = x.k
        if k == "num":
            return None
        if k == "var":
            return self.env[x.v]
        if k in ("cmp", "and", "not", "in", "bool"):
            return BOOL
        if k == "or":
            return INT if x.a[0].k == "do" else BOOL
        if k == "len":
            return INT
        if k == "at":
            t = self.natural(x.a[0])
            return U8 if t is STR else t.el
        if k == "part":
            return self.natural(x.a[0])
        if k == "conv":
            return x.v[0]
        if k == "fn" and x.v in ("popcount", "clz", "ctz"):
            return INT
        for y in x.a[1:] if k == "if" else x.a:
            t = self.natural(y)
            if t:
                return t
        return None

    def settle(self, x, want=None):
        """Give every part its type. What does not fit is converted."""
        k = x.k
        t = self.natural(x) or want or INT
        if k == "conv" and self.natural(x.a[0]) is t and not x.v[1]:  # already is one
            self.become(x, x.a[0])
            self.settle(x, t)
            return
        x.t = t
        if k == "num":
            x.t = t = t if t.k == "int" else INT
            x.v = min(max(x.v, t.lo), t.hi)
        elif k in ("bin", "neg", "inv", "cmp", "in") or k == "fn" and x.v not in ("popcount", "clz", "ctz"):
            types = [s for s in map(self.natural, x.a) if s]
            u = self.pick(types) if types and k in ("cmp", "in") else t if k not in ("cmp", "in") else INT
            for i, y in enumerate(x.a):
                x.a[i] = self.turned(y, u)
        elif k == "at":
            self.settle(x.a[0])
            self.settle(x.a[1])
        elif k == "part":
            self.settle(x.a[0])
            x.a[1:] = [self.turned(y, INT) for y in x.a[1:]]
        elif k == "if":
            self.settle(x.a[0])
            x.a[1:] = [self.turned(y, t) for y in x.a[1:]]
        elif k == "do":
            self.settle(x.a[0])
            el = self.natural(x.a[0]).el
            x.a[1:] = [self.turned(y, INT if x.v != "push" else el) for y in x.a[1:]]
            x.t = el
        else:
            for y in x.a:
                self.settle(y)

    def turned(self, x, t):
        s = self.natural(x)
        self.settle(x, t)
        return x if s is None or x.t is t else X("conv", (t, False), [x], t)

    @staticmethod
    def become(x, y):
        x.k, x.v, x.a, x.t = y.k, y.v, y.a, y.t

    def settle_body(self, body):
        for s in body:
            k, e = s.k, s.e
            if k == "let":
                t = s.t or self.natural(e[0]) or INT
                if s.t is None and t is INT and self.chance(self.wild * .5):  # a counter of another type
                    t = self.pick([I32, I32, U64, U64, U8, U32, I8, U16, I16])
                s.t = self.env[s.v] = t
                if e[0].k != "empty":
                    e[0] = self.turned(e[0], t)
            elif k == "list":
                self.settle(e[0])
                e[1] = self.turned(e[1], INT)
                self.env[s.v] = ls(e[0].t)
            elif k == "upto":
                e[0] = self.turned(e[0], INT)
                self.env[s.v] = ls(INT)
            elif k == "single":
                e[0] = self.turned(e[0], INT)
                self.env[s.v] = ls(INT)
            elif k == "set":
                self.settle(e[0])
                e[1] = self.turned(e[1], e[0].t)
            elif k == "both":
                s.e = [self.turned(y, self.env[n]) for y, n in zip(e, s.v)]
            elif k == "ret":
                e[0] = self.turned(e[0], INT)
            elif k == "for":
                t = self.natural(e[0]) or self.natural(e[1]) or INT
                s.e = [self.turned(y, t) for y in e]
                self.env[s.v] = t
            elif k == "each":
                self.settle(e[0])
                self.env[s.v] = e[0].t.el
            else:
                for y in e:
                    self.settle(y)
            for b in s.b:
                self.settle_body(b)

    # ---- random parts. self.now: the names that are visible
    def names(self, t):
        return [n for n in self.now if self.env[n] is t]

    def num_(self, t):
        c = self.r.random()
        if c < .07:
            v = self.pick([t.hi, t.hi, t.hi - 1, t.lo, t.lo + 1, 127, 128, 255, 256, 32767, 65535, (1 << 31) - 1, 1 << 31, (1 << 32) - 1, 1 << 32, 1 << 47, 1 << 62])
        else:
            v = self.pick([0, 0, 1, 1, 1, 1, 2, 2, 2, 3, 3, 4, 5, 7, 8, 9, 10, 15, 16, 31, 63])
            if t.signed and c > .85:
                v = -v
        return X("num", min(max(v, t.lo), t.hi), t=t)

    def var_(self, t):
        ns = self.names(t)
        if ns and self.chance(.85):
            return X("var", self.pick(ns), t=t)
        us = [n for n in self.now if self.env[n].k == "int" and self.env[n] is not t]
        if us and self.chance(.8):
            u = self.pick(us)
            return X("conv", (t, self.chance(.25)), [X("var", u, t=self.env[u])], t)
        return X("var", self.pick(ns), t=t) if ns else self.num_(t)

    def rnd(self, t, d):
        """A number of type t."""
        if d <= 0:
            return self.var_(t) if self.chance(.7) else self.num_(t)
        r = lambda: self.rnd(t, d - 1)
        b = lambda op, x, y: X("bin", op, [x, y], t)
        c = lambda *v: X("num", self.pick(v), t=t)

        def half():
            x, y = self.var_(t), self.var_(t)
            return self.choose([
                (3, lambda: b("/", b("+", x, y), c(2))), (3, lambda: b("+", x, b("/", b("-", y, x.copy()), c(2)))), (2, lambda: b("+", x, b(">>", b("-", y, x.copy()), c(1)))),
                (2, lambda: b("/", b("-", x, c(1)), c(2))), (2, lambda: b("/", x, c(2, 2, 3, 4))), (2, lambda: b(">>", x, c(1, 1, 2, 3)))])

        def length():
            ns = [n for n in self.now if self.env[n].k in ("list", "str")]
            if not ns:
                return None
            e = X("len", None, [X("var", self.pick(ns), t=None)], INT)
            e.a[0].t = self.env[e.a[0].v]
            if t is not INT:
                e = X("conv", (t, False), [e], t)
            return self.choose([(3, lambda: e), (4, lambda: b("-", e, c(1))), (1, lambda: b("/", e, c(2))), (2, lambda: b("-", e, self.var_(t))), (1, lambda: b("+", e, c(1)))])

        def element():
            ns = [n for n in self.now if self.env[n].k == "list" and self.env[n].el.k == "int"]
            if not ns:
                return None
            n = self.pick(ns)
            e = X("at", None, [X("var", n, t=self.env[n]), self.rnd(self.pick([INT, INT, U64, t]), d - 1)], self.env[n].el)
            return e if e.t is t else X("conv", (t, self.chance(.3)), [e], t)

        def there_and_back():
            u = self.pick([s for s in INTS if s is not t])
            return X("conv", (t, self.chance(.2)), [X("conv", (u, self.chance(.5)), [r()], u)], t)

        def rem():
            y = self.choose([(3, lambda: c(2, 3, 5, 7, 8, 10, 16)), (3, lambda: self.var_(t)), (1, r), (2, length)])
            return b(self.pick(["%", "%", "/"]), r(), y if y is not None else c(3))

        return self.choose([
            (12, lambda: self.var_(t)), (14, lambda: b(self.pick("+-"), r(), self.num_(t))), (9, lambda: b(self.pick("+--"), r(), r())), (3, lambda: b("*", r(), self.pick([r, lambda: c(2, 2, 3, 4)])())),
            (3, lambda: b("+", b("*", c(2), self.var_(t)), c(1, 1, 2))), (7, half), (4, lambda: b("-", b("-", self.var_(t), c(1)), self.var_(t))), (6, rem),
            (5, lambda: b("&", r(), self.pick([lambda: c(1, 3, 7, 15, 31, 63, 127), r])())), (2, lambda: b(self.pick("|^"), r(), r())), (4, lambda: b(self.pick(["<<", ">>", ">>"]), r(), self.pick([lambda: c(0, 1, 2, 3, 7), lambda: self.var_(t), lambda: b("&", r(), c(3, 7, t.bits - 1))])())),
            (6, lambda: X("fn", self.pick(["min", "max"]), [r(), r()], t)), (3, lambda: X("fn", "min", [X("fn", "max", [r(), c(0, 0, 1)], t), r()], t)), (2 * t.signed, lambda: X("fn", "abs", [r()], t)),
            (7, length), (5, there_and_back), (4, lambda: b(self.pick(["+%", "-%", "*%"]), r(), r())), (3, lambda: X("if", None, [self.cond(1), r(), r()], t)), (4, element),
            (1 * (t is INT), lambda: X("fn", self.pick(["popcount", "clz", "ctz"]), [self.rnd(self.pick([U64, INT, U32, U8]), 0)], INT)), (1 * t.signed, lambda: X("neg", None, [r()], t)), (1, lambda: X("inv", None, [r()], t)),
        ])

    def cond(self, d):
        if d > 0 and self.chance(.25):
            return X(self.pick(["and", "and", "or"]), None, [self.cond(d - 1), self.cond(d - 1)], BOOL)
        if self.chance(.05):
            return X("not", None, [self.cond(d - 1)], BOOL)
        ts = [self.env[n] for n in self.now if self.env[n].k == "int"] + [INT, INT]
        t = self.pick(ts)
        if self.chance(.1):
            return X("in", self.chance(.4), [self.rnd(t, 1), self.rnd(t, 0), self.rnd(t, 1)], BOOL)
        return X("cmp", self.pick(["<", "<", "<=", ">", ">=", ">=", "==", "!="]), [self.rnd(t, d), self.rnd(t, self.pick([0, 0, 1]))], BOOL)

    def new(self, t):
        self.nid += 1
        n = f"{'v' if t.k == 'int' else 'l'}{self.nid}"
        self.env[n] = t
        return n

    def changing(self):  # variables that may be set
        return [n for n in self.now if n not in self.fixed and self.env[n].k == "int"]

    def random_(self, d):
        """A random statement."""
        def set_():
            ns = self.changing()
            if not ns:
                return None
            n = self.pick(ns)
            t = self.env[n]
            v = X("var", n, t=t)
            op = self.pick(["", "", "+", "+", "-", "-", "+%", "-%", "/", "%", ">>", "&", "*"])
            e = self.rnd(t, 2) if op == "" else self.num_(t) if op in ("/", "%", ">>") or self.chance(.6) else self.rnd(t, 1)
            if op in ("/", "%", ">>"):
                e.v = max(e.v, 1) if op != ">>" else e.v & 3
            return S("set", op, [v, e])

        def add():
            e = self.rnd(self.pick([INT, INT, U8, I32, U64]), 2)
            return S("set", "+%", [X("var", "total", t=INT), e if e.t is INT else X("conv", (INT, True), [e], INT)])

        def store():
            ns = [n for n in self.now if self.env[n].k == "list" and n not in self.fixed and self.env[n].el.k == "int"]
            if not ns:
                return None
            n = self.pick(ns)
            t = self.env[n]
            i = lambda: self.rnd(self.pick([INT, INT, INT, U64, U8, I32]), 2)
            if self.chance(.25):
                return S("swap", None, [X("at", None, [X("var", n, t=t), i()], t.el), X("at", None, [X("var", n, t=t), i()], t.el)])
            return S("set", self.pick(["", "", "+%", "^"]), [X("at", None, [X("var", n, t=t), i()], t.el), self.rnd(t.el, 2)])

        def if_():
            c = self.cond(1)
            bs = [self.some(self.pick([1, 1, 2]), d - 1) for _ in range(self.pick([1, 1, 2]))]
            return S("if", None, [c], bs)

        def leave():
            w = [S("break"), S("continue")] if self.loop_depth else []
            q = self.pick(w * 2 + [S("ret", None, [self.rnd(INT, 0)])])
            return S("if", None, [self.cond(1)], [[q]])

        def let():
            t = self.pick([INT, INT, INT, T_, I32, U64, U8, U32, I8])
            e = self.rnd(t, 2)
            n = self.new(t)
            self.now.append(n)
            return S("let", n, [e], t=t)

        def length():
            ns = [n for n in self.now if self.env[n].k == "list" and n not in self.fixed and self.env[n].el.k == "int"]
            if not ns:
                return None
            n = self.pick(ns)
            l = X("var", n, t=self.env[n])
            f = self.pick(["push", "push", "push", "pop", "pop", "truncate", "clear", "remove", "insert"])
            if f == "push":
                return S("do", None, [X("do", f, [l, self.rnd(l.t.el, 1)])])
            if f in ("truncate", "remove"):
                e = self.rnd(INT, 1)
                if f == "truncate" and self.chance(.6):
                    e = X("fn", "max", [e, X("num", 0, t=INT)], INT)
                return S("do", None, [X("do", f, [l, e])])
            if f == "insert":
                return S("do", None, [X("do", f, [l, self.rnd(INT, 1), self.rnd(l.t.el, 0)])])
            return S("do", None, [X("do", f, [l])])

        def swap():
            ns = [n for n in self.now if self.env[n].k == "list" and n not in self.fixed]
            ps = [(a, b) for a in ns for b in ns if a < b and self.env[a] is self.env[b]]
            if not ps:
                return None
            a, b = self.pick(ps)
            return S("swap", None, [X("var", a, t=self.env[a]), X("var", b, t=self.env[b])])

        def for_():
            t = self.pick([INT, INT, INT, T_, I32, U64, U8])
            lo, hi = self.rnd(t, self.pick([0, 0, 1])), self.rnd(t, self.pick([0, 1, 1]))
            if untyped(lo) and untyped(hi) and t is not INT:
                lo = X("conv", (t, False), [lo if lo.k == "num" else X("num", self.pick([0, 1, 5]), t=INT)], t)
            n = self.new(t)
            self.fixed.add(n)
            return S("for", n, [lo, hi], [self.some(self.pick([1, 2]), d - 1, True, [n])], ("rev" if self.chance(.2) else False, self.chance(.15), self.pick([1, 1, 1, 1, 2, 3])))

        def while_():
            return S("while", None, [self.cond(1)], [self.some(self.pick([1, 2, 3]), d - 1, True)])

        def say():
            ns = [n for n in self.now if self.env[n].k == "int"]
            return S("say", None, [X("var", n, t=self.env[n]) for n in self.r.sample(ns, min(len(ns), 2))])

        T_ = self.T
        return self.choose([(14, set_), (8, add), (6, store), (7 * (d > 0), if_), (5, leave), (6, let), (4, length), (1, swap), (3 * (d > 0), for_), (3 * (d > 0), while_), (1, say)])

    def some(self, n, d, loop=False, more=()):
        keep = len(self.now)
        self.now += more
        self.loop_depth += loop
        body = [self.random_(d) for _ in range(n)]
        self.loop_depth -= loop
        del self.now[keep:]
        return body

    # ---- changes
    def change(self, x):
        """Something else of the same type."""
        t, k = x.t, x.k
        if t is None or t.k not in ("int", "bool"):
            return x
        n = lambda v: X("num", min(max(v, t.lo), t.hi), t=t)
        if t.k == "bool":
            def compare():
                if k != "cmp":
                    return None
                near = {"<": ["<=", "<=", "!=", ">"], "<=": ["<", "<", "=="], ">": [">=", ">=", "!=", "<"], ">=": [">", ">", "=="], "==": ["!=", "<=", ">="], "!=": ["==", "<", ">"]}
                return X("cmp", self.pick(near[x.v]), x.a, BOOL)

            def nearly():
                if k != "cmp" or x.a[0].t.k != "int":
                    return None
                i = self.r.randrange(2)
                x.a[i] = self.one_more(x.a[i])
                return x
            return self.choose([(6, compare), (6, nearly), (3 * (k in ("and", "or")), lambda: self.pick(x.a) if x.a[0].k != "do" else None), (1 * (k == "and"), lambda: X("or", None, x.a, BOOL)),
                                (1, lambda: X("and", None, [x, self.cond(0)], BOOL)), (1, lambda: X("or", None, [x, self.cond(0)], BOOL)), (1, lambda: self.cond(1)), (.3, lambda: X("not", None, [x], BOOL))])

        def operator():
            if k != "bin":
                return None
            other = {"+": ["-", "+%"], "-": ["+", "-%", "-%"], "+%": ["+"], "-%": ["-"], "*": ["*%", "+"], "*%": ["*", "+%"], "/": [">>", "%"], "%": ["/", "&"], "&": ["%", "|"], "|": ["^", "&"], "^": ["|", "&"], "<<": ["*%", ">>"], ">>": ["/", "<<"]}[x.v]
            return X("bin", self.pick(other), x.a, t)
        return self.choose([
            (8 * (k == "num"), lambda: n(x.v + self.pick([-1, 1, 1, -1, 2]))), (2 * (k == "num"), lambda: self.num_(t)), (5 * (k == "var"), lambda: self.var_(t)), (4, operator),
            (1 * (k == "bin"), lambda: x.a[0] if x.a[0].t is t else None), (1 * (k == "bin"), lambda: X("bin", x.v, x.a[::-1], t) if x.v in "+-*" else None),
            (5 * (k != "num"), lambda: self.one_more(x)), (1, lambda: X("fn", self.pick(["min", "max"]), [x, self.rnd(t, 0)], t)), (1, lambda: self.rnd(t, 1)),
            (1, lambda: X("conv", (t, self.chance(.3)), [X("conv", (u := self.pick([s for s in INTS if s is not t]), self.chance(.3)), [x], u)], t)),
        ])

    def one_more(self, x):
        t = x.t
        if x.k == "num":
            return X("num", min(max(x.v + self.pick([-1, 1]), t.lo), t.hi), t=t)
        return X("bin", self.pick("+-"), [x, X("num", 1, t=t)], t)

    def vary(self, x, p):
        if x.k == "do":
            x.a[1:] = [self.vary(y, p) for y in x.a[1:]]
            return x
        if x.k == "or" and x.a[0].k == "do":
            return x
        x.a = [self.vary(y, p) for y in x.a]
        return self.change(x) if self.chance(p) else x

    def vary_body(self, body, p):
        res = []
        keep = len(self.now)
        for s in body:
            k = s.k
            if k not in ("let", "list", "upto", "single") and self.chance(p * .25):
                continue
            place = s.e[0] if k in ("set", "swap") else None
            before = [self.show(y)[0] for y in s.e]
            if place is not None:  # what is changed stays a place
                for y in s.e if k == "swap" else s.e[:1]:
                    y.a = [self.vary(z, p) for z in y.a]
                if k == "set":
                    s.e[1] = self.vary(s.e[1], p)
            elif k in ("list", "upto"):
                s.e[-1] = self.vary(s.e[-1], p * .5)
            elif k != "each" and not (s.e and s.e[0].k in ("empty", "part")):
                s.e = [self.vary(y, p) for y in s.e]
            elif s.e and s.e[0].k == "part":
                s.e[0].a[1:] = [self.vary(y, p) for y in s.e[0].a[1:]]
            if k == "for" and [self.show(y)[0] for y in s.e] != before:
                s.t = (*s.t, "changed")
            if k == "for" and self.chance(p * .5):
                s.t = (not s.t[0], *s.t[1:])
            loop = k in ("for", "each", "while")
            for i, b in enumerate(s.b):
                self.loop_depth += loop
                self.now += [s.v] * (k in ("for", "each"))
                s.b[i] = self.vary_body(b, p)
                self.now = self.now[:len(self.now) - (k in ("for", "each"))]
                self.loop_depth -= loop
            if k in ("let", "list", "upto", "single"):
                self.now.append(s.v)
            res.append(s)
            if k in ("break", "continue", "ret"):
                break
            if self.chance(p * .8):
                res.append(self.random_(2))
        del self.now[keep:]
        return res or [S("say", None, [])]

    # ---- the two texts
    def show(self, x):
        """(huz, how strong it binds, Python)"""
        k, v, t = x.k, x.v, x.t
        a = [self.show(y) for y in x.a]

        def h(i, p):
            return a[i][0] if a[i][1] >= p else f"({a[i][0]})"
        if k in ("cmp", "in") and all(map(untyped, x.a)):
            a = [self.show(as_int(y)) for y in x.a]
        q = [y[2] for y in a]
        if k == "num":
            return str(v), 12 if v >= 0 else 11, f"({v})"
        if k == "bool":
            return "true" if v else "false", 12, str(v)
        if k == "var":
            return v, 12, v + "[0]"
        if k == "len":
            return f"{a[0][0]}.len", 12, f"len({q[0]})"
        if k in ("at", "part"):  # huz takes int for an index that says nothing about its type
            for j in range(1, len(x.a)):
                if isinstance(x.a[j], X):
                    a[j] = self.show(as_int(x.a[j]))
                    q[j] = a[j][2]
        if k == "at":
            return f"{a[0][0]}[{a[1][0]}]", 12, f"{'byte' if x.a[0].t is STR else 'at'}({q[0]}, {q[1]}, {LINE})"
        if k == "part":
            return f"{a[0][0]}[{h(1, 5)}..{h(2, 5)}]", 12, f"part({q[0]}, {q[1]}, {q[2]}, {LINE})"
        if k == "conv":
            u, wrap = v
            if untyped(x.a[0]):
                a = [self.show(as_int(x.a[0]))]
                q = [a[0][2]]
            return f"{u.name}{'%' * wrap}({a[0][0]})", 12, f"w_{u.name}({q[0]})" if wrap else f"c_{u.name}({q[0]}, {LINE})"
        if k == "fn":
            name, n = v, t.name if t else ""
            py = f"{v}({', '.join(q)})"
            if v == "abs":
                py = f"k_{n}(abs({q[0]}), {LINE})"
            elif v in ("popcount", "clz", "ctz"):
                py = f"{v}({q[0]}, {x.a[0].t.bits})"
            elif v == "half_":
                py = f"half_({', '.join(q)}, {LINE})"
            return f"{name}({', '.join(y[0] for y in a)})", 12, py
        if k == "if":
            return f"if {a[0][0]} then {a[1][0]} else {a[2][0]}", -1, f"({q[1]} if {q[0]} else {q[2]})"
        if k == "or" and x.a[0].k == "do":
            l = self.show(x.a[0].a[0])
            return f"{l[0]}.pop() or {h(1, 1)}", 0, f"({l[2]}.pop() if {l[2]} else {q[1]})"
        if k in ("and", "or"):
            p = 1 if k == "and" else 0
            return f"{h(0, p)} {k} {h(1, p + 1)}", p, f"({q[0]} {k} {q[1]})"
        if k == "not":
            return f"not {h(0, 2)}", 2, f"(not {q[0]})"
        if k == "cmp":
            return f"{h(0, 4)} {v} {h(1, 4)}", 3, f"({q[0]} {v} {q[1]})"
        if k == "in":
            return f"{h(0, 5)} in {h(1, 5)}..{'=' * v}{h(2, 5)}", 3, f"(lambda x_: {q[1]} <= x_ and x_ <{'=' * v} {q[2]})({q[0]})"
        if k == "empty":
            return "[]", 12, "[]"
        if k in ("neg", "bin") and plain(x):
            t = INT
        n = t.name if t else ""
        if k == "neg":
            return f"-{h(0, 12)}", 11, f"k_{n}(-{q[0]}, {LINE})"
        if k == "inv":
            return f"~{h(0, 11)}", 11, f"(~{q[0]})" if t.signed else f"({t.hi} - {q[0]})"
        if k == "bin":
            p = OPS[v]
            return f"{h(0, p)} {v} {h(1, p + 1)}", p, op_py(v, t, q[0], q[1])
        if k == "do":
            return f"{a[0][0]}.{v}({', '.join(y[0] for y in a[1:])})", 12, ""
        raise AssertionError(k)

    def statements_of(self, body):
        return [q for s in body for q in self.st(s)]

    def st(self, s):
        k, v = s.k, s.v
        e = [self.show(y) for y in s.e if y.k != "empty"]
        hz, py = [y[0] for y in e], [y[2] for y in e]
        if k == "let":
            t = s.t
            zero = {"int": "0", "bool": "false", "str": '""', "list": "[]"}[t.k]
            zpy = {"int": "0", "bool": "False", "str": "''", "list": "[]"}[t.k]
            spare = Part(f"{v}: {t.name} = {zero}", [f"{v} = [{zpy}]"])
            if not e:
                return [line(f"{v}: {t.name} = []", f"{v} = [[]]")]
            typed = self.natural(s.e[0]) is None and t is not INT or self.chance(.2)
            return [line(f"{v}: {t.name} = {hz[0]}" if typed else f"{v} := {hz[0]}", f"{v} = [{py[0]}]", spare=spare)]
        if k == "list":
            return [line(f"{v} := [{hz[0]}: {hz[1]}]", f"{v} = [sized({py[0]}, {py[1]}, {LINE})]", spare=Part(f"{v} := [{hz[0]}: 0]", [f"{v} = [[]]"]))]
        if k == "upto":
            return [line(f"{v} := [i for i in 0..{hz[0]}]", f"{v} = [upto({py[0]})]", spare=Part(f"{v}: [int] = []", [f"{v} = [[]]"]))]
        if k == "single":
            return [line(f"{v} := [{hz[0]}]", f"{v} = [[{py[0]}]]", spare=Part(f"{v}: [int] = []", [f"{v} = [[]]"]))]
        if k == "set":
            x = s.e[0]
            if x.k == "var":
                p = v and op_py(v, x.t, f"{x.v}[0]", "v_")
                return [line(f"{x.v} {v}= {hz[1]}", f"v_ = {py[1]}", f"{x.v}[0] = {p or 'v_'}")]
            l, i = self.show(x.a[0])[2], self.show(as_int(x.a[1]))[2]
            p = v and op_py(v, x.t, "c_[k_]", "v_")
            return [line(f"{hz[0]} {v}= {hz[1]}", f"v_ = {py[1]}", f"c_, k_ = {l}, ix({l}, {i}, {LINE})", f"c_[k_] = {p or 'v_'}")]
        if k == "swap":
            x, y = s.e
            if x.k == "var":
                return [line(f"{x.v}, {y.v} = {y.v}, {x.v}" if self.chance(.5) else f"swap({x.v}!, {y.v}!)", f"{x.v}[0], {y.v}[0] = {y.v}[0], {x.v}[0]")]
            l, m = self.show(x.a[0])[2], self.show(y.a[0])[2]
            i, j = self.show(as_int(x.a[1])), self.show(as_int(y.a[1]))
            if l == m and x.a[1].t is y.a[1].t is INT and self.chance(.4):
                return [line(f"{self.show(x.a[0])[0]}.swap({i[0]}, {j[0]})", f"i_, j_ = {i[2]}, {j[2]}", f"swap({l}, ix({l}, i_, {LINE}), {l}, ix({l}, j_, {LINE}))")]
            return [line(f"{hz[0]}, {hz[1]} = {hz[1]}, {hz[0]}", f"a_, b_ = {py[1]}, {py[0]}", f"{l}[ix({l}, {i[2]}, {LINE})] = a_", f"{m}[ix({m}, {j[2]}, {LINE})] = b_")]
        if k == "both":
            return [line(f"{v[0]}, {v[1]} = {hz[0]}, {hz[1]}", f"{v[0]}[0], {v[1]}[0] = {py[0]}, {py[1]}")]
        if k == "say":
            if not e:
                return [line('say "."', "out_.append('.\\n')")]
            return [line('say "' + " ".join("{" + h + "}" for h in hz) + '"', f"out_.append({" + ' ' + ".join(f"str({p})" for p in py)} + '\\n')")]
        if k in ("break", "continue"):
            return [St(Part(k, [k]), why="end")]
        if k == "ret":
            return [St(Part(f"ret {hz[0]}", [f"return {py[0]}"]), why="end")]
        if k == "do":
            x = s.e[0]
            l = self.show(x.a[0])[2]
            q = [self.show(y)[2] for y in x.a[1:]]
            f = x.v
            p = {"push": lambda: [f"v_ = {q[0]}", f"{l}.append(v_)"], "pop": lambda: [f"if {l}: {l}.pop()"], "clear": lambda: [f"{l}.clear()"], "truncate": lambda: [f"shorten({l}, {q[0]}, {LINE})"],
                 "remove": lambda: [f"{l}.pop(ix({l}, {q[0]}, {LINE}))"], "insert": lambda: [f"i_, v_ = {q[0]}, {q[1]}", f"{l}.insert(ix({l}, i_, {LINE}, 1), v_)"]}[f]()
            return [line(hz[0], *p)]
        if k == "if":
            blocks = [self.statements_of(b) for b in s.b]
            parts = [Part(f"{'if' if not i else 'elif'} {hz[i]}", (), f"{'if' if not i else 'elif'} {py[i]}:", (), blocks[i], inline=self.chance(.6)) for i in range(len(hz))]
            if len(blocks) > len(hz):
                parts.append(Part("else", (), "else:", (), blocks[-1], inline=self.chance(.6)))
            return [St(*parts)]
        body = self.statements_of(s.b[0])
        fuel = [St(Part("z -= 1", ["z[0] -= 1"]), why="step"), St(Part("if z < 0: break", ["if z[0] < 0: break"]), why="step")]
        if k == "while":
            return [St(Part(f"while {hz[0]}", (), f"while {py[0]}:", (), (fuel if self.wild else []) + body))]
        if k == "each":
            return [St(Part(f"for {v} in {hz[0]}", (), f"for v_ in list({py[0]}):", [f"{v} = [v_]"], body))]
        rev, incl, by = s.t[:3]
        tight = len(s.t) == 3 and rev != "rev"
        if by != 1 or self.wild and self.chance(.08):
            by = by if by != 1 else self.pick([2, 3])
        lo, hi = (hz[i] if e[i][1] >= 5 else f"({hz[i]})" for i in (0, 1))
        head = f"for {v} in {'rev ' * bool(rev)}{lo}..{'=' * bool(incl)}{hi}" + (f" by {by}" if by != 1 else "")
        return [St(Part(head, (), f"for i_ in steps({py[0]}, {py[1]} + {int(bool(incl))}, {by}, {bool(rev)}):", [f"{v} = [i_]"], ([] if tight else fuel) + body, inline=True))]

    # ---- functions
    def piece(self):
        """One of the pieces with names of its own."""
        text = self.pick(PIECES)
        text = re.sub(r"\{([^{}]*)\}", lambda m: self.pick(m[1].split(" // ")), text)
        if self.T is not INT:
            text = text.replace("half_(lo, hi)", "(lo + hi) / 2")
        text = re.sub(r"'(.)'", lambda m: str(ord(m[1])), text)
        text = re.sub(r"0x([0-9a-f]+)", lambda m: str(int(m[1], 16)), text)
        body = parse(text, {t.name: t for t in INTS} | {"T": self.T, "E": self.E})
        self.nid += 1
        names = {}

        def each(b, f):
            for s in b:
                f(s)
                for c in s.b:
                    each(c, f)

        def collect(s):
            if s.k in ("let", "list", "upto", "single", "for", "each"):
                names[s.v] = f"{s.v}{self.nid}"
                if s.k in ("for", "each"):
                    self.fixed.add(names[s.v])

        def rename(s):
            s.v = names.get(s.v, s.v) if isinstance(s.v, str) and s.k != "set" else tuple(names.get(n, n) for n in s.v) if s.k == "both" else s.v
            for e in s.e:
                self.rename(e, names)
        each(body, collect)
        each(body, rename)
        return body

    def rename(self, x, names):
        if x.k == "var":
            x.v = names.get(x.v, x.v)
        for y in x.a:
            self.rename(y, names)

    def function(self, i):
        r = self.r
        f = Fn(f"fn{i}")
        self.begin(f, 10)
        self.T = self.pick([INT] * 8 + [I32, I32, U64, U64, U64, U32, U32, U8, I8, U16, I16])
        self.E = self.pick([INT] * 5 + [U8, U8, U8, I32, I32, I8, U64, U16, I16, U32])
        self.wild = self.pick([0, 0, .03, .06, .06, .1, .1, .2])
        T, E = self.T, self.E
        f.ret, f.lo, f.hi = INT, INT.lo, INT.hi
        self.env = {"xs": ls(E), "ys": ls(E), "n": INT, "k": T, "x": E, "s": STR, "total": INT, "z": INT}
        self.fixed = {"xs", "n", "k", "x", "s", "z", "total"}
        self.now, self.loop_depth = ["xs", "ys", "n", "k", "x", "total"], 0
        self.mode = self.pick(["own", "own", "mut", "copy"])
        for n, mode in (("xs", "borrow"), ("ys", self.mode), ("n", "borrow"), ("k", "borrow"), ("x", "borrow"), ("s", "borrow")):
            f.params.append((Var(n if n != "ys" or mode != "copy" else "ys_", n if n != "ys" or mode != "copy" else "ys_", self.env[n], "borrow" if mode == "copy" else mode), None))
        out_ = []
        if self.mode == "copy":
            out_.append(line("ys := copy ys_", "ys = [cp(ys_[0])]"))
        out_ += [line("total := 0", "total = [0]"), line(f"z := {(z := self.pick([100, 300, 1000]))}", f"z = [{z}]")]
        body = []
        for _ in range(self.pick([1, 1, 1, 2, 2, 3])):
            if self.chance(.12) and self.wild:
                keep = self.now[:]
                b = [self.random_(3) for _ in range(self.pick([3, 5, 8]))]
                self.now = keep + [n for n in self.now if n not in keep]
            else:
                b = self.piece()
                self.settle_body(b)
                if self.wild:
                    b = self.vary_body(b, self.wild)
                self.now += [s.v for s in b if s.k in ("let", "list", "upto", "single")]
            body += b
        out_ += self.statements_of(body)
        if not (out_ and out_[-1].why == "end"):
            names = [n for n in self.now if n not in ("xs", "n", "k", "x", "ys")]
            for j in range(0, len(names), 6):
                some = names[j:j + 6]
                out_.append(line('say "' + " ".join("{" + n + "}" for n in some) + '"', f"out_.append({" + ' ' + ".join(f"text({n}[0], {self.ty(self.env[n])})" for n in some)} + '\\n')"))
            if self.mode != "mut":
                out_.append(line("say ys", f"out_.append(text(ys[0], {self.ty(ls(E))}) + '\\n')"))
            out_.append(St(Part("ret total", ["return total[0]"]), why="end"))
        f.body = out_
        f.types = T, E
        return f

    # ---- calls
    def data(self, t, n, wild):
        r = self.r
        top = min(t.hi, self.pick([3, 9, 20, 20, 60]))
        vs = [r.randrange(-3 if t.signed and self.chance(.3) else 0, top + 1) for _ in range(n)]
        if wild:
            for i in range(n):
                if self.chance(.3):
                    vs[i] = self.pick([t.lo, t.hi, t.lo + 1, t.hi - 1, 0])
        if self.chance(.5):
            vs.sort()
        return vs

    def test(self, i):
        f = self.fns[i // self.per]
        T, E = f.types
        how = i % self.per
        t = Fn(f"test{i}")
        self.begin(t, 10)
        mut = f.params[1][0].mode == "mut"
        for c in range(4 if how == 0 else 6):
            n = self.pick([5, 6, 8, 10, 12, 16, 17]) if how == 0 or self.chance(.3) else self.pick([0, 0, 1, 1, 2, 3, 4, 7, 8])
            m = self.pick([5, 7, 8, 9, 13]) if how == 0 or self.chance(.3) else self.pick([0, 1, 2, 3, 8])
            xs, ys = self.data(E, n, how == 2), self.data(E, m, how == 2)
            size = self.pick([n, m, n - 1, 10, 6, 3]) if how == 0 else self.pick([n, m, n + 1, m + 1, m - 1, n // 2, 0, 1, 2, -1, 33])
            if how == 2 and self.chance(.08):
                size = self.pick([1 << 31, (1 << 31) - 1, -(1 << 31), 1 << 40, INT.hi, INT.lo, 1000000])
            k = self.r.randrange(0, 12) if how == 0 else self.pick([0, 0, 1, 2, m, n, max(n - 1, 0), 100])
            if how == 2 and self.chance(.4):
                k = self.pick([T.hi, T.lo, T.hi - 1, T.lo + 1, T.hi // 2, T.hi // 2 + 1, -1])
            k = min(max(k, T.lo), T.hi)
            x = self.pick(xs or [0]) if self.chance(.7) else self.pick([0, 1, 5, 9]) if how < 2 else self.pick([E.hi, E.lo, 0])
            s = self.pick(["one two  three", "  42 is it ", "", " ", "x", "1234567890123", "a b c d", "99 999"])
            lists = [f"[{', '.join(map(str, q))}]" for q in (xs, ys)]
            if mut:
                t.body.append(line(f"y{c}: [{E.name}] = {lists[1]}", f"y{c} = [{lists[1]}]"))
            args = [lists[0], f"y{c}!" if mut else lists[1], str(size), str(k), str(x), f'"{s}"']
            py = [f"[{lists[0]}]", f"y{c}" if mut else f"[{lists[1]}]", f"[{size}]", f"[{k}]", f"[{x}]", f"[{s!r}]"]
            t.body.append(line(f"say {f.name}({', '.join(args)})", f"out_.append(str({f.name}({', '.join(py)})) + '\\n')"))
            if mut:
                t.body.append(line(f"say y{c}", f"out_.append(text(y{c}[0], {self.ty(ls(E))}) + '\\n')"))
        return t


def op_py(op, t, a, b):
    n = t.name
    if op in ("+", "-", "*"):
        return f"k_{n}({a} {op} {b}, {LINE})"
    if op[-1] == "%" and op != "%":
        return f"w_{n}({a} {op[0]} {b})"
    if op == "/":
        return f"div_{n}({a}, {b}, {LINE})"
    if op == "%":
        return f"rem({a}, {b}, {LINE}, {t.lo})"
    if op in ("<<", ">>"):
        return f"{'shl' if op == '<<' else 'shr'}_{n}({a}, {b}, {LINE})"
    return f"({a} {op} {b})"


def upto(n):  # list(range(n)) is one step for Python: nothing can stop it before it has eaten all memory
    if n > 100000:
        raise TooSlow
    return list(range(n))


def sized(v, n, line):
    if n < 0:
        raise Stop(NEGATIVE, line)
    if n > 100000:
        raise TooSlow
    return [v] * n


def shorten(xs, n, line):
    if n < 0:
        raise Stop(NEGATIVE, line)
    del xs[n:]


def div2(v):
    return v // 2 if v >= 0 else -(-v // 2)


LIB["half_"] = ["fun half_(lo, hi: int) int = lo + (hi - lo) / 2"]


if __name__ == "__main__":
    import sys
    g = Ranges(int(sys.argv[1]), int(sys.argv[2]))
    print(source(g)[1 if "--model" in sys.argv else 0], end="")
