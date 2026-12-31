"""Random loops over lists of integers for run.py --only lists: every round computes something from elements, stores it
and adds it up, with checks. build -O runs many of these loops on vectors (llvm_vectors.h). The lists have all lengths,
now and then a number near the end of its type somewhere, and some places of one list are only a few elements apart.
"""
from chains import Plain
from gen import *
from rows import Mut, sum_

TYPES = {"int": 64, "i32": 32, "i16": 16, "i8": 8, "u64": 64, "u32": 32, "u16": 16, "u8": 8}


def limits(t):
    b = TYPES[t]
    return (0, (1 << b) - 1) if t[0] == "u" else (-(1 << b - 1), (1 << b - 1) - 1)


def number(t, v):  # -9223372036854775808 cannot be written
    return f"({v})" if v > -(1 << 63) else f"({v + 1} - 1)"


class Lists(Gen):
    def place(self, l):
        """An element of the list l that moves with i: huz and model."""
        near = self.r.randrange(1, 12)
        at = self.choose([(12 if l != "a" or not self.close else 4, lambda: "i"), (2, lambda: f"i + {near}"), (1, lambda: f"{near} + i"), (3 if self.close else 1, lambda: "i + d"),
                          (.3, lambda: "d"), (1 if self.back else .2, lambda: "n - 1 - i")])
        return f"{l}[{at}]", f"{l}[ix({l}, {at}, {LINE})]", at

    def leaf(self, t):
        lists = [l for l, lt in (("x", self.t), ("y", self.u), ("a", self.t), ("b", self.u)) if lt == t]
        have = [v for v, vt in self.vars if vt == t]
        k = self.r.random()
        if lists and k < .55: return self.place(self.pick(lists[:1] * 3 + lists))[:2]
        if have and k < .8: return (v := self.pick(have)), v
        if t in (self.t, self.u) and k < .9: return ("k", "k") if t == self.t else ("m", "m")
        if t == "int" and k < .95: return "i", "i"
        v = self.r.randrange(1, 10)
        return (str(v),) * 2 if t == "int" else (f"{t}({v})", str(v))

    def expr(self, t, depth):
        if depth == 0 or self.chance(.2): return self.leaf(t)
        k = self.r.random()
        a, pa = self.expr(t, depth - 1)
        if k < .72:
            b, pb = self.expr(t, depth - 1)
            if k < .4:
                op = self.pick("+++--*" if TYPES[t] < 64 else "+++--")
                return f"({a} {op} {b})", f"k_{t}({pa} {op} {pb}, {LINE})"
            if k < .5:
                op = self.pick("+-*")
                return f"({a} {op}% {b})", f"w_{t}({pa} {op} {pb})"
            if k < .57:
                op = self.pick("&|^")
                return f"({a} {op} {b})", f"({pa} {op} {pb})"
            if k < .64:
                f = self.pick(["min", "max"])
                return f"{f}({a}, {b})", f"{f}({pa}, {pb})"
            c, pc = self.cond(depth - 1)
            return f"(if {c} then {a} else {b})", f"({pa} if {pc} else {pb})"
        if k < .8:
            n = self.r.randrange(TYPES[t])
            return f"({a} >> {n})", f"({pa} >> {n})"
        if k < .84 and t[0] == "i": return f"(-{a})", f"k_{t}(-{pa}, {LINE})"
        u = self.pick([self.t, self.u, "int"])
        a, pa = self.expr(u, depth - 1)
        return (f"{t}%({a})", f"w_{t}({pa})") if self.chance(.4) else (f"{t}({a})", f"c_{t}({pa}, {LINE})")

    def cond(self, depth):
        t = self.pick([self.t, self.u])
        (a, pa), (b, pb) = self.expr(t, depth), self.leaf(t)
        op = self.pick(["<", ">", "<=", ">=", "==", "!="])
        return f"{a} {op} {b}", f"({pa} {op} {pb})"

    def statement(self, i):
        k = self.r.random()
        if k < .2:
            t = self.pick([self.t, self.u])
            e, p = self.expr(t, 2)
            self.vars.append((f"v{i}", t))
            return line(f"v{i} := {e}", f"v{i} = {p}")
        if k < .6:  # store
            l, t = self.pick([("a", self.t), ("a", self.t), ("b", self.u)])
            e, p = self.expr(t, self.pick([1, 1, 2, 2, 3]))
            hz, _, at = self.place(l)
            if self.chance(.2):
                return line(f"{hz} += {e}", f"v_ = {p}", f"i_ = ix({l}, {at}, {LINE})", f"{l}[i_] = k_{t}({l}[i_] + v_, {LINE})")
            st = line(f"{hz} = {e}", f"v_ = {p}", f"{l}[ix({l}, {at}, {LINE})] = v_")
        else:
            s, t = self.pick([("s", self.t), ("s", self.t), ("r", "int"), ("r", "int"), ("q", self.u)])
            e, p = self.expr(t, self.pick([0, 0, 1, 1, 2]))
            how = self.r.random()
            if how < .5:
                op = self.pick("++++-")
                st = line(f"{s} {op}= {e}", f"v_ = {p}", f"{s} = k_{t}({s} {op} v_, {LINE})")
            elif how < .65:
                st = line(f"{s} +%= {e}" if self.chance(.5) else f"{s} = {s} +% {e}", f"v_ = {p}", f"{s} = w_{t}({s} + v_)")
            elif how < .75:
                op = self.pick("&|^")
                st = line(f"{s} = {s} {op} {e}", f"{s} = {s} {op} {p}")
            else:
                f, c = self.pick([("max", ">"), ("min", "<")])
                st = line(f"{s} = {f}({s}, {e})", f"{s} = {f}({s}, {p})") if self.chance(.5) else line(f"if {e} {c} {s}: {s} = {e}", f"if {p} {c} {s}: {s} = {p}")
        if self.chance(.15) and not st.parts[0].hz.startswith("if"):
            c, pc = self.cond(1)
            return St(Part(f"if {c}", (), f"if {pc}:", (), [st]))
        return st

    def function(self, i):
        self.t = self.pick(["int"] * 6 + list(TYPES))
        self.u = self.t if self.chance(.5) else self.pick(list(TYPES))
        self.close, self.back = self.chance(.25), self.chance(.25)
        self.vars = []
        f = Fn(f"fn{i}")
        self.begin(f, 0)
        form = self.r.random()
        f.body = [line(f"s: {self.t} = 0", "s = 0"), line(f"q: {self.u} = 0", "q = 0"), line("r := 0", "r = 0")]
        if form < .1:
            op = self.pick("+-")
            f.body.append(St(Part("for v! in a", (), "for i_ in range(len(a)):", (), [line(f"v {op}= k", f"a[i_] = k_{self.t}(a[i_] {op} k, {LINE})")])))
        elif form < .2:
            t, s = (self.t, "s") if self.chance(.5) else ("int", "r")
            e, p = ("v", "v") if t == self.t else ("int(v)", f"c_int(v, {LINE})")
            f.body.append(St(Part("for v in x", (), "for v in x:", (), [line(f"{s} += {e}", f"v_ = {p}", f"{s} = k_{t}({s} + v_, {LINE})")])))
        else:
            body = [self.statement(j) for j in range(self.pick([1, 1, 1, 2, 2, 3, 4]))]
            low, high = self.pick(["0", "0", "0", "1", "3"]), self.pick(["n", "n", "n", "n + 1", "x.len"])
            top = high.replace("x.len", "len(x)")
            if self.back: f.body.append(St(Part(f"for i in rev {low}..{high}", (), f"for i in reversed(range({low}, {top})):", (), body)))
            elif self.chance(.15):
                f.body += [line(f"i := {low}", f"i = {low}"), St(Part(f"while i < {high}", (), f"while i < {top}:", (), body + [St(Part("i += 1", ("i += 1",)), why="step")]))]
            else: f.body.append(St(Part(f"for i in {low}..{high}", (), f"for i in range({low}, {top}):", (), body)))
        f.body.append(line('say "{s} {q} {r}"', "out_.append(f'{s} {q} {r}\\n')"))
        T, U = self.t, self.u
        f.params = [(Plain("x", f"[{T}]"), None), (Plain("y", f"[{U}]"), None), (Mut("a", f"[{T}]"), None), (Mut("b", f"[{U}]"), None),
                    (Plain("k", T), None), (Plain("m", U), None), (Plain("n", "int"), None), (Plain("d", "int"), None)]
        self.of_ = getattr(self, "of_", {})
        self.of_[i] = T, U
        return f

    def list_(self, name, t, n):
        lo, hi = limits(t)
        most = min(self.pick([5, 20, 50, 1000]), hi // 3)
        least = -most if lo and self.chance(.4) else 0
        if self.chance(.1): least, most = max(lo // 4, -(1 << 61)), hi // 4  # sums overflow after a few
        by, special = self.r.randrange(1, 90), None
        if n and self.chance(.25): special = self.r.randrange(n), self.pick([hi - self.r.randrange(12), lo + self.r.randrange(12), hi // 2 + 1])
        span = most - least + 1
        hz, py = f"{t}(i * {by} % {span} + {least})", f"i * {by} % {span} + {least}"
        if special: hz, py = f"if i == {special[0]} then {number(t, special[1])} else {hz}", f"{special[1]} if i == {special[0]} else {py}"
        return line(f"{name}: [{t}] = [{hz} for i in 0..{n}]", f"{name} = [{py} for i in range({n})]")

    def test(self, i):
        test, (t, u) = Fn(f"test{i}"), self.of_[i]
        for r in range(5):
            n = self.pick([0, 1, 2, 3, 5, 7, 8, 9, 15, 16, 17, 31, 33, 40, 64, 65, 70, 130])
            size = n + (12 if self.chance(.97) else 0)
            for l, lt in (("x", t), ("y", u), ("a", t), ("b", u)): test.body.append(self.list_(f"{l}{r}", lt, size))
            k, m, d = self.r.randrange(9), self.r.randrange(9), self.pick([0, 1, 2, 3, 7, 8, 9, 10, 11])
            args = f"x{r}, y{r}, a{r}{{0}}, b{r}{{0}}, {k}, {m}, {n}, {d}"
            test.body += [line(f"fn{i}({args.format('!')})", f"fn{i}({args.format('')})"),
                          line(f'say "{{sum_(a{r})}} {{sum_(b{r})}}"', f"out_.append(sum_(a{r}, {t!r}) + ' ' + sum_(b{r}, {u!r}) + '\\n')")]
        return test

    def make_types(self):
        super().make_types()
        self.model |= {"sum_": sum_}


if __name__ == "__main__":
    import sys
    g = Lists(int(sys.argv[1]), int(sys.argv[2]))
    print(source(g)[1 if "--model" in sys.argv else 0], end="")
