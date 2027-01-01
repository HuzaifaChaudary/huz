"""Random functions with lists of indexes for run.py --only links: a list `next` whose elements say where to look in a
list `data`, as in a union-find, a linked list in an array or the neighbours in a grid. build -O follows what a program
stores into a list and how long a list gets, and leaves out the test of an index that comes out of one (ranges.c, "what
lists hold"). Here the lists are filled and changed in many ways, now and then with a number that does not fit or with
a list that got shorter, and then the program must stop at the same line as without any of that.

Every third function is a helper that stores into a list it is given, or returns a new one; the others call them.
"""
from chains import Plain
from gen import *
from rows import Mut

TYPES = ["u32", "u32", "int", "int", "u16", "u8", "i32"]


class Links(Gen):
    per = 4

    def num(self, hz, py=None):
        """The number as an element: huz and model."""
        py = py or hz
        return (hz, py) if self.t == "int" else (f"{self.t}({hz})", f"c_{self.t}({py}, {LINE})")

    def index(self, hz, py=None):
        """An element as a number."""
        return (hz, py or hz) if self.t == "int" else (f"int({hz})", py or hz)

    def value(self):
        n = self.size
        return self.choose([(5, lambda: str(self.r.randrange(n))), (2, lambda: str(n - 1)), (1, lambda: str(n)), (3, lambda: "bad"), (2, lambda: "p"),
                            (1, lambda: f"bad % {n}"), (1, lambda: f"(bad + {self.r.randrange(1, 9)}) / 2"), (1, lambda: "0")])

    def py_of(self, e):
        """The same expression for Python: % and / are those of huz."""
        if "%" in e:
            a, b = e.split(" % ")
            return f"rem({a}, {b}, {LINE}, {-1 << 63})"
        if "/" in e:
            a, b = e.split(" / ")
            return f"div_int(k_int{a[:-1]}, {LINE}), {b}, {LINE})"
        return e

    def place(self, l="next"):
        return self.choose([(4, lambda: (str(self.r.randrange(self.size)),) * 2), (3, lambda: ("p", "p")), (1, lambda: (f"{l}.len - 1", f"len({l}) - 1")), (1, lambda: ("0", "0"))])

    def change(self, depth=0):
        """One statement that changes the lists."""
        n, k = self.size, self.r.random()
        if k < .3:
            v = self.value()
            e, p = self.num(v, self.py_of(v))
            at, pat = self.place()
            return line(f"next[{at}] = {e}", f"v_ = {p}", f"next[ix(next, {pat}, {LINE})] = v_")
        if k < .42:
            v = self.value()
            e, p = self.num(v, self.py_of(v))
            return line(f"next.push({e})", f"next.append({p})")
        if k < .5: return line("next.pop()", "if next: next.pop()")
        if k < .58:
            (a, pa), (b, pb) = self.place(), self.place()
            return line(f"next.swap({a}, {b})", f"i_ = ix(next, {pa}, {LINE})", f"j_ = ix(next, {pb}, {LINE})", "next[i_], next[j_] = next[j_], next[i_]")
        if k < .63: return self.pick([line("next.sort()", "next.sort()"), line("next.reverse()", "next.reverse()")])
        if k < .7:  # the other list gets shorter, or is another one
            return self.pick([lambda: line("data.pop()", "if data: data.pop()"), lambda: line(f"data = [7: {n - 1}]", f"data = [7] * {n - 1}"),
                              lambda: line(f"data.truncate({n - 1})", f"del data[{n - 1}:]")])()
        if k < .8:  # all of them
            m = self.pick([n, n, n, n + 1, max(1, n - 1)])
            c = self.r.randrange(1, 6)
            e, p = self.num(f"({self.index('next[j]')[0]} + {c}) % {m}", f"rem(k_int(next[j] + {c}, {LINE}), {m}, {LINE}, {-1 << 63})")
            return St(Part("for j in 0..next.len", (), "for j in range(len(next)):", (), [line(f"next[j] = {e}", f"next[j] = {p}")]))
        if k < .92 and self.puts.get(self.t):
            h, kind = self.pick(self.puts[self.t])
            v = self.value()
            at, pat = self.place()
            if kind == "put": return line(f"fn{h}(next!, {at}, {v})", f"fn{h}(next, {pat}, {self.py_of(v)})")
            if kind == "make": return line(f"next = fn{h}({v}, {n})", f"next = fn{h}({self.py_of(v)}, {n})")
            return line(f"next = fn{h}(next, {v})", f"next = fn{h}(next, {self.py_of(v)})")
        if depth: return self.change(depth)
        st = self.change(1)
        c = self.pick(["bad > 3", f"bad >= {n}", "p == 1", "bad < 0", f"next.len > {n}", "p % 2 == 0"])
        return St(Part(f"if {c}", (), "if " + c.replace("next.len", "len(next)").replace("p % 2", f"rem(p, 2, {LINE}, {-1 << 63})") + ":", (), [st]))

    def walk(self):
        """The loop that uses the elements as indexes."""
        n, k = self.size, self.r.random()
        el, at = self.index("next[j]")[0], self.index("next[at]")[0]
        add = lambda hz, py: line(f"sum += data[{hz}]", f"sum += data[ix(data, {py}, {LINE})]")
        if k < .3: return [St(Part("for j in 0..next.len", (), "for j in range(len(next)):", (), [add(el, "next[j]")]))]
        if k < .4: return [St(Part("for v in next", (), "for v in next:", (), [add(self.index("v")[0], "v")]))]
        rounds = self.pick([1, 2, 3, n, 2 * n])
        start = self.pick(["0", "p", str(n - 1), f"bad % {n}"])
        first = line(f"at := {start}", f"at = {self.py_of(start)}")
        if k < .62:  # from one to the next
            return [first, St(Part(f"for _ in 0..{rounds}", (), f"for _ in range({rounds}):", (), [line(f"at = {at}", f"at = next[ix(next, at, {LINE})]"), add("at", "at")]))]
        if k < .8:  # to the root, and the way gets shorter
            body = [line(f"next[at] = next[{at}]", f"v_ = next[ix(next, next[ix(next, at, {LINE})], {LINE})]", f"next[ix(next, at, {LINE})] = v_"),
                    line(f"at = {at}", f"at = next[ix(next, at, {LINE})]"), line("steps += 1", "steps += 1")]
            return [first, line("steps := 0", "steps = 0"), St(Part(f"while {at} != at and steps < {rounds}", (), f"while next[ix(next, at, {LINE})] != at and steps < {rounds}:", (), body)), add("at", "at")]
        w = self.pick([2, 3, 4, 5, n])  # a grid: the neighbours to the left and to the right
        left = St(Part(f"if at % {w} > 0", (), f"if rem(at, {w}, {LINE}, {-1 << 63}) > 0:", (), [add("at - 1", f"k_int(at - 1, {LINE})")]))
        right = St(Part(f"if at % {w} < {w - 1}", (), f"if rem(at, {w}, {LINE}, {-1 << 63}) < {w - 1}:", (), [add("at + 1", f"k_int(at + 1, {LINE})")]))
        return [St(Part("for j in 0..next.len", (), "for j in range(len(next)):", (), [line(f"at := {el}", "at = next[j]"), left, right]))]

    def fill(self):
        n = self.size
        return self.choose([(3, lambda: "j"), (2, lambda: f"(j + {self.r.randrange(1, 9)}) % {n}"), (2, lambda: f"{n - 1} - j"), (1, lambda: "j / 2"), (1, lambda: "0"),
                            (1, lambda: f"j * {self.r.randrange(2, 7)} % {n}"), (.5, lambda: f"j * 2 % {n + 1}")])

    def function(self, i):
        self.puts = getattr(self, "puts", {})
        self.kind_ = getattr(self, "kind_", {})
        t = self.t = self.pick(TYPES)
        n = self.size = self.pick([1, 2, 3, 5, 8, 12, 17, 40])
        f = Fn(f"fn{i}")
        kind = self.pick(["put", "make", "keep"]) if i % 3 == 0 else "walk"
        self.kind_[i] = kind, t, n
        if kind == "put":  # stores where it is told to
            e, p = self.num("v")
            f.params = [(Mut("l", f"[{t}]"), None), (Plain("at", "int"), None), (Plain("v", "int"), None)]
            f.body = [self.pick([line(f"l[at] = {e}", f"v_ = {p}", f"l[ix(l, at, {LINE})] = v_"), line(f"l.push({e})", f"l.append({p})"),
                                 St(Part("if at > 0", (), "if at > 0:", (), [line(f"l[at - 1] = {e}", f"v_ = {p}", f"l[ix(l, at - 1, {LINE})] = v_")]))])]
        elif kind == "make":  # a new list of n numbers below v
            e, p = self.num("j % v", f"rem(j, v, {LINE}, {-1 << 63})")
            f.params, f.ret = [(Plain("v", "int"), None), (Plain("n", "int"), None)], Plain("", f"[{t}]")
            f.body = [line(f"l: [{t}] = []", "l = []"), St(Part("for j in 0..n", (), "for j in range(n):", (), [line(f"l.push({e})", f"l.append({p})")])), line("ret l", "return l")]
        elif kind == "keep":  # its own list comes back with one more
            e, p = self.num("v")
            f.params, f.ret = [(Own("l", f"[{t}]"), None), (Plain("v", "int"), None)], Plain("", f"[{t}]")
            f.body = [line(f"l.push({e})", f"l.append({p})"), line("ret l", "return l")]
        else:
            fill = self.fill()
            e, p = self.num(fill, fill.replace(" / ", " // "))
            f.params = [(Plain("bad", "int"), None), (Plain("p", "int"), None)]
            f.body = [line(f"data := [j * 3 + 1 for j in 0..{n}]", f"data = [j * 3 + 1 for j in range({n})]"),
                      line(f"next: [{t}] = [{e} for j in 0..{n}]", f"next = [{p} for j in range({n})]")]
            f.body += [self.change() for _ in range(self.pick([0, 1, 1, 1, 2, 2, 3]))]
            f.body.append(line("sum := 0", "sum = 0"))
            f.body += self.walk()
            if self.chance(.3): f.body += [self.change()] + self.walk()
            f.body.append(line('say "{sum} {next.len} {data.len}"', "out_.append(f'{sum} {len(next)} {len(data)}\\n')"))
        if kind != "walk": self.puts.setdefault(t, []).append((i, kind))
        return f

    def test(self, i):
        test, k = Fn(f"test{i}"), i // self.per
        kind, t, n = self.kind_[k]
        self.t = t
        bad = self.pick([0, 1, 2, n - 1, n - 1, n, n, n + 1, 2 * n, 255, 256, 65535, 65536, 70000, -1, -2, 1 << 40])
        p = self.pick([0, 0, 1, 1, 2, n - 1, n - 1, n, n + 1, -1])
        if kind == "walk":
            test.body = [line(f"fn{k}({bad}, {p})", f"fn{k}({bad}, {p})")]
            return test
        start = line(f"l: [{t}] = [{self.num('j')[0]} for j in 0..{n}]", f"l = list(range({n}))")
        v = self.pick([0, 1, n - 1, n, 255, 256, -1, 70000])
        if kind == "put": test.body = [start, line(f"fn{k}(l!, {p}, {v})", f"fn{k}(l, {p}, {v})")]
        elif kind == "make": test.body = [line(f"l := fn{k}({v}, {n})", f"l = fn{k}({v}, {n})")]
        else: test.body = [start, line(f"l = fn{k}(l, {v})", f"l = fn{k}(l, {v})")]
        test.body.append(line('say "{l.len} {l}"', "out_.append(f'{len(l)} {l}\\n')"))
        return test


class Own(Plain):
    mode = "own"


if __name__ == "__main__":
    import sys
    g = Links(int(sys.argv[1]), int(sys.argv[2]))
    print(source(g)[1 if "--model" in sys.argv else 0], end="")
