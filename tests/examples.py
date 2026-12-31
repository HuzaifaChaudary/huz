#!/usr/bin/env python3
"""Checks the examples: runs their own tests, builds each of them both ways, and tries a few from the command line.
The programs in README.md and in the skill for AI agents have to work, too.

  python3 tests/examples.py [--compiler PATH]     default build/huz
"""
import argparse, json, os, re, shutil, socket, subprocess, sys, tempfile, urllib.request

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
    (["ai_search/search.huz", "Xcode command line tools", "1", "../README.md"], "", '"text": "### Build it yourself'),
]


def web_app():
    """Starts the web app of examples/ai_search, asks it a question, and returns what it says."""
    with socket.create_server(("127.0.0.1", 0)) as free:
        port = free.getsockname()[1]
    server = subprocess.Popen([sys.executable, "-u", "ai_search/server.py", "--port", str(port)], cwd=EXAMPLES, stdout=subprocess.PIPE, encoding="utf-8")
    try:
        if "http://" not in server.stdout.readline():
            return "it did not start"
        question = json.dumps({"question": "Xcode command line tools"}).encode()
        ask = urllib.request.Request(f"http://127.0.0.1:{port}/ask", question, {"Content-Type": "application/json"})
        with urllib.request.urlopen(ask, timeout=30) as answer:
            return answer.read().decode()
    except OSError as e:
        return str(e)
    finally:
        server.kill()
        server.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--compiler", default=os.path.join(ROOT, "build", "huz"))
    parser.add_argument("--under", metavar="PROGRAM", help="start everything with this program, for example wine")
    o = parser.parse_args()
    under = [o.under] * bool(o.under)
    ending = ".exe" if os.name == "nt" or o.compiler.endswith(".exe") else ""
    huz = [*under, os.path.abspath(o.compiler.removesuffix(".exe") + ending)]
    bad = done = 0

    def huz_(args, stdin="", wanted=""):
        start([*huz, *args], stdin, wanted)

    def start(command, stdin, wanted):
        nonlocal bad, done
        p = subprocess.run(command, cwd=EXAMPLES, input=stdin, capture_output=True, encoding="utf-8", timeout=60)
        done += 1
        if p.returncode or wanted not in p.stdout:
            bad += 1
            print(f"FAIL {' '.join(command)}: exit code {p.returncode}\n{p.stdout}{p.stderr}")

    files = sorted(os.path.relpath(os.path.join(folder, f), EXAMPLES) for folder, _, names in os.walk(EXAMPLES) for f in names if f.endswith(".huz"))
    with tempfile.TemporaryDirectory() as tmp:
        for f in files:
            huz_(["test", f])
            for flags in [], ["-O"]:
                huz_(["build", *flags, f, "-o", os.path.join(tmp, "example")])
        for page in "README.md", "skills/huz/SKILL.md":
            with open(os.path.join(ROOT, page), encoding="utf-8") as text:
                for i, program in enumerate(re.findall(r"```huz\n(.*?)```", text.read(), re.S)):
                    file = os.path.join(tmp, f"{page.split('/')[-1]}-{i}.huz")
                    with open(file, "w", encoding="utf-8", newline="\n") as out:
                        out.write(program)
                    huz_(["test", file])
        # A name with letters from several languages, for every way to give and to use it.
        name = os.path.join(tmp, "Größe 世界 مرحبا")
        shutil.copy(os.path.join(EXAMPLES, "words.huz"), name + ".huz")
        huz_(["run", name + ".huz"], "b a b\n", "2 b\n1 a\n")
        shutil.copy(os.path.join(EXAMPLES, "hello.huz"), name + ".huz")
        huz_(["run", name + ".huz", "世界"], "", "hello, 世界\n")
        for flags in [], ["-O"]:
            huz_(["build", *flags, name + ".huz", "-o", name + ending])
            start([*under, name + ending, "世界"], "", "hello, 世界\n")
    if not under and os.path.samefile(huz[0], os.path.join(ROOT, "build", "huz" + ending)):  # that one is used by both
        start([sys.executable, "with_python/report.py"], "", " 664,579 primes up to 10,000,000\n")
        done += 1
        said = web_app()
        if "Build it yourself" not in said:
            bad += 1
            print(f"FAIL ai_search/server.py: {said}")
    for args, stdin, wanted in RUNS:
        huz_(["run", *args], stdin, wanted)
    print(f"{done - bad} of {done} checks of {len(files)} examples passed")
    sys.exit(bad != 0)


main()
