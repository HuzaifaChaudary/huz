"""Random loops for run.py --only picks: a counter walks through a list and steps to the neighbour whose element is
smaller or larger, as a heap does that goes down to the smaller child (llvm_picks.h). The choice is written in
several ways, and in ways that only look like it: a step of two or the other way, two steps, an element that is no
neighbour or from another list, a value instead of an element, a place that has moved since. Lists are short and
long, and some walks leave their list.
"""
from gen import *
from chains import Plain

OPS = ["<", "<", "<", ">", ">", "<=", ">=", "==", "!="]


class Picks(Gen):
    def el(self, at):  # an element of hs: huz and Python
        return f"hs[{at}]", f"hs[ix(hs, {at}, {LINE})]"

    def choice(self, c, side, guard):
        """The if that moves the counter c to its neighbour at `side` (1 or -1), or something that only looks like it."""
        to = f"{c} + 1" if side > 0 else f"{c} - 1"
        op = self.pick(OPS)
        (a, pa), (b, pb) = self.el(to), self.el(c)
        if self.chance(.3):
            (a, pa), (b, pb) = (b, pb), (a, pa)
        step, pstep = (f"{c} += 1", f"{c} = {c} + 1") if side > 0 else (f"{c} -= 1", f"{c} = {c} - 1")
        more = ()
        spoil = self.pick([0] * 14 + [1, 2, 3, 4, 5, 6, 7, 8, 9])
        if spoil == 1:  # a step of two
            step, pstep = (f"{c} += 2", f"{c} = {c} + 2") if side > 0 else (f"{c} -= 2", f"{c} = {c} - 2")
        elif spoil == 2:  # no neighbour
            far = f"{c} + 2" if side > 0 else f"{c} - 2"
            a, pa = self.el(far)
        elif spoil == 3:  # a value that is carried along
            a, pa = f"{self.el_}%(b)", f"w_{self.el_}(b)"
        elif spoil == 4:  # two steps
            more = ("total +%= 1", "total = w_int(total + 1)")
        elif spoil == 6:  # a step away from the neighbour
            step, pstep = (f"{c} -= 1", f"{c} = {c} - 1") if side > 0 else (f"{c} += 1", f"{c} = {c} + 1")
        elif spoil == 7 and c != "i":  # the neighbour of another counter
            a, pa = self.el("i + 1")
        elif spoil == 8:  # an element of another list
            a, pa = f"ys[{to}]", f"ys[ix(ys, {to}, {LINE})]"
        elif spoil == 9:  # two places apart, and a step of two
            a, pa = self.el(f"{c} + 2" if side > 0 else f"{c} - 2")
            step, pstep = (f"{c} += 2", f"{c} = {c} + 2") if side > 0 else (f"{c} -= 2", f"{c} = {c} - 2")
        test, ptest = f"{a} {op} {b}", f"{pa} {op} {pb}"
        if guard:
            test, ptest = f"{guard} and {test}", f"{guard} and {ptest}"
        if more:
            return [St(Part(f"if {test}", (), f"if {ptest}:", (), [line(step, pstep), line(*more)]))]
        if spoil == 5:  # something else to do in the other case
            return [St(Part(f"if {test}", (), f"if {ptest}:", (), [line(step, pstep)]), Part("else", (), "else:", (), [line("total +%= 3", "total = w_int(total + 3)")]))]
        return [St(Part(f"if {test}: {step}", (), f"if {ptest}:", (pstep,)))]

    def named(self, first, other, guard, spoil):
        """The same with a name for each neighbour: `chosen = other` where `chosen` was `first`."""
        op = self.pick(OPS)
        (a, pa), (b, pb) = self.el(other), self.el(first)
        if self.chance(.3):
            (a, pa), (b, pb) = (b, pb), (a, pa)
        test, ptest = f"{a} {op} {b}", f"{pa} {op} {pb}"
        if guard:
            test, ptest = f"{guard} and {test}", f"{guard} and {ptest}"
        start = "2 * i + 2" if spoil == 1 else first  # 1: the counter is at the other neighbour already
        return [line(f"chosen := {start}", f"chosen = {start}"), St(Part(f"if {test}: chosen = {other}", (), f"if {ptest}:", (f"chosen = {other}",)))]

    def use(self, c):  # what a round does with the place it has chosen
        e, p = self.el(c)
        t = self.el_
        return self.choose([
            (4, lambda: [line(f"total = total *% 31 +% int%({e})", f"total = w_int(total * 31 + w_int({p}))")]),
            (2, lambda: [St(Part(f"if {e} == v: break", (), f"if {p} == v:", ("break",))), line(f"total +%= int%({e})", f"total = w_int(total + w_int({p}))")]),
            (2, lambda: [line(f"hs[i] = {e}", f"hs[ix(hs, i, {LINE})] = {p}"), line("total +%= 1", "total = w_int(total + 1)")]),
            (1, lambda: [line(f"total ^= {c}", f"total = total ^ {c}")]),
            (1, lambda: [])])

    def function(self, i):
        f = Fn(f"fn{i}")
        self.begin(f, 0)
        el = self.el_ = self.pick(["int", "int", "int", "u8", "i32", "u32", "i16", "u64"])
        shape = self.pick(["heap", "heap", "heap", "names", "names", "down", "up"])
        guarded = self.chance(.8)
        if shape == "heap":
            body = [line("c := 2 * i + 1", "c = 2 * i + 1"), St(Part("if c >= n: break", (), "if c >= n:", ("break",)))]
            body += self.choice("c", 1, "c + 1 < n" if guarded else "") + self.use("c") + [line("i = c", "i = c")]
            loop = Part("while true", (), "while True:", (), body)
        elif shape == "names":
            # 2: `right` lies next to another number, 3: `left` has moved since, 4: two places apart
            spoil = self.pick([0] * 10 + [1, 2, 3, 4])
            if not spoil and self.chance(.4):  # `right` is computed from `left` and lies below it; the counter starts at either
                body = [line("left := 2 * i + 2", "left = 2 * i + 2"), St(Part("if left >= n: break", (), "if left >= n:", ("break",))), line("right := left - 1", "right = left - 1")]
                body += self.named(*self.pick([("left", "right"), ("right", "left")]), "", 0)
            else:
                to = {2: "i + 1", 4: "left + 2"}.get(spoil, "left + 1")
                body = [line("left := 2 * i + 1", "left = 2 * i + 1"), St(Part("if left >= n: break", (), "if left >= n:", ("break",))), line(f"right := {to}", f"right = {to}")]
                if spoil == 3:
                    body.append(line("left += 1", "left = left + 1"))
                body += self.named("left", "right", "right < n" if guarded or spoil == 3 else "", spoil)
            body += self.use("chosen") + [line("i = chosen", "i = chosen")]
            loop = Part("while true", (), "while True:", (), body)
        elif shape == "down":
            body = self.choice("i", -1, "") + self.use("i") + [line("i -= 1", "i = i - 1")]
            loop = Part("while i > 1", (), "while i > 1:", (), body)
        else:
            body = self.choice("i", 1, "") + self.use("i") + [line("i += 1", "i = i + 1")]
            loop = Part("while i + 2 < n", (), "while i + 2 < n:", (), body)
        start = ("i := n - 1", "i = n - 1") if shape == "down" else ("i := lo", "i = lo")
        f.body = [line("hs := copy xs", "hs = list(xs)"), line("ys := [x ^ 5 for x in xs]", "ys = [x ^ 5 for x in xs]"), line("total := 0", "total = 0"), line(f"v := {el}%(b)", f"v = w_{el}(b)"), line(*start), St(loop),
                  line('say "{i} {total}"', "out_.append(f'{i} {total}\\n')")]
        f.body.append(line("say hs", "out_.append(str(hs) + '\\n')") if self.chance(.4) else line("if hs.len == 99: say 1", "pass"))
        self.heads_ = getattr(self, "heads_", {})
        self.heads_[i] = el
        f.params = [(Plain(n, t), None) for n, t in (("xs", f"[{el}]"), ("lo", "int"), ("n", "int"), ("b", "int"))]
        return f

    def test(self, i):
        t = Fn(f"test{i}")
        el = self.heads_[i]
        lo, hi = {"int": (-(1 << 63), (1 << 63) - 1), "u8": (0, 255), "i32": (-(1 << 31), (1 << 31) - 1), "u32": (0, (1 << 32) - 1), "i16": (-32768, 32767),
                  "u64": (0, (1 << 64) - 1)}[el]
        for size in self.r.sample([0, 1, 2, 3, 4, 5, 7, 8, 9, 12, 15, 16, 17, 23, 31, 33, 40, 57, 72, 100, 130, 200], 5):
            few = self.pick([2, 3, 9, 99, 0])  # how many different values: ties, or anything
            xs = [self.r.randrange(max(lo, -few), min(hi, few)) if few else self.pick([lo, hi, self.r.randrange(lo, hi), 1]) for _ in range(size)]
            a = self.pick([0, 0, 0, 1, 2, 5])
            n = max(0, size + (self.pick([0, 0, 0, -1, -3, 1]) if self.chance(.5) else 0))
            b = self.pick([0, 1, 2, 3, -1, 7])
            t.body.append(line(f"fn{i}({xs if xs else '[]'}, {a}, {n}, {b})", f"fn{i}({xs}, {a}, {n}, {b})"))
        return t


if __name__ == "__main__":
    import sys
    g = Picks(int(sys.argv[1]), int(sys.argv[2]))
    print(source(g)[1 if "--model" in sys.argv else 0], end="")
