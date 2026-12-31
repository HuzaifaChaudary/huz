"""Random functions that call themselves with smaller or larger numbers for run.py --only steps: f(n - 2) +
f(n - 1) and what looks like it. The compiler may change the order of such calls (order_calls in llvm.c)
unless that can be seen: here there are checks of several kinds, texts, more parameters, and calls whose
arguments are used twice.
"""
from chains import Plain
from gen import *


class Steps(Gen):
    def function(self, i):
        t = self.pick([INT, INT, INT, INT, I32, U8, U64])
        f, name, k = Fn(f"fn{i}"), t.name, f"k_{t.name}"
        f.ret = t
        odd = self.pick([0, 0, .15, .5])  # how often something is not as usual
        up, two = self.chance(.2), self.chance(.35)  # two: a second parameter
        steps = [self.r.randrange(1, 5) for _ in range(self.pick([2, 2, 2, 3, 3, 4]))]
        if self.chance(.4):
            steps = sorted(set(steps), reverse=self.chance(.6))
        sign, body, names, uses = "-+"[up], [], [], []

        def own(hz, py, much):  # as it is, or by way of a name
            if not self.chance(much):
                return hz, py
            names.append(f"x{len(names)}")
            body.append(line(f"{names[-1]} := {hz}", f"{names[-1]} = {py}"))
            return names[-1], names[-1]

        def extra(hz, py):  # one more operation: other checks
            op, m = self.pick("*+/%"), self.r.randrange(1, 4)
            if op in "/%" and self.chance(.5):
                b, q = ("n", "n") if t is INT else (f"{name}(n)", f"c_{name}(n, {LINE})")
            else:
                b = q = str(m)
            model = {"*": f"{k}({py} * {q}, {LINE})", "+": f"{k}({py} + {q}, {LINE})", "/": f"div_{name}({py}, {q}, {LINE})", "%": f"rem({py}, {q}, {LINE}, {-1 << 63 if t is INT else 1})"}[op]
            return f"({hz} {op} {b})", model

        def call(s):
            a, p = own(f"n {sign} {s}", f"k_int(n {sign} {s}, {LINE})", .3)
            if a[0] == "x" and self.chance(.4):  # somebody else needs it before the call does
                body.append(line(f"z{len(uses)} := {a} ^ 5", f"z{len(uses)} = {a} ^ 5"))
                uses.append(f"z{len(uses)}")
            if two:
                b = "b" if not self.chance(odd) else self.pick(["b + 1", "b - 1", "n", a])
                a, p = f"{a}, {b}", f"{p}, " + (b if b in ("b", "n", p) else f"k_int({b}, {LINE})")
            hz, py = own(f"fn{i}({a})", f"fn{i}({p})", .3)
            return extra(hz, py) if self.chance(odd) else (hz, py)
        hz, py = call(steps[0])
        for s in steps[1:]:
            b, q = call(s)
            op = "+" if not self.chance(odd) else self.pick(["-", "+%", "^", "*", "max"])
            if op == "max":
                hz, py = f"max({hz}, {b})", f"max({py}, {q})"
            else:
                hz = f"({hz} {op} {b})"
                py = f"w_{name}({py} + {q})" if op == "+%" else f"({py} ^ {q})" if op == "^" else f"{k}({py} {op} {q}, {LINE})"
        if self.chance(odd):
            hz, py = extra(hz, py)
        for z in uses:
            hz, py = (f"({hz} ^ {z})", f"({py} ^ {z})") if t is INT else (f"({hz} ^ {name}%({z}))", f"({py} ^ w_{name}({z}))")
        end = self.pick([1, 1, 2, max(steps)])
        most = (1 << {INT: 63, I32: 31, U8: 8, U64: 64}[t]) - 1
        value = str(self.pick([1, 1, 2, most // 3, most // 40, most // 3000])) if t is not INT or self.chance(.7) else "n"
        first = [line(f"if n {'<>'[up]} {end}: ret {value}", f"if n {'<>'[up]} {end}: return {value}")]
        if self.chance(odd / 2):  # it stops with a text
            m = self.r.randrange(-3, 8)
            first.append(line(f'check n != {m}, "no {m}"', f"if n == {m}: raise Stop('no {m}', {LINE})"))
        if self.chance(.2):  # small numbers fail, each in its own way: the first call decides which error it is
            lo = "9223372036854775807"
            sg, v = ("", "n") if not up else ("-", "(-n)")

            def under(m):  # fails if v < m
                return f"-{lo} + ({sg}n - {m + 1})", f"k_int(-{lo} + k_int({v} - {m + 1}, {LINE}), {LINE})"
            low = abs(end) if not up else -end
            ms = [low + self.r.randrange(0, 4) for _ in "ab"]
            (a, p), (b, q) = under(ms[0]), under(ms[1])
            way = self.r.randrange(5)
            if way > 2 and t is INT and not up:  # one number fails here and its neighbour there: odd and even ways differ
                for d in (1, 0):
                    m = end + d
                    first.append(line(f"if n == {m}: ret {int(lo) - m + 1} + n", f"if n == {m}: raise Stop(OVERFLOW, {LINE})"))
            elif way == 0:  # the same error in two lines
                first += [line(f"w0 := {a}", f"w0 = {p}"), line(f"w1 := {b}", f"w1 = {q}")]
            elif way == 1:  # two errors in one line
                first.append(line(f"w0 := ({a}) ^ int(u8({sg}n - {ms[1]}))", f"w0 = {p} ^ c_u8({v} - {ms[1]}, {LINE})"))
            else:
                first.append(line(f"w0 := 100 / ({sg}n - {ms[0]}) ^ ({b})", f"w0 = div_int(100, {v} - {ms[0]}, {LINE}) ^ {q}"))
        f.body = first + body + [line(f"ret {hz}", f"return {py}")]
        f.params = [(Plain(q, "int"), None) for q in (["n", "b"] if two else ["n"])]

        # So far down (or up) that all calls together stay few.
        count, n = {}, 0
        while n < 40:
            v = n if not up else -n
            count[v] = 1 if (v > end if up else v < end) else 1 + sum(count.get(v + s if up else v - s, 1) for s in steps)
            if count[v] > 60000:
                break
            n += 1
        self.far = getattr(self, "far", {})
        self.far[i] = (n - 1, up, two)
        return f

    def test(self, i):
        t, (far, up, two) = Fn(f"test{i}"), self.far[i]
        t.body = [line('say "begin"', "out_.append('begin\\n')", f"globals()['fn{i}'] = memo_(fn{i})")]
        for n in sorted({0, 1, 2, 3, self.r.randrange(4, 9), far // 2, far}):
            a = f"{-n if up else n}" + f", {self.r.randrange(0, 5)}" * two
            t.body.append(line(f'say "{{fn{i}({a})}}"', f"out_.append(str(fn{i}({a})) + '\\n')"))
        return t

    def make_types(self):
        super().make_types()
        self.model |= {"memo_": memo_}


def memo_(f):
    known = {}

    def g(*a):
        if a not in known:
            try:
                known[a] = (f(*a), None)
            except Stop as e:
                known[a] = (None, e)
        v, e = known[a]
        if e:
            raise e
        return v
    return g


if __name__ == "__main__":
    import sys
    g = Steps(int(sys.argv[1]), int(sys.argv[2]))
    print(source(g)[1 if "--model" in sys.argv else 0], end="")
