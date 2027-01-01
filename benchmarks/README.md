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
| [bintrees](programs/bintrees) | 39 ms | 205 ms |  | 5.26× faster |  |
| [csv](programs/csv) | 29 ms | 40 ms | 586 ms | 1.35× faster | 19.9× faster |
| [dijkstra](programs/dijkstra) | 25 ms | 25 ms |  | level |  |
| [expr](programs/expr) | 19 ms | 49 ms |  | 2.55× faster |  |
| [fannkuch](programs/fannkuch) | 79 ms | 90 ms | 2.0 s | 1.14× faster | 25.4× faster |
| [hashmap](programs/hashmap) | 34 ms | 133 ms |  | 3.93× faster |  |
| [jacobi](programs/jacobi) | 57 ms | 56 ms |  | level |  |
| [knapsack](programs/knapsack) | 32 ms | 32 ms |  | level |  |
| [lu](programs/lu) | 39 ms | 39 ms |  | level |  |
| [mandelbrot](programs/mandelbrot) | 40 ms | 181 ms |  | 4.55× faster |  |
| [matmul](programs/matmul) | 33 ms | 110 ms |  | 3.29× faster |  |
| [nbody](programs/nbody) | 105 ms | 127 ms | 12.1 s | 1.21× faster | 115× faster |
| [queens](programs/queens) | 104 ms | 107 ms |  | level |  |
| [quicksort](programs/quicksort) | 109 ms | 160 ms |  | 1.46× faster |  |
| [sieve](programs/sieve) | 110 ms | 119 ms | 450 ms | 1.08× faster | 4.1× faster |
| [sortwords](programs/sortwords) | 30 ms | 85 ms | 592 ms | 2.89× faster | 20× faster |
| [spectral](programs/spectral) | 49 ms | 114 ms | 5.8 s | 2.31× faster | 117× faster |
| [strbuild](programs/strbuild) | 83 ms | 108 ms | 4.4 s | 1.3× faster | 52.8× faster |
| [unionfind](programs/unionfind) | 32 ms | 37 ms |  | 1.14× faster |  |
| [wordcount](programs/wordcount) | 28 ms | 119 ms | 653 ms | 4.25× faster | 23.4× faster |

Medians of 15 runs, for Python of 3. Apple M5, macOS 26.5.2, Apple clang version 21.0.0 (clang-2100.1.1.101), Python 3.15.0, 2027-01-01.
Against C: faster in 15, level in 6, slower in 0 of 21 programs.
Against Python: faster in 8, level in 0, slower in 0 of 8 programs.
<!-- end -->

## On other systems

The same programs on the machines that GitHub rents out. "On average" is the geometric mean over all programs.

| machine | huz against C: faster, level, slower | on average | huz against Python, on average |
|---|---:|---:|---:|
| Apple M5, macOS (the table above) | 15, 6, 0 | 1.73× | 30× |
| Apple M1, macOS | 15, 4, 2 | 1.72× | 33× |
| AMD EPYC 9V74, Linux | 20, 1, 0 | 2.04× | 53× |
| AMD EPYC (family 25, model 17), Windows | 19, 2, 0 | 1.82× | 49× |
| Neoverse N2 (ARM), Linux | 18, 3, 0 | 1.57× | 36× |

C was faster in two of these 84 races, both on the Apple M1: in `lu` by 13% and in `fannkuch` by 7%. These are virtual
machines that others use at the same time, and GitHub does not always give the same model, so in another run one or two
programs may change sides. On Windows even a copy of the same file can take 20% longer or shorter, because Windows loads
every file at another random address. Anyone can repeat it with [this workflow](../.github/workflows/benchmarks.yml).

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
- **Rounding:** in `nbody` a product and the sum after it are rounded once, in C because clang does so by default, in huz
  because the program says `v = v - d * m`. On the M5 two roundings are faster in both languages: 89 ms for C with
  `-ffp-contract=off`, 86 ms for huz with `v -= d * m`. On the other machines above huz is faster with one.
- **No `fib`:** the usual recursive Fibonacci function is missing on purpose. huz's compiler removes most of its calls,
  so it would not measure calls.

## Adding a program or a language

A program is a folder `programs/NAME` with `NAME.huz`, `NAME.c` and `expected.txt`. It should run for 20 to 200 ms and
print something that depends on all of its work. `NAME.py` is optional. For another language, add its commands to
`LANGUAGES` in [run.py](run.py). Improvements to the C and Python versions are as welcome as those to huz.

[agents.py](agents.py) compares something else: what each language says about typical mistakes, and how long it takes
from a changed file to the result of its tests. See [huz for AI agents](../docs/ai-agents.md).
