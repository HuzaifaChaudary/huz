#!/usr/bin/env python3
"""Builds the benchmark programs, checks that all languages print the same, and times them.

usage: python3 benchmarks/run.py [--rounds N] [--write] [NAME...]

Every program is a folder in programs/ with one source file per language and the expected output. Each round runs every
binary once in a new random order, so a busy moment of the machine does not hit one language alone. The first round is
not counted. The table shows medians; --write puts it into benchmarks/README.md.

Python takes seconds, not milliseconds. It gets three runs at the end, three programs at a time.

To add a language, add it to LANGUAGES and NAME.<ending> to the programs. Not every program needs every language.
"""
import argparse, concurrent.futures, datetime, os, pathlib, platform, random, statistics, subprocess, sys, tempfile, time

HERE = pathlib.Path(__file__).resolve().parent
X86 = platform.machine() in ("x86_64", "AMD64")
EXE = ".exe" if os.name == "nt" else ""
LANGUAGES = {  # name: ending of the source file, build command or None, run command
    "huz": (".huz", [HERE.parent / "build" / f"huz{EXE}", "build", "-O", "{source}", "-o", "{out}"], ["{out}"]),
    "C": (".c", ["clang", "-O3", "-march=native" if X86 else "-mcpu=native", "{source}", "-o", "{out}"] + ["-lm"] * (os.name != "nt"), ["{out}"]),
    "Python": (".py", None, [sys.executable, "{source}"]),
}
SLOW = ["Python"]
ARM_PARTS = {"0xd0c": "Neoverse N1", "0xd40": "Neoverse V1", "0xd49": "Neoverse N2", "0xd4f": "Neoverse V2", "0xd84": "Neoverse V3"}


def build(name, language, folder):
    """The command that runs the program, or None if there is no version in this language."""
    ending, command, run = LANGUAGES[language]
    source, out = HERE / "programs" / name / (name + ending), folder / f"{name}{ending}.out{EXE}"
    if not source.exists():
        return None
    if command:
        p = subprocess.run([str(part).format(source=source, out=out) for part in command], capture_output=True, text=True)
        if p.returncode:
            sys.exit(f"cannot build {source}\n{p.stdout}{p.stderr}")
    return [str(part).format(source=source, out=out) for part in run]


def measure(command, expected):
    start = time.perf_counter()
    p = subprocess.run(command, capture_output=True)
    ms = (time.perf_counter() - start) * 1000
    if p.returncode or p.stdout.replace(b"\r\n", b"\n") != expected:
        sys.exit(f"{command[-1]}: wrong output or exit code {p.returncode}")
    return ms


def system():
    if sys.platform == "darwin":
        cpu = subprocess.run(["sysctl", "-n", "machdep.cpu.brand_string"], capture_output=True, text=True).stdout.strip()
        name = f"macOS {platform.mac_ver()[0]}"
    else:
        cpu = platform.processor() or platform.machine()
        name = f"{platform.system()} {platform.release()}"
        if os.path.exists("/proc/cpuinfo"):
            for line in open("/proc/cpuinfo"):
                if line.startswith("model name"):
                    cpu = line.split(":")[1].strip()
                    break
                if line.startswith("CPU part"):  # ARM says a number only
                    part = line.split(":")[1].strip()
                    cpu = ARM_PARTS.get(part, cpu)
                    break
    clang = subprocess.run(["clang", "--version"], capture_output=True, text=True).stdout.splitlines()[0]
    return f"{cpu}, {name}, {clang}, Python {platform.python_version()}, {datetime.date.today()}"


def compared(huz, other):
    """Differences of up to 5% are noise."""
    if other is None:
        return ""
    if 1 / 1.05 <= other / huz <= 1.05:
        return "level"
    return f"{other / huz:.3g}× faster" if other > huz else f"{huz / other:.3g}× slower"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("names", nargs="*", metavar="NAME", help="only these programs")
    parser.add_argument("--rounds", type=int, default=8)
    parser.add_argument("--write", action="store_true")
    o = parser.parse_args()
    names = o.names or sorted(p.name for p in (HERE / "programs").iterdir() if p.is_dir())
    expected = {name: (HERE / "programs" / name / "expected.txt").read_bytes() for name in names}
    with tempfile.TemporaryDirectory() as tmp:
        commands = {(name, language): build(name, language, pathlib.Path(tmp)) for name in names for language in LANGUAGES}
        commands = {key: command for key, command in commands.items() if command}
        times = {key: [] for key in commands}
        fast = [key for key in commands if key[1] not in SLOW]
        for round_number in range(o.rounds + 1):
            for key in random.sample(fast, len(fast)):
                ms = measure(commands[key], expected[key[0]])
                if round_number:
                    times[key].append(ms)
        with concurrent.futures.ThreadPoolExecutor(3) as pool:
            slow = [key for key in commands if key[1] in SLOW]
            for key, runs in zip(slow, pool.map(lambda key: [measure(commands[key], expected[key[0]]) for _ in range(3)], slow)):
                times[key] = runs
    median = {key: statistics.median(runs) for key, runs in times.items()}
    others = [language for language in LANGUAGES if language != "huz"]

    def show(ms):
        return "" if ms is None else f"{ms:.0f} ms" if ms < 1000 else f"{ms / 1000:.1f} s"

    lines = [f"| program | huz | {' | '.join(others)} | {' | '.join(f'huz against {x}' for x in others)} |",
             "|---|" + "---:|" * (1 + 2 * len(others))]
    for name in names:
        huz, rest = median[name, "huz"], [median.get((name, x)) for x in others]
        lines.append(f"| [{name}](programs/{name}) | {' | '.join([show(huz), *map(show, rest), *(compared(huz, x) for x in rest)])} |")
    lines += ["", f"Medians of {o.rounds} runs, for Python of 3. {system()}."]
    for x in others:
        results = [compared(median[name, "huz"], median.get((name, x))) for name in names]
        counts = [sum(word in r for r in results) for word in ("faster", "level", "slower")]
        lines.append(f"Against {x}: faster in {counts[0]}, level in {counts[1]}, slower in {counts[2]} of {sum(counts)} programs.")
    print("\n".join(lines))
    if o.write:
        file = HERE / "README.md"
        head, start, rest = file.read_text().partition("<!-- results -->\n")
        file.write_text(head + start + "\n".join(lines) + "\n<!-- end -->" + rest.partition("<!-- end -->")[2])


main()
