# How the compiler works

For people who want to change huz, or who want to know why it is fast. The compiler is written in C, without
dependencies, and everything is in `src/`.

## One front end, two back ends

```
source ──► lexer, parser ──► checks and lowering ──► IR ──┬──► arm64 or x86-64 code ──► run it, or write a file
           one function at a time, all cores              └──► LLVM ──► clang ──► linked file (-O)
```

`huz run`, `huz test` and `huz build` use the first way, `huz build -O` the second.

| files | what they do |
|---|---|
| `main.c` | the command line, the threads, what is remembered between runs |
| `lex.c`, `parse.c`, `decl.c` | text to tokens, tokens to a syntax tree, files to a table of declarations |
| `types.c`, `front.h` | the table of types and how each one is stored |
| `lower.c`, `expr.c`, `glue.c` | the checks of types and ownership, and the translation to IR: statements, expressions, code for each type |
| `prelude.huz` | the part of the library that is written in huz |
| `ir.h` | the intermediate code, IR: the contract between the front end and both back ends. **Read this first** |
| `ranges.c`, `choose.h`, `ahead.c` | optimisations on the IR, for both back ends |
| `native_regs.h`, `native_inline.h`, `native_tidy.h` | the instant back end, as far as it is the same for every processor: clean-up, live ranges, registers |
| `a64.c`, `x64.c` | the rest of it for arm64 and for x86-64: which registers there are, and the instructions for each IR operation |
| `native.c`, `native_a64.h`, `native_x64.h`, `stub.c` | running that code, or writing the executable around it |
| `llvm.c`, `llvm_*.h` | the optimising back end: IR to LLVM's language, clang, linking. `no_llvm.c` takes its place where there is none yet |
| `rt.c`, `rt_*.h` | the runtime that every program contains: memory, output, text, sorting |
| `ir.c`, `ir_check.c` | printing and checking IR |

`huz run --emit-ir FILE` shows the IR of a program, `huz build -O --emit-ll OUT.ll FILE` the LLVM code, `--time` where
the time goes.

The front end does what a general optimiser cannot, because it still knows what the program means: who
owns what, which list a loop walks over, which key a look-up will use. Both back ends get the result, so
the instant build profits as well.

## Fast compiling

**No tools, no library to load.** Without `-O`, huz writes machine code and the finished, signed
executable itself (`a64.c` or `x64.c`, `native.c`). `huz run` and `huz test` do not even write a file. That also
avoids the check that macOS makes when a new executable starts for the first time, 0.35 to 0.42 s on our
machine.

**The runtime is part of the compiler.** It was compiled when huz itself was built. An executable is a copy
of it with the program put in.

**One declaration, one job.** A line that starts at the left edge starts a declaration, so finding all of
them means finding line starts. Each function is parsed, checked, lowered and turned into machine code in
one go while its data is still in the processor's cache. All cores take functions from one list
(`decl.c`, `main.c`).

**No syntax tree for the program.** Trees live only as long as their function. Names are numbers, types are
shared, and memory comes from arenas that are never freed (`lex.c`, `types.c`).

**A few passes to machine code.** One clean-up, then live ranges, registers, output. Checks jump to code
behind the function, so the normal path stays short (`native_regs.h`).

**Nothing to do is noticed early.** An executable carries the hash of everything it was made from. If it
still matches, `huz build` ends there. `huz check` remembers the hashes of the last programs without
mistakes, and `huz test` those whose tests passed, provided that the tests read no file, clock, argument or
input and printed nothing (`main.c`).

**With `-O`, only what changed goes through LLVM.** Large programs are cut into parts at places that do not
move when a function changes. The machine code of each part is kept under the hash of its text. The text
contains no line numbers, so adding a line at the top of a file changes nothing (`llvm.c`).

## Two processors, one set of rules

The compiler makes code for the processor it was built for. `native_regs.h` decides which value lives in which register
and which instructions become one. `a64.c` and `x64.c` answer its questions (*can this constant be part of the
instruction?*) and write the instructions. A third processor would need a third file of that kind, and nothing else.

What x86-64 does its own way:

- It needs a processor with AVX2, FMA and BMI2, which is the level called x86-64-v3. That allows `a * b + c` with one
  rounding, as on arm64, so programs print the same numbers on both.
- A value without a register is read from memory by the instruction that uses it, and so is a value from a list if
  nothing else needs it: `sum += v[i]` is one addition with the address in it.
- Division looks first whether both numbers fit 32 bits, because many processors divide those several times faster.
- `MIN / -1` stops an x86-64 processor, a shift by 64 counts as 0, a float that fits no integer becomes -2^63. Code
  behind the function takes care of these, so programs behave as on arm64.
- Jumps are 2 bytes long if their target is near. Forward it is not known yet how near, so a label that is at most
  10 IR instructions ahead is taken for near. If that was wrong, the function is written again with long jumps.
- Functions of the runtime are called the same way on every system (System V). Between functions of huz, seven integers
  and eight floats travel in registers, results too.

## Fast programs

Each of these rules can be turned off by its name, to see what it brings: `HUZ_NO=once,ahead huz build -O file.huz`,
or `HUZ_NO=all`. No rule looks for a certain program. Each one has conditions that it proves from the code, and leaves the loop alone if it cannot.

**Leaving out checks**

| name | what it does | where |
|---|---|---|
| `ranges` | For every integer the compiler works out between which numbers it always lies, and for pairs, which one is always smaller. Checks that can never fail are left out: in `while lo < hi`, the middle of the two is a good index. | `ranges.c` |
| `callers` | The same across functions: what all callers pass is known inside, and what a function returns is known outside. | `ranges.c` |
| `once` | A loop that counts makes its index checks once, before the first round. If something would go wrong, a second copy of the loop runs that checks each round, so the program stops at the same place, with the same output before it. | `lower.c` |
| `sums` | The same for totals and for products with the loop variable: one test in front shows that they cannot overflow. | `lower.c` |

