"""Random loops that move the bits of bytes about and look them up in small tables for run.py --only bytes. On ARM,
build -O makes sixteen rounds of such a loop at once (llvm_bytes.h), if a round reads its bytes before it stores
them, stores every byte of its part of a list once and takes no index further than the table goes. Here many loops
are like that and the others are nearly: with a hole or a byte stored twice, a byte read after it was stored, a
table that is too short, bits of two bytes mixed where that cannot be followed. Lists are too short now and then.
"""
import types

from chains import Plain
from gen import *
from rows import Mut, sum_

SIZES = [16, 16, 32, 64, 64, 64, 128, 256, 256, 2, 8, 10, 100]


class Bytes(Gen):
    def place(self, l, by, off):
        at = f"{by} * i + {off}" if off else f"{by} * i"
        if by == 1: at = f"i + {off}" if off else "i"
        return f"{l}[{at}]", f"{l}[ix({l}, {at}, {LINE})]", at

    def leaf(self):
        """A byte that the round reads, or a name for one: huz, model, and the bits that may be set."""
        k = self.r.random()
        if self.temps and k < .3: return self.pick(self.temps)
        if k < .12 and self.inplace:  # the list that is stored to
            return *self.place("a", self.ka, self.r.randrange(self.ka) if not self.chance(self.odd) else self.r.randrange(2 * self.ka + 1))[:2], 255
        l, by = self.pick([("x", self.kx)] * 3 + [("y", self.ky)])
        off = self.r.randrange(by) if not self.chance(self.odd) else self.r.randrange(2 * by + 3)
        hz, py, _ = self.place(l, by, off)
        if l != "y" or not self.signed: return hz, py, 255
        n = self.r.randrange(8)  # a shift keeps the sign
        return (f"u8%({hz} >> {n})", f"({py} >> {n} & 255)", 255) if self.chance(.4) else (f"u8%({hz})", f"({py} & 255)", 255)

    def index(self, size, depth):
        """A place in a table of this size, as an int."""
        bits = size.bit_length() - 1
        fits = size == 1 << bits and not self.chance(self.odd)
        over = (2 << bits) - 1  # a mask that lets some places through that are not in the table
        if self.chance(.5):  # from one byte
            a, pa, m = self.byte(depth)
            if m < size and fits: return f"int({a})", pa
            if fits and bits < 8 and self.chance(.5):
                n = 8 - bits
                return f"int({a}) >> {n}", f"({pa} >> {n})"
            if not fits and self.chance(.7): return f"int({a}) % {size}", f"({pa} % {size})"
            m = (1 << bits) - 1 if fits else over
            return (f"int({a} & {m})", f"({pa} & {m})") if m < 256 and self.chance(.5) else (f"int({a}) & {m}", f"({pa} & {m})")
        w, pw, m = self.wide(depth)
        n = self.pick([k for k in range(24) if m >> k] or [0])
        if not fits and self.chance(.7): return f"({w} >> {n}) % {size}", f"(({pw} >> {n}) % {size})"
        k = (1 << bits) - 1 if fits else over
        if m >> n <= k and self.chance(.7): return (f"{w} >> {n}", f"({pw} >> {n})") if n else (w, pw)
        return (f"{w} >> {n} & {k}", f"({pw} >> {n} & {k})") if n else (f"{w} & {k}", f"({pw} & {k})")

    def piece(self, depth):
        """A byte, or some of its bits in another place."""
        if depth > 0 and self.luts and self.chance(.45):
            t, bytes_ = self.pick(self.luts)
            e, p = self.index(len(bytes_), depth - 1)
            a, pa, m = f"{t}[{e}]", f"{t}[ix({t}, {p}, {LINE})]", 255
        else:
            a, pa, m = self.leaf()
        for _ in range(self.pick([0, 0, 1, 1, 2])):
            k = self.r.random()
            if k < .35:
                n = self.r.randrange(1, 8)
                a, pa, m = f"({a} >> {n})", f"({pa} >> {n})", m >> n
            elif k < .7:
                n = self.r.randrange(1, 8)
                a, pa, m = f"({a} << {n})", f"({pa} << {n} & 255)", m << n & 255
            elif k < .9:
                c = self.pick([1, 3, 7, 15, 31, 63, 127, 128, 192, 240, 0x55, self.r.randrange(256)])
                a, pa, m = f"({a} & {c})", f"({pa} & {c})", m & c
            else:
                c, op = self.pick([1, 32, 128, 0x41]), "|" if not self.chance(self.odd) else "^"
                a, pa, m = f"({a} {op} {c})", f"({pa} {op} {c})", m | c
        return a, pa, m

    def byte(self, depth):
        """An expression of type u8. Where two bytes are joined, no bit comes from both, most of the time."""
        if depth > 0 and self.chance(.2):
            w, pw, m = self.wide(depth - 1)
            if self.chance(.7): return f"u8%({w})", f"w_u8({pw})", m & 255
            return f"u8({w} & 255)", f"({pw} & 255)", m & 255
        a, pa, m = self.piece(depth)
        for _ in range(self.pick([0, 0, 1, 1, 2]) if depth > 0 else 0):
            b, pb, mb = self.piece(depth - 1)
            if self.chance(self.odd):
                op = self.pick("|&^")
                a, pa, m = f"({a} {op} {b})", f"({pa} {op} {pb})", m | mb
                continue
            free = mb & ~m & 255
            if not free: continue
            if free != mb: b, pb = f"({b} & {free})", f"({pb} & {free})"
            a, pa, m = f"({a} | {b})", f"({pa} | {pb})", m | free
        return a, pa, m

    def wide(self, depth):
        """An expression of type int that is not negative and stays small."""
        a, pa, m = self.piece(depth)
        e, p = f"int({a})", pa
        if self.signed and self.chance(.3):  # a byte with a sign: its number may be below 0 until the mask
            hz, py, _ = self.place("y", self.ky, self.r.randrange(self.ky))
            n, m = self.pick([0, 1, 2, 3, 4, 5, 6, 7, 56, 59, 60, 62, 63]), self.pick([255, 63, 15, 0xff0, 0x1ff])
            e, p = f"(int({hz}) >> {n} & {m})", f"({py} >> {n} & {m})"
        for _ in range(self.pick([0, 1, 1, 2, 3])):
            k = self.r.random()
            if k < .4:
                n = self.pick([1, 2, 4, 6, 8, 8, 10, 12, 16, 18])
                if m << n >= 1 << 40: continue
                e, p, m = f"({e} << {n})", f"({p} << {n})", m << n
            elif k < .5:
                n = self.r.randrange(1, 9)
                e, p, m = f"({e} >> {n})", f"({p} >> {n})", m >> n
            elif k < .9:
                b, pb, mb = self.piece(depth - 1)
                n = self.pick([0, 0, 8, 16, 4, 6, 12])
                b, pb, mb = (f"(int({b}) << {n})", f"({pb} << {n})", mb << n) if n else (f"int({b})", pb, mb)
                if self.chance(self.odd):
                    op = self.pick("|+^&")
                else:
                    op, free = self.pick("|||+"), mb & ~m
                    if not free: continue
                    if free != mb: b, pb, mb = f"({b} & {free})", f"({pb} & {free})", free
                e, p, m = (f"({e} {op} {b})", f"({p} {op} {pb})", m | mb) if op != "+" else (f"({e} + {b})", f"k_int({p} + {pb}, {LINE})", m | mb | (m | mb) << 1)
            else:
                c = self.pick([63, 255, 0xfff, 0xff00, 0x3f000])
                e, p, m = f"({e} & {c})", f"({p} & {c})", m & c
        return e, p, m

    def function(self, i):
        r = self.r
        self.odd = self.pick([0, 0, 0, .1, .3])  # how often something is not as the rule wants it
        self.kx, self.ky, self.ka, self.kb = (self.pick([1, 1, 2, 3, 3, 4, 4] + [5] * (self.odd > 0)) for _ in range(4))
        self.inplace, self.signed = self.chance(.25), self.chance(.3)
        self.temps, self.luts = [], []
        f = Fn(f"fn{i}")
        self.begin(f, 0)
        for t in range(self.pick([1, 1, 2])):
            size = self.pick(SIZES)
            bytes_ = [r.randrange(256) for _ in range(size)]
            name = f"T{i}_{t}"
            self.consts.append((name, types.SimpleNamespace(name="str"), types.SimpleNamespace(hz='"' + "".join(f"\\x{b:02x}" for b in bytes_) + '"')))
            self.luts.append((f"t{t}", bytes_))
            f.body.append(line(f"t{t} := {name}.bytes()", f"t{t} = {bytes_}"))
        body = []
        stores = [("a", self.ka, c) for c in range(self.ka)]
        if self.chance(.3): stores += [("b", self.kb, c) for c in range(self.kb)]
        if len(stores) > 1 and self.chance(self.odd): stores.pop(r.randrange(len(stores)))
        if self.chance(self.odd): stores.append(self.pick(stores))
        if self.chance(self.odd): stores = [(l, by, c + self.pick([1, by, 7])) for l, by, c in stores]
        r.shuffle(stores)
        first = self.chance(.5)  # the values first, then the stores
        for j in range(self.pick([0, 0, 1, 2])):
            e, p, m = self.byte(self.pick([1, 2, 2]))
            body.append(line(f"v{j} := {e}", f"v{j} = {p}"))
            self.temps.append((f"v{j}", f"v{j}", m))
        values = []
        for j, (l, by, c) in enumerate(stores):
            e, p, _ = self.byte(self.pick([1, 2, 2, 3]))
            hz, _, at = self.place(l, by, c)
            if first and self.chance(.8):
                body.append(line(f"w{j} := {e}", f"w{j} = {p}"))
                values.append(line(f"{hz} = w{j}", f"{l}[ix({l}, {at}, {LINE})] = w{j}"))
            else:
                values.append(line(f"{hz} = {e}", f"v_ = {p}", f"{l}[ix({l}, {at}, {LINE})] = v_"))
        body += values
        low, high = self.pick(["0", "0", "0", "0", "1", "2"]), self.pick(["n", "n", "n", "n", f"x.len / {self.kx}"] + ["n + 1"] * (self.odd > 0))
        top = high.replace("x.len /", "len(x) //")
        f.body.append(St(Part(f"for i in {low}..{high}", (), f"for i in range({low}, {top}):", (), body)))
        f.params = [(Plain("x", "[u8]"), None), (Plain("y", "[i8]" if self.signed else "[u8]"), None), (Mut("a", "[u8]"), None), (Mut("b", "[u8]"), None), (Plain("n", "int"), None)]
        self.of_ = getattr(self, "of_", {})
        self.of_[i] = self.kx, self.ky, self.ka, self.kb, self.odd, self.signed
        return f

    def test(self, i):
        test, (kx, ky, ka, kb, odd, signed) = Fn(f"test{i}"), self.of_[i]
        for r in range(6):
            n = self.pick([0, 1, 2, 3, 15, 16, 17, 18, 19, 31, 32, 33, 34, 35, 47, 48, 49, 50, 64, 65, 66, 67, 70, 100, 130])
            for l, by in (("x", kx), ("y", ky), ("a", ka), ("b", kb)):
                size = max(0, n * by + (self.pick([0, 0, 1, by, 2 * by + 3, 40]) + (3 * by + 9 if odd and self.chance(.8) else 0) if self.chance(.985) else -self.r.randrange(1, 2 * by + 2)))
                mul, add = self.r.randrange(1, 255, 2), self.r.randrange(256)
                if l == "y" and signed:
                    test.body.append(line(f"{l}{r}: [i8] = [i8%(i * {mul} + {add}) for i in 0..{size}]", f"{l}{r} = [w_i8(i * {mul} + {add}) for i in range({size})]"))
                    continue
                test.body.append(line(f"{l}{r}: [u8] = [u8%(i * {mul} + {add}) for i in 0..{size}]", f"{l}{r} = [(i * {mul} + {add}) & 255 for i in range({size})]"))
            test.body += [line(f"fn{i}(x{r}, y{r}, a{r}!, b{r}!, {n})", f"fn{i}(x{r}, y{r}, a{r}, b{r}, {n})"),
                          line(f'say "{{sum_(a{r})}} {{sum_(b{r})}}"', f"out_.append(sum_(a{r}, 'u8') + ' ' + sum_(b{r}, 'u8') + '\\n')")]
        return test

    def make_types(self):
        super().make_types()
        self.model |= {"sum_": sum_}


if __name__ == "__main__":
    import sys
    g = Bytes(int(sys.argv[1]), int(sys.argv[2]))
    print(source(g)[1 if "--model" in sys.argv else 0], end="")
