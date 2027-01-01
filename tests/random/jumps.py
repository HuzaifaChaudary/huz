"""Random functions with loops that jump about in their lists, for run.py --only jumps: each round steps a number of
its own, looks where that number says and goes on one way or another with what it finds, as a union-find joining
random pairs does. build reads such places some rounds early (ahead.c, "early reads"): it foresees the later round,
a call and the first round of a `while` included.
Here the loop also stores into its lists, lets them get shorter, puts other lists into the variables, ends rounds early
and stops with an index that does not fit. Whatever the looks ahead see, the program must do what it does without them.

With a compiler from make CHECK=ir and HUZ_EARLY=always the loops look ahead however short their lists are.

Every third function is a helper, as in links.py; half of those walk along a list from a place they are given.
"""
from chains import Plain
from gen import *
from links import Links, TYPES
from rows import Mut

M64 = (1 << 64) - 1
MIN = -1 << 63


class Jumps(Links):
    per = 4

    def step(self, x):
        """Statements that step the number x: huz and model."""
        a = self.pick([6364136223846793005, 2862933555777941757, 3, 5])
        c = self.pick([1442695040888963407, 1, 7, 3037000493])
        k = self.r.random()
        if k < .45: return [line(f"{x} = {x} *% {a} +% {c}", f"{x} = ({x} * {a} + {c}) & {M64}")]
        if k < .6:
            return [line(f"{x} ^= {x} << 13", f"{x} ^= ({x} << 13) & {M64}"), line(f"{x} ^= {x} >> 7", f"{x} ^= {x} >> 7"),
                    line(f"{x} ^= {x} << 17", f"{x} ^= ({x} << 17) & {M64}")]
        if k < .75: return [line(f"half := {x} >> 1", f"half = {x} >> 1"), line(f"{x} = ({x} ^ half) *% {a}", f"{x} = (({x} ^ half) * {a}) & {M64}")]
        if k < .9 and self.rands:
            h, a, c = self.pick(self.rands)
            return [line(f"{x} = fn{h}({x})", f"{x} = fn{h}({x})")]
        return [line(f"{x} +%= {c}", f"{x} = ({x} + {c}) & {M64}")]

    def where(self, x):
        """A place that follows from x: huz and model."""
        n = self.size
        m = self.pick([n, n, n, n, n + 1, max(1, n - 1), 2 * n])
        sh = self.pick([1, 8, 33, 40, 55])
        if self.chance(.8): return f"int(({x} >> {sh}) % {m})", f"({x} >> {sh}) % {m}"
        return f"int({x} >> {sh}) % {m}", f"({x} >> {sh}) % {m}"

    def add(self, hz, py):
        """Statements that use data[hz]: mostly so that what stands there decides what the round does."""
        read, k, lim = f"data[ix(data, {py}, {LINE})]", self.r.random(), self.r.randrange(1, 3 * self.size + 2)
        if k < .3: return [line(f"sum += data[{hz}]", f"sum += {read}")]
        if k < .6: return [St(Part(f"if data[{hz}] > {lim}", (), f"if {read} > {lim}:", (), [line("sum += 1", "sum += 1")]))]
        if k < .8:  # through a name
            return [line(f"v := data[{hz}]", f"v = {read}"), St(Part(f"while v > {lim}", (), f"while v > {lim}:", (), [line(f"v -= {lim}", f"v -= {lim}")])), line("sum += v", "sum += v")]
        more = line(f"sum += data[{hz}]", f"sum += {read}")
        return [St(Part(f"if data[{hz}] % 2 == 1", (), f"if {read} % 2 == 1:", (), [more, line("continue", "continue")])), line("sum -= 1", "sum -= 1")]

    def use(self, x):
        """Statements of the round that use a place."""
        at, pat = self.where(x)
        add = self.add
        el = lambda hz, py: (self.index(f"next[{hz}]")[0], f"next[ix(next, {py}, {LINE})]")
        k = self.r.random()
        if k < .2: return add(at, pat)
        if k < .4: return add(*el(at, pat))
        if k < .5: return [line(f"at := {at}", f"at = {pat}")] + add("at", "at") + add(*el("at", "at"))
        if k < .55: return [line(f"at := {at}", f"at = {pat}"), line(f"sum += int(next[{el('at', 'at')[0]}]) % 100", f"sum += rem(next[ix(next, {el('at', 'at')[1]}, {LINE})], 100, {LINE}, {MIN})")]
        if k < .75 and self.walks.get(self.t):
            h = self.pick(self.walks[self.t])
            return [line(f"sum += fn{h}(next!, {at})", f"sum += fn{h}(next, {pat})")]
        if k < .85:
            v = self.value()
            e, p = self.num(v, self.py_of(v))
            return [line(f"next[{at}] = {e}", f"v_ = {p}", f"next[ix(next, {pat}, {LINE})] = v_")]
        c = self.pick([3, 5, 7])
        cond = f"sum % {c} == 1", f"rem(sum, {c}, {LINE}, {MIN}) == 1"
        what = self.pick([line("data.pop()", "if data: data.pop()"), line("next.pop()", "if next: next.pop()"), line("continue", "continue"), line("break", "break"),
                          line(f"data = [7: {self.size}]", f"data = [7] * {self.size}"), None])
        if what is None: return [self.change(1)]
        return [St(Part("if " + cond[0], (), "if " + cond[1] + ":", (), [what]))]

    def walk(self):
        """The loop: it steps its numbers and uses the places they lead to."""
        self.nw = getattr(self, "nw", 0) + 1
        x, y = f"x{self.nw}", f"y{self.nw}"
        two = self.chance(.25)
        a, b = self.pick([self.r.randrange(1, 1 << 40), 88172645463325252]), self.r.randrange(1, 1000)
        out = [line(f"{x}: u64 = {a}", f"{x} = {a}")]
        if two: out.append(line(f"{y}: u64 = {b}", f"{y} = {b}"))
        rounds = self.pick([1, 2, 3, 20, 40, 40, 300])
        body = []
        if self.chance(.15): body += self.use(x)  # a use of the last round's number
        body += self.step(x)
        body += self.use(x)
        if two: body += self.step(y) + self.use(y)
        for _ in range(self.pick([0, 0, 1, 1, 2])):
            body += self.pick([lambda: self.use(x), lambda: self.step(x) + self.use(x), lambda: self.use(y if two else x)])()
        if self.chance(.3):
            items = line(f"items := [j * 5 for j in 0..{rounds}]", f"items = [j * 5 for j in range({rounds})]")
            return out + [items, St(Part("for v in items", (), "for v in items:", (), body + [line("sum += v % 3", "sum += v % 3")]))]
        return out + [St(Part(f"for _ in 0..{rounds}", (), f"for _ in range({rounds}):", (), body))]

    def function(self, i):
        self.walks = getattr(self, "walks", {})
        self.rands = getattr(self, "rands", [])
        self.kind_ = getattr(self, "kind_", {})
        if i % 6 != 3: return super().function(i)
        f = Fn(f"fn{i}")
        if self.chance(.3):  # the next number
            a, c = self.pick([6364136223846793005, 3]), self.pick([1442695040888963407, 12345])
            f.params, f.ret = [(Plain("x", "u64"), None)], Plain("", "u64")
            f.body = [line(f"ret x *% {a} +% {c}", f"return (x * {a} + {c}) & {M64}")]
            self.kind_[i] = "rand", "u64", 0
            self.rands.append((i, a, c))
            return f
        t = self.t = self.pick(TYPES)
        el = self.index("l[at]")[0]
        f.params, f.ret = [(Mut("l", f"[{t}]"), None), (Plain("start", "int"), None)], Plain("", "int")
        f.body = [line("at := start", "at = start"), line("steps := 0", "steps = 0")]
        if self.chance(.6):  # to the root, and the way gets shorter
            body = [line(f"l[at] = l[{el}]", f"v_ = l[ix(l, l[ix(l, at, {LINE})], {LINE})]", f"l[ix(l, at, {LINE})] = v_"),
                    line(f"at = {el}", f"at = l[ix(l, at, {LINE})]"), line("steps += 1", "steps += 1")]
            f.body.append(St(Part(f"while {el} != at and steps < 4", (), f"while l[ix(l, at, {LINE})] != at and steps < 4:", (), body)))
        else:  # to the first element that is not small
            body = [line("at += 1", "at += 1"), line("steps += 1", "steps += 1")]
            f.body.append(St(Part(f"while at < l.len and {el} < 2 and steps < 4", (), f"while at < len(l) and l[ix(l, at, {LINE})] < 2 and steps < 4:", (), body)))
        f.body.append(line("ret at + steps", "return at + steps"))
        self.kind_[i] = "walks", t, self.pick([1, 2, 3, 5, 8, 12, 17, 40])
        self.walks.setdefault(t, []).append(i)
        return f

    def test(self, i):
        k = i // self.per
        kind, t, n = self.kind_[k]
        if kind not in ("rand", "walks"): return super().test(i)
        test = Fn(f"test{i}")
        if kind == "rand":
            v = self.pick([0, 1, 12345, (1 << 64) - 1, 1 << 63])
            test.body = [line(f'say "{{fn{k}({v})}}"', f"out_.append(f'{{fn{k}({v})}}\\n')")]
            return test
        self.t = t
        fill = self.pick(["j", f"{n - 1} - j", "j / 2", "0", f"(j + 1) % {n}", f"j * 2 % {n + 1}"])
        e, p = self.num(fill, fill.replace(" / ", " // "))
        start = self.pick([0, 0, 1, n - 1, n - 1, n, n + 1, -1])
        test.body = [line(f"l: [{t}] = [{e} for j in 0..{n}]", f"l = [{p} for j in range({n})]"),
                     line(f'say "{{fn{k}(l!, {start})}} {{l}}"', f"r_ = fn{k}(l, {start})", "out_.append(f'{r_} {l}\\n')")]
        return test


if __name__ == "__main__":
    import sys
    g = Jumps(int(sys.argv[1]), int(sys.argv[2]))
    print(source(g)[1 if "--model" in sys.argv else 0], end="")
