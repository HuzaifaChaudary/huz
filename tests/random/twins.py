"""Random statements for run.py --only twins: fields of elements of a list of records are changed one after the
other. build -O computes two neighbouring fields together (llvm_twins.h) if two statements do the same to them.
Here most statements come in such pairs. Some only look like one: the second one needs what the first one stored,
the two elements may be the same one or neighbours, the fields lie apart or the other way round, a field is also
stored alone, or the list is too short, so that a check fails between them.
"""
from chains import Plain
from gen import *
from rows import Mut

NAMES = "abcdefg"
PRIME, MASK = 1099511628211, (1 << 64) - 1


class Twins(Gen):
    def odd(self, usual, *others):
        """Mostly the usual form. How often another one: about one of these per function, or many."""
        return self.pick(others) if self.chance(self.odd_) else usual

    def function(self, i):
        self.odd_ = self.pick([0, .08, .08, .3])
        f = Fn(f"fn{i}")
        self.begin(f, 0)
        single = self.chance(.3)
        el, rec, w, fuse = ("f32", "Twin9", "to_f32", "tfuse9_") if single else ("f64", "Twin8", "", "tfuse8_")
        root = "to_f32(math.sqrt(abs({})))" if single else "math.sqrt(abs({}))"
        looped = self.chance(.4)
        here, there = ("i", "k") if looped else ("k", "j")

        def at(index, n):  # a field of an element: huz and model
            return f"b[{index}].{NAMES[n]}", f"b[ix(b, {index}, {LINE})][{n}]"

        def leaf(index, kind, step):  # what a statement computes with; step 1: for the field behind
            if kind[0] == "field":
                return at(index, (kind[1] + step) % len(NAMES))
            if kind[0] == "two":  # another number for each of the two
                return (kind[1 + step % 2],) * 2
            return (kind[1],) * 2

        def kind_of():
            return self.choose([(3, lambda: ("same", self.pick(["s", "t", "0.5", "1.25", "3.0"]))), (2, lambda: ("two", "s", "t")),
                                (4, lambda: ("field", self.r.randrange(len(NAMES))))])

        def statement(index, n, shape, kinds, step):
            h, slot, where = at(index, n)[0], f"b[i_][{n}]", f"i_ = ix(b, {index}, {LINE})"
            (xh, xp), (yh, yp) = leaf(index, kinds[0], step), leaf(index, kinds[1], step)
            if shape == "once":  # one rounding
                sign = kinds[2]
                return line(f"{h} = {h} {sign} {xh} * {yh}", where, f"x_ = {xp}", f"y_ = {yp}", f"{slot} = {fuse}({'-' * (sign == '-')}x_, y_, {slot})")
            if shape == "twice":  # the product is rounded first
                sign = kinds[2]
                return line(f"{h} {sign}= {xh} * {yh}", where, f"x_ = {xp}", f"y_ = {yp}", f"{slot} = {w}({slot} {sign} {w}(x_ * y_))")
            if shape == "plain":
                return line(f"{h} {kinds[2]}= {xh}", where, f"x_ = {xp}", f"{slot} = {w}({slot} {kinds[2]} x_)")
            if shape == "scale":
                return line(f"{h} = {h} * {xh}", where, f"x_ = {xp}", f"{slot} = {w}({slot} * x_)")
            if shape == "share":
                return line(f"{h} = {h} / {xh}", where, f"x_ = {xp}", f"{slot} = {w}(tdiv_({slot}, x_))")
            if shape == "root":
                return line(f"{h} = sqrt(abs({h})) + {xh}", where, f"x_ = {xp}", f"{slot} = {w}({root.format(slot)} + x_)")
            if shape == "named":  # through a name: the next statement may compute with it
                self.names_ += 1
                q = f"q{self.names_}"
                if kinds[4] and step:  # it does: then the second statement needs the number of the first one
                    xh = xp = f"q{self.names_ - 1}"
                return [line(f"{q} := {h} * {xh}", where, f"x_ = {xp}", f"{q} = {w}({slot} * x_)"), line(f"{h} = {q}", where, f"{slot} = {q}")]
            if shape == "set":  # the field itself is not loaded
                return line(f"{h} = {xh} * {yh} + {kinds[3]}", where, f"x_ = {xp}", f"y_ = {yp}", f"{slot} = {fuse}(x_, y_, {kinds[3]})")
            return line(f"{h} = {xh}", where, f"{slot} = {xp}")  # alone: a plain store

        body, self.names_ = [], 0
        touch = line(f"z = z + {at(here, 0)[0]} + {at(there, 0)[0]}", f"z = {w}({w}(z + {at(here, 0)[1]}) + {at(there, 0)[1]})")
        for _ in range(self.pick([1, 2, 2, 3, 4])):
            shape = self.pick(["once", "once", "once", "twice", "twice", "plain", "scale", "share", "root", "set", "named", "local"])
            kinds = [kind_of(), kind_of(), self.pick("+-"), self.pick(["s", "t", "0.25"]), self.chance(.4)]
            n = self.r.randrange(len(NAMES) - 1)
            index = self.odd(here, there)
            if shape == "local":  # through the names m and u, which live on after the statements
                (h0, _), (h1, _), where, s0, s1 = at(index, n), at(index, n + 1), f"i_ = ix(b, {index}, {LINE})", f"b[i_][{n}]", f"b[i_][{n + 1}]"
                c = self.pick(["s", "t", "0.5"])
                how = self.pick(["carry", "carry", "waits", "waits", "renew", "crossed", "through"])
                if how == "carry":  # the second one changes a number that the first one computes with
                    body += [line(f"{h0} = {h0} * m", where, f"{s0} = {w}({s0} * m)"), line(f"m = {h1}", where, f"m = {s1}"),
                             line(f"{h1} = m * {c}", where, f"{s1} = {w}(m * {c})")]
                elif how == "waits":  # the second one computes with a number that the first one makes on its way
                    body += [line(f"m = {h0} * {c}", where, f"m = {w}({s0} * {c})"), line(f"{h0} = m * t", where, f"{s0} = {w}(m * t)"),
                             line(f"{h1} = {h1} * m * t", where, f"{s1} = {w}({w}({s1} * m) * t)")]
                elif how == "renew":  # between them the name gets a constant
                    body += [line(f"{h0} = {h0} * m", where, f"{s0} = {w}({s0} * m)"), line("m = 0.75", "m = 0.75"),
                             line(f"{h1} = {h1} * m", where, f"{s1} = {w}({s1} * m)")]
                elif how == "crossed":  # each name gets its last number from another statement
                    body += [line(f"m = {h0}", where, f"m = {s0}"), line(f"u = m * {c}", f"u = {w}(m * {c})"), line(f"{h0} = u", where, f"{s0} = u"),
                             line(f"u = {h1}", where, f"u = {s1}"), line(f"m = u * {c}", f"m = {w}(u * {c})"), line(f"{h1} = m", where, f"{s1} = m")]
                else:
                    body += [line(f"m = {h0} * {c}", where, f"m = {w}({s0} * {c})"), line(f"{h0} = m", where, f"{s0} = m"),
                             line(f"m = {h1} * {c}", where, f"m = {w}({s1} * {c})"), line(f"{h1} = m", where, f"{s1} = m")]
                continue
            how = self.odd("twin", "twin", "other element", "other element", "apart", "back", "reads", "other shape", "third", "stored alone")
            if how == "other element" and self.chance(.6):  # both elements are known to be there, and nothing is loaded
                shape, kinds[0], kinds[1] = "set", ("same", self.pick(["s", "t", "1.25"])), ("two", "s", "t")
                body.append(touch)
            body.extend(one(statement(index, n, shape, kinds, 0)))
            if how == "other element":
                body.extend(one(statement(there if index == here else here, n + 1, shape, kinds, 1)))
            elif how == "apart":
                body.extend(one(statement(index, (n + 2) % len(NAMES), shape, kinds, 1)))
            elif how == "back":
                body.extend(one(statement(index, (n - 1) % len(NAMES), shape, kinds, 1)))
            elif how == "reads":  # the second one loads the field that the first one stored
                body.extend(one(statement(index, n + 1, shape, [("field", n - 1), kinds[1]] + kinds[2:], 1)))
            elif how == "other shape":
                body.extend(one(statement(index, n + 1, self.pick(["once", "twice", "plain", "scale"]), kinds, 1)))
            else:
                body.extend(one(statement(index, n + 1, shape, kinds, 1)))
                if how == "third" and n + 2 < len(NAMES):
                    body.extend(one(statement(index, n + 2, shape, kinds, 2 if kinds[0][0] == "field" else 1)))
                if how == "stored alone":
                    body.insert(self.r.randrange(len(body) + 1), statement(index, n + self.pick([0, 1]), "alone", [("same", self.pick(["s", "t"])), kinds[1]] + kinds[2:], 0))
        if looped:
            head = self.odd(("for i in 0..n", "for i in range(0, n):"), ("for i in 0..b.len", "for i in range(0, len(b)):"), ("for i in rev 0..n", "for i in range(n - 1, -1, -1):"))
            body = [St(Part(head[0], (), head[1], (), body))]
        kind = "F32" if single else "F64"
        f.body = [line(f"m: {el} = s", "m = s"), line(f"u: {el} = t", "u = t"), line(f"z: {el} = 0.25", "z = 0.25")] + body
        f.body += [line('say "{m} {u} {z}"', f"out_.append(text(m, {kind}) + ' ' + text(u, {kind}) + ' ' + text(z, {kind}) + '\\n')")]
        f.params = [(Mut("b", f"[{rec}]"), None)] + [(Plain(q, "int"), None) for q in ("n", "k", "j")] + [(Plain(q, el), None) for q in ("s", "t")]
        self.of_ = getattr(self, "of_", {})
        self.of_[i] = single
        return f

    def test(self, i):
        t, single = Fn(f"test{i}"), self.of_[i]
        rec, wide = ("Twin9", "f64(x)") if single else ("Twin8", "x")
        fields = ", ".join(f"p.{n}" for n in NAMES)
        conv = "f32" if single else "f64"
        for r in range(4):
            size = self.pick([1, 2, 3, 4, 5, 8, 11]) if self.chance(.96) else 0
            n = size if self.chance(.85) else self.pick([0, max(0, size - 1), size + 1] if self.chance(.2) else [0, max(0, size - 1)])  # rarely past the end
            k = self.r.randrange(size) if size and self.chance(.97) else size
            j = k if self.chance(.3) else self.r.randrange(size) if size and self.chance(.97) else size
            s, u = self.pick(["0.125", "0.75", "-1.5", "3.0", "0.0"]), self.pick(["0.3", "2.0", "-0.01", "1.0"])
            hz = f"{rec}({conv}(i % 7) * 0.75 - 2.0, {conv}(i * 3 % 5) + 0.25, {conv}(i % 3) * 0.5, 0.125, {conv}(i % 4), -0.5, 1.0 + {conv}(i % 3))"
            py = "[(i % 7) * 0.75 - 2.0, (i * 3 % 5) + 0.25, (i % 3) * 0.5, 0.125, float(i % 4), -0.5, 1.0 + (i % 3)]"
            t.body += [line(f"b{r} := [{hz} for i in 0..{size}]", f"b{r} = [{py} for i in range({size})]"),
                       line(f"fn{i}(b{r}!, {n}, {k}, {j}, {s}, {u})", f"fn{i}(b{r}, {n}, {k}, {j}, {'to_f32(' + s + ')' if single else s}, {'to_f32(' + u + ')' if single else u})"),
                       line(f"h{r}: u64 = 7", f"h{r} = tfold_(b{r})"),  # all that is not a number counts the same
                       St(Part(f"for p in b{r}", (), "if True:", (), [line(f"for x in [{fields}]: h{r} = (h{r} ^ bits(if x != x then 0.0 else {wide})) *% {PRIME}", "pass")])),
                       line(f'say "{{h{r}}}"', f"out_.append(h{r} + '\\n')")]
        return t

    def make_types(self):
        super().make_types()
        for name, part in (("Twin8", F64), ("Twin9", F32)):
            self.recs.append(Ty("rec", name, parts=[part] * len(NAMES), names=list(NAMES)))
        self.model |= {"tfold_": tfold_, "tfuse8_": tfuse8_, "tfuse9_": tfuse9_, "tdiv_": tdiv_}


def one(x):
    return x if isinstance(x, list) else [x]


def tfold_(b):  # all that is not a number counts the same: its bits differ from processor to processor
    h = 7
    for p in b:
        for x in p:
            h = (h ^ struct.unpack("<Q", struct.pack("<d", 0.0 if x != x else x))[0]) * PRIME & MASK
    return str(h)


def tfuse8_(a, b, c):  # a * b + c with one rounding
    try:
        return math.fma(a, b, c)
    except (OverflowError, ValueError):
        return a * b + c  # too large or not a number: nothing to round


def tfuse9_(a, b, c):
    return fma32(a, b, c) if math.isfinite(a) and math.isfinite(b) and math.isfinite(c) else to_f32(a * b + c)


def tdiv_(a, b):  # a quotient as the processor gives it, also by zero
    if b != 0:
        return a / b
    if a != a or a == 0:
        return math.nan
    return math.copysign(math.inf, a) * math.copysign(1.0, b)


if __name__ == "__main__":
    import sys
    g = Twins(int(sys.argv[1]), int(sys.argv[2]))
    print(source(g)[1 if "--model" in sys.argv else 0], end="")
