#!/usr/bin/env python3
"""Calls between huz and C, with C as the judge: python3 tests/extern/run.py [options]

Writes a library in C with random functions, and two programs that call them with the same values, one in C and one in
huz. Each function makes one number of everything it gets, changes what it gets an address of, fills all registers that
it need not keep with something else, and gives back a part of that number. Both programs must print the same, with
`huz run`, `huz build` and `huz build -O`. Then: what a program says that needs a library or a function that is not there.

  --compiler PATH     the compiler, default build/huz
  --cc COMMAND        the compiler for C, default clang (for Windows: for programs as MinGW makes them)
  --functions N       default 400
  --seed N            default 1
  --modes LIST        of run, build, -O; default all three
  --keep FOLDER       work there and leave everything as it is
"""
import argparse, os, random, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
WINDOWS = os.name == "nt"
LIBRARY = "cases.dll" if WINDOWS else "libcases.dylib" if sys.platform == "darwin" else "libcases.so"
EXE = ".exe" if WINDOWS else ""
CLANG = "clang -target x86_64-w64-windows-gnu" if WINDOWS else "clang"
ROUNDS = 4

# huz's name, the name in C, its bits; 0 for floats and pointers
INTS = [("i8", "int8_t", 8), ("u8", "uint8_t", 8), ("i16", "int16_t", 16), ("u16", "uint16_t", 16), ("i32", "int32_t", 32),
        ("u32", "uint32_t", 32), ("i64", "int64_t", 64), ("u64", "uint64_t", 64)]
C = {h: c for h, c, _ in INTS} | {"bool": "_Bool", "f64": "double", "f32": "float", "ptr": "void *", "ptr?": "void *"}
BITS = {h: b for h, _, b in INTS}

TRASH = """
// What a function may leave behind: nothing that its caller still needs may be there
#ifdef __aarch64__
#define TRASH() __asm__ volatile( \\
  "mov x0, #-1\\n mov x1, x0\\n mov x2, x0\\n mov x3, x0\\n mov x4, x0\\n mov x5, x0\\n mov x6, x0\\n mov x7, x0\\n" \\
  "mov x8, x0\\n mov x9, x0\\n mov x10, x0\\n mov x11, x0\\n mov x12, x0\\n mov x13, x0\\n mov x14, x0\\n mov x15, x0\\n" \\
  "mov x16, x0\\n mov x17, x0\\n movi v0.16b, #85\\n movi v1.16b, #85\\n movi v2.16b, #85\\n movi v3.16b, #85\\n" \\
  "movi v4.16b, #85\\n movi v5.16b, #85\\n movi v6.16b, #85\\n movi v7.16b, #85\\n movi v16.16b, #85\\n" \\
  "movi v17.16b, #85\\n movi v18.16b, #85\\n movi v19.16b, #85\\n movi v20.16b, #85\\n movi v21.16b, #85\\n" \\
  "movi v22.16b, #85\\n movi v23.16b, #85\\n movi v24.16b, #85\\n movi v25.16b, #85\\n movi v26.16b, #85\\n" \\
  "movi v27.16b, #85\\n movi v28.16b, #85\\n movi v29.16b, #85\\n movi v30.16b, #85\\n movi v31.16b, #85\\n" \\
  "cmp x0, #3\\n" ::: "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", \\
  "x16", "x17", "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", \\
  "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31", "cc")
#else
#ifdef _WIN32
#define MORE
#define MORE_LOST
#else
#define MORE "mov %%rax, %%rsi\\n mov %%rax, %%rdi\\n movq %%rax, %%xmm6\\n movq %%rax, %%xmm7\\n movq %%rax, %%xmm8\\n" \\
  "movq %%rax, %%xmm9\\n movq %%rax, %%xmm10\\n movq %%rax, %%xmm11\\n movq %%rax, %%xmm12\\n movq %%rax, %%xmm13\\n" \\
  "movq %%rax, %%xmm14\\n movq %%rax, %%xmm15\\n"
#define MORE_LOST , "rsi", "rdi", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15"
#endif
#define TRASH() __asm__ volatile( \\
  "mov $-1, %%rax\\n mov %%rax, %%rcx\\n mov %%rax, %%rdx\\n mov %%rax, %%r8\\n mov %%rax, %%r9\\n mov %%rax, %%r10\\n" \\
  "mov %%rax, %%r11\\n movq %%rax, %%xmm0\\n movq %%rax, %%xmm1\\n movq %%rax, %%xmm2\\n movq %%rax, %%xmm3\\n" \\
  "movq %%rax, %%xmm4\\n movq %%rax, %%xmm5\\n" MORE \\
  ::: "rax", "rcx", "rdx", "r8", "r9", "r10", "r11", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5" MORE_LOST, "cc")
#endif
"""