**Better order of work**

| name | what it does | where |
|---|---|---|
| `jam` | An outer loop runs four rounds at once around its inner loop. Values then stay in registers instead of being loaded and stored four times. | `llvm_jam.h` |
| `wide` | If the loop around such a nest only changes another row, four of its rounds go together too, with four or six rounds of the middle loop. This is the kernel that people write by hand for a matrix product. | `llvm_jam.h` |
| `lanes` | Eight rounds of an outer loop run side by side in vectors, also if their inner loops end at different times. Results are the same to the last bit. | `llvm_lanes.h` |
| `chains` | In `h = h * 31 + x` each round waits for the last. Several rounds are computed apart and then joined, which gives the same `h`. Only for wrapping arithmetic. | `llvm_chains.h` |
| `ahead` | A loop that looks up `map[key]` often knows its next keys. It computes the key of 32 rounds later and asks for that entry's memory. Only for maps above 20 MB, tested once per loop, and for integer keys. Loops that jump far through a large list do the same. | `ahead.c` |
| `choose` | A small `if` becomes a choice between two results, without a jump that the processor could guess wrong. This also works where one way can fail or reads a list, which LLVM has to leave alone. | `choose.h` |

**Less work**

| name | what it does | where |
|---|---|---|
| `parts` | `for word in text.split(" ")` finds each word when it is its turn, 64 bytes at a time, and makes no list. | `lower.c` |
| `twice` | A search in a map is not repeated if nothing has changed since: `if k in m: m[k] += 1` searches once. | `glue.c` |
| `words` | A loop that copies up to 64 bytes becomes a few 8-byte moves. | `lower.c` |
| `merge` | A function that only computes may be called once where the program calls it twice with the same arguments. Its checks do not prevent that: they would stop the program both times. | `llvm.c` |
| `order` | `f(n - 2) + f(n - 1)` calls `f(n - 1)` first, so that `merge` works however the sum is written. | `llvm.c` |
| `unroll` | A recursive function contains a few copies of itself, so it calls less often. | `llvm.c` |

**Better machine code**

| name | what it does | where |
|---|---|---|
| `tiny` | A very small loop that jumps about in memory does four rounds between two tests of its end. | `llvm.c` |
| `place` | Functions move by a few bytes, so that their loops do not lie across the lines that the processor fetches. | `llvm.c` |
| `whole` | A loop that writes records of four numbers is kept from being cut into pairs. | `llvm.c` |
| `inline`, `tidy` | For instant builds, which have no LLVM: small functions go into their callers, values are reused, and what stays the same in a loop is computed before it. | `native_inline.h`, `native_tidy.h` |

**The language itself.** The rest cannot be turned off, because it is how huz works:

- **Values are registers.** Records, lists, texts and optionals are taken apart into numbers before the IR.
  Nothing has to be found out again by an optimiser.
- **Memory** comes from one free list for each size, and compiled code takes and returns blocks itself, in a
  few instructions. Freed blocks know their size from the type, so they have no header.
- **Maps** are one block of memory: tags of one byte, and next to them the entries. A search compares 8 tags
  at once and then usually looks at one entry. Compiled code is made for each type of key.
- **Every type gets its own code** for copying, comparing, hashing and freeing.
- **Borrowing instead of copying** is the rule, and copies are visible: `copy x`.
- **Aliasing is known.** Two owners never share memory, and LLVM is told.
- **Output is collected** and written in large pieces.

## What the speed costs

- `a * b + c` in one expression is rounded once, not twice. Results can differ from C in the last digit; they
  are the same in all builds of huz.
- `-O` makes code for the processor it runs on. Use `--portable` for other Macs.
- Maps have no order.
- The sign of a NaN depends on the processor, but only `bits(x)` shows it. Sorted lists have every NaN at the end.
- When a program stops because of a mistake, the message has the line, but no list of callers.
- Loops over small maps carry the test of `ahead` for nothing. With 30,000 entries that costs 2 to 5%.

## How the rules are tested

A wrong rule gives wrong results, so most of the tests are about that:

- Programs made at random run in four ways: instant and `-O`, each with all rules and with none. A model in Python
  says what they must print, and where they must stop. There is a generator for each kind of trouble: loops with
  indexes near the limits, nests of loops, chains, maps, blocks of memory.
- The instant back ends have tests of their own (`tests/backend`): each IR operation with every type on edge values,
  whole modules, and random functions, compared with an evaluator of IR that knows nothing about processors.
  Each function is compiled with all registers, with few and with none, so that all ways to do without are used.
- Whoever adds a rule puts mistakes into it on purpose, to see if the tests notice them. `x64.c` had 51 of them. The
  tests found 42 and are better now.
- `make CHECK=ir` builds a compiler that checks its own intermediate code after each step, and `CHECK=1` one whose
  programs check their memory.

## What did not help

Tried, measured and thrown away, so that nobody has to try it again. Numbers are millions of processor cycles for the
[benchmark](../benchmarks/README.md) of that name.

- **fannkuch:** swapping without jumps 491 to 549, look-up tables for the turned order 526 to 728, telling LLVM
  that the lists can be read safely: no change. What helped was the order of the swaps and 8-byte copies: 483
  before, 411 after.
- **nbody:** rounding `t += a * b` only once: 495 instead of 397, because each step then waits longer for the
  one before it. That is why `+=` rounds the product first.
- **strbuild:** 306 of its 390 are its hash, a chain of multiplications in which each one waits for the last. No
  language can shorten that.
