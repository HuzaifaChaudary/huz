#!/usr/bin/env python3
"""Print a deterministic huz program with many functions, to test and time the compiler with.

usage: python3 gen_large.py --funcs N [--edit K] [--tests]

describe(n, edit) builds the program as plain tuples, and Printer turns them into source text.

--edit K adds K to one integer constant in the middle of the program, which changes exactly one
line (and the checksum). K = 0, the default, is the unedited program.

The checksum that the program prints does not depend on the optimiser:
- integers are u64, and results are reduced so that nothing overflows or goes below zero;
- f64 values are multiples of a small power of two, so every operation is exact and fused
  multiply-add cannot change a result.

The description
  program    {"structs": [(name, [(field, type)])], "functions": [function], "main": [statement]}
  function   (name, [(parameter, type)], result type, [statement])
  type       "u64" | "f64" | ("struct", name) | ("vec",) | ("view",)
             a vec is an owned growable vector of u64; a view is a borrowed, read-only one.
             Struct and view parameters are borrowed too.
  statement  ("let", name, type, expression)          a new variable, which may be set later
             ("set", name, expression)
             ("push", vector name, expression)
             ("for", name, count, [statement])        name runs over 0..count, a constant
             ("while", expression, [statement])
             ("if", expression, [statement], [statement])
             ("return", expression)                   always the last statement of a function
             ("print", name)                          "checksum <value>" and a line feed, in main
  expression ("int", n) | ("num", x) | ("var", name) | ("op", operator, left, right)
             | ("field", expression, field) | ("at", vector name, index) | ("len", vector name)
             | ("call", function name, [expression]) | ("new", struct name, [(field, expression)])
             | ("to_f64", expression) | ("to_u64", expression)     exact / toward zero
"""

import argparse
import sys

GROUP = 50  # main calls one helper per this many functions


class Rand:
    """A 64-bit LCG, so that the output does not depend on the Python version."""

    def __init__(self, seed):
        self.x = seed

    def below(self, n):
        self.x = (self.x * 6364136223846793005 + 1442695040888963407) % 2**64
        return (self.x >> 33) % n

    def between(self, lo, hi):
        return lo + self.below(hi - lo + 1)

    def pick(self, items):
        return items[self.below(len(items))]


def num(n):
    return ("int", n) if isinstance(n, int) else ("num", n)


def var(name):
    return ("var", name)


def op(operator, left, right):
    fix = lambda e: var(e) if isinstance(e, str) else num(e) if isinstance(e, (int, float)) else e
    return ("op", operator, fix(left), fix(right))


def let(name, kind, value):
    return ("let", name, kind, value)


def put(name, value):
    return ("set", name, value)


# Function bodies. Each takes u64 parameters below 2**32 unless noted and returns a small value.
# `seed` is the constant that --edit changes; it is always the first line of the body.


def int_loop(r, seed):
    m = r.pick([997, 1009, 4093, 8191])
    body = [
        put("x", op("%", op("+", op("*", "x", r.between(3, 61)), op("+", "y", "i")), m)),
        ("if", op("==", op("%", "x", r.between(2, 5)), 0),
         [put("y", op("+", "y", op("%", "x", r.between(7, 31))))],
         [put("y", op("^", "y", r.between(1, 255)))]),
    ]
    if r.below(2):
        body.append(put("y", op("&", op("+", "y", op(">>", "x", r.between(1, 4))), 65535)))
    else:
        body.append(put("y", op("%", "y", 60013)))
    return [let("seed", "u64", num(seed)),
            let("x", "u64", op("%", op("+", "a", "seed"), m)),
            let("y", "u64", op("%", "b", r.between(100, 999))),
            ("for", "i", r.between(4, 20), body),
            ("return", op("+", op("*", "x", 3), "y"))]


def float_loop(r, seed):
    """fn(x: f64, n: u64) -> f64, with 0 <= x < 64 and x a multiple of 1/4."""
    step = r.between(1, 60) / 4
    return [let("seed", "u64", num(seed)),
            let("v", "f64", var("x")),
            let("total", "f64", ("to_f64", op("%", op("+", "n", "seed"), 32))),
            ("for", "i", r.between(4, 12), [
                put("v", op("+", op("*", "v", 0.5), step)),
                ("if", op(">", "v", r.between(8, 40) / 2),
                 [put("total", op("+", "total", op("*", "v", r.pick([0.5, 1.5, 2.0]))))],
                 [put("total", op("+", "total", r.between(1, 9) / 4))]),
            ]),
            ("return", op("+", "total", "v"))]


def while_loop(r, seed):
    return [let("seed", "u64", num(seed)),
            let("n", "u64", op("+", op("%", op("+", "a", "seed"), r.between(50, 90)), 2)),
            let("steps", "u64", op("%", "b", 16)),
            ("while", op("!=", "n", 1), [
                ("if", op("==", op("&", "n", 1), 0),
                 [put("n", op("/", "n", 2))],
                 [put("n", op("+", op("*", "n", 3), 1))]),
                put("steps", op("+", "steps", r.between(1, 7))),
            ]),
            ("return", var("steps"))]


