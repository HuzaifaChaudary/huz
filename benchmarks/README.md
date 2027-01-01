# Benchmarks

Small programs, written in huz and in C with the same algorithm and the same data, eight of them also in Python. All
versions must print the same result. `make bench` builds and times them; `python3 benchmarks/run.py --write` also
updates the table below.

huz is built with `huz build -O`, C with `clang -O3 -mcpu=native`. Python is the usual CPython, without packages.
"Level" means a difference of at most 5%, which is noise.

<!-- results -->
| program | huz | C | Python | huz against C | huz against Python |
|---|---:|---:|---:|---:|---:|
| [base64](programs/base64) | 29 ms | 38 ms |  | 1.31× faster |  |
| [bintrees](programs/bintrees) | 41 ms | 215 ms |  | 5.21× faster |  |
| [csv](programs/csv) | 33 ms | 43 ms | 583 ms | 1.32× faster | 17.9× faster |
| [dijkstra](programs/dijkstra) | 27 ms | 27 ms |  | level |  |
| [expr](programs/expr) | 19 ms | 52 ms |  | 2.67× faster |  |
| [fannkuch](programs/fannkuch) | 83 ms | 95 ms | 2.1 s | 1.13× faster | 25.6× faster |
| [hashmap](programs/hashmap) | 38 ms | 144 ms |  | 3.77× faster |  |
| [jacobi](programs/jacobi) | 50 ms | 61 ms |  | 1.22× faster |  |
| [knapsack](programs/knapsack) | 28 ms | 34 ms |  | 1.22× faster |  |
| [lu](programs/lu) | 38 ms | 42 ms |  | 1.1× faster |  |
| [mandelbrot](programs/mandelbrot) | 42 ms | 184 ms |  | 4.37× faster |  |
| [matmul](programs/matmul) | 36 ms | 118 ms |  | 3.32× faster |  |
| [nbody](programs/nbody) | 108 ms | 131 ms | 12.8 s | 1.21× faster | 118× faster |
| [queens](programs/queens) | 110 ms | 113 ms |  | level |  |
| [quicksort](programs/quicksort) | 117 ms | 164 ms |  | 1.4× faster |  |
| [sieve](programs/sieve) | 116 ms | 121 ms | 477 ms | level | 4.11× faster |
| [sortwords](programs/sortwords) | 32 ms | 90 ms | 610 ms | 2.78× faster | 18.8× faster |
| [spectral](programs/spectral) | 52 ms | 119 ms | 6.4 s | 2.27× faster | 122× faster |
| [strbuild](programs/strbuild) | 87 ms | 112 ms | 5.0 s | 1.29× faster | 57.1× faster |
| [unionfind](programs/unionfind) | 35 ms | 40 ms |  | 1.14× faster |  |
| [wordcount](programs/wordcount) | 31 ms | 126 ms | 753 ms | 4.06× faster | 24.3× faster |

Medians of 15 runs, for Python of 3. Apple M5, macOS 26.5.2, Apple clang version 21.0.0 (clang-2100.1.1.101), Python 3.15.0, 2027-01-01.
Against C: faster in 18, level in 3, slower in 0 of 21 programs.
Against Python: faster in 8, level in 0, slower in 0 of 8 programs.
<!-- end -->

## On other systems

The same programs on the machines that GitHub rents out, 30 rounds each, in three runs of
[this workflow](../.github/workflows/benchmarks.yml). GitHub decides which machine a run gets, so some appear more
than once. "On average" is the geometric mean over all programs.

| machine | runs | huz against C: faster, level, slower | on average | huz against Python, on average |
|---|---:|---:|---:|---:|
| Apple M5, macOS (the table above) | 1 | 18, 3, 0 | 1.78× | 30× |
| Apple M1, macOS | 3 | 18, 3, 0 and 18, 3, 0 and 17, 3, 1 | 1.71× to 1.75× | 30× to 32× |
| AMD EPYC 7763 (Zen 3), Linux | 2 | 21, 0, 0 both times | 1.93× and 1.94× | 54× and 67× |
| Intel Xeon 6973P, Linux | 1 | 20, 1, 0 | 1.78× | 42× |
| AMD Zen 5 (family 26), Windows | 1 | 21, 0, 0 | 1.96× | 46× |
| AMD Zen 4 (family 25, model 17), Windows | 2 | 21, 0, 0 both times | 1.87× and 1.89× | 48× |
| Neoverse V3 (ARM), Linux | 1 | 21, 0, 0 | 1.61× | 32× |
| Neoverse N2 (ARM), Linux | 2 | 19, 2, 0 both times | 1.64× and 1.71× | 36× and 37× |

Of the 252 races on rented machines huz was faster in 237 and level in 14. C was faster in one: `lu` on one of the
three Apple M1 machines, by 6%. On the other two huz was 4 to 5% ahead in `lu`, which counts as level. The level
ones are `dijkstra`, `lu`, `queens` and `sieve` on the Apple M1, `expr` and `spectral` on the Neoverse N2 and `queens`
on the Xeon. For `dijkstra`, `queens` and `spectral` huz and clang make the same machine code for the loop that takes
the time.

These are virtual machines that others use at the same time, so a level race can come out about 5% to either side
from one run to the next, as `lu` on the Apple M1 did. On Windows even a copy of the same file can take 20% longer or
shorter, because Windows loads every file at another random address. Anyone can repeat it with the workflow above.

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
