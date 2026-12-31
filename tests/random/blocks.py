"""Random programs about memory, for run.py --only blocks: lists and texts from a few hundred bytes to many
megabytes that are made, grow, shrink, move, get copied and freed, again and again, so that blocks of all
sizes are used a second time. What a list holds is seen through look_, which reads about 500 places of it.
"""
from array import array

from gen import *

TYPES = {"u8": ("B", 1), "i16": ("h", 2), "i32": ("i", 4), "int": ("q", 8), "f64": ("d", 8), "str": ("B", 1)}
SIZES = [300, 500, 511, 512, 513, 520, 600, 640, 641, 1000, 1024, 1025, 1500, 2000, 3000, 4096, 5000, 10000, 20000, 40000, 65535, 65536, 65537, 70000, 100000,
         200000, 262144, 262145, 300000, 1 << 20, (1 << 20) + 1, 3 << 20, 5 << 20, 16 << 20, 17 << 20]
LIB.update({
    "look_": ["fun look_[T](xs: [T]) str", "  h := xs.len", "  for i in 0..xs.len by xs.len / 500 + 1: h = h *% 31 +% int(xs[i])",
              "  if xs.len > 0: h = h *% 31 +% int(xs[xs.len - 1])", '  ret "{xs.len} {h}"'],
    "eat_": ["fun eat_[T](own xs: [T]) int", "  xs.push(xs[0])", "  ret xs.len"],
    "bigger_": ["fun bigger_[T](own xs: [T], more: [T]) [T]", "  xs.append(more)", "  ret xs"],
})


