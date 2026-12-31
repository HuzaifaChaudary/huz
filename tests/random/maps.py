"""Random programs about maps, for run.py --maps. The rest of the language comes from gen.py.

Most statements look at, change or remove an entry of a map, often the same entry several times in a row with
something in between: a search is not repeated if nothing has changed (HUZ_NO=twice). Text keys have lengths
around 16, where the layout of an entry changes. Maps grow to thousands of entries, shrink, are copied, moved,
compared and passed on, as variables and as parts of records.
"""
from gen import *

LONG = "abcdefghijklmnopqrstuvwxyz0123456789ABCDEFGH"
HELPERS = 8
LENGTHS = [0, 0, 1, 1, 2, 7, 8, 9, 15, 15, 16, 16, 16, 17, 17, 31, 32, 33, 40, 40]


def variables(e):  # that an expression names
    return ([e.root] if e.root is not None else []) + [v for k, _ in e.kids for v in variables(k)]


class Maps(Gen):
    def make_types(self):
        super().make_types()
        r = self.r
        self.combos = []
        for k in [STR, STR, self.pick([INT, INT, U8, I32, U64, tup(INT, INT)])]:
            v = self.pick([INT, INT, INT, U8, STR, STR, ls(INT), BOOL, F64, tup(STR, INT), opt(INT), box(INT), ls(STR)])
            self.combos.append(mp(k, v))
        self.tables = [Ty("rec", f"Rec{8 + i}", parts=[INT, t, STR], names=[f"{c}{8 + i}" for c in "abc"], pod=False) for i, t in enumerate(self.combos[:2])]
        self.pool = [ls(INT), ls(STR), opt(INT), opt(STR), tup(INT, STR)] + [t.el for t in self.combos if t.el.k not in ("int", "str", "bool", "float")]
        for i in range(HELPERS):  # small ones, called between two searches
            self.fns.append(self.helper(i))

    def var_type(self):
        return self.choose([(50, lambda: self.pick([INT, INT, STR, STR, U8, BOOL, F64])), (15, lambda: self.pick(self.pool))])

    # ---- keys
    def start(self, f, cost):
        self.begin(f, cost)
        self.arguments = False  # inside a test: calls only f
        words = []
        while len(words) < 7:
            w = LONG[:self.pick(LENGTHS)]
            c = self.r.randrange(6)
            if w and c < 3:  # the same but for one byte
                i = self.pick([0, len(w) - 1, len(w) // 2])
                w = w[:i] + self.pick(["_", "z", "\\0"]) + w[i + 1:]
            elif c == 3 and len(w) < 40:
                w += "\\0"  # not the same as the text without it
            words.append(w)
        self.some = {STR: words, INT: [0, 1, -1, 5, 8, 1 << 32, -(1 << 62), 1000, 31], U8: [0, 1, 7, 128, 255], I32: [0, -1, 7, 1 << 30, -5], U64: [0, 1, 8, 1 << 40, (1 << 64) - 1]}

    def key(self, t, d):
        """A key, without calls: some lines need it twice."""
        keep, self.quiet = self.quiet, True
        k = self.key_(t)
        self.quiet = keep
        return k

    def key_(self, t):
        if t.k == "tup":
            a, b = self.fit(self.num(INT, 0), -20, 20), self.lit(INT, self.pick([0, 1, 2]))
            return E(t, "(\x10, \x11)", "(\x10, \x11)", [(a, -1), (b, -1)])
        if self.chance(.55):
            vs = [v for v in self.visible() if v.t is t]
            if vs:
                v = self.pick(vs)
                self.touched.append(v)
                return self.whole(v)
        if t is STR and self.chance(.2):
            return self.txt(1)
        if t is STR and self.chance(.15):
            return self.mk(STR, '"{\x10}"', f"text(\x10, {self.ty(INT)})", [(self.num(INT, 0), -9)], 12, open=False)
        return self.lit(t, self.pick(self.some[t]))

    def kept(self, k):  # a key that is given to the map
        return E(k.t, "copy \x10", "\x10", [(k, 11)], p=11) if k.root is not None and not k.t.pod and self.chance(.6) else k

    # ---- maps
    def spots(self, change, t=None):
        res = []
        for v in self.visible():
            if change and not self.free(v):
                continue
            if v.t.k == "map" and t in (None, v.t):
                res.append((v, None))
            elif v.t in self.tables and t in (None, v.t.parts[1]):
                res.append((v, 1))
        return res

    def map_at(self, change, t=None):
        s = self.spots(change, t)
        if not s:
            return None
        v, part = self.pick(s)
        self.touched.append(v)
        e = self.whole(v)
        return e if part is None else self.step(e, ("f", part), 1)

    def entry(self, m, k):
        return E(opt(m.t.el), "\x10[\x11]", "\x10.get(\x11)", [(m, 12), (k, -9)], fresh=False)

    def opt_look(self, t, d):
        m = self.map_at(False) if self.chance(.8) else None
        if m is None or m.t.el is not t.el:
            return super().opt_look(t, d)
        return self.entry(m, self.key(m.t.key, d))

    def new_map(self, t, d):
        n = self.pick([0, 0, 1, 2, 3, 5, 9])
        kids = []
        keep, self.quiet = self.quiet, self.quiet or self.arguments
        for _ in range(n):
            k = self.key(t.key, 0)
            kids += [(self.kept(k), -1), (self.stored(t.el, 1), -1)]
        self.quiet = keep
        items = ", ".join(f"{slot(2 * i)}: {slot(2 * i + 1)}" for i in range(n))
        return E(t, "{" + items + "}", "{" + items + "}", kids)

    def val(self, t, d, typed=True):
        if t.k == "map" or t in self.tables:
            c = self.r.random()
            if c < .3:
                m = self.map_at(False, t) if t.k == "map" else self.place(t, d)
                if m is not None and m.t is t:
                    return E(t, "copy \x10", "cp(\x10)", [(m, 11)], p=11)
            if c < .45 and t.k == "map":
                e = self.moved(t)
                if e is not None:
                    return e
            if t.k == "map":
                return self.new_map(t, d)
            return E(t, f"{t.name}(\x10, \x11, \x12)", "[\x10, \x11, \x12]", [(self.stored(p, 1) if p.k != "map" else self.val(p, 1), -1) for p in t.parts])
        return super().val(t, d, typed)

    # ---- statements
    def inside(self, f, *args):
        """What f makes becomes a block: its names end there."""
        keep, outer = len(self.scope), self.block_vars
        self.block_vars = []
        b = f(*args)
        del self.scope[keep:]
        while self.leases and self.leases[-1][0] >= keep:
            self.leases.pop()[1].frozen -= 1
        self.block_vars = outer
        return b

    def statement(self):
        deep = len(self.loops) + self.nest
        big = 1 if deep < 3 else .2 if deep < 5 else 0
        return self.choose([
            (40, self.s_pair), (16, self.s_change), (8 * big, self.s_if_entry), (8 * big, self.s_if_has), (6, self.s_many), (5, self.s_walk),
            (4, self.s_new_map), (5, self.s_map_say), (4 * big, self.s_while_has), (3 * big, self.s_keys), (6, self.s_new_key), (3, self.s_same),
            (22, super().statement),
        ])

    def s_new_map(self):
        ts = [v for v in self.visible() if (v.t.k == "map" or v.t in self.tables) and self.free(v)]
        if ts and self.chance(.5):
            v = self.pick(ts)
            self.touched.append(v)
            keep, self.no_moves, v.dead = self.no_moves, True, True
            e = self.val(v.t, 1)
            self.no_moves, v.dead = keep, False
            return line(f"{v.hz} = \x10", f"{v.py}[0] = \x10", kids=[(e, -1)])
        t = self.pick(self.combos + self.tables)
        e = self.val(t, 1)
        v = self.declare(t)
        self.add(v)
        return line(f"{v.hz}: {t.name} = \x10", f"{v.py} = [\x10]", kids=[(e, -1)], spare=self.spare_let(v))

    def basic(self, t, typed):
        if t in self.tables:
            return E(t, f'{t.name}(0, {{}}, "")', "[0, {}, '']")
        return super().basic(t, typed)

    def s_new_key(self):
        t = self.pick(self.combos).key
        if t.k == "tup":
            return None
        vs = [v for v in self.visible() if v.t is t and self.free(v)]
        if vs and self.chance(.6):
            return self.change_key(self.pick(vs))
        e = self.key(t, 1)
        e = E(t, "copy \x10", "\x10", [(e, 11)], p=11) if t is STR and e.root is not None else e
        v = self.declare(t, lo=t.lo if t.k == "int" else None, hi=t.hi if t.k == "int" else None)
        self.add(v)
        return line(f"{v.hz}: {t.name} = \x10", f"{v.py} = [\x10]", kids=[(e, -1)], spare=self.spare_let(v))

    def change_key(self, v):
        v.known = None
        w = self.whole(v)
        self.touched.append(v)
        if v.t is STR:
            c = self.r.randrange(6)
            if c == 0:
                return line("\x10 += \x11", f"{v.py}[0] = \x10 + \x11", kids=[(w, 12), (self.lit(STR, self.pick(["x", "_", "z", LONG[:15]])), -1)]) if self.mult <= 50 else None
            if c == 1:
                return line("\x10.pop()", f"{v.py}[0] = \x10[:-1]", kids=[(w, 12)])
            if c == 2:
                return line("\x10.truncate(\x11)", f"{v.py}[0] = \x10[:\x11]", kids=[(w, 12), (self.lit(INT, self.pick([0, 1, 15, 16, 17])), -9)])
            if c == 3:
                return line("\x10.push(\x11)", f"{v.py}[0] += chr(\x11)", kids=[(w, 12), (self.lit(U8, self.pick([0, 97, 122])), -9)]) if self.mult <= 50 else None
        elif self.chance(.4):
            n = v.t.name
            return line("\x10 +%= \x11", f"{v.py}[0] = w_{n}(\x10 + \x11)", kids=[(w, 12), (self.lit(v.t, self.pick([1, 2, 8])), -1)])
        keep, v.dead = self.no_moves, True
        self.no_moves = True
        e = self.key(v.t, 0)
        self.no_moves, v.dead = keep, False
        e = E(STR, "copy \x10", "\x10", [(e, 11)], p=11) if v.t is STR and e.root is not None else e
        return line(f"{v.hz} = \x10", f"{v.py}[0] = \x10", kids=[(e, -1)])

    def s_change(self, m=None, k=None):
        """One entry changes."""
        m = m or self.map_at(True)
        if m is None:
            return None
        k = k or self.key(m.t.key, 1)
        el = m.t.el
        store = self.kept(k)
        c = self.r.random()
        if c < .2:
            return line("\x10.remove(\x11)", "\x10.pop(\x11, None)", kids=[(m, 12), (k, -9)])
        if c < .23:
            return line("\x10.clear()", "\x10.clear()", kids=[(m, 12)])
        if c < .6:
            if el.k == "int" and self.mult <= 200:
                e = self.lit(el, self.pick([1, 2, 5]))
                op = self.pick(["+", "+", "+%"])
                return line(f"\x10[\x11] {op}= \x12", "entry(\x10, \x13, 0)", f"\x10[\x13] = {'w' if op == '+%' else 'k'}_{el.name}(\x10[\x13] + \x12{'' if op == '+%' else ', ' + LINE})",
                            kids=[(m, 12), (store, -9), (e, -1), (k, -9)])
            if el is STR and self.mult <= 20:
                return line("\x10[\x11] += \x12", "\x10[entry(\x10, \x13, '')] += \x12", kids=[(m, 12), (store, -9), (self.literal(STR), -1), (k, -9)])
            if el.k == "list" and self.mult <= 100:
                return line("\x10[\x11].push(\x12)", "v_ = \x12", "\x10[entry(\x10, \x13, [])].append(v_)", kids=[(m, 12), (store, -9), (self.stored(el.el, 1), -1), (k, -9)])
            if el is F64:
                return line("\x10[\x11] *= \x12", "\x10[entry(\x10, \x13, 0.0)] *= \x12", kids=[(m, 12), (store, -9), (self.lit(F64, self.pick([.5, -1.0])), -1), (k, -9)])
        return line("\x10[\x11] = \x12", "v_ = \x12", "\x10[\x13] = v_", kids=[(m, 12), (store, -9), (self.stored(el, 1), -1), (k, -9)])

    def s_if_entry(self, m=None, k=None):
        """if v := m[k], or if v! := m[k] and a change in place."""
        mut = self.chance(.35)
        m = m or self.map_at(mut)
        if m is None:
            return None
        el = m.t.el
        k = k or self.key(m.t.key, 1)
        mut = mut and self.free(m.root)
        e = self.entry(m, k)
        v, lenders = self.borrowed(el, e, mut)
        if not mut and not el.pod:
            v.mode = "borrow"
        if mut:
            e.py = "(\x10, (lambda k_: k_ if k_ in \x10 else None)(\x11))"
        self.nest += 1
        has_else = self.chance(.5)
        blocks = self.arms([lambda: self.lend(lenders, lambda: self.block(self.small(), [v]))] + [lambda: self.block(self.small())] * has_else)
        self.nest -= 1
        tmp = f"q{self.fresh_id()}"
        if mut:
            pre, inside, head = [f"c{tmp}, k{tmp} = \x10"], [f"{v.py} = R(c{tmp}, k{tmp})"], f"if k{tmp} is not None:"
            if el.k == "opt":
                head = f"if k{tmp} is not None:"
        else:
            pre, inside, head = [f"h{tmp} = \x11 in \x12", f"{tmp} = \x10"], [f"{v.py} = [cp({tmp})]" if el.pod else f"{v.py} = [{tmp}]"], f"if h{tmp}:"
        kids = [(e, 0)] if mut else [(e, 0), (k, 5), (m, 5)]
        parts = [Part(f"if {v.hz}{'!' if mut else ''} := \x10", pre, head, inside, blocks[0], kids=kids, inline=self.chance(.3))]
        if has_else:
            parts.append(Part("else", (), "else:", (), blocks[1]))
        return St(*parts)

    def s_if_has(self, m=None, k=None):
        """if k in m: m[k] += 1 else m[k] = ..."""
        m = m or self.map_at(True)
        if m is None:
            return None
        k = k or self.key(m.t.key, 1)
        neg = self.chance(.3)
        test = E(BOOL, "\x11.has(\x10)" if self.chance(.2) else "\x10 in \x11", "(\x10 in \x11)", [(k, 5), (m, 12)], p=3)
        if neg:
            test = E(BOOL, "not (\x10)", "(not \x10)", [(test, -9)], p=2)
        if self.chance(.2):
            test = E(BOOL, "\x10 and \x11", "(\x10 and \x11)", [(test, 1), (self.boo(1), 2)], p=1)

        def arm(same):
            return lambda: self.inside(f, same)

        def f(same):
            if True:
                self.new_stmt()
                b = []
                if self.chance(.3):
                    b = self.statements(1)
                    if b and b[-1].why == "end":
                        return b
                if same or self.chance(.5):
                    self.new_stmt()
                    self.touched += [m.root]
                    s = self.s_change(m, k) if self.free(m.root) and self.there([m.root] + variables(k)) else None
                    b += [s] if s else []
                return b or self.statements(1)
        self.nest += 1
        blocks = self.arms([arm(True)] + [arm(True)] * self.chance(.6))
        self.nest -= 1
        return self.if_parts([test], blocks)

    def s_while_has(self):
        """while k in m: k changes, or the entry goes."""
        m = self.map_at(True)
        if m is None or self.mult > 20 or m.t.key.k == "tup":
            return None
        ks = [v for v in self.visible() if v.t is m.t.key and self.free(v) and v is not m.root]
        if not ks:
            return None
        v = self.pick(ks)
        v.known = None
        w = self.whole(v)
        n = v.t.name
        self.cost += 100 * self.mult
        step = self.pick([
            line("\x10.remove(\x11)", "\x10.pop(\x11, None)", kids=[(m, 12), (w, -9)]),
            line('\x10 += "x"', f"{v.py}[0] += 'x'", kids=[(w, 12)]) if v.t is STR else line("\x10 +%= 1", f"{v.py}[0] = w_{n}(\x10 + 1)", kids=[(w, 12)]),
        ])
        test = E(BOOL, "\x10 in \x11", "(\x10 in \x11)", [(w, 5), (m, 5)], p=3)
        n1 = self.declare(INT)
        n1.hz = n1.py
        count = line(f"{n1.hz} := 0", f"{n1.py} = [0]")
        guard = line(f"{n1.hz} += 1", f"{n1.py}[0] += 1")
        guard.why = step.why = "step"
        stop = St(Part(f"if {n1.hz} > 300: break", [f"if {n1.py}[0] > 300: break"]), why="step")
        self.touched = []
        return [count, St(Part("while \x10", (), "while \x10:", (), [guard, stop, step], kids=[(test, 0)]))]

    def s_pair(self):
        """Several looks at one entry and changes of it, with other things in between."""
        s = self.spots(False)
        if not s:
            return None
        v, part = self.pick(s)
        m = self.whole(v) if part is None else self.step(self.whole(v), ("f", part), 1)
        k = self.key(m.t.key, 1)
        while k.kids and self.chance(.8):  # mostly names and literals
            k = self.key(m.t.key, 1)
        owner, used = k.root, [v] + variables(k)
        res = []
        for i in range(self.pick([2, 2, 3, 3, 4])):
            if not self.there(used):
                break
            if i:
                c = self.r.random()
                self.new_stmt()
                b = None
                if c < .12 and owner is not None and owner is not v and owner.t is m.t.key and self.free(owner):
                    b = self.change_key(owner)
                elif c < .3 and self.free(v):
                    b = self.s_change(m)
                elif c < .42:
                    b = self.s_call()
                elif c < .55:
                    b = self.statement()
                if b:
                    res += b if isinstance(b, list) else [b]
                    if res[-1].why == "end":
                        return res
                    if not self.there(used):
                        break
            self.new_stmt()
            self.touched += [v] + ([owner] if owner else [])
            s = self.look_or_change(m, k)
            if s:
                res += s if isinstance(s, list) else [s]
                if res[-1].why == "end":
                    return res
        return res or None

    def there(self, vs):  # still visible, not moved away
        now = self.visible()
        return all(v in now for v in vs)

    def look_or_change(self, m, k):
        el = m.t.el
        free = self.free(m.root)
        deep = len(self.loops) + self.nest
        big = 1 if deep < 3 else .2 if deep < 5 else 0
        return self.choose([
            (8 * free, lambda: self.s_change(m, k)),
            (5 * big, lambda: self.s_if_entry(m, k)),
            (4 * big * free, lambda: self.s_if_has(m, k)),
            (3, lambda: self.look_say(m, k)),
            (3, lambda: self.look_let(m, k)),
        ])

    def look_say(self, m, k):
        c = self.r.randrange(4)
        if c == 0:
            return line('say "{\x11 in \x10} {\x10.len}"', f"out_.append(text(\x11 in \x10, {self.ty(BOOL)}) + ' ' + text(len(\x10), {self.ty(INT)}) + '\\n')", kids=[(m, 12), (k, 5)])
        if c == 1:
            return line('say "{\x10} {\x11.len}"', f"out_.append(text(\x10, {self.ty(opt(m.t.el))}) + ' ' + text(len(\x11), {self.ty(INT)}) + '\\n')", kids=[(self.entry(m, k), -9), (m, 12)])
        if c == 2:
            return line("say \x10 != none", f"out_.append(text(\x11 in \x12, {self.ty(BOOL)}) + '\\n')", kids=[(self.entry(m, k), 5), (k, 5), (m, 5)]) if m.t.el.k != "opt" else None
        return line("say \x10", f"out_.append(text(\x10, {self.ty(opt(m.t.el))}) + '\\n')", kids=[(self.entry(m, k), -1)])

    def look_let(self, m, k):
        t = m.t.el
        if t.k not in ("int", "bool", "float", "str"):
            return None
        d = self.literal(t)
        e = E(t, "\x10 or \x11", "(lambda o_: \x11 if o_ is None else o_)(\x10)", [(self.entry(m, k), 1), (d, 1)], p=0, fresh=t is not STR)
        if t is STR:
            e = E(t, "copy (\x10)", "\x10", [(e, -9)], p=11)
        v = self.declare(t, lo=t.lo if t.k == "int" else None, hi=t.hi if t.k == "int" else None)
        if t.k == "float":
            v.lo, v.hi = -1e6, 1e6
        v.big = t is STR
        self.add(v)
        return line(f"{v.hz}: {t.name} = \x10", f"{v.py} = [\x10]", kids=[(e, -1)], spare=self.spare_let(v))

    def s_map_say(self):
        m = self.map_at(False)
        return self.show_map(m) if m is not None and self.mult <= 5 else None

    def show_map(self, m):
        self.shows.setdefault(m.t.name, (len(self.shows), m.t))
        n = self.shows[m.t.name][0]
        return line(f"say show{n}(\x10)", f"out_.append(show{n}([\x10]) + '\\n')", kids=[(m, -1)])

    def s_same(self):
        m = self.map_at(False)
        if m is None:
            return None
        o = self.map_at(False, m.t)
        neg = self.chance(.3)
        return line(f"say \x10 {'!=' if neg else '=='} \x11", f"out_.append(text(\x10 {'!=' if neg else '=='} \x11, {self.ty(BOOL)}) + '\\n')", kids=[(m, 5), (o, 5)])

    def s_many(self):
        """Many entries come or go: the map grows, and holes are left behind."""
        m = self.map_at(True)
        ns = [n for n in (7, 8, 9, 14, 15, 28, 29, 100, 300, 1000, 3000) if self.cost + self.mult * n * 3 <= self.max_cost]
        if m is None or not ns:
            return None
        n = self.pick(ns)
        self.cost += self.mult * n * 2
        i = f"i{self.fresh_id()}"
        t, el = m.t.key, m.t.el
        if t is STR:
            pre = self.pick(["", "k", "abcdefghijkl", "abcdefghijklm", "a key of 17 bytes", LONG])
            key, pk = f'"{pre}{{{i}}}"', f"'{pre}' + str({i})"
        elif t.k == "tup":
            key, pk = self.pick([(f"({i}, 0)", f"({i}, 0)"), (f"({i} % 9, {i})", f"({i} % 9, {i})")])
        else:
            c = self.pick([1, 1, 3, 8, 1024] + ([1 << 32] if t.bits == 64 else []))
            key, pk = (f"{t.name}%({i} * {c})", f"w_{t.name}({i} * {c})") if t is not INT else (f"{i} * {c}", f"{i} * {c}")
        by = self.pick([1, 1, 2, 3])
        over = f"for {i} in 0..{n}" + (f" by {by}" if by > 1 else "")
        head = f"for {i} in range(0, {n}, {by}):"
        if self.chance(.35):
            return St(Part(f"{over}: \x10.remove({key})", (), head, (f"\x10.pop({pk}, None)",), kids=[(m, 12)]))
        if el.k == "int" and self.chance(.3):
            return St(Part(f"{over}: \x10[{key}] +%= 1", (), head, (f"entry(\x10, {pk}, 0)", f"\x10[{pk}] = w_{el.name}(\x10[{pk}] + 1)"), kids=[(m, 12)]))
        v, pv = {"int": (f"{el.name}%({i})", f"w_{el.name}({i})") if el.k == "int" and el is not INT else (i, i), "str": (f'"v{{{i}}}"', f"'v' + str({i})"), "bool": (f"{i} % 2 == 0", f"{i} % 2 == 0"),
                 "float": (f"f64({i})", f"float({i})"), "list": (f"[{i}]", f"[{i}]") if el.k == "list" and el.el is INT else ('["x"]', "['x']"), "tup": (f'("t", {i})', f"['t', {i}]"),
                 "opt": (f"some_{self.tag(opt(INT))}({i})", i) if el.k == "opt" else None, "box": (f"box {i}", f"[{i}]")}[el.k]
        return St(Part(f"{over}: \x10[{key}] = {v}", (), head, (f"\x10[{pk}] = {pv}",), kids=[(m, 12)]))

    def s_walk(self):
        """for k, v in m, in no particular order."""
        change = self.chance(.3)
        m = self.map_at(change)
        if m is None or self.mult > 20:
            return None
        self.cost += 200 * self.mult
        t, el = m.t.key, m.t.el
        k, x, n = f"k{self.fresh_id()}", f"v{self.fresh_id()}", f"n{self.fresh_id()}"
        a, pa = (f"{k}.len", f"len({k})") if t is STR else (f"{k}.0", f"{k}[0]") if t.k == "tup" else (f"int%({k})", f"w_int({k})")
        num = {"int": (f"int({x})", x), "str": (f"{x}.len", f"len({x})"), "list": (f"{x}.len", f"len({x})"), "bool": (f"(if {x} then 1 else 0)", f"({x} * 1)"),
               "float": (f"int({x} * 2.0)", f"int({x} * 2.0)"), "tup": (f"{x}.1", f"{x}[1]"), "box": (f"{x}.it", f"{x}[0]"), "opt": (f"({x} or 3)", f"(3 if {x} is None else {x})")}[el.k]
        up = {"int": (f"{x} = {x} +% 1", f"w_{el.name}({x} + 1)"), "str": (f'{x} += "+"', f"{x} + '+'"), "bool": (f"{x} = not {x}", f"not {x}"), "float": (f"{x} = -{x}", f"-{x}")}.get(el.k)
        if el is U64:
            num = (f"{x} % 100", f"{x} % 100")
            num = (f"int({x} % 100)", num[1])
        first = line(f"{n} := 0", f"{n} = 0")
        last = line(f'say "{{{n}}}"', f"out_.append(str({n}) + '\\n')")
        if change and up and self.free(m.root):
            body = f"for {k}, {x}! in \x10: {up[0]}"
            return St(Part(body, (), f"for {k}, {x} in list(\x10.items()):", (f"\x10[{k}] = {up[1]}",), kids=[(m, 12)]))
        add = f"{n} +%= ({a} *% 31 +% {num[0]}) *% 7"
        return [first, St(Part(f"for {k}, {x} in \x10: {add}", (), f"for {k}, {x} in \x10.items():", (f"{n} = w_int({n} + ({pa} * 31 + {num[1]}) * 7)",), kids=[(m, 12)])), last]

    def s_keys(self):
        """ks := m.keys(), sorted, and a loop over them in which the map may change."""
        m = self.map_at(False)
        if m is None or self.mult > 1 or m.t.key.k == "tup":
            return None
        ks = self.declare(ls(m.t.key))
        ks.hz = ks.py
        self.add(ks)
        head = [line(f"{ks.hz} := \x10.keys()", f"{ks.py} = [list(\x10)]", kids=[(m, 12)], spare=self.spare_let(ks)), line(f"{ks.hz}.sort()", f"{ks.py}[0].sort()"),
                line(f"{ks.hz}.truncate(12)", f"del {ks.py}[0][12:]")]
        for v in self.scope:
            v.known = None
        k = self.declare(m.t.key, "iter", lo=m.t.key.lo if m.t.key.k == "int" else None, hi=m.t.key.hi if m.t.key.k == "int" else None)
        k.hz = k.py
        k.roots = {ks}
        body = self.lend([ks], lambda: self.loop(12, [k]))
        return head + [St(Part(f"for {k.hz} in {ks.hz}", (), f"for x_ in {ks.py}[0]:", (f"{k.py} = [x_]",), body))]

    # ---- functions
    def helper(self, i):
        f = Fn(f"fn{i}")
        self.start(f, 3000)
        t = self.pick(self.combos)
        self.add_params(f, [(t, "mut")] + ([(t.key, "borrow")] if t.key.k != "tup" else []))
        f.ret = self.pick([None, INT, BOOL])
        self.finish(f, self.pick([1, 2]))
        return f

    def add_params(self, f, ps):
        for t, mode in ps:
            v = Var(self.name(t), "", t, mode)
            v.py = v.hz
            if t.k == "int":
                v.lo, v.hi = t.lo, t.hi
            f.params.append((v, None))
            self.scope.append(v)

    def finish(self, f, n):
        t = f.ret
        if t is INT:
            f.lo, f.hi = nominal(t)
        f.body = self.statements(n)
        if not (f.body and f.body[-1].why == "end"):
            self.new_stmt()
            f.body += self.show_all() if n > 2 else []
            if t is not None:
                self.new_stmt()
                e = self.result(1) or self.result(0)
                f.body.append(St(Part("ret \x10", ["return \x10"], kids=[(e, -1)]), why="end", spare=self.spare_ret()))
        f.cost = self.cost + 1

    def function(self, i):
        f = Fn(f"fn{HELPERS + i}")
        self.start(f, 20000)
        t = self.pick(self.combos)
        ps = [(t, self.pick(["mut", "mut", "mut", "own", "borrow"]))]
        if self.chance(.5):
            ps.append((self.pick(self.combos + self.tables + [t]), self.pick(["mut", "borrow", "own"])))
        for c in [t] + self.combos[:1]:
            if c.key.k != "tup":
                ps.append((c.key, self.pick(["borrow", "borrow", "own"])))
        ps.append((INT, "borrow"))
        self.add_params(f, ps)
        f.ret = self.pick([None, INT, INT, STR, BOOL])
        self.finish(f, self.pick([4, 6, 9]))
        return f

    def show_all(self):
        vs = [v for v in self.visible() if self.printable(v.t)][:4]
        res = []
        if vs:
            hz = " ".join("{" + slot(i) + "}" for i in range(len(vs)))
            py = " + ' ' + ".join(f"text({slot(i)}, {self.ty(v.t)})" for i, v in enumerate(vs))
            res.append(line(f'say "{hz}"', f"out_.append({py} + '\\n')", kids=[(self.whole(v), -9) for v in vs]))
        for v in self.visible():
            if v.t.k == "map":
                res.append(self.show_map(self.whole(v)))
            elif v.t in self.tables:
                res.append(self.show_map(self.step(self.whole(v), ("f", 1), 1)))
        return res[:4]

    def test(self, i):
        f, t = self.fns[HELPERS + i], Fn(f"test{i}")
        self.start(t, 1000000)
        self.arguments = True
        for _ in range(2):
            made_ = []
            for p, _ in f.params:
                if p.mode == "mut" and not any(v.t is p.t and self.free(v) and v.mode == "own" for v in self.visible()):
                    self.new_stmt()
                    made_.append(self.variable_for(p))
            self.new_stmt()
            e = self.call(f.ret, 1, lambda g: g is f)
            t.body += [m for m in made_ if m]
            if e is None:
                continue
            t.body.append(line("\x10", "\x10", kids=[(e, -1)]) if f.ret is None else line("say \x10", f"out_.append(text(\x10, {self.ty(f.ret)}) + '\\n')", kids=[(e, -1)]))
            t.body += self.show_all()
        if not t.body:
            t.body = [line('say "nothing"', "out_.append('nothing\\n')")]
        return t


if __name__ == "__main__":
    import sys
    g = Maps(int(sys.argv[1]), int(sys.argv[2]))
    print(source(g)[1 if "--model" in sys.argv else 0], end="")
