"""What the branch is pushed to GitHub's free machines for: see free_ci.py. Lines with RESULT are the answer."""
import os, pathlib, platform, subprocess, sys

root = pathlib.Path(__file__).resolve().parent.parent
exe = ".exe" if os.name == "nt" else ""
print("RESULT", platform.processor() or platform.machine(), platform.system(), platform.release(), flush=True)


def run(name, *args, env=None):
    p = subprocess.run([sys.executable, *args], cwd=root, capture_output=True, text=True, env={**os.environ, **(env or {})})
    last = (p.stdout.strip().splitlines() or ["(nothing)"])[-1]
    print(f"RESULT {name}: exit {p.returncode}: {last[:150]}", flush=True)
    if p.returncode:
        for line in (p.stdout + p.stderr).splitlines()[-8:]:
            print("RESULT    |", line[:160], flush=True)


if exe and platform.machine() == "ARM64":  # huz itself is the one for Intel and AMD processors here, which Windows imitates
    subprocess.run("where mingw32-make clang gcc; gcc -dumpmachine; clang --version", shell=True)
    for backend in ("native", "llvm"):
        run(f"language tests with --target windows-arm64, {backend}", "tests/run.py", "--target", "windows-arm64", "--backend", backend, "-j", "4")
        run(f"language tests with --target windows-x64, {backend}", "tests/run.py", "--target", "windows-x64", "--backend", backend, "-j", "4")
    run("language tests, the usual way", "tests/run.py", "--backend", "both", "-j", "4")
    run("numbers", "tests/numbers.py", env={"CC": "clang -target x86_64-w64-windows-gnu"})
    sys.exit()
names = [line.split()[0] for line in subprocess.run([root / "build" / ("huz" + exe), "targets"], capture_output=True, text=True).stdout.splitlines()]
run("language tests, the usual way", "tests/run.py", "--backend", "both", "-j", "4")
run("language tests with --target this", "tests/run.py", "--target", "this", "--backend", "native", "-j", "4")
run("language tests with -O --target this", "tests/run.py", "--target", "this", "--backend", "llvm", "-j", "4")
for name in names:
    run(f"programs for {name}", "tests/run.py", "--target", name, "--out", f"build/out-{name}", "--backend", "both", "-j", "4")
run("numbers", "tests/numbers.py", env={"CC": "clang -target x86_64-w64-windows-gnu"} if exe else None)
run("back end", "tests/backend/run.py")
if sys.platform == "darwin" and platform.machine() == "x86_64":
    run("speed of -O", "benchmarks/run.py") if False else None
