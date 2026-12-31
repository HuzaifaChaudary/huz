#!/usr/bin/env python3
"""Builds the benchmark programs, checks that all languages print the same, and times them.

usage: python3 benchmarks/run.py [--rounds N] [--write] [NAME...]

Every program is a folder in programs/ with one source file per language and the expected output. Each round runs every
binary once in a new random order, so a busy moment of the machine does not hit one language alone. The first round is
not counted. The table shows medians; --write puts it into benchmarks/README.md.

To add a language, add its build command to LANGUAGES and NAME.<ending> to the programs.
"""
import argparse, datetime, pathlib, platform, random, statistics, subprocess, sys, tempfile, time

HERE = pathlib.Path(__file__).resolve().parent
LANGUAGES = {  # name: ending of the source file, build command
    "huz": (".huz", [HERE.parent / "build" / "huz", "build", "-O", "{source}", "-o", "{out}"]),
    "C": (".c", ["clang", "-O3", "-mcpu=native", "{source}", "-o", "{out}", "-lm"]),
}


def build(name, language, folder):
    ending, command = LANGUAGES[language]
    source, out = HERE / "programs" / name / (name + ending), folder / f"{name}{ending}.out"
    p = subprocess.run([str(part).format(source=source, out=out) for part in command], capture_output=True, text=True)
    if p.returncode:
        sys.exit(f"cannot build {source}\n{p.stdout}{p.stderr}")
    return out


def measure(binary, expected):
    start = time.perf_counter()
    p = subprocess.run([binary], capture_output=True)
    ms = (time.perf_counter() - start) * 1000
    if p.returncode or p.stdout != expected:
        sys.exit(f"{binary.name}: wrong output or exit code {p.returncode}")
    return ms


def system():
    cpu = subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True).stdout.strip()
    clang = subprocess.run(["clang", "--version"], capture_output=True, text=True).stdout.splitlines()[0]
    return f"{cpu}, macOS {platform.mac_ver()[0]}, {clang}, {datetime.date.today()}"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("names", nargs="*", metavar="NAME", help="only these programs")
    parser.add_argument("--rounds", type=int, default=10)
    parser.add_argument("--write", action="store_true")
    o = parser.parse_args()
    names = o.names or sorted(p.name for p in (HERE / "programs").iterdir() if p.is_dir())
    with tempfile.TemporaryDirectory() as tmp:
        runs = {(name, language): (build(name, language, pathlib.Path(tmp)), []) for name in names for language in LANGUAGES}
        expected = {name: (HERE / "programs" / name / "expected.txt").read_bytes() for name in names}
        for round_number in range(o.rounds + 1):
            for (name, language), (binary, times) in random.sample(list(runs.items()), len(runs)):
                ms = measure(binary, expected[name])
                if round_number:
                    times.append(ms)
    median = {key: statistics.median(times) for key, (_, times) in runs.items()}
    others = [language for language in LANGUAGES if language != "huz"]
    lines = [f"| program | huz | {' | '.join(others)} | {' | '.join(f'huz / {x}' for x in others)} |",
             "|---|" + "---:|" * (1 + 2 * len(others))]
    for name in names:
        huz = median[name, "huz"]
        lines.append(f"| [{name}](programs/{name}) | {huz:.1f} ms | " + " | ".join(f"{median[name, x]:.1f} ms" for x in others) + " | "
                     + " | ".join(f"{huz / median[name, x]:.2f}" for x in others) + " |")
    lines += ["", f"Medians of {o.rounds} runs. {system()}."]
    print("\n".join(lines))
    if o.write:
        file = HERE / "README.md"
        head, start, rest = file.read_text().partition("<!-- results -->\n")
        file.write_text(head + start + "\n".join(lines) + "\n<!-- end -->" + rest.partition("<!-- end -->")[2])


main()