HEAD = """#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#define OPEN __declspec(dllexport)
#else
#define OPEN __attribute__((visibility("default")))
#endif
"""

HELPERS = """
static uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 0x9E3779B97F4A7C15u ^ (h >> 29); }
static uint64_t bits(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
OPEN void *at(uint64_t n) { return (void *)(uintptr_t)n; }
OPEN uint64_t number(void *p) { return (uint64_t)(uintptr_t)p; }
OPEN uint64_t bits64(double d) { return bits(d); }
OPEN uint32_t bits32(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
"""


def value(r, t):
    """A number of type t as both languages write it: (in huz, in C)"""
    if t == "bool":
        v = r.random() < 0.5
        return ("true", "1") if v else ("false", "0")
    if t in ("f64", "f32"):
        v = r.choice([0.0, 1.0, -1.0, 0.5, -2.25, 1e10, 123456.75, -0.0625, r.randrange(-4000, 4000) / 8])
        return repr(v), repr(v) + ("f" if t == "f32" else "")
    if t in ("ptr", "ptr?"):
        v = r.randrange(1, 1 << 48)
        return f"at({v})", f"at({v}u)"
    b = BITS[t]
    low, high = (0, (1 << b) - 1) if t[0] == "u" else (-(1 << b - 1), (1 << b - 1) - 1)
    v = r.choice([low, high, low + 1, high - 1, 0, 1, r.randint(low, high), r.randint(low, high)])
    c = f"{v}u" if t == "u32" else f"{v}ull" if t == "u64" else f"(-{-v - 1}ll - 1)" if v < 0 else f"{v}ll" if b == 64 else str(v)
    return str(v), c


class Function:
    def __init__(self, r, n):
        self.n = n
        self.more = r.random() < 0.15
        count = r.choice([0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 16, 20, 26, 32])
        kinds = [t for t, _, _ in INTS] + ["bool", "f64", "f64", "f64", "f32", "f32", "f32", "ptr", "ptr?"]
        if r.random() < 0.3:
            kinds = r.sample(kinds, 3)
        self.fixed = r.randint(1, count) if self.more and count else count
        self.more = self.more and count > 0
        self.args = []
        for i in range(count):
            t = r.choice(kinds)
            by = i < self.fixed and t != "ptr" and r.random() < 0.12  # the address of a variable
            self.args.append((t, by, r.random() < 0.5))
        self.result = r.choice([t for t, _, _ in INTS] + ["bool", "f64", "f32", "ptr", "ptr?", None])

    def in_c(self):
        fixed = ", ".join(f"{C[t]}{' *' if by else ' '}a{i}" for i, (t, by, _) in enumerate(self.args[:self.fixed]))
        o = [f"OPEN {C[self.result] if self.result else 'void'} take{self.n}({fixed or 'void'}{', ...' if self.more else ''}) {{", f"  uint64_t h = {self.n};"]
        if self.more:
            o += ["  va_list ap;", f"  va_start(ap, a{self.fixed - 1});"]
        for i, (t, by, _) in enumerate(self.args):
            if i >= self.fixed:  # small ones come as int, and float as double
                wide = "double" if t in ("f64", "f32") else "int" if t == "bool" or BITS.get(t, 64) < 32 else C[t]
                o.append(f"  {wide} a{i} = va_arg(ap, {wide});")
            v = f"*a{i}" if by else f"a{i}"
            o.append(f"  h = mix(h, {'bits(' + v + ')' if t in ('f64', 'f32') else '(uintptr_t)' + v if t in ('ptr', 'ptr?') else '(uint64_t)(int64_t)' + v});")
            if by:
                o.append(f"  {v} = " + ("h >> 9 & 1;" if t == "bool" else f"{v} * 0.5f + 3;" if t in ("f64", "f32") else "(void *)(uintptr_t)(h >> 20 & ~(h >> 3 & 1) * 255);" if t == "ptr?" else f"({C[t]})(h >> 7);"))
        if self.more:
            o.append("  va_end(ap);")
        o.append("  TRASH();")
        if self.result in ("f64", "f32"):
            o.append("  return (int32_t)(h >> 40) / 64;" if self.n % 2 else "  return (float)(int16_t)(h >> 33) / 32;")
        elif self.result == "bool":
            o.append("  return h >> 11 & 1;")
        elif self.result == "ptr":
            o.append("  return (void *)(uintptr_t)(h | 1);")
        elif self.result == "ptr?":
            o.append("  return h & 3 ? (void *)(uintptr_t)h : 0;")
        elif self.result:
            o.append(f"  return ({C[self.result]})(h >> 5);")
        return "\n".join(o + ["}"])

    def declared(self):
        names = [f"a{i}{'!' if by else ''}: {t}" for i, (t, by, _) in enumerate(self.args)]
        if self.more:
            names.insert(self.fixed, "..")
        return f"  fun take{self.n}({', '.join(names)}) {self.result or ''}".rstrip()


