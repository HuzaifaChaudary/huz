#!/usr/bin/env python3
"""What somebody who writes code by trial and error gets back, a person or an AI agent: python3 benchmarks/agents.py

1. Eight common mistakes, each in huz, C and Python: does somebody notice, and when?
2. The time from a changed file to the result of its tests. macOS inspects every new executable when it starts for the
   first time, which takes far longer than the C compiler. That is not the fault of C, so it is left out.

The languages are used as they come: `huz check`, `clang -Wall -Wextra`, `python3 -m py_compile`. More tools find more:
type checkers in Python, `-fsanitize=address,undefined` in C.
"""
import pathlib, re, statistics, subprocess, sys, tempfile, time

HUZ = pathlib.Path(__file__).resolve().parent.parent / "build" / "huz"
INCLUDES = "#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n"
MISTAKES = {  # what: the right output, then the program with the mistake in each language
    "a misspelled name in a branch that rarely runs": ("ok", {
        "huz": 'fun f(n: int) str\n  if n > 100: ret mesage\n  ret "ok"\nsay f(1)\n',
        "C": 'const char *f(int n) {\n  if (n > 100) return mesage;\n  return "ok";\n}\nint main(void) { puts(f(1)); }\n',
        "Python": 'def f(n):\n    if n > 100:\n        return mesage\n    return "ok"\nprint(f(1))\n'}),
    "an index one past the end": ("an error", {
        "huz": 'xs := [1, 2, 3]\ntotal := 0\nfor i in 0..=xs.len: total += xs[i]\nsay total\n',
        "C": 'int main(void) {\n  int xs[] = {1, 2, 3}, total = 0;\n  for (int i = 0; i <= 3; i++) total += xs[i];\n  printf("%d\\n", total);\n}\n',
        "Python": 'xs = [1, 2, 3]\ntotal = 0\nfor i in range(len(xs) + 1):\n    total += xs[i]\nprint(total)\n'}),
    "a sum too big for 32 bits": ("3000000000", {
        "huz": 'fun add(a, b: i32) i32 = a + b\nn: i32 = 1_500_000_000\nsay add(n, n)\n',
        "C": 'int32_t add(int32_t a, int32_t b) { return a + b; }\nint main(void) { printf("%d\\n", add(1500000000, 1500000000)); }\n',
        "Python": 'def add(a, b):\n    return a + b\nprint(add(1500000000, 1500000000))\n'}),
    "forgetting that a search can find nothing": ("an error", {
        "huz": 'mail := "ada.example.org"\nat := mail.find("@")\nsay mail[at + 1..]\n',
        "C": 'int main(void) {\n  const char *mail = "ada.example.org";\n  char *at = strchr(mail, \'@\');\n  puts(at + 1);\n}\n',
        "Python": 'mail = "ada.example.org"\nat = mail.find("@")\nprint(mail[at + 1:])\n'}),
    "using memory after it was freed": ("an error", {
        "huz": 'fun eat(own s: str): say s.len\ns := "hello"\neat(s)\nsay s\n',
        "C": 'void eat(char *s) {\n  printf("%zu\\n", strlen(s));\n  free(s);\n}\nint main(void) {\n  char *s = strdup("hello");\n  eat(s);\n  puts(s);\n}\n',
        "Python": None}),
    "a forgotten case": ("an error", {
        "huz": 'kind State: Open | Paid | Refunded\nfun text(s: State) str\n  pick s\n    Open: ret "open"\n    Paid: ret "paid"\nsay text(Refunded)\n',
        "C": 'enum state { OPEN, PAID, REFUNDED };\nconst char *text(enum state s) {\n  switch (s) {\n  case OPEN: return "open";\n  case PAID: return "paid";\n  }\n  return "";\n}\nint main(void) { puts(text(REFUNDED)); }\n',
        "Python": 'from enum import Enum\nState = Enum("State", "OPEN PAID REFUNDED")\ndef text(s):\n    match s:\n        case State.OPEN: return "open"\n        case State.PAID: return "paid"\nprint(text(State.REFUNDED))\n'}),
    "text where a number belongs": ("an error", {
        "huz": 'fun double(n: int) int = 2 * n\nsay double("21")\n',
        "C": 'int twice(int n) { return 2 * n; }\nint main(void) { printf("%d\\n", twice("21")); }\n',
        "Python": 'def double(n):\n    return 2 * n\nprint(double("21"))\n'}),
    "removing from a list while walking over it": ("[1, 3]", {
        "huz": 'xs := [1, 2, 2, 3]\nfor i, x in xs\n  if x == 2: _ := xs.remove(i)\nsay xs\n',
        "C": 'int main(void) {\n  int xs[] = {1, 2, 2, 3}, n = 4;\n  for (int i = 0; i < n; i++)\n    if (xs[i] == 2) memmove(xs + i, xs + i + 1, (size_t)(--n - i) * sizeof *xs);\n  for (int i = 0; i < n; i++) printf("%d ", xs[i]);\n}\n',
        "Python": 'xs = [1, 2, 2, 3]\nfor i, x in enumerate(xs):\n    if x == 2:\n        del xs[i]\nprint(xs)\n'}),
}
PROGRAM = {  # a function with tests; @ is a number that changes each time
    "huz": 'fun fib(n: int) int\n  a, b := 0, 1\n  for _ in 0..n\n    a, b = b, a + b\n  ret a\ntest "fib"\n  check fib(10) == 55\n  check fib(0) + @ == @\n',
    "C": '#include <assert.h>\nlong fib(int n) {\n  long a = 0, b = 1;\n  while (n-- > 0) {\n    long t = a + b;\n    a = b;\n    b = t;\n  }\n  return a;\n}\nint main(void) {\n  assert(fib(10) == 55);\n  assert(fib(0) + @ == @);\n}\n',
    "Python": 'import unittest\ndef fib(n):\n    a, b = 0, 1\n    for _ in range(n):\n        a, b = b, a + b\n    return a\nclass Test(unittest.TestCase):\n    def test_fib(self):\n        self.assertEqual(fib(10), 55)\n        self.assertEqual(fib(0) + @, @)\nunittest.main()\n',
}


