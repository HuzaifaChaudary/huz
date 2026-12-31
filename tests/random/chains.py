"""Random loops with chains for run.py --only chains: numbers such as h = h *% 31 +% x that go from round to
round, alone or two or three at a time, mixed with ifs, checks that fail, writes, breaks, and uses of h that
forbid to make the rounds in parts (llvm_chains.h). Each loop runs over few and over many elements.
"""
from gen import *

BITS = {"u64": 64, "int": 64, "u32": 32, "i32": 32, "u16": 16}
FACTORS = [2, 3, 5, 7, 10, 16, 31, 33, 37, 131, 257, 65537, 1000003, 0x100000001B3, 0x9E3779B97F4A7C15, 1, 0]


class Chains(Gen):
    def number(self, t):
        v = self.pick(FACTORS)
        if BITS[t] < 64 or t == "int":
            v &= (1 << BITS[t] - 1) - 1
        return v

    def part(self, t, deep=1):
        """Something of type t that does not depend on a chain: huz and Python."""
        def element():
            d = self.pick([0, 0, 0, 1]) if self.wild else 0
            i, p = ("i + 1", "i + 1") if d else ("i", "i")
            return f"{t}%(xs[{i}])", f"w_{t}(xs[ix(xs, {p}, {LINE})])"

        def both():
            (a, p), (b, q) = self.part(t, 0), self.part(t, 0)
            op = self.pick(["+%", "-%", "*%", "^", "&", "|"])
            return f"({a} {op} {b})", f"w_{t}({p} {op[0]} {q})"

        def choice():
            (a, p), (b, q), (c, r) = self.part(t, 0), self.part(t, 0), self.test_()
            return f"(if {c} then {a} else {b})", f"({p} if {r} else {q})"
        k = self.number(t)
        return self.choose([(6, element), (2, lambda: (f"{t}%(i)", f"w_{t}(i)")), (1, lambda: (f"{t}({k})", str(k))), (1, lambda: (f"{t}%(b)", f"w_{t}(b)"))]
                           + ([(3, both), (1, choice)] if deep else []))

    def test_(self):
        k = self.r.randrange(1, 9)
        return self.pick([(f"xs[i] > {k}", f"xs[ix(xs, i, {LINE})] > {k}"), (f"i % {k + 1} == 0", f"i % {k + 1} == 0"), (f"i > {k}", f"i > {k}"),
                          (f"xs[i] & 1 == 0", f"xs[ix(xs, i, {LINE})] & 1 == 0"), ("b > 3", "b > 3")])

    def step(self, h, t):
        """Statements that move the chain h on by one round."""
        k, (e, p) = self.factor[h], self.part(t)
        w = f"w_{t}"

        def plain():
            return [line(f"{h} = {h} *% {k} +% {e}", f"{h} = {w}({h} * {k} + {p})")]

        def two():
            return [line(f"{h} *%= {k}", f"{h} = {w}({h} * {k})"), line(f"{h} {self.pick(['+', '-'])}%= {e}", None)]

        def shift():
            n = self.r.randrange(1, 9)
            op = self.pick("+-")
            return [line(f"{h} = ({h} << {n}) {op}% {h} +% {e}", f"{h} = {w}(({h} << {n}) {op} {h} + {p})")]

        def turned():
            return [line(f"{h} = {e} -% {h} *% {k}", f"{h} = {w}({p} - {h} * {k})")]

        def by():
            return [line(f"{h} = {h} *% {t}%(b) +% {e}", f"{h} = {w}({h} * b + {p})")]

        def through():
            return [line(f"t{h} := {h} *% {k}", f"t{h} = {w}({h} * {k})"), line(f"{h} = t{h} +% {e}", f"{h} = {w}(t{h} + {p})")]

        def branches():
            c, r = self.test_()
            f, q = self.part(t)
            j = k if self.chance(.8) else self.number(t)
            return [St(Part(f"if {c}", (), f"if {r}:", (), [line(f"{h} = {h} *% {k} +% {e}", f"{h} = {w}({h} * {k} + {p})")]),
                       Part("else", (), "else:", (), [line(f"{h} = {h} *% {j} -% {f}", f"{h} = {w}({h} * {j} - {q})")]))]

        def more():
            c, r = self.test_()
            f, q = self.part(t)
            return plain() + [St(Part(f"if {c}: {h} +%= {f}", (), f"if {r}:", (f"{h} = {w}({h} + {q})",)))]

        def spoiled():  # no chain
            c = self.r.randrange(1, 200)
            return plain() + [self.pick([line(f"last = {'' if t == 'u64' else 'u64%'}({h})", f"last = w_u64({h})"), line(f"last +%= u64%({h})", f"last = w_u64(last + {h})"),
                                         St(Part(f"if {h} > {c}: last +%= 1", (), f"if {h} > {c}:", ("last = w_u64(last + 1)",))),
                                         St(Part(f"if {h} & 15 == 3: break", (), f"if {h} & 15 == 3:", ("break",))),
                                         line(f"ys[i] = int%({h})", f"ys[ix(ys, i, {LINE})] = w_int({h})"),
                                         line(f"{h} ^= {t}%(i)", f"{h} = {w}({h} ^ w_{t}(i))"), line(f"last = u64%({h})", f"last = w_u64({h})"),
                                         St(Part(f"if {h} & 7 == 3: last +%= 1", (), f"if {h} & 7 == 3:", ("last = w_u64(last + 1)",))),
                                         line(f"{h} = {h} >> 1", f"{h} >>= 1")])]
        s = self.choose([(6, plain), (3, two), (3, shift), (2, turned), (3, by), (2, through), (3, branches), (4, more), (5, spoiled)])
        for x in s:  # two(): the Python text follows from the huz text
            q = x.parts[0]
            if q.pre == [None]:
                q.pre = [f"{h} = {w}({h} {q.hz.split()[1][0]} {p})"]
        return s

    def function(self, i):
        f = Fn(f"fn{i}")
        self.begin(f, 0)
        self.wild = self.chance(.3)
        el = self.pick(["int", "int", "u8", "u32", "i16", "u64"])
        self.el_ = el
        hs = [(f"h{k}", self.pick(["u64", "u64", "u64", "int", "u32", "u32", "i32", "u16"])) for k in range(self.pick([1, 1, 1, 2, 3]))]
        self.factor = {h: self.number(t) for h, t in hs}
        body = []
        for h, t in hs:
            body += self.step(h, t)
        extra = [
            (6, lambda: []), (2, lambda: [line("ys[i] = int%(xs[i]) ^ i", f"ys[ix(ys, i, {LINE})] = w_int(xs[ix(xs, i, {LINE})]) ^ i")]),
            (1, lambda: [line("total += int%(xs[i]) & 0xFFFF", f"total = k_int(total + (w_int(xs[ix(xs, i, {LINE})]) & 0xFFFF), {LINE})")]),
            (1, lambda: [line("total += int%(xs[i])", f"total = k_int(total + w_int(xs[ix(xs, i, {LINE})]), {LINE})")]),
            (1, lambda: [St(Part("if xs[i] == 77: break", (), f"if xs[ix(xs, i, {LINE})] == 77:", ("break",)))]),
            (1, lambda: [St(Part("if xs[i] == 78: continue", (), f"if xs[ix(xs, i, {LINE})] == 78:", ("continue",)))])]
        add = self.choose(extra)
        at = self.r.randrange(len(body) + 1)
        body[at:at] = add
        by = self.pick([1, 1, 1, 1, 2, 3, 64])
        rev = self.chance(.1)
        head = self.pick(["lo..n", "0..n", "lo..n", "0..xs.len", "lo..=n"])
        a, z = head.split("..")
        z, incl = z.lstrip("="), "=" in z
        f.body = [line(f"{h}: {t} = {self.number(t)}" if k is None else f"{h}: {t} = {k}", f"{h} = {k}") for h, t in hs for k in [self.number(t)]]
        f.body += [line("last: u64 = 0", "last = 0"), line("total := 0", "total = 0"), line("ys := [0: 80]", "ys = [0] * 80")]
        f.body.append(St(Part(f"for i in {'rev ' * rev}{head}" + f" by {by}" * (by > 1), (), f"for i in steps({a}, {z.replace('xs.len', 'len(xs)')} + {int(incl)}, {by}, {rev}):", (), body)))
        f.body.append(line('say "' + " ".join("{" + h + "}" for h, _ in hs) + ' {last} {total}"', "out_.append(f'" + " ".join("{" + h + "}" for h, _ in hs) + " {last} {total}\\n')"))
        f.body.append(line("say ys", "out_.append(str(ys) + '\\n')") if add and "ys" in add[0].parts[0].hz or self.chance(.3) else line("if ys[0] == 1: say 1", "pass"))
        self.heads_ = getattr(self, "heads_", {})
        self.heads_[i] = el
        f.params = [(Plain(n, t), None) for n, t in (("xs", f"[{el}]"), ("lo", "int"), ("n", "int"), ("b", "int"))]
        return f

    def test(self, i):
        t = Fn(f"test{i}")
        el = self.heads_[i]
        lo, hi = {"int": (-(1 << 63), (1 << 63) - 1), "u8": (0, 255), "u32": (0, (1 << 32) - 1), "i16": (-32768, 32767), "u64": (0, (1 << 64) - 1)}[el]
        for size in self.r.sample([0, 1, 2, 3, 4, 5, 7, 8, 9, 12, 15, 16, 17, 23, 24, 25, 31, 33, 40, 57, 72], 5):
            small = self.chance(.7)
            xs = [self.r.randrange(max(lo, -9), min(hi, 99)) if small else self.pick([lo, hi, self.r.randrange(lo, hi), 77, 78, 1]) for _ in range(size)]
            a = self.pick([0, 0, 1, 2, 5])
            n = max(0, size + (self.pick([0, 0, 0, -1, -3, 1]) if self.chance(.5) else 0))
            b = self.pick([0, 1, 2, 3, 10, 31, 1000003, -7, (1 << 62) + 12345])
            t.body.append(line(f"fn{i}({xs if xs else '[]'}, {a}, {n}, {b})", f"fn{i}({xs}, {a}, {n}, {b})"))
        return t


class Plain:
    """A parameter with a type that is only a name."""
    mode = "borrow"

    def __init__(self, n, t):
        self.hz = self.py = n
        self.t = self
        self.name = t


if __name__ == "__main__":
    import sys
    g = Chains(int(sys.argv[1]), int(sys.argv[2]))
    print(source(g)[1 if "--model" in sys.argv else 0], end="")
