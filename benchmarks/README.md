# Benchmarks

Small programs, written in huz and in C with the same algorithm and the same data, eight of them also in Python. All
versions must print the same result. `make bench` builds and times them; `python3 benchmarks/run.py --write` also
updates the table below.

huz is built with `huz build -O`, C with `clang -O3 -mcpu=native`. Python is the usual CPython, without packages.
"Level" means a difference of at most 5%, which is noise.

<!-- results -->
| program | huz | C | Python | huz against C | huz against Python |
|---|---:|---:|---:|---:|---:|
| [base64](programs/base64) | 36 ms | 36 ms |  | level |  |
| [bintrees](programs/bintrees) | 40 ms | 202 ms |  | 5.09× faster |  |
| [csv](programs/csv) | 30 ms | 40 ms | 582 ms | 1.33× faster | 19.2× faster |
| [dijkstra](programs/dijkstra) | 28 ms | 26 ms |  | 1.08× slower |  |
| [expr](programs/expr) | 18 ms | 49 ms |  | 2.66× faster |  |
| [fannkuch](programs/fannkuch) | 79 ms | 91 ms | 2.0 s | 1.14× faster | 25.4× faster |
| [hashmap](programs/hashmap) | 36 ms | 140 ms |  | 3.87× faster |  |
| [jacobi](programs/jacobi) | 58 ms | 58 ms |  | level |  |
| [knapsack](programs/knapsack) | 52 ms | 33 ms |  | 1.57× slower |  |
| [lu](programs/lu) | 40 ms | 39 ms |  | level |  |
| [mandelbrot](programs/mandelbrot) | 40 ms | 182 ms |  | 4.54× faster |  |
| [matmul](programs/matmul) | 34 ms | 111 ms |  | 3.29× faster |  |
| [nbody](programs/nbody) | 86 ms | 128 ms | 12.1 s | 1.48× faster | 141× faster |
| [queens](programs/queens) | 105 ms | 108 ms |  | level |  |
| [quicksort](programs/quicksort) | 153 ms | 161 ms |  | 1.05× faster |  |
| [sieve](programs/sieve) | 116 ms | 127 ms | 470 ms | 1.1× faster | 4.05× faster |
| [sortwords](programs/sortwords) | 31 ms | 86 ms | 603 ms | 2.75× faster | 19.3× faster |
| [spectral](programs/spectral) | 50 ms | 115 ms | 5.8 s | 2.3× faster | 117× faster |
| [strbuild](programs/strbuild) | 85 ms | 109 ms | 4.5 s | 1.29× faster | 52.9× faster |
| [unionfind](programs/unionfind) | 38 ms | 40 ms |  | level |  |
| [wordcount](programs/wordcount) | 29 ms | 120 ms | 665 ms | 4.08× faster | 22.6× faster |

Medians of 8 runs, for Python of 3. Apple M5, macOS 26.5.2, Apple clang version 21.0.0 (clang-2100.1.1.101), Python 3.15.0, 2026-12-31.
Against C: faster in 14, level in 5, slower in 2 of 21 programs.
Against Python: faster in 8, level in 0, slower in 0 of 8 programs.
<!-- end -->

## How to read this

These are small programs on one machine. They show what the compilers do with certain loops, not how large
applications behave.

- **huz checks, C does not.** huz stops on overflow and on a bad index. In `knapsack` that costs a lot, because the check
  of each sum keeps the inner loop from running in vectors.
- **Python** versions are written the way a Python programmer would, with its fast built-in functions where they fit. In
  `sieve`, `sortwords` and `wordcount` those do most of the work. Libraries like numpy would make `nbody` and
  `spectral` much faster.
- **Memory:** `bintrees` allocates millions of small blocks. C uses the `malloc` of macOS, huz has its own lists of free
  blocks. A C program with such an allocator would be much faster than the one here.
- **Maps:** C has no maps, so `hashmap` and `wordcount` contain a simple table with linear probing. A tuned C library
  would do better. For large maps huz asks for memory ahead of time, which the C table does not.
- **Loop order:** in `matmul`, `spectral` and `mandelbrot` huz's compiler rearranges the outer loops, see
  [internals](../docs/internals.md#fast-programs). A C programmer can write the same by hand.
- **Rounding:** clang turns `a * b + c` into one operation in `nbody`, which is slower there. With
  `-ffp-contract=off` C needs about as long as huz.
- **No `fib`:** the usual recursive Fibonacci function is missing on purpose. huz's compiler removes most of its calls,
  so it would not measure calls.

## Adding a program or a language

A program is a folder `programs/NAME` with `NAME.huz`, `NAME.c` and `expected.txt`. It should run for 20 to 200 ms and
print something that depends on all of its work. `NAME.py` is optional. For another language, add its commands to
`LANGUAGES` in [run.py](run.py). Improvements to the C and Python versions are as welcome as those to huz.

[agents.py](agents.py) compares something else: what each language says about typical mistakes, and how long it takes
from a changed file to the result of its tests. See [huz for AI agents](../docs/ai-agents.md).