def shown(t, x):  # how each language prints x: huz, C
    if t == "bool":
        return f"say {x}", f'puts({x} ? "true" : "false");'
    if t == "f64":
        return f"say bits64({x})", f'printf("%llu\\n", (unsigned long long)bits64({x}));'
    if t == "f32":
        return f"say bits32({x})", f'printf("%llu\\n", (unsigned long long)bits32({x}));'
    if t == "ptr":
        return f"say number({x})", f'printf("%llu\\n", (unsigned long long)number({x}));'
    if t == "ptr?":
        return f"say address({x})", f'printf("%llu\\n", (unsigned long long)number({x}));'
    return f"say {x}", f'printf("%ll{"u" if t[0] == "u" else "d"}\\n", (long long){x});'


def programs(r, count):
    fs = [Function(r, n) for n in range(count)]
    lib = HEAD + TRASH + HELPERS + "\n".join(f.in_c() for f in fs) + "\n"
    huz = [f'extern "./{LIBRARY}"', "  fun at(n: u64) ptr", "  fun number(p: ptr) u64", "  fun number0(p: ptr?) u64 = \"number\"",
           "  fun bits64(d: f64) u64", "  fun bits32(f: f32) u32"] + [f.declared() for f in fs]
    huz += ["", "fun address(p: ptr?) u64 = number0(p)", ""]
    c = [HEAD.replace("dllexport", "dllimport"), "void *at(uint64_t n);", "uint64_t number(void *p);", "uint64_t bits64(double d);", "uint32_t bits32(float f);"]
    main = []
    types = [t for t, _, _ in INTS] + ["bool", "f64", "f32"]
    some = {t: [value(r, t) for _ in range(ROUNDS)] for t in types}
    for f in fs:
        fixed = ", ".join(f"{C[t]}{' *' if by else ' '}" for t, by, _ in f.args[:f.fixed])
        c.append(f"OPEN {C[f.result] if f.result else 'void'} take{f.n}({fixed or 'void'}{', ...' if f.more else ''});".replace("OPEN ", ""))
        # Both keep a sum over the rounds in which a wrong register would show
        h = [f"fun call{f.n}({', '.join(f'{t}s: [{t}]' for t in types)})", "  x, y := 1, 0.5", f"  for k in 0..{ROUNDS}"]
        b = [f"static void call{f.n}(void) {{", "  int64_t x = 1;", "  double y = 0.5;", f"  for (int k = 0; k < {ROUNDS}; k++) {{"]
        hs, cs = [], []
        for i, (t, by, listed) in enumerate(f.args):
            one = (f"{t}s[k]", f"{t}s[k]") if listed and t in types else value(r, t)
            if by:
                h.append(f"    v{i}: {t} = {one[0]}")
                b.append(f"    {C[t]} v{i} = {one[1]};")
                hs.append(f"v{i}!")
                cs.append(f"&v{i}")
            else:
                hs.append(one[0])
                cs.append(f"({C[t]}){one[1]}")
        call = f"take{f.n}({', '.join(hs)})", f"take{f.n}({', '.join(cs)})"
        h.append(f"    got := {call[0]}" if f.result else f"    {call[0]}")
        b.append(f"    {C[f.result]} got = {call[1]};" if f.result else f"    {call[1]};")
        h += ["    x += k", "    y += 0.25"]
        b += ["    x += k;", "    y += 0.25;"]
        for name, t in ([("got", f.result)] if f.result else []) + [(f"v{i}", t) for i, (t, by, _) in enumerate(f.args) if by]:
            a, z = shown(t, name)
            h.append("    " + a)
            b.append("    " + z)
        h += ['  say "{x} {y}"', ""]
        b += ['  printf("%lld %.2g\\n", (long long)x, y);'.replace("%.2g", "%.1f"), "}"]
        b.insert(-2, "  }")
        huz += h
        c += b
        main.append(f.n)
    huz += [f"{t}s: [{t}] = [{', '.join(a for a, _ in some[t])}]" for t in types]
    huz += [f"call{n}({', '.join(t + 's' for t in types)})" for n in main]
    tables = [f"static const {C[t]} {t}s[] = {{{', '.join(z for _, z in some[t])}}};" for t in types]
    c[5:5] = tables
    c += ["int main(void) {"] + [f"  call{n}();" for n in main] + ["  return 0;", "}"]
    return lib, "\n".join(c) + "\n", "\n".join(huz) + "\n"