def run(*command):
    return subprocess.run(command, capture_output=True, text=True, errors="replace", timeout=20)


def tools(language, file):
    """The commands that check a program and that run it."""
    out = file.with_suffix("")
    return {"huz": ([HUZ, "check", file], [HUZ, "run", file]),
            "C": (["clang", "-Wall", "-Wextra", file, "-o", out], [out]),
            "Python": ([sys.executable, "-m", "py_compile", file], [sys.executable, file])}[language]


def verdict(language, text, right, folder):
    if text is None:
        return "cannot happen"
    file = folder / ("mistake" + {"huz": ".huz", "C": ".c", "Python": ".py"}[language])
    file.write_text((INCLUDES if language == "C" else "") + text)
    check, start = tools(language, file)
    p = run(*check)
    if p.returncode or "warning:" in p.stderr:
        return "**before it runs**"
    p = run(*start)
    if p.returncode:
        return "stops, names the line" if re.search(r"\.huz:\d+|line \d+", p.stderr) else "crashes, no message"
    return "right result" if p.stdout.strip() == right else "wrong, no message"


def main():
    languages = ["huz", "C", "Python"]
    with tempfile.TemporaryDirectory() as tmp:
        folder = pathlib.Path(tmp)
        print("| mistake | huz | C | Python |\n|---|---|---|---|")
        for what, (right, programs) in MISTAKES.items():
            print(f"| {what} | {' | '.join(verdict(x, programs[x], right, folder) for x in languages)} |")
        times = {x: [] for x in languages}
        for i in range(21):
            for x in languages:
                file = folder / f"tests{i}{ {'huz': '.huz', 'C': '.c', 'Python': '.py'}[x]}"
                file.write_text(PROGRAM[x].replace("@", str(i + 1)))
                commands = {"huz": [[HUZ, "test", file]], "C": tools("C", file), "Python": [[sys.executable, file]]}[x]
                ms = 0
                for command in commands:
                    for attempt in range(2 if command == commands[-1] and x == "C" else 1):
                        start = time.perf_counter()
                        if run(*command).returncode:
                            sys.exit(f"the {x} test fails")
                        last = (time.perf_counter() - start) * 1000
                    ms += last
                times[x].append(ms)
    print("\n| | huz | C | Python |\n|---|---:|---:|---:|")
    print(f"| from a changed file to the result of its tests | {' | '.join(f'{statistics.median(times[x][1:]):.0f} ms' for x in languages)} |")


main()
