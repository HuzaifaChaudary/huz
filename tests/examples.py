#!/usr/bin/env python3
"""Checks the examples: runs their own tests, builds each of them both ways, and tries a few from the command line.

  python3 tests/examples.py [--compiler PATH]     default build/huz
"""
import argparse, os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXAMPLES = os.path.join(ROOT, "examples")
RUNS = [  # arguments, standard input, a text that the output must contain
    (["hello.huz", "you"], "", "hello, you\n"),
    (["calc.huz", "2 * (3 + 4) - 1"], "", "= 13.0\n"),
    (["words.huz"], "b a b\n", "2 b\n1 a\n"),
    (["csv_report.huz", "data/sales.csv", "region"], "", "North               28     2136.50\n"),
    (["json.huz"], '{"a":[1,true]}', '{\n  "a": [\n    1,\n    true\n  ]\n}\n'),
    (["markdown.huz"], "# Hi\n", "<h1>Hi</h1>\n"),
    (["with_python/primes.huz"], "10\n1000\n", "4\n168\n"),
]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--compiler", default=os.path.join(ROOT, "build", "huz"))
    huz = os.path.abspath(parser.parse_args().compiler)
    bad = done = 0

    def huz_(args, stdin="", wanted=""):
        nonlocal bad, done
        p = subprocess.run([huz, *args], cwd=EXAMPLES, input=stdin, capture_output=True, text=True, timeout=60)
        done += 1
        if p.returncode or wanted not in p.stdout:
            bad += 1
            print(f"FAIL huz {' '.join(args)}: exit code {p.returncode}\n{p.stdout}{p.stderr}")

    files = sorted(os.path.relpath(os.path.join(folder, f), EXAMPLES) for folder, _, names in os.walk(EXAMPLES) for f in names if f.endswith(".huz"))
    with tempfile.TemporaryDirectory() as tmp:
        for f in files:
            huz_(["test", f])
            for flags in [], ["-O"]:
                huz_(["build", *flags, f, "-o", os.path.join(tmp, "example")])
    for args, stdin, wanted in RUNS:
        huz_(["run", *args], stdin, wanted)
    print(f"{done - bad} of {done} checks of {len(files)} examples passed")
    sys.exit(bad != 0)


main()