def run(cmd, cwd):
    p = subprocess.run(cmd, cwd=cwd, capture_output=True, timeout=300)
    return p.returncode, p.stdout.decode().replace("\r\n", "\n"), p.stderr.decode().replace("\r\n", "\n")


def must(cmd, cwd):
    code, out, err = run(cmd, cwd)
    if code:
        sys.exit(f"{' '.join(cmd)}: exit code {code}\n{out}{err}"[:3000])
    return out


def save(folder, name, text):
    os.makedirs(os.path.dirname(os.path.join(folder, name)), exist_ok=True)
    with open(os.path.join(folder, name), "w", newline="\n") as f:
        f.write(text)


def start(o, folder, source, mode, name):
    """(exit code, output, errors) of a program in this mode. What is built goes into another folder."""
    if mode == "run":
        return run([o.compiler, "run", source], folder)
    exe = os.path.join("out", name + ("-O" if mode == "-O" else "") + EXE)
    must([o.compiler, "build", *(["-O"] if mode == "-O" else []), source, "-o", exe], folder)
    return run([os.path.join(folder, exe)], folder)


def missing(o, folder, mode):
    """A program that needs something that is not there says so when it starts."""
    here = f"./{LIBRARY}"
    cases = [
        ('extern "no_such_library" fun f() i32\nsay 1\nsay f()\n', "huz: there is no library no_such_library on this computer\n"),
        ('extern "c" fun no_such_function() i32\nsay 1\nsay no_such_function()\n', "huz: the library c has no function no_such_function\n"),
        (f'extern "{here}" fun nothing() i32\nsay 1\nsay nothing()\n', f"huz: the library {here} has no function nothing\n"),
        ('extern "./not/here.so" fun f() i32\nsay 1\nsay f()\n', "huz: there is no library ./not/here.so\n"),
        ('extern "c" fun no_such_function() i32\nsay 1\nif false: say no_such_function()\n', None),
    ]
    bad = 0
    for i, (text, err) in enumerate(cases if mode == "run" else cases[2:3]):  # all use the same function of the runtime
        save(folder, f"missing{i}.huz", text)
        got = start(o, folder, f"missing{i}.huz", mode, f"missing{i}")
        want = (1, "", err) if err else (0, "1\n", "")
        if got != want:
            bad += 1
            print(f"FAIL ({mode}) {text!r}\n  expected {want}\n  got      {got}")
    return bad


def main():
    ap = argparse.ArgumentParser(usage=__doc__)
    ap.add_argument("--compiler", default=os.path.join(ROOT, "build", "huz"))
    ap.add_argument("--cc", default=CLANG)
    ap.add_argument("--functions", type=int, default=400)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--modes", default="run,build,-O")
    ap.add_argument("--keep")
    o = ap.parse_args()
    o.compiler = os.path.abspath(o.compiler)
    folder = os.path.abspath(o.keep) if o.keep else tempfile.mkdtemp(prefix="huz-extern-")
    lib, c, huz = programs(random.Random(o.seed), o.functions)
    for name, text in ("cases.c", lib), ("judge.c", c), ("calls.huz", huz):
        save(folder, name, text)
    os.makedirs(os.path.join(folder, "out"), exist_ok=True)
    cc = o.cc.split() + ["-std=gnu17", "-O2", "-w"]
    must(cc + ["-shared", *([] if WINDOWS else ["-fPIC"]), "cases.c", "-o", LIBRARY], folder)
    must(cc + ["judge.c", LIBRARY if WINDOWS else f"./{LIBRARY}", "-o", "judge" + EXE, *([] if WINDOWS else [f"-Wl,-rpath,{folder}"])], folder)
    code, want, err = run([os.path.join(folder, "judge" + EXE)], folder)
    if code:
        sys.exit(f"the judge fails: exit code {code}\n{err}")
    bad = 0
    for mode in o.modes.split(","):
        code, out, err = start(o, folder, "calls.huz", mode, "calls")
        a, b = want.split("\n"), out.split("\n")
        if code or err or a != b:
            bad += 1
            at = next((i for i in range(min(len(a), len(b))) if a[i] != b[i]), min(len(a), len(b)))
            print(f"FAIL ({mode}) exit code {code}, line {at + 1} of {len(a)}: expected {a[at:at + 1]}, got {b[at:at + 1]}\n{err[:1500]}")
        else:
            print(f"{mode}: {o.functions} functions, {len(a) - 1} lines as in C")
        bad += missing(o, folder, mode)
    if not o.keep:
        import shutil
        shutil.rmtree(folder, ignore_errors=True)
    print("all as expected" if not bad else f"{bad} problems")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
