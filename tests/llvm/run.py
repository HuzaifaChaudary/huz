#!/usr/bin/env python3
"""Tests the optimising back end (src/llvm.c): python3 tests/llvm/run.py [options] [steps...]

  ops      every instruction with every type on edge values and random operands, against a reference
           evaluator (ref.h), in one program that is cut into many parts
  random   random programs with loops, branches, calls, lists and blocks, against the same evaluator
  nests    random loops around loops, most of which run eight rounds in step (src/llvm_lanes.h)
  nests16  the same loops with sixteen rounds in step
  jams     random loops around loops, many of which run four rounds at once (src/llvm_jam.h)
  vectors  random loops over lists, most of which run on vectors (src/llvm_vectors.h)
  signs    random programs whose float sums often cancel: the sign of zero
  e2e      whole programs: output, exit code, trap message, build id; linked by llvm.c, by the system
           linker and from several parts; the same bytes with any number of jobs and with the cache
  builds   the real compiler on generated programs: the same bytes with any number of jobs and with the
           cache, and few parts compiled again after an edit

  --compiler PATH   for "builds", default build/huz
  --random N        number of random programs, default 1000; of nests and jams half as many
  --seed N          another number gives other random programs, default 3
  --out DIR         where to build, default the folder llvm-tests next to the compiler
  -j N              steps at once, default 3; each uses two processes for its compiling

Without steps all of them run, the longest first.
"""
import argparse, concurrent.futures, filecmp, os, platform, re, shutil, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
MAC = sys.platform == "darwin"
RT = ["-mcpu=apple-m1", "-mmacosx-version-min=13.0"]
LIBS = [] if MAC else ["-lm", "-lpthread"]


