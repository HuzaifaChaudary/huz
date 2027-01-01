"""Random functions that call themselves, for run.py --only calls. build -O makes the first steps of such a function
where it is called: up to its first ways out. If none of them is taken it calls the rest of the function, which is a
function of its own (llvm_ends.h, rule `ends`). Here the first steps compute, read lists, overflow and divide by
nothing, the ways out give back what the steps found, and the rest stores, speaks and adds up what its calls give.
Whatever is moved in front of a call, the program must print the same and stop at the same line.

Where build -O copies a function into itself instead (rule `unroll`, on ARM also in loops), HUZ_NO=unroll shows the
other rule.
"""
from chains import Plain
from gen import *
from rows import Mut

MIN = -1 << 63
M32 = (1 << 32) - 1


class Calls(Gen):
    per = 4

    def steps(self, names):
        """First steps: statements that set the names h0, h1 from the parameters. names: what may be read."""
        out, made = [], []
        for k in range(self.pick([0, 1, 1, 2])):
            h, a = f"h{k}", self.pick(names + made)
            c = self.pick([2, 3, 5, 7, 1000003, 1 << 40])
            out.append(self.choose([
                (3, lambda: line(f"{h} := {a} * {c}", f"{h} = k_int({a} * {c}, {LINE})")),
                (3, lambda: line(f"{h} := {a} + bad", f"{h} = k_int({a} + bad, {LINE})")),
                (2, lambda: line(f"{h} := {a} % {c}", f"{h} = rem({a}, {c}, {LINE}, {MIN})")),
                (1, lambda: line(f"{h} := {a} / bad", f"{h} = div_int({a}, bad, {LINE})")),
                (2, lambda: line(f"{h} := depth * 2 - {a}", f"{h} = k_int(k_int(depth * 2, {LINE}) - {a}, {LINE})")),
            ]))
            made.append(h)
        return out, made

    def result(self, names):
        """What a way out gives back: huz and model."""
        a = self.pick(names)
        c = self.r.randrange(1, 9)
        return self.choose([(4, lambda: (a, a)), (2, lambda: (str(c), str(c))), (2, lambda: (f"{a} + {c}", f"k_int({a} + {c}, {LINE})")),
                            (1, lambda: (f"100 / ({a} - {c})", f"div_int(100, k_int({a} - {c}, {LINE}), {LINE})")),
                            (1, lambda: (f"{a} % {c}", f"rem({a}, {c}, {LINE}, {MIN})"))])

    def ways(self, names, give):
        """Ways out. One of them ends the recursion: depth goes down with every call. give: a result as a statement."""
        tests = [("depth <= 0", "depth <= 0")]
        for _ in range(self.pick([0, 0, 1, 1, 2])):
            a, c = self.pick(names), self.r.randrange(-3, 40)
            tests.append(self.choose([(3, lambda: (f"{a} < {c}", f"{a} < {c}")), (2, lambda: (f"{a} == {c}", f"{a} == {c}")),
                                      (2, lambda: (f"{a} % 3 == 1", f"rem({a}, 3, {LINE}, {MIN}) == 1")), (1, lambda: (f"{a} > bad", f"{a} > bad"))]))
        self.r.shuffle(tests)
        return [St(Part(f"if {hz}", (), f"if {py}:", (), [give()])) for hz, py in tests]

    def arg(self, names, i):
        """An argument that changes from call to call."""
        a = self.pick(names)
        return self.choose([(4, lambda: (f"{a} + {i}", f"k_int({a} + {i}, {LINE})")), (3, lambda: (f"{a} - {i} - 1", f"k_int(k_int({a} - {i}, {LINE}) - 1, {LINE})")),
                            (2, lambda: (f"{a} * 2 + {i}", f"k_int(k_int({a} * 2, {LINE}) + {i}, {LINE})")),
                            (2, lambda: (f"sum % 100 + {i}", f"k_int(rem(sum, 100, {LINE}, {MIN}) + {i}, {LINE})"))])

    def speak(self, me):
        return [St(Part("if n % 3 == 0", (), f"if rem(n, 3, {LINE}, {MIN}) == 0:", (), [line(f'say "{me} {{n}} {{depth}}"', f"out_.append(f'{me} {{n}} {{depth}}\\n')")]))] if self.chance(.4) else []

    def tree(self, f, me):
        """Numbers: a loop of calls, and their sum."""
        f.params, f.ret = [(Plain("n", "int"), None), (Plain("depth", "int"), None), (Plain("bad", "int"), None)], Plain("", "int")
        steps, made = self.steps(["n", "depth"])
        names = ["n", "depth", "bad"] + made

        def give():
            hz, py = self.result(names)
            return line(f"ret {hz}", f"return {py}")

        start = self.pick(["0", "0", "n"] + made)
        f.body = steps + self.ways(names, give) + [line(f"sum := {start}", f"sum = {start}")] + self.speak(me)
        m = self.pick([7, 1000, 1000003, 0])
        hz, py = self.arg(names, "i")
        call, pcall = f"{me}({hz}, depth - 1, bad)", f"{me}({py}, depth - 1, bad)"
        add = line(f"sum += {call} % {m}", f"sum = k_int(sum + rem({pcall}, {m}, {LINE}, {MIN}), {LINE})") if m else line(f"sum += {call}", f"sum = k_int(sum + {pcall}, {LINE})")
        rounds = self.pick([1, 2, 2, 3])
        f.body.append(St(Part(f"for i in 0..{rounds}", (), f"for i in range({rounds}):", (), [add])))
        if self.chance(.3):
            hz, py = self.arg(names, "1")
            f.body.append(line(f"sum += {me}({hz}, depth - 2, bad) % 5", f"sum = k_int(sum + rem({me}({py}, depth - 2, bad), 5, {LINE}, {MIN}), {LINE})"))
        hz, py = self.pick([("sum", "sum")] + [(f"sum + {h}", f"k_int(sum + {h}, {LINE})") for h in made])
        f.body.append(line(f"ret {hz}", f"return {py}"))

    def bits(self, f, me):
        """Sets of bits, as in a search for places on a board: the loop makes no round if nothing is free."""
        w = self.w = self.pick([3, 4, 5, 6])
        full = (1 << w) - 1
        f.params, f.ret = [(Plain("a", "u32"), None), (Plain("b", "u32"), None), (Plain("c", "u32"), None)], Plain("", "int")
        one = self.pick(["1", "1", "int(b % 3)"])
        f.body = [St(Part(f"if a == {full}", (), f"if a == {full}:", (), [line(f"ret {one}", f"return {one.replace('int(b % 3)', 'b % 3')}")])), line("n := 0", "n = 0")]
        free = self.pick(["a | b | c", "a | b | c", "a | b", "a | c"])
        f.body.append(line(f"free := {full} & ~({free})", f"free = {full} & ~({free})"))
        left, right = self.pick([1, 1, 2]), self.pick([1, 1, 2])
        m = self.pick([0, 0, 1000])
        call = f"{me}(a | bit, (b | bit) << {left}, (c | bit) >> {right})"
        pcall = f"{me}(a | bit, ((b | bit) << {left}) & {M32}, (c | bit) >> {right})"
        body = [line("bit := free & (~free + 1)", f"bit = free & ((~free & {M32}) + 1)"), line("free ^= bit", "free ^= bit"),
                line(f"n += {call} % {m}", f"n = k_int(n + rem({pcall}, {m}, {LINE}, {MIN}), {LINE})") if m else line(f"n += {call}", f"n = k_int(n + {pcall}, {LINE})")]
        if self.chance(.3): body.insert(2, St(Part("if bit == 2", (), "if bit == 2:", (), [line(f'say "{me} {{a}}"', f"out_.append(f'{me} {{a}}\\n')")])))
        f.body += [St(Part("while free != 0", (), "while free != 0:", (), body)), line("ret n", "return n")]

    def lists(self, f, me, mut):
        """A list that the first steps read, and that the rest may change."""
        f.params = [((Mut if mut else Plain)("data", "[int]"), None), (Plain("at", "int"), None), (Plain("depth", "int"), None), (Plain("bad", "int"), None)]
        f.ret = Plain("", "int")
        bang = "!" if mut else ""
        f.body = [line("v := data[at]", f"v = data[ix(data, at, {LINE})]")]
        names = ["v", "at", "depth", "bad"]

        def give():
            hz, py = self.result(names)
            return line(f"ret {hz}", f"return {py}")

        f.body += self.ways(names, give)
        if self.chance(.5): f.body.insert(1 + self.r.randrange(len(f.body)), St(Part("if v == 0", (), "if v == 0:", (), [line("ret 0", "return 0")])))
        f.body.append(line("sum := v", "sum = v"))
        if mut: f.body.append(self.pick([line("data[at] -= 1", f"data[ix(data, at, {LINE})] = k_int(data[ix(data, at, {LINE})] - 1, {LINE})"),
                                         line("data[at] = v / 2", f"data[ix(data, at, {LINE})] = div_int(v, 2, {LINE})"),
                                         line("data[depth] += v", f"v_ = k_int(data[ix(data, depth, {LINE})] + v, {LINE})", f"data[ix(data, depth, {LINE})] = v_")]))
        by = self.pick([1, 1, 2, 3, -1])
        rounds = self.pick([1, 2, 2, 3])
        where, pwhere = self.pick([(f"at + k * {by}", f"k_int(at + k_int(k * {by}, {LINE}), {LINE})"), ("v % 7 + k", f"k_int(rem(v, 7, {LINE}, {MIN}) + k, {LINE})")])
        add = line(f"sum += {me}(data{bang}, {where}, depth - 1, bad) % 1000", f"sum = k_int(sum + rem({me}(data, {pwhere}, depth - 1, bad), 1000, {LINE}, {MIN}), {LINE})")
        f.body += [St(Part(f"for k in 1..{rounds + 1}", (), f"for k in range(1, {rounds + 1}):", (), [add])), line("ret sum", "return sum")]

    def two(self, f, me):
        """Two results, which the callers take into names of their own."""
        f.params, f.ret = [(Plain("n", "int"), None), (Plain("depth", "int"), None), (Plain("bad", "int"), None)], Plain("", "(int, int)")
        steps, made = self.steps(["n", "depth"])
        names = ["n", "depth", "bad"] + made

        def give():
            (a, pa), (b, pb) = self.result(names), self.result(names)
            return line(f"ret ({a}, {b})", f"return ({pa}, {pb})")

        f.body = steps + self.ways(names, give) + [line("sum, other := n, 1", "sum, other = n, 1")]
        hz, py = self.arg(names, "i")
        if self.chance(.5):  # back into the names the arguments came from, crosswise too
            back = self.pick(["sum, other", "other, sum"])
            body = [line(f"{back} = {me}(sum % 50 + i, depth - 1, other % 9)", f"{back} = {me}(k_int(rem(sum, 50, {LINE}, {MIN}) + i, {LINE}), depth - 1, rem(other, 9, {LINE}, {MIN}))")]
        else:
            body = [line(f"x, y := {me}({hz}, depth - 1, bad)", f"x, y = {me}({py}, depth - 1, bad)"), line("sum += x % 1000", f"sum = k_int(sum + rem(x, 1000, {LINE}, {MIN}), {LINE})"),
                    line("other += y % 1000", f"other = k_int(other + rem(y, 1000, {LINE}, {MIN}), {LINE})")]
        rounds = self.pick([1, 2, 2, 3])
        f.body += [St(Part(f"for i in 0..{rounds}", (), f"for i in range({rounds}):", (), body)), self.pick([line("ret (sum, other)", "return (sum, other)"), line("ret (other, sum)", "return (other, sum)")])]

    def function(self, i):
        self.kind_ = getattr(self, "kind_", {})
        kind = self.kind_[i] = self.pick(["tree", "tree", "tree", "bits", "list", "mut", "two", "two"])
        f = Fn(f"fn{i}")
        if kind == "tree": self.tree(f, f.name)
        elif kind == "bits": self.bits(f, f.name)
        elif kind == "two": self.two(f, f.name)
        else: self.lists(f, f.name, kind == "mut")
        if kind == "bits": self.kind_[i] = f"bits{self.w}"
        return f

    def test(self, i):
        test, k = Fn(f"test{i}"), i // self.per
        kind = self.kind_[k]
        depth = self.pick([0, 1, 2, 3, 3, 4])
        bad = self.pick([0, 1, 2, 3, 7, -1, 1000, 1 << 40, 1 << 62])
        n = self.pick([0, 1, 2, 5, 9, 14, 40, -3, 1000, 1 << 61])
        if kind == "tree":
            test.body = [line(f"say fn{k}({n}, {depth}, {bad})", f"out_.append(f'{{fn{k}({n}, {depth}, {bad})}}\\n')")]
        elif kind.startswith("bits"):
            full = (1 << int(kind[4:])) - 1
            a, b, c = self.pick([(0, 0, 0), (0, 0, 0), (1, 0, 0), (0, 1, 2), (full, 0, 0), (full >> 1, 0, 0), (4, full, 0), (0, M32, 1), (1 << 31, 1 << 31, 1 << 31)])
            test.body = [line(f"say fn{k}({a}, {b}, {c})", f"out_.append(f'{{fn{k}({a}, {b}, {c})}}\\n')")]
        elif kind == "two":
            test.body = [line(f"x, y := fn{k}({n}, {depth}, {bad})", f"x, y = fn{k}({n}, {depth}, {bad})"), line('say "{x} {y}"', "out_.append(f'{x} {y}\\n')")]
        else:
            size = self.pick([1, 2, 5, 12, 40])
            fill = self.pick(["j * 3 + 1", f"(j * 7 + 3) % {size + 2}", "j % 4", f"{size} - j"])
            at = self.pick([0, 0, 1, size // 2, size - 1, size, -1])
            start = line(f"data := [{fill} for j in 0..{size}]", f"data = [{fill} for j in range({size})]")
            if kind == "mut":
                test.body = [start, line(f"say fn{k}(data!, {at}, {depth}, {bad})", f"out_.append(f'{{fn{k}(data, {at}, {depth}, {bad})}}\\n')"),
                             line('say "{data.len} {data[0]}"', f"out_.append(f'{{len(data)}} {{data[ix(data, 0, {LINE})]}}\\n')")]
            else:
                test.body = [start, line(f"say fn{k}(data, {at}, {depth}, {bad})", f"out_.append(f'{{fn{k}(data, {at}, {depth}, {bad})}}\\n')")]
        return test


if __name__ == "__main__":
    import sys
    g = Calls(int(sys.argv[1]), int(sys.argv[2]))
    print(source(g)[1 if "--model" in sys.argv else 0], end="")
