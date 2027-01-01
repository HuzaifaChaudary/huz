#!/usr/bin/env python3
"""Compares what src/rt_*.h says about a system with the headers of that system: python3 tests/numbers.py

The runtime of huz programs is compiled without headers of the system, so that it can be compiled on every other one,
too. All numbers, structures and prototypes that it needs are written by hand, and a wrong one is a call of something
else. So each system looks at its own file:

  rt_linux.h      on Linux
  rt_darwin.h     on macOS
  rt_kernel32.h   on Windows, and with a compiler for Windows on other systems (--windows)

Every constant, the size of every structure and the place of each of its fields is printed by two small programs, one
that includes our file and one that includes the system's. The prototypes are compiled behind those of the system:
the compiler refuses them if they say something else.
"""
import argparse, os, re, subprocess, sys, tempfile

SRC = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "src")
FILES = {
    "linux": ("rt_linux.h", ["asm/unistd.h", "fcntl.h", "sys/mman.h"]),
    "darwin": ("rt_darwin.h", ["errno.h", "fcntl.h", "signal.h", "sys/mman.h", "sys/stat.h", "sys/sysctl.h", "time.h", "unistd.h", "stdlib.h"]),
    "win32": ("rt_kernel32.h", ["windows.h"]),
}


def fields(body):
    """The names in what stands between the braces of a structure."""
    names = []
    for one in body.split(";"):
        one = re.sub(r"\[[^]]*\]", "", one).strip()
        pointer = re.search(r"\(\*(\w+)\)", one)  # to a function
        if pointer:
            names.append(pointer[1])
        elif one:
            names += re.findall(r"(\w+)\s*(?:,|$)", one)
    return names


def questions(text):
    """What to print, as expressions of C."""
    ask = re.findall(r"^#define (__NR_\w+) ", text, re.M) + re.findall(r"^#define ([A-Z]\w+) [^(\n]*\(?[^\n]*$", text, re.M)
    ask = [n for n in dict.fromkeys(ask) if n not in ("NR", "CALLBACK", "KERNEL32", "OPEN")]
    for body in re.findall(r"^(?:typedef )?enum \{(.*?)\}", text, re.M | re.S):
        ask += re.findall(r"\b([A-Z]\w*)\s*=", body)
    for kind, tag, body, name in re.findall(r"^(?:typedef )?(struct|union) ?(\w*) \{(.*?)^\} ?(\w*);", text, re.M | re.S):
        name = name or f"{kind} {tag}"
        ask += [f"sizeof({name})"] + [f"__builtin_offsetof({name}, {f})" for f in fields(body)]
    return ask


def prototypes(text):
    """The functions, without the names that the linker sees instead."""
    text = re.sub(r"^#.*", "", text, flags=re.M)
    text = re.sub(r"\bKERNEL32\((.+?), (\w+),\s*(\(.*?\))\);", r"__declspec(dllimport) \1 WINAPI \2\3;", text, flags=re.S)
    text = re.sub(r" __asm__\([^)]*\);", ";", text).replace("LONG(CALLBACK *handler)", "LONG(WINAPI *handler)")
    found = re.findall(r"^(?!typedef|enum|struct \w+ \{|#)((?:[\w()]+[ *]+)+(\w+)\((?:[^;{}])*\);)", text, re.M)
    return [p for p, name in found if not name.endswith("_stack")]  # open_stack is no function of the system


def values(ask, include, tmp, which, flags):
    source, exe = os.path.join(tmp, which + ".c"), os.path.join(tmp, which + ".exe")
    with open(source, "w") as f:
        f.write(f"{include}\nint printf(const char *, ...);\nint main(void) {{\n")
        f.writelines(f'  printf("%lld {q}\\n", (long long)({q}));\n' for q in ask)
        f.write("  return 0;\n}\n")
    subprocess.run([*flags, "-w", source, "-o", exe], check=True)
    out = subprocess.run([*UNDER, exe], capture_output=True, text=True, check=True).stdout
    return {q: n for n, q in (line.split(" ", 1) for line in out.splitlines())}


def main():
    global UNDER
    ap = argparse.ArgumentParser(usage=__doc__)
    ap.add_argument("--windows", action="store_true", help="compare rt_kernel32.h, with the compiler in CC")
    ap.add_argument("--under", default="", help="start the programs with this one, for example wine")
    o = ap.parse_args()
    UNDER = o.under.split()
    which = "win32" if o.windows or sys.platform in ("win32", "cygwin") else "darwin" if sys.platform == "darwin" else "linux"
    name, headers = FILES[which]
    with open(os.path.join(SRC, name)) as f:
        text = re.sub(r" *//.*", "", f.read()).replace("\\\n", "")
    compiler = os.environ.get("CC", "clang").split() + ["-std=gnu17"]
    ask, types = questions(text), prototypes(text)
    theirs = "#define _GNU_SOURCE\n" + "\n".join(f"#include <{h}>" for h in headers)
    with tempfile.TemporaryDirectory() as tmp:
        a = values(ask, f'#include "{os.path.join(SRC, name)}"', tmp, "ours", compiler)
        b = values(ask, theirs, tmp, "theirs", compiler)
        bad = [f"{q} is {b[q]}, not {a[q]}" for q in ask if a[q] != b[q]]
        source = os.path.join(tmp, "prototypes.c")
        with open(source, "w") as f:
            f.write(theirs + "\n#undef open\n" + "\n".join(types) + "\n")
        p = subprocess.run([*compiler, "-fsyntax-only", "-Wno-everything", source], capture_output=True, text=True)
        bad += [line.split("error: ", 1)[1] for line in p.stderr.splitlines() if "error: " in line]
    print("\n".join(f"FAIL {name}: {line}" for line in bad) or f"ok   {name}: {len(ask)} numbers and {len(types)} functions are those of this system")
    return 1 if bad or not ask else 0


if __name__ == "__main__":
    sys.exit(main())
