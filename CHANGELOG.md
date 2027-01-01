# Changes

huz follows [semantic versioning](https://semver.org). Before 1.0, every 0.x version may change the language.

## Not released yet

- `huz build --target windows-x64` writes a program for another system, on every system, without other tools, in the same
  time as for your own: macOS, Linux and Windows on ARM and Intel processors. `huz targets` lists them. Such a program
  contains only what it uses of huz's runtime: hello world has 13 to 17 KB for Linux and Windows
- New systems for programs: Windows on ARM, Linux on RISC-V (this one always needs clang), and the command line of Android
- `huz build -O` on Macs with an Intel processor
- Colours and indentation for VS Code, Vim, Neovim, Emacs and Sublime Text: see [editors](editors/README.md)
- huz comes with a library. `use roman` looks for `roman.huz` next to the file first, then for a file of the library, which
  is inside the compiler
- Names of used files no longer hide built-in functions: `text.split(",")` means the same whatever a file uses. The `split`
  of a used file `re.huz` is spelled out, as `re.split(...)`. `x.area()` finds the function `area` in the file that
  declares the type of `x`, also if another used file has one, or if `area` is built in
- Fixed: a small program that uses large files could stop with "too many different names"
- Files of huz's own library can call the runtime: `extern "huz" fun clock_ns() int`, or a list of functions below
  `extern "huz"`. `extern` is only special in front of a name in quotes
- `build -O` on Apple's processors: a loop whose rounds take a root or a quotient and then change one place that every
  round changes and one of their own, as when every body of a simulation pulls every other one, computes two rounds
  side by side before it stores. All results keep their bits. A simulation of five bodies is 1.1 to 1.2 times as fast
- `build -O` on Apple's processors: two statements that do the same to two neighbouring fields of a record, as
  `b.vx = b.vx - dx * m` and `b.vy = b.vy - dy * m`, load, compute and store both fields together. All results keep
  their bits. The simulation of five bodies is another 1.07 to 1.2 times as fast
- Linux: programs with large lists and maps are up to 1.4 times faster, because they ask for memory pages of 2 MB
- Large lists do not start at the same place of a page any more. Loops over several of them are up to 1.6 times faster on
  Intel and AMD processors
- `build -O` on Intel and AMD processors: loops that look things up in a table are up to 1.5 times faster
- `build -O` with clang 20 on Intel and AMD processors compiled every part of a program twice, and the second time without
  huz's own settings. A long list of processor features did not fit into the command
- `build -O`: a loop that looks for an element, as in `while a[i] < pivot: i += 1`, reads ahead in the list. A quicksort is
  1.15 to 1.7 times as fast, a search through a long list 1.5 to 3 times
- `build -O`: loops over lists with checked `+` and `-` take 128 bytes a round and test all their checks at once: up to
  1.2 times as fast
- `build -O` on Intel and AMD processors: a loop of about a hundred rounds or more that fills a list starts its writes
  at a 64-byte line of memory: 1.1 to 1.4 times as fast on AMD, up to 1.2 times on Intel while the list fits into the
  second cache, and one kind of loop 2.5 times on Intel. An LU decomposition is 1.15 to 1.25 times as fast on AMD
- `build -O` on ARM processors: such a loop lines up its writes too, at 16 bytes on Apple's processors and at 32 on
  others. An LU decomposition is 1.05 to 1.1 times as fast, a knapsack 1.1 to 1.2 times. On every processor the loop
  behind the single rounds keeps its four vectors a round: an LU decomposition on AMD Zen 3 is 1.1 times as fast again
- `build -O` with AVX-512: loops around a loop whose steps wait for each other run sixteen rounds side by side: 1.4 times
  as fast for a Mandelbrot set
- `build -O`: after a call that changes the numbers of a list but not the list, indexes are not checked a second time
- Windows: a large list that grows in its place asks the system only for its new pages
- `build -O` knows what a program stores into a list, and how long a list is after a loop has filled it. An index that
  comes out of a list, as in `i = parent[i]`, is not checked if every number stored there fits. A union-find has no
  index check left
- `build -O` learns from `if i % width > 0` that `i - 1` is a good index, and from `< width - 1` that `i + 1` is one
- `build -O`: a loop that picks its places in large lists with a number it steps itself, and goes one way or another
  with what it finds there, reads those places early. A union-find that joins random pairs is 1.15 to 1.7 times as fast
- `build -O`: a function that calls itself in a loop tests first whether the call would return at once, and otherwise
  calls only the rest of itself. A search that tries every way, as for queens on a board, is up to 1.1 times as fast
- `build -O` on Intel and AMD processors: where such a call is left out, what the caller does with its result is done
  on the spot, with a result that is often a known number. The same search is 1.02 to 1.16 times as fast again
- `build -O` on AMD Zen 5 processors: innermost loops start at a 64-byte line of memory. A small loop that lies across
  two lines is slow on these processors: a search for the cheapest ways with a heap is 5% faster, and no benchmark
  program is slower
- `build -O` on Macs with Apple's processors: since 0.2.0 one of huz's settings for clang switched off, as a side effect
  in clang 21 and older, what clang knows about these processors: every loop on vectors got two copies at most, where
  clang means to make four. The setting is gone; it no longer made anything faster
- `build -O` on Apple's processors: a loop that reads three to five places of its lists and writes one gets two copies,
  not the four that LLVM would make. With four, a heat plate takes 1.15 times as long on an M5 and 1.4 times on an M1
- `build -O` on ARM's Neoverse N2: loops on vectors get up to four copies, not two. An LU decomposition is 1.06 times as
  fast, a heat plate 1.03 times
- `build -O`: a loop that moves the bits of bytes about and looks the results up in a small table, as an encoder for
  base64 or hex does, makes 16 rounds at once on ARM processors, and 32 on Intel and AMD processors with AVX2.
  An encoder for base64 is 5 times as fast on an Apple M5 and 4.6 times on an AMD Zen 3, one for hex 9 and 10 times
- `build -O`: a loop that goes on with the smaller of two neighbours of a list, as a heap does with its two children,
  makes that step without a jump while the list is short, and with a jump when it is long. Each is the fast way
  there, and where a list is a long one depends on the processor. On Intel and AMD a search for the cheapest ways with a
  heap is 1.35 to 1.55 times as fast and a heapsort of random numbers 1.5 to 1.9 times. On ARM a heap of floating-point
  numbers is 1.2 to 1.7 times as fast, and a heap of whole numbers that no longer fits into the caches 1.2 to 2.5
  times: on a Neoverse N2 such a heap had taken 2.2 times as long as in C. A heap of numbers that are all equal is 3 to
  11% slower on Intel and AMD
- Fixed: a slice from the start of a list, as in `p := xs[0..n]`, followed `n` when that variable changed afterwards
- Fixed, Intel and AMD processors without `-O`: a comparison of a 64-bit number with an element of a list of `i32` or
  `u32` read eight bytes of the list, so `if xs.len > int(xs[k])` could go the wrong way
- Fixed, Intel and AMD processors without `-O`: a division whose numbers do not change in a loop was computed in front
  of the loop. If the loop made no round, the program could stop there with a division by zero
- Fixed, `build -O`: LLVM was told that two lists lie apart after they had changed names, as in `a, b = b, a`, in a
  function that changes both and gives nothing back, or in a function that LLVM copies into a loop which passes them
  the other way round each time. A loop could then read an element before it was written. No program is known that
  went wrong with the settings huz ships; a setting of the tests showed it
- Fixed, `build -O`: a loop with a step of its own, as in `for j in a..b by s`, asks early for the place of a later
  round. Near the end that place lies behind the list, and LLVM was told that it lies inside. No program is known
  that went wrong; asking cannot fail, but the claim was not true
- Fixed: a loop such as `n += clz(i)` was not tested for overflow if `clz`, `ctz` or `popcount` was a function of the
  program itself, so the sum could be wrong instead of stopping the program

## 0.2.0

- huz runs on Linux (ARM, Intel and AMD) and on Windows (Intel and AMD), with both back ends. On Macs with Intel processors
  everything but `build -O` works
- Programs for Linux and Windows contain no C library: hello world has about 70 KB and depends on nothing
- `lines()` also cuts at `\r\n`, the line ends of Windows
- Fixed: a loop over constant `u64` numbers from a huge one down to a small one, which has no rounds, ran
- `build -O` runs loops over lists of integers on vectors although they check for overflow: twice as fast for `int`, up to
  ten times for `u8`
- `sort()` puts every NaN last, whatever its sign
- `make release` builds the compiler for other computers than your own
- `sin`, `cos`, `tan`, `atan2`, `exp`, `log`, `pow` and `%` on floats are written in huz. They give the same digits on every
  system and are never further than 0.51 units in the last place from the exact value in our tests. The last digit of a
  result can differ from that of 0.1.0, which used the C library of macOS

## 0.1.0

The first version.

- The language: records, kinds, optionals, generics, lists, maps, ownership without a garbage collector, tests
- `huz run`, `check`, `test` and `build` with an own back end for arm64, `huz build -O` with LLVM
- macOS on Apple silicon
- A skill that teaches huz to AI agents