def view_reader(r, seed):
    """fn(xs: view, k: u64) -> u64"""
    return [let("seed", "u64", num(seed)),
            let("best", "u64", op("%", "seed", 100)),
            let("sum", "u64", num(0)),
            ("for", "i", 8, [  # every vector passed to a view has at least 8 elements
                let("x", "u64", ("at", "xs", var("i"))),
                put("sum", op("+", "sum", op("*", "x", op("+", "i", "k")))),
                ("if", op(">", "x", "best"), [put("best", var("x"))], []),
            ]),
            ("return", op("%", op("+", op("*", "best", r.between(2, 9)), "sum"), 1000003))]


def vec_filler(r, seed, reader):
    return [let("seed", "u64", num(seed)),
            let("v", ("vec",), ("vec",)),
            ("for", "i", r.between(8, 24), [
                ("push", "v", op("%", op("+", op("*", "a", op("+", "i", "seed")), "b"), r.between(200, 999))),
            ]),
            let("last", "u64", ("at", "v", op("-", ("len", "v"), 1))),
            ("return", op("+", ("call", reader, [var("v"), op("%", "b", r.between(3, 13))]), "last"))]


def struct_maker(r, seed, struct, fields):
    values = []
    for i, (field, kind) in enumerate(fields):
        e = op("%", op("+", op("*", "a", r.between(2, 40)), op("+", "b", "seed")), r.between(100, 900) + i)
        values.append((field, ("to_f64", e) if kind == "f64" else e))
    return [let("seed", "u64", num(seed)), ("return", ("new", struct, values))]


def struct_reader(r, seed, fields):
    body = [let("seed", "u64", num(seed)), let("sum", "u64", op("%", "seed", 64))]
    for field, kind in fields:
        value = ("field", var("p"), field)
        if kind == "f64":
            value = ("to_u64", op("*", value, r.pick([0.5, 1.5, 2.5])))
        body.append(put("sum", op("+", op("*", "sum", r.between(2, 5)), value)))
    return body + [("return", op("%", "sum", 1000003))]


def caller(r, seed, callees):
    body = [let("seed", "u64", num(seed)), let("sum", "u64", op("%", op("+", "a", "seed"), 1000))]
    for i, callee in enumerate(callees):
        body += callee(op("+", "sum", r.between(1, 50)), op("%", "b", r.between(20, 200)), f"c{i}")
        body.append(put("sum", op("%", op("+", op("*", "sum", r.between(3, 17)), f"c{i}"), 1000003)))
    return body + [("return", var("sum"))]


def direct(name):
    """How to call a (u64, u64) -> u64 function: statements that define `out` from two u64 values."""
    return lambda a, b, out: [let(out, "u64", ("call", name, [a, b]))]


def through_f64(name):
    def call(a, b, out):
        x = op("*", ("to_f64", op("%", a, 256)), 0.25)
        return [let(out, "u64", ("to_u64", op("*", ("call", name, [x, b]), 16.0)))]
    return call


def through_struct(maker, struct, reader):
    def call(a, b, out):
        made = f"{out}_made"
        return [let(made, ("struct", struct), ("call", maker, [a, b])),
                let(out, "u64", ("call", reader, [var(made)]))]
    return call


def describe(n, edit):
    """The program with n functions, one group helper per GROUP of them, and main."""
    r = Rand(n)
    ab = [("a", "u64"), ("b", "u64")]
    structs, functions = [], []
    units = []  # (how to call it, cost), one per function or pair of functions
    groups, group = [], []

    def add(params, result, body):
        name = f"f{len(functions)}"
        functions.append((name, params, result, body))
        return name

    def seed():
        base = r.between(100, 900)
        return base + edit if len(functions) == n // 2 else base

    while len(functions) < n:
        kind = r.below(9)
        if kind >= 7 and n - len(functions) < 2:
            kind = 0
        cost = 1
        if kind <= 1 or kind == 6 and not units:
            call = direct(add(ab, "u64", int_loop(r, seed())))
        elif kind <= 3:
            call = through_f64(add([("x", "f64"), ("n", "u64")], "f64", float_loop(r, seed())))
        elif kind == 4:
            call = direct(add(ab, "u64", while_loop(r, seed())))
        elif kind <= 6:
            near = [u for u in units[-40:] if u[1] <= 6] or [(direct("f0"), 1)] if units else []
            if not near:
                call = direct(add(ab, "u64", int_loop(r, seed())))
            else:
                chosen = [r.pick(near) for _ in range(r.between(2, 3))]
                cost += sum(u[1] for u in chosen)
                call = direct(add(ab, "u64", caller(r, seed(), [u[0] for u in chosen])))
        elif kind == 7:
            reader = add([("xs", ("view",)), ("k", "u64")], "u64", view_reader(r, seed()))
            call = direct(add(ab, "u64", vec_filler(r, seed(), reader)))
        else:
            if not structs or r.below(3) == 0:
                fields = [(f"m{i}", r.pick(["u64", "u64", "f64"])) for i in range(r.between(2, 5))]
                structs.append((f"S{len(structs)}", fields))
            struct, fields = r.pick(structs[-8:])
            maker = add(ab, ("struct", struct), struct_maker(r, seed(), struct, fields))
            reader = add([("p", ("struct", struct))], "u64", struct_reader(r, seed(), fields))
            call = through_struct(maker, struct, reader)
        units.append((call, cost))
        group.append(call)
        if len(functions) >= (len(groups) + 1) * GROUP or len(functions) == n:
            groups.append(group)
            group = []

    main = [let("sum", "u64", num(1))]
    for g, calls in enumerate(groups):
        body = [let("sum", "u64", var("start"))]
        for i, call in enumerate(calls):
            body += call(op("+", "sum", i), num(r.between(1, 5000)), f"r{i}")
            body.append(put("sum", op("%", op("+", op("*", "sum", 31), f"r{i}"), 1000000007)))
        functions.append((f"group{g}", [("start", "u64")], "u64", body + [("return", var("sum"))]))
        main.append(put("sum", ("call", f"group{g}", [var("sum")])))
    main.append(("print", "sum"))
    return {"structs": structs, "functions": functions, "main": main}


