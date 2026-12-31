#!/usr/bin/env python3
"""Python for the convenience, huz for the speed: python3 report.py

Builds primes.huz once, gives it numbers on standard input and reads the answers from its output. The same way
works from every language that can start a program.
"""
import pathlib
import subprocess

here = pathlib.Path(__file__).resolve().parent
huz = here.parent.parent / "build" / "huz"
program = here.parent.parent / "build" / "primes"

subprocess.run([huz, "build", "-O", here / "primes.huz", "-o", program], check=True)
limits = [10**k for k in range(1, 8)]
answer = subprocess.run([program], input="\n".join(map(str, limits)), capture_output=True, text=True, check=True).stdout

for limit, primes in zip(limits, answer.split()):
    print(f"{int(primes):>8,} primes up to {limit:,}")