def sh(cmd, env=None, cwd=ROOT):
    p = subprocess.run(cmd, cwd=cwd, env={**os.environ, "HUZ_CACHE": "", **(env or {})}, capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


def must(cmd):
    code, text = sh(cmd)
    if code or "warning:" in text:
        sys.exit(f"{' '.join(cmd)}\n{text}")


def build(out, jobs, built):
    """The runtime as llvm.mk builds it, then the tests with the back end inside. Files of the compiler come from `built`."""
    here = f'-DHUZ_RT_DIR="{out}"'
    c = ["clang", "-std=gnu17", "-D_GNU_SOURCE", "-Wall", "-Wextra", "-Wno-format"]  # uint64_t is a long on Linux, a long long on macOS
    if platform.machine() in ("x86_64", "AMD64"):
        c.append("-march=x86-64-v3")
    if MAC:
        must(["clang", "-std=c17", *RT, "-DHUZ_IMAGE_STUB", "-c", "src/llvm.c", "-o", f"{out}/image_stub.o"])
        for name, flags in ("rt_llvm", []), ("rt_llvm_more", ["-DHUZ_MORE"]):
            must(["clang", "-std=c17", "-O3", *RT, "-fno-stack-protector", "-DHUZ_LLVM_MAIN", *flags, "-c", "src/rt.c", "-o", f"{out}/{name}.o"])
            must(["clang", *RT, f"{out}/{name}.o", f"{out}/image_stub.o", "-o", f"{out}/{name}.image"])
    extra = [f"{built}/{name}.o" for name in ("os", "native", "target", "linker", "runtime")]
    with concurrent.futures.ThreadPoolExecutor(jobs) as ex:
        list(ex.map(must, [
            [*c, here, "-O2", "-c", "src/llvm.c", "-o", f"{out}/llvm.o"],
            # The short fuse makes nests give up after so many steps, as a loop without end would.
            [*c, here, "-O1", "-g", "-DGEN", "-DHUZ_IR_CHECK", "-DHUZ_FUSE=5000", "tests/llvm/ops.c", "src/ir.c", "src/ir_check.c", *extra, f"{built}/rt.o", "-o", f"{out}/ops_gen", *LIBS],
            [*c, "-O1", "-g", "-c", "tests/llvm/ops.c", "-o", f"{out}/ops_harness.o"],
            [*c, "-O1", "-g", "-c", "src/ir.c", "-o", f"{out}/ir.o"],
        ]))
    must([*c, "-O1", "-g", "tests/llvm/e2e.c", "src/ir.c", f"{out}/llvm.o", *extra, "-o", f"{out}/e2e", *LIBS])


def operations(out, name, extra, env):
    """Compile the test program, link its objects with the harness, run it."""
    code, made = sh([f"{out}/ops_gen", f"{out}/{name}"], env)
    if code:
        return False, made[:2000]
    objects = [os.path.join(out, f) for f in os.listdir(out) if re.fullmatch(name + r"\.\d+\.o", f)]
    code, text = sh(["clang", *objects, f"{out}/ops_harness.o", f"{out}/ir.o", "-o", f"{out}/{name}", *LIBS])
    if not code:
        code, text = sh([f"{out}/{name}", str(extra)], env)
    for f in os.listdir(out):
        if re.fullmatch(name + r"\.\d+\.(o|ll)", f):
            os.remove(os.path.join(out, f))
    return code == 0, made.strip() + "; " + text.strip()


def builds(o, out):
    """One huz program many times: nothing but its text may decide what comes out."""
    bad, said = [], []
    compiler = os.path.join(ROOT, o.compiler)
    cache = os.path.join(out, "cache")
    os.makedirs(os.path.join(out, "again"), exist_ok=True)

    def huz(source, to, jobs, use_cache, **env):
        if os.path.exists(to):
            os.remove(to)
        code, text = sh([compiler, "build", "-O", "-v", source, "-o", to], {"HUZ_JOBS": str(jobs), "HUZ_CACHE": cache if use_cache else "", **env})
        if code:
            sys.exit(text)
        return text.count("compiled in"), text.count("from the cache")

    for funcs in (12, 200, 700):
        names = []
        for edit in (0, 1):
            names.append(os.path.join(out, f"large{edit}.huz"))
            with open(names[-1], "w") as f:
                subprocess.run([sys.executable, "tests/llvm/gen_large.py", "--funcs", str(funcs), "--edit", str(edit)], cwd=ROOT, stdout=f, check=True)
        first, again = os.path.join(out, "large"), os.path.join(out, "again", "large")  # one name: it is in the signature
        shutil.rmtree(cache, ignore_errors=True)
        parts, _ = huz(names[0], first, o.j, False)
        for jobs, use_cache in ((1, funcs == 200), (2, True), (o.j, True)):
            compiled, cached = huz(names[0], again, jobs, use_cache)
            if not filecmp.cmp(first, again, shallow=False):
                bad.append(f"{funcs} functions: {jobs} jobs{' and a cache' if use_cache else ''} give another executable")
        if compiled or cached != parts:
            bad.append(f"{funcs} functions: {compiled} of {parts} parts compiled again without any change")
        compiled, cached = huz(names[1], again, o.j, True)
        if parts > 1 and compiled > 4:
            bad.append(f"{funcs} functions: {compiled} of {parts} parts compiled again after one small edit")
        huz(names[1], first, o.j, False)
        if not filecmp.cmp(first, again, shallow=False):
            bad.append(f"{funcs} functions: after an edit the cache gives another executable")
        # Damage every object in the cache: that must be noticed.
        for f in os.listdir(cache):
            with open(os.path.join(cache, f), "r+b") as g:
                g.seek(200), g.write(b"damaged")
        compiled, cached = huz(names[1], again, o.j, True)
        if cached or not filecmp.cmp(first, again, shallow=False):
            bad.append(f"{funcs} functions: damaged objects were used")
        said.append(f"{funcs + 6} functions in {parts} parts")
    shutil.rmtree(cache, ignore_errors=True)
    return not bad, "\n".join(bad or [", ".join(said)])


def main():
    p = argparse.ArgumentParser(usage=__doc__)
    p.add_argument("steps", nargs="*")
    p.add_argument("--compiler", default="build/huz")
    p.add_argument("--random", type=int, default=1000)
    p.add_argument("--seed", type=int, default=3)
    p.add_argument("--out")
    p.add_argument("-j", type=int, default=3)
    o = p.parse_args()
    out = os.path.abspath(o.out or os.path.join(os.path.dirname(os.path.join(ROOT, o.compiler)), "llvm-tests"))
    os.makedirs(os.path.join(out, "exe"), exist_ok=True)
    jobs = {"HUZ_JOBS": "2"}
    loops = {**jobs, "HUZ_LLVM_NESTS": "1", "HUZ_LLVM_VERIFY": "1"}  # even where it does not pay
    steps = {
        "ops": lambda: operations(out, "ops", 100, jobs),
        "random": lambda: operations(out, "random", 60, {**jobs, "HUZ_TEST_RANDOM": f"{o.seed} {o.random}"}),
        "nests": lambda: operations(out, "nests", 20, {**loops, "HUZ_TEST_NESTS": f"{o.seed} {o.random // 2}"}),
        "nests16": lambda: operations(out, "nests16", 20, {**loops, "HUZ_LLVM_NESTS": "16", "HUZ_TEST_NESTS": f"{o.seed} {o.random // 2}"}),
        "signs": lambda: operations(out, "signs", 100, {**jobs, "HUZ_TEST_SIGNS": f"{o.seed} {2 * o.random}"}),
        "jams": lambda: operations(out, "jams", 20, {**loops, "HUZ_TEST_JAMS": f"{o.seed} {o.random // 2}"}),
        "vectors": lambda: operations(out, "vectors", 20, {**jobs, "HUZ_LLVM_VERIFY": "1", "HUZ_TEST_VECTORS": f"{o.seed} {o.random}"}),
        "e2e": lambda: (lambda r: (r[0] == 0, r[1].strip()))(sh([f"{out}/e2e", f"{out}/exe"], jobs)),
        "builds": lambda: builds(o, out),
    }
    unknown = [s for s in o.steps if s not in steps]
    if unknown:
        sys.exit(f"no such step: {' '.join(unknown)}; there are {', '.join(steps)}")
    wanted = o.steps or ["e2e", "random", "nests", "nests16", "jams", "vectors", "ops", "signs", "builds"]
    if set(wanted) != {"builds"}:
        build(out, o.j, os.path.dirname(os.path.abspath(o.compiler)))
    def one(name):
        t = time.time()
        ok, text = steps[name]()
        print(f"{'ok  ' if ok else 'FAIL'} {name} ({time.time() - t:.1f} s): {text}", flush=True)
        return ok

    with concurrent.futures.ThreadPoolExecutor(max(1, o.j)) as ex:  # no step touches a file of another one
        failed = len(wanted) - sum(ex.map(one, wanted))
    sys.exit(failed != 0)


main()