def helpers(p):
    return [f[0] for f in p["functions"] if f[0].startswith("group")]


class Printer:
    """Prints a description as one source file. With tests, there is one for each group helper; it holds for every edit."""

    def program(self, p, tests=False):
        return self.source(p) + ("\n" + "\n".join(self.test(name) for name in helpers(p)) if tests else "")

    def function(self, name):  # f32 and f64 are types in huz
        return "fn" + name[1:] if name[1:].isdigit() else name

    def test(self, name):
        return f'test "{name} stays small"\n  check {name}(7) < 1000000007\n'

    def source(self, p):
        out = []
        for name, fields in p["structs"]:
            out += [f"rec {name}"] + [f"  {f}: {self.type(t)}" for f, t in fields] + [""]
        for name, params, result, body in p["functions"]:
            args = ", ".join(f"{x}: {self.type(t)}" for x, t in params)
            out += [f"fun {self.function(name)}({args}) {self.type(result)}"] + self.block(body, 1) + [""]
        out += ["fun main()"] + self.block(p["main"], 1)
        return "\n".join(out) + "\n"

    def type(self, t):
        return t[1] if t[0] == "struct" else "[u64]" if t[0] in ("vec", "view") else t

    def block(self, statements, depth):
        out = []
        for s in statements:
            out += self.statement(s, depth)
        return out

    def statement(self, s, depth):
        pad = "  " * depth
        kind = s[0]
        if kind == "let":
            return [f"{pad}{s[1]}: {self.type(s[2])} = {self.top(s[3])}"]
        if kind == "set":
            return [f"{pad}{s[1]} = {self.top(s[2])}"]
        if kind == "push":
            return [f"{pad}{s[1]}.push({self.top(s[2])})"]
        if kind == "for":
            return [f"{pad}for {s[1]} in u64(0)..{s[2]}"] + self.block(s[3], depth + 1)
        if kind == "while":
            return [f"{pad}while {self.top(s[1])}"] + self.block(s[2], depth + 1)
        if kind == "if":
            out = [f"{pad}if {self.top(s[1])}"] + self.block(s[2], depth + 1)
            return out + [pad + "else"] + self.block(s[3], depth + 1) if s[3] else out
        if kind == "return":
            return [f"{pad}ret {self.top(s[1])}"]
        if kind == "print":
            return [f'{pad}say "checksum {{{s[1]}}}"']
        raise ValueError(kind)

    def top(self, e):
        """An expression that needs no parentheses around it."""
        if e[0] == "op":
            return f"{self.inner(e[2])} {e[1]} {self.inner(e[3])}"
        return self.inner(e)

    def inner(self, e):
        kind = e[0]
        if kind in ("int", "num", "var"):
            return str(e[1])
        if kind == "op":
            return f"({self.top(e)})"
        if kind == "field":
            return f"{self.inner(e[1])}.{e[2]}"
        if kind == "at":
            return f"{e[1]}[{self.top(e[2])}]"
        if kind == "len":
            return f"{e[1]}.len"
        if kind == "vec":
            return "[]"
        if kind == "call":
            return f"{self.function(e[1])}({', '.join(self.top(a) for a in e[2])})"
        if kind == "new":
            return f"{e[1]}({', '.join(self.top(v) for _, v in e[2])})"
        if kind in ("to_f64", "to_u64"):
            return f"{kind[3:]}({self.top(e[1])})"
        raise ValueError(kind)


def main():
    parser = argparse.ArgumentParser(description="Print a deterministic program with many functions.")
    parser.add_argument("--funcs", type=int, required=True, metavar="N")
    parser.add_argument("--edit", type=int, default=0, metavar="K")
    parser.add_argument("--tests", action="store_true")
    args = parser.parse_args()
    if args.funcs < 2:
        parser.error("--funcs must be at least 2")
    if not 0 <= args.edit < 1000000:
        parser.error("--edit must be between 0 and 999999")
    sys.stdout.write(Printer().program(describe(args.funcs, args.edit), args.tests))


if __name__ == "__main__":
    main()
