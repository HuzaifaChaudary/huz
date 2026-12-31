"""Random nests of three loops for run.py --only rows: products of matrices and what looks like them. Two rounds
of the outermost loop may go together (llvm_jam.h) if they change rows that do not overlap. Here some do
overlap, some lists are too short, so that a check fails in the middle, and some nests need the order.
"""
from chains import Plain
from gen import *


class Rows(Gen):
    def odd(self, usual, *others):
        """Mostly the usual form. How often another one: about one of these per nest, or many."""
        return self.pick(others) if self.chance(self.odd_) else usual

    def function(self, i):
        self.odd_ = self.pick([0, .1, .1, .4])
        f = Fn(f"fn{i}")
        self.begin(f, 0)
        el = self.pick(["f64", "f64", "f64", "int", "u64", "f32", "u32"])
        real = el[0] == "f"
        plus, times = ("+", "*") if real else ("+%", "*%")
        w = {"f64": "", "int": "w_int", "u64": "w_u64", "f32": "to_f32", "u32": "w_u32"}[el]

        def at(l, hz, py=None):
            return f"{l}[{hz}]", f"{l}[ix({l}, {py or hz}, {LINE})]"

        def mix(p, q):  # an index: the row p of width q
            return self.pick([f"{p} * {q} + j", f"{p} * {q} + j", f"{p} * {q} + j", f"j + {p} * {q}", f"{q} * {p} + j"])
        width = self.odd("p", "q", "q", "m", str(self.pick([4, 9, 16])))
        cols = self.pick(["p"] * 5 + ["8", "9", "17"])
        if cols != "p":
            width = self.odd(cols, "p", "8", "9", "16")
        target = mix(self.odd("i", "k"), width)  # who counts the rows of c
        pre, row = [], None
        if target.count("i") and self.chance(.3):
            pre.append(line(f"row := i * {width}", f"row = k_int(i * {width}, {LINE})"))
            row = "row + j"
        c = row or self.odd(target, f"{target} + 1", "j", f"i * {width} + k * {width} + j", f"i * {width} - j + p", "i + j")
        x = self.pick(["i * m + k", "i * m + k", "k", "i", "k * n + i"])
        y = self.odd(mix("k", "p"), "j", "i * p + j", "i + j", "k + j")
        (xh, xp), (yh, yp), (ch, cp) = at("a", x), at("b", y), at("c", c)
        first, inner = [], []
        if self.chance(.6):
            first.append(line(f"x := {xh}", f"x = {xp}"))
            xh = xp = "x"
        op = self.odd(plus, "-" if real else "-%", times)
        value, model = self.choose([(6, lambda: (f"{xh} {times} {yh}", f"{w}({xp} * {yp})")), (1, lambda: (yh, yp)),
                                    (1, lambda: (f"{xh} {times} {yh} {plus} {xh}", f"{w}({w}({xp} * {yp}) + {xp})"))])
        half = "0.5" if real else "3"

        def turn(l, hz, value, model):  # the order of these changes the result
            return line(f"{l}[{hz}] = {l}[{hz}] {times} {half} {plus} {value}", f"v_ = {w}({l}[ix({l}, {hz}, {LINE})] * {half})", f"v_ = {w}(v_ + {model})", f"{l}[ix({l}, {hz}, {LINE})] = v_")
        if self.chance(.6):
            inner.append(turn("c", c, value, model))
        else:
            inner.append(line(f"{ch} {op}= {value}", f"v_ = {model}", f"i_ = ix(c, {c}, {LINE})", f"c[i_] = {w}(c[i_] {op[0]} v_)"))
        more = self.odd(None, "second", "second", "read", "read", "sum", "seen", "early", "early", "count", "count")
        if more == "second":
            dh, dp = at("d", to := self.pick([target, "k * p + j", "j"]))
            inner.append(line(f"{dh} = {ch}", f"v_ = {cp}", f"{dp} = v_") if self.chance(.3) else turn("d", to, value, model))
        if more == "read":  # another place of the same list
            zh, zp = at("c", self.pick(["j", "k", "i"]))
            inner.append(line(f"{ch} {plus}= {zh}", f"v_ = {zp}", f"i_ = ix(c, {c}, {LINE})", f"c[i_] = {w}(c[i_] + v_)"))
        if more == "sum":
            (first if self.chance(.5) else inner).append(line(f"s {plus}= {xh}", f"s = {w}(s + {xp})"))
        if more == "seen":
            pre.append(line(f"s {plus}= {at('c', 'i')[0]}", f"v_ = {at('c', 'i')[1]}", f"s = {w}(s + v_)"))
        if more == "count":
            pre.append(line(f"s = s {times} {half} {plus} {el}(i)", f"s = {w}({w}(s * {half}) + i)"))
        if more == "early":  # what the round before has written
            yh, yp = at("c", self.pick(["i", "i * p", "j"]).replace("j", "n"))
            pre.append(line(f"e := {yh}", f"e = {yp}"))
            inner.append(line(f"{ch} {plus}= e", f"i_ = ix(c, {c}, {LINE})", f"c[i_] = {w}(c[i_] + e)"))
        ks, js = self.odd(("0", "m"), ("i", "m"), ("0", "i"), ("1", "m")), self.odd(cols, "i", "k")
        low = self.odd("0", "1", "2")
        by = self.odd(1, 2)
        kby = self.odd(1, 2, 3)
        jl = St(Part(f"for j in {low}..{js}", (), f"for j in range({low}, {js}):", (), inner))
        kl = St(Part(f"for k in {ks[0]}..{ks[1]}" + f" by {kby}" * (kby > 1), (), f"for k in range({ks[0]}, {ks[1]}, {kby}):", (), first + [jl]))
        z = "0" if not real else "0.0"
        f.body = [line(f"s: {el} = {z}", f"s = {z}")]
        f.body.append(St(Part("for i in 0..n" + f" by {by}" * (by > 1), (), f"for i in range(0, n, {by}):", (), pre + [kl])))
        f.body.append(line('say "{s}"', f"out_.append(text(s, {'F32' if el == 'f32' else 'F64' if real else 'INT'}) + '\\n')"))
        f.params = [(Plain(q, t), None) for q, t in (("a", f"[{el}]"), ("b", f"[{el}]"))] + [(Mut(q, f"[{el}]"), None) for q in "cd"] + [(Plain(q, "int"), None) for q in "nmpq"]
        self.of_ = getattr(self, "of_", {})
        self.of_[i] = el
        return f

    def test(self, i):
        t, el = Fn(f"test{i}"), self.of_[i]
        conv = {"f64": "f64(i % 13) + 0.5", "f32": "f32(i % 13) + 0.5", "int": "i % 13", "u64": "u64(i % 13)", "u32": "u32(i % 13)"}[el]
        z = "0.0" if el[0] == "f" else "0"
        short = self.chance(.25)
        for r in range(4):
            n, m = (self.pick([0, 1, 2, 3, 4, 5, 6, 7, 8, 9]) for _ in "nm")
            if self.chance(.4): m = self.r.randrange(10, 30)  # six rounds of k go together
            p = self.pick([0, 1, 2, 5, 8, 9, 11, 16, 17, 24])
            q = self.pick([p, p + 1, max(0, p - 1), 0, 3])
            most = max(p, q, 17)
            size = max((n + m + 1) * most + 2 * most + 2, n * m + n + m + 1)
            c = size if not short or self.chance(.75) else self.r.randrange(1, max(2, n * p + 1))
            b = size if not short or self.chance(.85) else self.r.randrange(1, max(2, m * p + 1))
            a = size if not short or self.chance(.85) else self.r.randrange(1, max(2, n * m + 1))
            py = "[" + conv.replace("f64(", "(").replace("f32(", "(").replace("u64(", "(").replace("u32(", "(") + " for i in range({})]"
            t.body += [line(f"a{r} := [{conv} for i in 0..{a}]", f"a{r} = {py.format(a)}"), line(f"b{r} := [{conv} for i in 0..{b}]", f"b{r} = {py.format(b)}"),
                       line(f"c{r}: [{el}] = [{z}: {c}]", f"c{r} = [{z}] * {c}"), line(f"d{r}: [{el}] = [{z}: {size}]", f"d{r} = [{z}] * {size}"),
                       line(f"fn{i}(a{r}, b{r}, c{r}!, d{r}!, {n}, {m}, {p}, {q})", f"fn{i}(a{r}, b{r}, c{r}, d{r}, {n}, {m}, {p}, {q})"),
                       line(f'say "{{sum_(c{r})}} {{sum_(d{r})}}"', f"out_.append(sum_(c{r}, {el!r}) + ' ' + sum_(d{r}, {el!r}) + '\\n')")]
        return t

    def make_types(self):
        super().make_types()
        self.model |= {"sum_": sum_}


LIB["sum_"] = ["fun sum_[T](xs: [T]) str", "  h: u64 = 7", "  for i, x in xs: h = (h ^ u64%(int%(x)) +% u64(i)) *% 1099511628211", '  ret "{h}"']


def sum_(xs, el):
    h = 7
    for i, x in enumerate(xs):
        v = int(x) if el[0] != "f" or abs(x) < 2.0 ** 63 else ((1 << 63) - 1 if x > 0 else -(1 << 63))
        h = (h ^ ((v & ((1 << 64) - 1)) + i & ((1 << 64) - 1))) * 1099511628211 & ((1 << 64) - 1)
    return str(h)


class Mut(Plain):
    mode = "mut"


if __name__ == "__main__":
    import sys
    g = Rows(int(sys.argv[1]), int(sys.argv[2]))
    print(source(g)[1 if "--model" in sys.argv else 0], end="")
