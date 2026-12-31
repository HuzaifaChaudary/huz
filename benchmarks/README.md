# Benchmarks

Small programs, written once in huz and once in C with the same algorithm and the same data. Both must print the same
result. `make bench` builds and times them; `python3 benchmarks/run.py --write` also updates the table below.

huz is built with `huz build -O`, C with `clang -O3 -mcpu=native`. In the last column, less than 1 means that huz was
faster.

<!-- results -->
| program | huz | C | huz / C |
|---|---:|---:|---:|
| [base64](programs/base64) | 36.6 ms | 36.3 ms | 1.01 |
| [bintrees](programs/bintrees) | 39.3 ms | 203.8 ms | 0.19 |
| [csv](programs/csv) | 29.9 ms | 40.3 ms | 0.74 |
| [dijkstra](programs/dijkstra) | 27.6 ms | 25.8 ms | 1.07 |
| [expr](programs/expr) | 18.5 ms | 49.2 ms | 0.38 |
| [fannkuch](programs/fannkuch) | 79.4 ms | 90.7 ms | 0.88 |
| [hashmap](programs/hashmap) | 36.7 ms | 139.5 ms | 0.26 |
| [jacobi](programs/jacobi) | 58.6 ms | 58.9 ms | 1.00 |
| [knapsack](programs/knapsack) | 52.1 ms | 32.7 ms | 1.59 |
| [lu](programs/lu) | 39.7 ms | 39.6 ms | 1.00 |
| [mandelbrot](programs/mandelbrot) | 40.0 ms | 181.5 ms | 0.22 |
| [matmul](programs/matmul) | 33.9 ms | 112.0 ms | 0.30 |
| [nbody](programs/nbody) | 86.2 ms | 127.1 ms | 0.68 |
| [queens](programs/queens) | 104.5 ms | 107.6 ms | 0.97 |
| [quicksort](programs/quicksort) | 153.3 ms | 160.5 ms | 0.96 |
| [sieve](programs/sieve) | 115.6 ms | 125.9 ms | 0.92 |
| [sortwords](programs/sortwords) | 30.5 ms | 85.8 ms | 0.36 |
| [spectral](programs/spectral) | 49.8 ms | 114.2 ms | 0.44 |
| [strbuild](programs/strbuild) | 83.9 ms | 109.6 ms | 0.77 |
| [unionfind](programs/unionfind) | 37.6 ms | 39.5 ms | 0.95 |
| [wordcount](programs/wordcount) | 30.0 ms | 119.6 ms | 0.25 |

Medians of 10 runs. Apple M5, macOS 26.5.2, Apple clang version 21.0.0 (clang-2100.1.1.101), 2026-12-31.
<!-- end -->

## How to read this

These are small programs on one machine. They show what the compilers do with certain loops, not how large
applications behave. Differences of 5% are noise.

- **huz checks, C does not.** huz stops on overflow and on a bad index. In `knapsack` that costs a lot, because the check
  of each sum keeps the inner loop from running in vectors.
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
print something that depends on all of its work. For another language, add its build command to `LANGUAGES` in
[run.py](run.py) and a source file to every program. Improvements to the C versions are as welcome as those to huz.
