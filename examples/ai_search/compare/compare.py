#!/usr/bin/env python3
"""Times the search in huz, C and Python on the same generated documents: python3 compare.py [--megabytes N]

All three read the files, cut them into sections, rank them and print the best four, and must print the same. A run is
a whole start of the program, as the web app does it. The runs take turns, and the table shows medians.
"""
import argparse
import pathlib
import random
import statistics
import subprocess
import sys
import tempfile
import time

HERE = pathlib.Path(__file__).resolve().parent
HUZ = HERE.parent.parent.parent / "build" / "huz"


def documents(megabytes):
    """Sections of 40 to 400 words. As in real text, a few words are very common and most are rare."""
    r = random.Random(1)
    words = ["".join(r.choices("etaoinshrdlucmfw", k=r.randint(2, 10))) for _ in range(40_000)]
    weights = [1 / (i + 3) for i in range(len(words))]
    parts, size = [], 0
    while size < megabytes * 1_000_000:
        chosen = r.choices(words, weights, k=r.randint(40, 400))
        lines = [" ".join(chosen[i : i + 14]) for i in range(0, len(chosen), 14)]
        parts.append(f"## {' '.join(r.choices(words, k=3)).capitalize()}\n\n" + "\n".join(lines) + ".\n\n")
        size += len(parts[-1])
    return "".join(parts), [" ".join(r.choices(words[:2000], k=6)) + "?" for _ in range(10)]


def lines_of_code(name):
    """Without blank lines, comments and tests."""
    text = (HERE / name).read_text().split('\ntest "')[0].split('\nfun best_of')[0]
    return sum(1 for line in text.splitlines() if line.strip() and not line.strip().startswith(("#", "//", '"""')) or line.startswith("#include"))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--megabytes", type=int, default=10)
    megabytes = parser.parse_args().megabytes
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        subprocess.run([HUZ, "build", "-O", HERE.parent / "search.huz", "-o", tmp / "huz"], check=True)
        subprocess.run(["clang", "-O3", "-mcpu=native", HERE / "search.c", "-o", tmp / "c", "-lm"], check=True)
        programs = {"huz": [tmp / "huz"], "C": [tmp / "c"], "Python": [sys.executable, HERE / "search.py"]}
        sources = {"huz": "../search.huz", "C": "search.c", "Python": "search.py"}
        text, questions = documents(megabytes)
        (tmp / "documents.md").write_text(text)
        times = {name: [] for name in programs}
        for question in questions:
            answers = set()
            for name, program in random.sample(list(programs.items()), len(programs)):
                start = time.perf_counter()
                p = subprocess.run([*program, question, "4", tmp / "documents.md"], capture_output=True, check=True)
                times[name].append((time.perf_counter() - start) * 1000)
                answers.add(p.stdout)
            if len(answers) != 1 or not p.stdout:
                sys.exit(f"the programs do not agree on: {question}")
    print(f"| {megabytes} MB of documents | time per question | lines of code |\n|---|---:|---:|")
    for name in programs:
        print(f"| {name} | {statistics.median(times[name]):.0f} ms | {lines_of_code(sources[name])} |")


main()
