"""Random loops for run.py --only pairs: a round computes a root or a quotient from elements of a list of records,
then changes one element that every round changes and one of its own. build -O computes two rounds side by side
(llvm_pairs.h) if no round needs what the round before has stored. Here some rounds do need it, some places are
the same one, some lists are too short, so that a check fails in the middle, and some loops count in other ways.
"""
from chains import Plain
from gen import *
from rows import Mut

NAMES = "xyzuvwm"  # x y z are only read, u v w are changed, m is a weight
PRIME, MASK = 1099511628211, (1 << 64) - 1


class Pairs(Gen):
    def odd(self, usual, *others):
        """Mostly the usual form. How often another one: about one of these per loop, or many."""
        return self.pick(others) if self.chance(self.odd_) else usual

    def function(self, i):
        self.odd_ = self.pick([0, .1, .1, .4])
        f = Fn(f"fn{i}")
        self.begin(f, 0)
        single = self.chance(.25)
        el, rec, w, fuse = ("f32", "Pair9", "to_f32", "fuse9_") if single else ("f64", "Pair8", "", "fuse8_")
        root = "to_f32(math.sqrt({}))" if single else "math.sqrt({})"
        outer = self.chance(.5)
        fixed = "i" if outer else "k"

        def at(index, name):  # a field of an element: huz and model
            return f"b[{index}].{name}", f"b[ix(b, {index}, {LINE})][{NAMES.index(name)}]"
        moving = self.odd("j", "j", "j", "j + 1", "k", "n - 1 - j")
        first, second, squares = [], [], []
        for n, name in enumerate(self.r.sample("xyz", self.pick([1, 2, 2, 3]))):
            name = self.odd(name, "u", "v")  # a field that the loop changes: then the rounds have to wait
            (ah, ap), (bh, bp) = at(fixed, name), at(moving, name)
            first.append(line(f"d{n} := {ah} - {bh}", f"d{n} = {w}({ap} - {bp})"))
            first.append(line(f"p{n} := d{n} * d{n}", f"p{n} = {w}(d{n} * d{n})"))
            squares.append(f"p{n}")
        hz, py = squares[0], squares[0]
        for p in squares[1:] + [self.pick(["1.0", "0.125", "2.5"])]:
            hz, py = f"{hz} + {p}", f"{w}({py} + {p})"
        if self.chance(.2):  # the counter is part of it
            hz, py = f"{hz} + {el}(j)", f"{w}({py} + j)"
        carried = self.odd(False, True)
        if carried:  # what the round before has computed
            hz, py = f"{hz} + s", f"{w}({py} + s)"
        first.append(line(f"e := {hz}", f"e = {py}"))
        top, top_py = self.choose([(3, lambda: ("dt", "dt")), (2, lambda: at(moving, "m")), (1, lambda: at(fixed, "m")), (1, lambda: ("1.0", "1.0"))])
        hz, py = self.choose([(3, lambda: (f"{top} / sqrt(e)", f"{w}({top_py} / {root.format('e')})")),
                              (3, lambda: (f"{top} / (e * sqrt(e))", f"{w}({top_py} / {w}(e * {root.format('e')}))")),
                              (2, lambda: (f"{top} / e", f"{w}({top_py} / e)")),
                              (1, lambda: ("sqrt(e)", root.format("e"))),
                              (1, lambda: (f"{top} * e", f"{w}({top_py} * e)"))])  # no root and no quotient: nothing to gain
        first.append(line(f"q := {hz}", f"q = {py}"))
        if self.chance(.3):
            mh, mp = at(moving, "m")
            first.append(line(f"q2 := q * {mh}", f"q2 = {w}(q * {mp})"))
        else:
            first.append(line("q2 := q", "q2 = q"))

        def change(index, name, sign, value, how):
            h, slot, where = at(index, name)[0], f"b[i_][{NAMES.index(name)}]", f"i_ = ix(b, {index}, {LINE})"
            if how == "once":  # v = v - d * q: one rounding
                return line(f"{h} = {h} {sign} d0 * {value}", where, f"{slot} = {fuse}({'-' * (sign == '-')}d0, {value}, {slot})")
            if how == "twice":  # v -= d * q: the product is rounded first
                return line(f"{h} {sign}= d0 * {value}", where, f"{slot} = {w}({slot} {sign} {w}(d0 * {value}))")
            return line(f"{h} {sign}= {value}", where, f"{slot} = {w}({slot} {sign} {value})")
        names = self.r.sample("uvw", self.pick([1, 1, 2, 3]))
        for name in names:
            second.append(change(fixed, name, "-", "q2", self.pick(["once", "once", "twice", "plain"])))
        for name in names:
            second.append(change(moving, self.odd(name, "u", "w"), "+", "q", self.pick(["once", "once", "twice", "plain"])))
        if self.chance(.25):
            self.r.shuffle(second)
        if carried:
            second.append(line("s = s + q * 0.5", f"s = {fuse}(q, 0.5, s)"))
        elif self.chance(.3):
            second.append(line("s = q", "s = q"))  # the last one is wanted after the loop
        lo = self.odd("i + 1" if outer else "lo", "0", "lo", "k")
        hi = self.odd("n", "b.len", "hi")
        hi_py = "len(b)" if hi == "b.len" else hi
        head = self.odd((f"for j in {lo}..{hi}", f"for j in range({lo}, {hi_py}):"), (f"for j in rev {lo}..{hi}", f"for j in range({hi_py} - 1, {lo} - 1, -1):"),
                        (f"for j in {lo}..{hi} by 2", f"for j in range({lo}, {hi_py}, 2):"))
        loop = St(Part(head[0], (), head[1], (), first + second))
        if outer:
            loop = St(Part("for i in 0..n", (), "for i in range(0, n):", (), [loop]))
        f.body = [line(f"s: {el} = 0.25", "s = 0.25"), loop, line('say "{s}"', f"out_.append(text(s, {'F32' if single else 'F64'}) + '\\n')")]
        f.params = [(Mut("b", f"[{rec}]"), None)] + [(Plain(q, "int"), None) for q in ("n", "k", "lo", "hi")] + [(Plain("dt", el), None)]
        self.of_ = getattr(self, "of_", {})
        self.of_[i] = single
        return f

    def test(self, i):
        t, single = Fn(f"test{i}"), self.of_[i]
        rec, wide = ("Pair9", "f64(x)") if single else ("Pair8", "x")
        fields = ", ".join(f"p.{n}" for n in NAMES)
        for r in range(4):
            size = self.pick([0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 12, 17])
            n = size if self.chance(.8) else self.pick([0, max(0, size - 1), size + 1])  # sometimes past the end
            k = self.r.randrange(size) if size and self.chance(.9) else size
            lo = self.pick([0, 0, 1, 2, n // 2, n])
            hi = n if self.chance(.7) else self.pick([0, n // 2, max(0, n - 1)])
            dt = self.pick(["0.125", "0.01", "1.0", "0.3"])
            conv = "f32" if single else "f64"
            hz = f"{rec}({conv}(i % 7) * 0.75 - 2.0, {conv}(i * 3 % 5) + 0.25, {conv}(i % 3) * 0.5, 0.125, {conv}(i % 4), -0.5, 1.0 + {conv}(i % 3))"
            py = "[(i % 7) * 0.75 - 2.0, (i * 3 % 5) + 0.25, (i % 3) * 0.5, 0.125, float(i % 4), -0.5, 1.0 + (i % 3)]"
            t.body += [line(f"b{r} := [{hz} for i in 0..{size}]", f"b{r} = [{py} for i in range({size})]"),
                       line(f"fn{i}(b{r}!, {n}, {k}, {lo}, {hi}, {dt})", f"fn{i}(b{r}, {n}, {k}, {lo}, {hi}, {'to_f32(' + dt + ')' if single else dt})"),
                       line(f"h{r}: u64 = 7", f"h{r} = fold_(b{r})"),  # all that is not a number counts the same
                       St(Part(f"for p in b{r}", (), "if True:", (), [line(f"for x in [{fields}]: h{r} = (h{r} ^ bits(if x != x then 0.0 else {wide})) *% {PRIME}", "pass")])),
                       line(f'say "{{h{r}}}"', f"out_.append(h{r} + '\\n')")]
        return t

    def make_types(self):
        super().make_types()
        for name, part in (("Pair8", F64), ("Pair9", F32)):
            self.recs.append(Ty("rec", name, parts=[part] * len(NAMES), names=list(NAMES)))
        self.model |= {"fold_": fold_, "fuse8_": fuse8_, "fuse9_": fuse9_}


def fold_(b):  # all that is not a number counts the same: its bits differ from processor to processor
    h = 7
    for p in b:
        for x in p:
            h = (h ^ struct.unpack("<Q", struct.pack("<d", 0.0 if x != x else x))[0]) * PRIME & MASK
    return str(h)


def fuse8_(a, b, c):  # a * b + c with one rounding
    try:
        return math.fma(a, b, c)
    except (OverflowError, ValueError):
        return a * b + c  # too large or not a number: nothing to round


def fuse9_(a, b, c):
    return fma32(a, b, c) if math.isfinite(a) and math.isfinite(b) and math.isfinite(c) else to_f32(a * b + c)


if __name__ == "__main__":
    import sys
    g = Pairs(int(sys.argv[1]), int(sys.argv[2]))
    print(source(g)[1 if "--model" in sys.argv else 0], end="")