def row(t, n, b=0):  # n numbers: b, b + 1, ... b + 99, b, ...
    return (array(TYPES[t][0], range(b, b + 100)) * (n // 100 + 1))[:max(n, 0)]


def flat(t, n, v):
    return array(TYPES[t][0], [v]) * max(n, 0)


def look_(xs):
    h = len(xs)
    for x in xs[::len(xs) // 500 + 1]:
        h = h * 31 + int(x)
    if len(xs):
        h = h * 31 + int(xs[-1])
    return f"{len(xs)} {((h + (1 << 63)) & (1 << 64) - 1) - (1 << 63)}\n"


def put(xs, at, t, b):  # xs[at] is set for every place in the range at
    xs[at.start:at.stop:at.step] = row(t, len(range(*slice(at.start, at.stop, at.step).indices(len(xs)))), b)


class Blocks(Gen):
    def make_types(self):
        super().make_types()
        self.model |= {"array": array, "look_": look_, "row": row, "flat": flat, "put": put}

    def size(self, t, limit):
        """A number of elements, as huz and as Python, and the most it can be."""
        w = TYPES[t][1]
        n = self.pick([s for s in SIZES if s <= limit]) if self.chance(.5) else self.r.randrange(1, limit)
        n = max(1, n // w + self.pick([0, 0, 0, -1, 1]))
        if self.rounds_ and self.chance(.6):
            form = self.pick(["{n} * (r + 1)", "{n} + r * 40", "{n} / (r + 1)", "{n} - r * {n} / 10"])
            hz = form.replace("{n}", str(n // (self.rounds_ if "*" in form[:5] else 1)))
            return hz, hz.replace("/", "//"), n + self.rounds_ * 40
        return str(n), str(n), n

    def step_(self, limit):
        name, t = self.pick(self.vars_)
        same = [v for v, u in self.vars_ if u == t and v != name]
        w, text = TYPES[t][1], t == "str"
        n, pn, most = self.size(t, limit)
        self.work += most
        b = self.r.randrange(0, 20)
        bytes_ = f"{name}.bytes()" if text else name
        see = line(f"say look_({bytes_})", f"out_.append(look_({name}))")
        num = (lambda e: f"{e}" if t == "int" else f"{t}({e})")

        def make():
            if text:
                return self.pick([lambda: line(f'{name} = "{chr(48 + b)}".repeat({n})', f"{name} = flat('str', {pn}, {48 + b})"),
                                  lambda: line(f'{name} = "0123456789".repeat(({n}) / 10)', f"{name} = array('B', b'0123456789' * (({pn}) // 10))")])()
            v = self.pick(["0", "0", "0", str(b)])
            return self.pick([lambda: line(f"{name} = [{num(v)}: {n}]", f"{name} = flat({t!r}, {pn}, {v})"),
                              lambda: line(f"{name} = [{v}{'.0' if t == 'f64' else ''}: {n}]", f"{name} = flat({t!r}, {pn}, {v})"),
                              lambda: line(f"{name} = [{num(f'i % 100 + {b}')} for i in 0..{n}]", f"{name} = row({t!r}, {pn}, {b})")])()

        def push():
            x = f"u8(i % 100 + {b})" if text else num(f"i % 100 + {b}")
            return line(f"for i in 0..{n}: {name}.push({x})", f"{name}.extend(row({t!r}, {pn}, {b}))")

        def pop():
            return line(f"for _ in 0..{n}: {name}.pop()", f"del {name}[max(0, len({name}) - ({pn})):]")

        def cut():
            return line(f"{name}.truncate({n})", f"del {name}[{pn}:]")

        def clear():
            return self.pick([lambda: line(f"{name}.clear()", f"del {name}[:]"), lambda: line(f"{name} = {'[]' if not text else chr(34) * 2}", f"{name} = row({t!r}, 0)")])()

        def other():
            if not same:
                return None
            o = self.pick(same)
            c = self.r.randrange(6)
            grow = [line(f"{name} += {o}", f"{name} = {name} + {o}") if text else line(f"{name}.append({o})", f"{name} = {name} + {o}")]
            grow = [St(Part(f"if {name}.len + {o}.len < {limit // w}", (), f"if len({name}) + len({o}) < {limit // w}:", (), grow, inline=True))]
            if c < 2:
                return grow
            if c == 2:
                return line(f"{name} = copy {o}", f"{name} = {o}[:]")
            if c == 3:
                return line(f"swap({name}!, {o}!)", f"{name}, {o} = {o}, {name}")
            if c == 4:
                k = self.r.randrange(1, 5)
                return line(f"{name} = copy {o}[{o}.len / {k + 1}..{o}.len / {k}]", f"{name} = {o}[len({o}) // {k + 1}:len({o}) // {k}]")
            if text or self.rounds_:
                return None
            return [line(f"{name} = {o}", f"{name} = {o}"), line(f"{o} = [{num(b)}: {n}]", f"{o} = flat({t!r}, {pn}, {b})")]

        def write():
            by = self.pick([7, 97, 1021, 4099])
            if text:
                return None
            return line(f"for i in {b}..{name}.len by {by}: {name}[i] = {num(f'(i - {b}) / {by} % 100 + {b}')}", f"put({name}, slice({b}, None, {by}), {t!r}, {b})")

        def middle():
            if text:
                return None
            c = self.r.randrange(3)
            if c == 0:
                return line(f"{name}.insert({name}.len / 2, {num(b)})", f"{name}.insert(len({name}) // 2, {b})")
            return St(Part(f"if {name}.len > 1: {name}.remove({name}.len / {c + 1})", (), f"if len({name}) > 1:", (f"{name}.pop(len({name}) // {c + 1})",)))

        def nested():
            if not self.deep_ or t != "int":
                return None
            c = self.r.randrange(4)
            z = self.deep_
            if c < 2:
                return St(Part(f"if {z}.len < 6: {z}.push(copy {name})", (), f"if len({z}) < 6:", (f"{z}.append({name}[:])",)))
            if c == 2:
                return St(Part(f"if {z}.len > 0: {z}.remove(0)", (), f"if len({z}) > 0:", (f"{z}.pop(0)",)))
            return St(Part(f"if {z}.len > 0: {name} = must({z}.pop())", (), f"if len({z}) > 0:", (f"{name} = {z}.pop()",)))

        def give():
            if text:
                return None
            c = self.r.randrange(3)
            if c == 0:
                return line(f"{name} = bigger_({name}, [{num(b)}: {n}])", f"{name} = {name} + flat({t!r}, {pn}, {b})")
            if c == 1:
                return line(f"say eat_([{num(b)}: {n}])", f"out_.append(str({pn} + 1) + '\\n')")
            return St(Part("if true", (), "if True:", (), [line(f"t := [{num(b)}: {n}]", f"t = flat({t!r}, {pn}, {b})"), line(f"for i in 0..{n} by 50: t[i] = {num(1)}", f"t[::50] = flat({t!r}, len(t[::50]), 1)"),
                                                         line("say look_(t)", "out_.append(look_(t))")]))

        def room():
            return line(f"{name}.reserve({n})", "pass")
        s = self.choose([(6, make), (8, push), (4, pop), (3, cut), (3, clear), (7, other), (4, write), (3, middle), (3, nested), (3, give), (1, room)])
        return (s if isinstance(s, list) else [s]) + ([see] if self.chance(.6) else [])

    def function(self, i):
        f = Fn(f"fn{i}")
        self.begin(f, 0)
        self.rounds_, self.work, self.deep_ = 0, 0, None
        ts = self.r.sample(list(TYPES), self.pick([1, 2, 2]))
        self.vars_ = [(f"{'s' if t == 'str' else 'xs'}{k}", t) for k, t in enumerate(ts * 2 + ts[:1])]
        f.body = [line(f'{v} := ""' if t == "str" else f"{v}: [{t}] = []", f"{v} = row({t!r}, 0)") for v, t in self.vars_]
        if "int" in ts and self.chance(.6):
            self.deep_ = "zs"
            f.body.append(line("zs: [[int]] = []", "zs = []"))
        limit = self.pick([2000, 5000, 80000, 80000, 400000, 400000, 2 << 20, 6 << 20, 20 << 20])
        for _ in range(self.r.randrange(4, 14)):
            if self.work > 20000000:
                break
            if self.chance(.35):
                self.rounds_ = self.r.randrange(2, 7)
                before = self.work
                body = [s for _ in range(self.r.randrange(1, 6)) for s in self.step_(limit)]
                self.work = before + (self.work - before) * self.rounds_
                f.body.append(St(Part(f"for r in 0..{self.rounds_}", (), f"for r in range({self.rounds_}):", (), body)))
                self.rounds_ = 0
            else:
                f.body += self.step_(limit)
        f.body += [line(f"say look_({v}.bytes())" if t == "str" else f"say look_({v})", f"out_.append(look_({v}))") for v, t in self.vars_]
        if self.deep_:
            f.body.append(line("for z in zs: say look_(z)", "for z in zs: out_.append(look_(z))"))
        return f

    def test(self, i):
        t = Fn(f"test{i}")
        t.body = [line(f"fn{i}()", f"fn{i}()")]
        return t


if __name__ == "__main__":
    import sys
    g = Blocks(int(sys.argv[1]), int(sys.argv[2]))
    print(source(g)[1 if "--model" in sys.argv else 0], end="")
