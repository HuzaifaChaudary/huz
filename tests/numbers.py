#!/usr/bin/env python3
"""Compares what src/rt_linux.h says about the Linux kernel with the headers of this system: python3 tests/numbers.py

The runtime of huz programs for Linux is compiled without headers of the system, so that it can be compiled on every
other one, too. All numbers in it are written by hand, and a wrong one is a call of something else. Each name that
rt_linux.h defines is printed by two small programs, one that includes it and one that includes the headers of Linux.
On other systems there is nothing to compare with.
"""
import os, re, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
HEADER = os.path.join(os.path.dirname(HERE), "src", "rt_linux.h")
THEIRS = ["asm/unistd.h", "fcntl.h", "sys/mman.h"]


def values(names, include, tmp, which):
    source, exe = os.path.join(tmp, which + ".c"), os.path.join(tmp, which)
    with open(source, "w") as f:
        f.write(f"#define _GNU_SOURCE\n#include <stdio.h>\n{include}\nint main(void) {{\n")
        f.writelines(f'  printf("{n} %lld\\n", (long long)({n}));\n' for n in names)
        f.write("  return 0;\n}\n")
    subprocess.run([os.environ.get("CC", "clang"), "-w", source, "-o", exe], check=True)
    return dict(line.split() for line in subprocess.run([exe], capture_output=True, text=True, check=True).stdout.splitlines())


def main():
    if not sys.platform.startswith("linux"):
        print("numbers: only Linux has the headers to compare with")
        return 0
    with open(HEADER) as f:
        text = re.sub(r"//.*", "", f.read())
    names = re.findall(r"^#define (__NR_\w+) ", text, re.M)
    for body in re.findall(r"^enum \{(.*?)\};", text, re.M | re.S):
        names += re.findall(r"\b([A-Z]\w*)\s*=", body)
    with tempfile.TemporaryDirectory() as tmp:
        ours = values(names, f'#include "{HEADER}"', tmp, "ours")
        theirs = values(names, "\n".join(f"#include <{h}>" for h in THEIRS), tmp, "theirs")
    bad = [f"{n} is {theirs[n]}, not {ours[n]}" for n in names if ours[n] != theirs[n]]
    print("\n".join(f"FAIL {b}" for b in bad) or f"ok   {len(names)} numbers of the Linux kernel")
    return 1 if bad or not names else 0


if __name__ == "__main__":
    sys.exit(main())
