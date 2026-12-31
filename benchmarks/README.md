# Benchmarks

Small programs, written in huz and in C with the same algorithm and the same data, eight of them also in Python. All
versions must print the same result. `make bench` builds and times them; `python3 benchmarks/run.py --write` also
updates the table below.

huz is built with `huz build -O`, C with `clang -O3 -mcpu=native`. Python is the usual CPython, without packages.
"Level" means a difference of at most 5%, which is noise.

<!-- results -->
| program | huz | C | Python | huz against C | huz against Python |
|---|---:|---:|---:|---:|---:|
| [base64](programs/base64) | 37 ms | 37 ms |  | level |  |
| [bintrees](programs/bintrees) | 40 ms | 224 ms |  | 5.63× faster |  |
| [csv](programs/csv) | 31 ms | 42 ms | 584 ms | 1.33× faster | 18.6× faster |
| [dijkstra](programs/dijkstra) | 27 ms | 26 ms |  | level |  |
| [expr](programs/expr) | 19 ms | 51 ms |  | 2.62× faster |  |
| [fannkuch](programs/fannkuch) | 81 ms | 93 ms | 2.0 s | 1.14× faster | 24.8× faster |
| [hashmap](programs/hashmap) | 36 ms | 136 ms |  | 3.8× faster |  |
| [jacobi](programs/jacobi) | 59 ms | 59 ms |  | level |  |
| [knapsack](programs/knapsack) | 34 ms | 34 ms |  | level |  |
| [lu](programs/lu) | 41 ms | 41 ms |  | level |  |
| [mandelbrot](programs/mandelbrot) | 42 ms | 180 ms |  | 4.32× faster |  |
| [matmul](programs/matmul) | 35 ms | 116 ms |  | 3.33× faster |  |
| [nbody](programs/nbody) | 90 ms | 129 ms | 12.3 s | 1.43× faster | 137× faster |
| [queens](programs/queens) | 108 ms | 112 ms |  | level |  |
| [quicksort](programs/quicksort) | 153 ms | 161 ms |  | 1.05× faster |  |
| [sieve](programs/sieve) | 104 ms | 119 ms | 450 ms | 1.15× faster | 4.32× faster |
| [sortwords](programs/sortwords) | 31 ms | 90 ms | 586 ms | 2.87× faster | 18.8× faster |
| [spectral](programs/spectral) | 52 ms | 118 ms | 6.0 s | 2.28× faster | 117× faster |
| [strbuild](programs/strbuild) | 84 ms | 110 ms | 4.7 s | 1.3× faster | 55.6× faster |
| [unionfind](programs/unionfind) | 38 ms | 38 ms |  | level |  |
| [wordcount](programs/wordcount) | 30 ms | 123 ms | 686 ms | 4.07× faster | 22.7× faster |

Medians of 8 runs, for Python of 3. Apple M5, macOS 26.5.2, Apple clang version 21.0.0 (clang-2100.1.1.101), Python 3.15.0, 2026-12-31.
Against C: faster in 14, level in 7, slower in 0 of 21 programs.
Against Python: faster in 8, level in 0, slower in 0 of 8 programs.
<!-- end -->

## On other systems

The same programs on the machines that GitHub rents out. "On average" is the geometric mean over all programs.

| machine | huz against C: faster, level, slower | on average | huz against Python, on average |
|---|---:|---:|---:|
| Apple M5, macOS (the table above) | 14, 7, 0 | 1.71× | 31× |
| Apple M1, macOS | 16, 4, 1 | 1.65× | 31× |
| AMD EPYC 9V45, Linux | 14, 6, 1 | 1.65× | 46× |
| Intel Xeon (family 6, model 207), Windows | 13, 6, 2 | 1.60× | 41× |
| Neoverse N2 (ARM), Linux | 12, 7, 2 | 1.33× | 30× |

C was faster in `unionfind` on three of them (by 11 to 22%), and once each in `base64` (25%, Windows), `nbody` (11%, ARM)
and `dijkstra` (7%, AMD). These are virtual machines that others use at the same time, and GitHub does not always give the
same model: in other runs one or two programs changed sides. Anyone can repeat it with
[this workflow](../.github/workflows/benchmarks.yml).

The version of clang matters for both languages. On ARM Linux in a virtual machine on the M5, `nbody` took 117 ms with
clang 18 and 102 ms with clang 20.

## How to read this

These are small programs on one machine. They show what the compilers do with certain loops, not how large
applications behave.

- **huz checks, C does not.** huz stops on overflow and on a bad index. The compiler proves many checks needless and
  makes others for eight numbers at a time, as in `knapsack`. What is left costs a few percent, for example in
  `unionfind`, where every index comes from memory.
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
