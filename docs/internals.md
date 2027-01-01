# How the compiler works

For people who want to change huz, or who want to know why it is fast. The compiler is written in C, without
dependencies, and everything is in `src/`.

## One front end, two back ends

```
source ──► lexer, parser ──► checks and lowering ──► IR ──┬──► machine code ──► run it, or write an executable
           one function at a time, all cores              └──► LLVM ──► clang ──► linked executable (-O)
```

`huz run`, `huz test` and `huz build` use the first way, `huz build -O` the second.

| files | what they do |
|---|---|
| `main.c` | the command line, the threads, what is remembered between runs |
| `lex.c`, `parse.c`, `decl.c` | text to tokens, tokens to a syntax tree, files to a table of declarations |
| `types.c`, `front.h` | the table of types and how each one is stored |
| `lower.c`, `expr.c`, `glue.c` | the checks of types and ownership, and the translation to IR: statements, expressions, code for each type |
| `extern.c` | functions that huz does not compile: their declaration, which types can cross, the call |
| `prelude.huz` | the built-in functions that are written in huz |
| `library.c`, `pack.c` | the files of `lib/` inside the compiler, which `use` finds, and the program that puts them there |
| `math_*.huz`, `math.c` | `sin`, `cos`, `tan`, `atan2`, `exp`, `log` and `pow` in huz, and how programs and constants get them |
| `ir.h` | the intermediate code, IR: the contract between the front end and both back ends. **Read this first** |
| `ranges.c`, `choose.h`, `ahead.c` | optimisations on the IR, for both back ends |
| `native_regs.h`, `native_inline.h`, `native_tidy.h` | the instant back end, as far as it is the same for every processor: clean-up, live ranges, registers |
| `a64.c`, `x64.c` | the rest of it for arm64 and for x86-64: which registers there are, and the instructions for each IR operation |
| `native.c`, `native_a64.h`, `native_x64.h`, `image_*.h` | running that code, or putting it into an executable |
| `stub.c`, `exe*.h`, `sign.h` | that executable, for macOS, Linux and Windows |
| `llvm.c`, `llvm_*.h`, `link*.h` | the optimising back end: IR to LLVM's language, clang, linking |
| `rt.c`, `rt_*.h` | the runtime that every program contains: memory, output, text, sorting |
| `rt_proc.h` | the part of the runtime that only some programs contain |
| `target.c`, `other.c`, `runtime.c`, `linker.c`, `write_*.h` | programs for other systems: the table of them, the code generator for the other processor, the runtimes, the linker with its three kinds of files |
| `os.c`, `os_*.h` | what the compiler needs from the operating system |
| `simd.h` | vectors of 16 bytes under one name for both kinds of processor |
| `ir.c`, `ir_check.c` | printing and checking IR |

`huz run --emit-ir FILE` shows the IR of a program, `huz build -O --emit-ll OUT.ll FILE` the LLVM code, `--time` where
the time goes.

The front end does what a general optimiser cannot, because it still knows what the program means: who
owns what, which list a loop walks over, which key a look-up will use. Both back ends get the result, so
the instant build profits as well.

## Fast compiling

**No tools, no library to load.** Without `-O`, huz writes machine code and the finished executable itself
(`a64.c` or `x64.c`, `native.c`), signed where macOS wants that. `huz run` and `huz test` do not even write a file.
On macOS that also avoids the check of an executable that starts for the first time, 0.35 to 0.42 s on our machine.

**The runtime is part of the compiler.** It was compiled when huz itself was built. An executable is a copy
of it with the program put in. There are two of them: programs that call a function of the list `HUZ_RT_MORE` in `rt.h`
get the larger one, so that the others do not carry what they do not use. A new function of the runtime that not
every program needs is a line in that list and its code in a file `rt_*.h`.

**So is the library.** The files of `lib/` are in there as text, compressed and without their tests (`pack.c`). Only those
that a program names with `use` are unpacked, and of these only the functions that it calls are compiled.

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
| `holds` | What a list holds is what the program stores into it. In `i = parent[i]` the index comes out of the list itself, but every number that any store of the program puts there fits, so no test is needed. A list counts only while all its memory is reached by plain stores and loads of whole elements; after anything else, such as a copy by the runtime or an address into it, nothing is assumed. | `ranges.c` |
| `closer` | While the program is read, a range that keeps growing is set to a round limit. When nothing grows any more, everything is read once more with what is known, and a smaller result is kept if a further reading confirms it. | `ranges.c` |
| `once` | A loop that counts makes its index checks once, before the first round. If something would go wrong, a second copy of the loop runs that checks each round, so the program stops at the same place, with the same output before it. | `lower.c` |
| `sums` | The same for totals and for products with the loop variable: one test in front shows that they cannot overflow. | `lower.c` |

**Better order of work**

| name | what it does | where |
|---|---|---|
| `jam` | An outer loop runs four rounds at once around its inner loop. Values then stay in registers instead of being loaded and stored four times. | `llvm_jam.h` |
| `wide` | If the loop around such a nest only changes another row, four of its rounds go together too, with four or six rounds of the middle loop. This is the kernel that people write by hand for a matrix product. | `llvm_jam.h` |
| `lanes` | Eight rounds of an outer loop run side by side in vectors, also if their inner loops end at different times. Results are the same to the last bit. | `llvm_lanes.h` |
| `sixteen` | With registers of 64 bytes (AVX-512), sixteen rounds side by side instead of eight, if each step of the inner loop waits for the one before it: eight rounds then leave half of the vector units idle. | `llvm_lanes.h` |
| `chains` | In `h = h * 31 + x` each round waits for the last. Several rounds are computed apart and then joined, which gives the same `h`. Only for wrapping arithmetic. | `llvm_chains.h` |
| `vectors` | `a[i] = b[i] + k` and `sum += b[i]` with checks for overflow run on vectors, 128 bytes of each list at a time. All checks of these rounds come before their stores, and for `+ k` they are one test of a sign for all numbers together. If a check fails, the loop goes on round by round from the first of them, and stops where it always would. For integers; LLVM does the same for loops without checks. | `llvm_vectors.h` |
| `scans` | `while a[i] < pivot: i += 1` ends on a jump that the processor cannot guess. The compiler knows how long the list is, so it reads ahead: six elements are compared without a jump between them, and the counter moves to the first that stops the loop. A search that goes on for long continues on vectors, 64 bytes a round. A quicksort is 1.15 to 1.7 times as fast, a long search 1.5 to 3 times. | `llvm_scans.h` |
| `ahead` | A loop that looks up `map[key]` often knows its next keys. It computes the key of 32 rounds later and asks for that entry's memory. Only for maps above 20 MB, tested once per loop, and for integer keys. Loops that jump far through a large list do the same. | `ahead.c` |
| `early` | A loop that picks its places with a number it steps itself, and goes one way or another with what it finds there, as a union-find that joins random pairs does. The processor cannot run ahead through such rounds: it has to guess the way. But the number of any later round follows by arithmetic alone, so two copies of it run ahead of the loop. With the one 32 rounds ahead the loop asks for the elements that the number leads to; with the one 16 rounds ahead it reads them and asks for the elements that they lead to, such as `size[parent[i]]`. The later round is foreseen, through calls and the first round of a `while`, and not run; if it is foreseen wrongly that costs time and nothing else. Only for loops of 256 rounds or more over lists of 16 MB and more (4 MB on ARM servers, where it pays earlier), tested once per loop. Loops whose rounds only read are left alone: the processor runs ahead through them by itself, and a look made them faster on some processors and slower on others. | `ahead.c` |
| `choose` | A small `if` becomes a choice between two results, without a jump that the processor could guess wrong. This also works where one way can fail or reads a list, which LLVM has to leave alone. | `choose.h` |

**Less work**

| name | what it does | where |
|---|---|---|
| `small` | LLVM inlines functions that it finds small, but it counts their checks. Functions of a few lines get a hint, so that they are not left as calls where the same function in C would be inlined. | `llvm.c` |
| `parts` | `for word in text.split(" ")` finds each word when it is its turn, 64 bytes at a time, and makes no list. | `lower.c` |
| `twice` | A search in a map is not repeated if nothing has changed since: `if k in m: m[k] += 1` searches once. | `glue.c` |
| `words` | A loop that copies up to 64 bytes becomes a few 8-byte moves. | `lower.c` |
| `merge` | A function that only computes may be called once where the program calls it twice with the same arguments. Its checks do not prevent that: they would stop the program both times. | `llvm.c` |
| `order` | `f(n - 2) + f(n - 1)` calls `f(n - 1)` first, so that `merge` works however the sum is written. | `llvm.c` |
| `unroll` | A recursive function contains a few copies of itself, so it calls less often. On x86-64, which has fewer registers, not if it calls itself in a loop. | `llvm.c` |
| `ends` | A function that calls itself in a loop, as a search that tries every way does, often returns at once: there is nothing left to try. Its first tests are made where it is called, and if one of them ends it, no call is made. If none does, the rest of the function is called: a second function that starts behind these tests and gets what they found. Of the 27 million calls that count the ways to put 14 queens on a board, a third are not made. Also for a function that is too large for `unroll`. On x86-64, what the caller does with the result is done again where a call is left out: there the result is often a known number, and adding 0 is no work at all. | `llvm_ends.h` |
| `kept` | `sort(a!, from, to)` changes numbers in the list, not where the list lies or how long it is. The caller goes on with the values it had and takes nothing out of the result, so indexes that were checked before the call need no second check. | `llvm.c` |

**Better machine code**

| name | what it does | where |
|---|---|---|
| `tiny` | A very small loop that jumps about in memory does four rounds between two tests of its end. | `llvm.c` |
| `streams` | On Apple's processors LLVM makes four copies of a short loop on vectors that writes to one list, however many places it reads. A loop that reads three to five places gets two copies: once its lists do not fit into the first cache, that is up to 1.4 times as fast. | `llvm.c` |
| `bytes` | A loop that takes bytes from a list, moves their bits about and looks the results up in a small table that the compiler knows, as an encoder for base64 or hex does. LLVM runs it one round at a time: it has no vectors for a look into a table. Processors have an instruction for that: TBL on ARM, for tables of up to 64 bytes, and PSHUFB on Intel and AMD with AVX2, for 16. The compiler follows every bit of a round, from the bytes that are read to the bytes that are stored, and makes 16 rounds at once on ARM and 32 on Intel and AMD, in a new loop in front of the old one. A larger table is looked up in parts. A loop whose bits it cannot follow stays as it is. An encoder for base64 is 5 times as fast on an Apple M5 and 4.6 times on an AMD Zen 3, one for hex 9 and 10 times. | `llvm_bytes.h` |
| `place` | Functions move by a few bytes, so that their loops do not lie across the lines that the processor fetches. | `llvm.c` |
| `whole` | A loop that writes records of four numbers is kept from being cut into pairs. | `llvm.c` |
| `tables` | On x86-64, a loop that looks up in a table what it has just read is not run in vectors. | `llvm.c` |
| `lines` | A loop that fills a list does single rounds first, until its writes start at a line of memory: at a multiple of 64 bytes on x86-64, of 16 on Apple's processors, of 32 on other ARM processors. Vectors that are written across the end of a 64-byte line take longer: 1.1 to 1.4 times on AMD processors, up to 1.2 times on Intel's while the list fits into the second cache, 2.5 times for one loop on an Intel Xeon, 1.05 to 1.2 times on ARM processors. The loop needs about a hundred rounds for that (96 for numbers of 8 bytes, 48 on Apple's processors): with fewer, the single rounds cost more than they bring. LLVM is told that the loop behind the single rounds has a round to make. Without that it no longer knows, and runs one vector a round instead of four. | `llvm_lines.h` |
| `picks` | `if heap[down + 1] < heap[down]: down += 1`: a loop that goes on with the smaller of two neighbours, as a heap does with its two children. Which of them that is, is a coin for the processor, and a wrong guess costs it as much as 15 to 20 additions. While the list is short, the step is made without a jump: the comparison gives 0 or 1, and that is added. A long list gets a jump, because there most of the time goes into waiting for memory, and a processor that guesses asks for the memory of the next rounds early. Where a list is a long one depends on the processor: from 4 MB on Intel and AMD, 8 MB on ARM, 2 MB on a Neoverse N2. On Intel and AMD a search for the cheapest ways with a heap is 1.35 to 1.55 times as fast, and a heapsort of random numbers 1.5 to 1.9 times while it fits into the caches. On ARM processors a heap of floating-point numbers is 1.2 to 1.7 times as fast, and a heap of whole numbers that no longer fits into the caches 1.2 to 2.5 times. A heap of numbers that are all equal is 3 to 11% slower on Intel and AMD: that jump was guessed right every time. | `llvm_picks.h` |
| `pairs` | Apple's processors. `v[i] -= d * m` and `v[j] += d * m` in one round, as when every body pulls every later one: a round computes a root or a quotient from what it loads, then changes a place that every round changes and one of its own. The two places may be the same one, so LLVM takes no two rounds together, and each root and each quotient is made for one number. The unit that makes them takes two numbers in a vector as fast as one. The first part of a round is what stands before its first store, and before the first load that a store of the loop can reach; it only loads and computes. The first parts of two rounds run side by side on vectors of two, then the second parts run one after the other, so every result has the same bits as before. A simulation of five bodies is 1.1 to 1.2 times as fast on an M5 and 1.1 times on an M1. Processors of AMD and Intel and ARM's servers have more of that unit, and lose 4 to 11% by the moves between vectors and single numbers: there the rule is off. | `llvm_pairs.h` |
| `twins` | Apple's processors. `b.vx = b.vx - dx * m` and then `b.vy = b.vy - dy * m`: two statements, one behind the other, do the same to two neighbouring fields of one element. Both fields are loaded, computed on a vector of two and stored together, so every result has the same bits as before. LLVM finds such pairs itself, but not always and not the same ones in every loop. A loop with many numbers then runs out of registers, and a number that waits in memory for its next use makes the longest chain of a round longer; and a load of two fields has to wait for long if they were stored one at a time just before. So the choice is the same wherever the fields are used, and no pair is made in a function that also stores one of the two fields alone. A simulation of five bodies, which keeps thirty numbers, is 1.07 to 1.12 times as fast on an M5 and 1.1 to 1.2 times on an M1. Processors of AMD and Intel lose up to 12% by it: there the rule is off. | `llvm_twins.h` |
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
- **Aliasing is known.** Two owners never share memory, and LLVM is told: for one call of a function, and only for
  lists that keep their names in it. Lists that swap, go round, or pass through a call that may change them count
  as one.
- **Output is collected** and written in large pieces.

## What the speed costs

- `a * b + c` in one expression is rounded once, not twice. Results can differ from C in the last digit; they
  are the same in all builds of huz.
- `-O` makes code for the processor it runs on. Use `--portable` if the program has to run on others. It then needs an
  Apple M1, any 64-bit ARM processor, or an Intel or AMD processor with AVX2.
- Maps have no order.
- The sign of a NaN depends on the processor, but only `bits(x)` shows it. Sorted lists have every NaN at the end.
- When a program stops because of a mistake, the message has the line, but no list of callers.
- Loops over small maps carry the test of `ahead` for nothing. With 30,000 entries that costs 2 to 5%.

## Systems and processors

The front end, the optimisations on the IR and most of the runtime do not know where they run. The rest is this:

| | macOS | Linux | Windows |
|---|---|---|---|
| the compiler and the system | `os_unix.h` | `os_unix.h` | `os_win.h` |
| a program and the system | the C library, `rt_os.h` | the kernel itself, `rt_os.h` | `kernel32.dll`, `rt_win.h` |
| executables | `exe_macho.h` | `exe_elf.h` | `exe_pe.h` |
| linking with `-O` | `link_macho.h` | `link_elf.h` | `link_elf.h` |

- **No C library on Linux and Windows.** A program contains its own start and the few functions that a compiler expects
  (`rt_mem.h`). So it depends on nothing but the system, runs on every distribution, and hello world has about 70 KB.
- **One way to call functions.** On Windows, huz code calls the way Linux does. Only the calls into the system use the
  convention of Windows. That is why clang makes ELF objects there, too, and one linker is enough.
- **Memory** is reserved as addresses and then taken in steps, because Windows wants to be asked for every piece.
- **Paths, arguments and output** are UTF-8 everywhere. On Windows, `rt_win.h` translates for programs, and the manifest of
  `huz.exe` for the compiler. `text.lines()` accepts the line ends of Windows.
- **Old processors.** Code for x86-64 uses AVX2 and what came with it. `cpu.h` tests that once at the start and says so if
  something is missing.
- **What clang is told about the processor.** With `-O`, code is made for the very processor the compiler runs on. Three
  measured settings come on top of clang's own (`llvm.c`). On AMD Zen 3 and newer, loops get fewer copies of their
  bodies: that saves a third of the build time. On ARM's Neoverse N2, loops on vectors get four copies, not two. On AMD
  Zen 5, innermost loops start at a 64-byte line of memory: a small loop that lies across two lines is slow there, and
  a search with a heap was 5 to 8% slower whenever its loop of 53 bytes did. clang 18 does not know Zen 5 yet, so
  `cpu.h` asks the processor.

**Another system for huz itself** needs its own version of `rt_os.h` and `os_unix.h`, and an `exe_*.h` if it has its own
file format. **Another processor** needs the counterpart of `a64.c`, `native_a64.h` and `simd.h`. `tests/backend` then
checks every instruction of the IR. Programs for it come first, see below.

## Programs for other systems

`huz build --target NAME` makes programs for every system in the table of `target.c`, which `huz targets` prints. It does
so on every system in the same way and needs no other compiler, no linker, and no headers or libraries of the system that
the program is for. Only `-O` needs clang, as always.

```
IR ──┬──► a64.c or x64.c ──► machine code ──┬──► linker.c ──► ELF, Mach-O or PE
     └──► llvm.c ──► clang ──► ELF objects ─┤
          the runtime for that system ──────┘
```

- **Two questions.** What depends on the processor or the system of the *program* asks `g_target`. `#if __aarch64__`
  says where the *compiler* runs, which is the right question only for vectors inside the compiler, in `os_*.h`, and for
  the quicker ways that programs for the own system take (`exe_*.h`, `link_elf.h`, `link_macho.h`).
- **Both code generators** are in every compiler: `other.c` includes the one for the other processor under other names.
- **The runtime** is compiled for all systems while huz is built (`runtime.mk`). The finished objects are a part of the
  compiler, compressed. Clang believes that all of them are for Linux, so all of them are ELF files and `linker.c` has one
  kind of file to read. What the system is say macros.
- **No headers.** The runtime for another system cannot use the headers of that system, because they are not there. What
  it needs to know is written down in `rt_linux.h`, `rt_darwin.h` and `rt_kernel32.h`, and `tests/numbers.py` compares
  these files with the headers on each system. A function that the runtime calls for the first time needs a line there;
  otherwise huz does not compile, on no system.
- **`linker.c`** takes only what the program can reach. Of the table of runtime functions in `huz_ctx` it fills in those
  that the program calls. So hello world has 12 to 17 KB for Linux and Windows, and 34 KB for macOS, whose segments are
  multiples of 16 KB.
- **`write_elf.h`, `write_macho.h`, `write_pe.h`** make the files. A name such as `kernel32.dll!WriteFile` in an object is
  a function of a library of the system. Programs for macOS are signed (`sign.h`), or Apple's processors would not
  start them.

**A new target**, step by step:

1. A row in `target.c`: its name, the processor, the system, and what clang has to know about the processor. Then
   `build -O --target NAME` works if the system is one of the three: clang compiles the runtime from its source, which
   is inside the compiler as well, when somebody asks for that target for the first time.
2. Its name in `RUNTIMES` in `runtime.mk`, with the same flags, if the finished runtime is worth its 30 KB in every copy
   of huz.
3. For a new system: a part of `rt_os.h`, or a file of its own like `rt_win.h`, and a `write_*.h` if it has its own kind
   of executables.
4. For a new processor: its relocations in `elf_object.h`, how a program starts and calls the system in `rt_os.h`, what
   `llvm.c` knows about processors, and for instant builds a code generator. Without one, `huz build` takes clang, as for
   RISC-V.
5. `tests/run.py --target NAME --under PROGRAM` builds the programs of the language tests for it and starts them with an
   emulator, or builds them with `--out FOLDER` here and runs them with `--built FOLDER` there.

## A library file that needs the runtime

What huz cannot do by itself, such as talking to the system, is a C function of the runtime. A file of huz's own library
calls it by name:

```huz
extern "huz"
  fun read_file(path: str) str?
  fun find(text, part: str) int = "str_find"    # under a name of our own
extern "huz" fun clock_ns() int                 # one alone
```

Three steps make a new one:

1. Write `HUZ_ABI ... huz_NAME(...)` in a file `rt_*.h` that `rt.c` includes at its end, under `HUZ_MORE`.
2. Add `X(NAME, results, arguments)` to a list of `HUZ_RT_MORE` in `rt.h`, so that only programs that call it contain
   it. A letter stands for each word of 64 bits, and six are the most for the arguments.
3. Declare it with `extern "huz"` in the library file. The compiler compares the types with the letters.

| letters | argument | result |
|---|---|---|
| `i` | a whole number or a `bool` | the same. Only the bits that the type has count |
| `d` | `f64`, `f32` | the same |
| `p` | `x!: T`, a number that the function may change: its address | |
| `pi` | `str` or `[T]`: the address and the length, borrowed for the time of the call. `xs!: [T]`: it may change the elements, not the length | `str` or `[T]`, or with `?` after it, where a null pointer is `none`. The program owns the block from now on, so it must come from `huz_alloc` with exactly the bytes that are in use; if it is empty, `huz_alloc(0)` will do |
| `ii` | | an optional number: its value (the bits of an `f64`) and 1, or anything and 0. Or a pair of whole numbers |

Both back ends assume that such a function may change any memory. If it does not, `RT_ATTR` in `llvm.c` and the list in
`native_tidy.h` can say so. One that reads something from outside of the program sets `huz_outside = 1`, so that `huz test`
runs a test again although nothing has changed.

Files of the library are those that are part of the compiler, and those in a folder named `lib`, so that `huz test
lib/NAME.huz` works. `tests/lang/lib/` has an example.

## Math

`sin` and the others are ordinary huz functions (`math_trig.huz`, `math_exp.huz`, `math_atan.huz`), so the C library of a
system cannot change a program's digits, and `-O` can build them into a loop. The names in the files end in `_`, and those
in `far_` are for rare arguments: huge, tiny, infinite.

- **How they work.** A table gives the value at the closest of many fixed points, a short polynomial the rest. What the
  table and the sums lose in rounding is carried along in a second number. That relies on the fused `a * b + c`.
  Angles from 2^30 on are multiplied by 1280 bits of 1/(2π).
- **The tables** at the end of the files are written by `tests/math/tables.py`, with nothing but whole numbers. Change them
  there.
- **Who pays.** `math.c` looks through the text of a program for the names. Only a program that contains one gets the file,
  and only the functions that are called are compiled.
- **Constants.** For `const X = sin(1.0)` the compiler compiles the same function in memory and calls it. So a constant has
  the bits that the program would compute. In other places a call with a literal is not worked out in advance.

`tests/math/accuracy.py` measures the errors against exact values, `tests/math/many.py` compares with the C library at as
many points as you like. Both show the arguments of a bad result.

The runtime also turns numbers to text and back by itself (`rt_num.h`). The usual cases fit 128 bits; what does not, such as
`"{1e300:.2}"` or a text with 30 digits, is worked out exactly in long whole numbers. `tests/backend/numbers.c` compares
with `printf` and `strtod`.

## How the rules are tested

A wrong rule gives wrong results, so most of the tests are about that:

- Programs made at random run in four ways: instant and `-O`, each with all rules and with none. A model in Python
  says what they must print, and where they must stop. There is a generator for each kind of trouble: loops with
  indexes near the limits, nests of loops, chains, maps, blocks of memory, bytes that go through tables.
- The instant back ends have tests of their own (`tests/backend`): each IR operation with every type on edge values,
  whole modules, and random functions, compared with an evaluator of IR that knows nothing about processors.
  Each function is compiled with all registers, with few and with none, so that all ways to do without are used.
- Whoever adds a rule puts mistakes into it on purpose, to see if the tests notice them. `x64.c` had 51 of them. The
  tests found 42 and are better now. The rule for searches had 17: the tests found 13, and 14 with one more test. Of
  the other three, two read one element behind the end of a list, which no output shows, and one only made programs
  slower.
  The rule for bytes and tables had 14: the tests found 10, and 11 when the random programs had learned to shift
  signed bytes. Two of the rest are conditions that no program can reach, because the language refuses it before: a
  list that is changed under two names, and an index that may lie behind its table. The last one showed that a
  condition was not needed, and it is gone.
  What `lines` tells LLVM had 4. The tests found the one that says the opposite. The other three say it for loops
  where it is not known to be true, and LLVM makes no use of it there that an output would show.
  The rule `picks` had 18. Two showed conditions that were not needed, and they are gone. Of the other 16 the tests
  find 14, after they had learned two more shapes of a loop; the last two are conditions that no program reaches.
  Which lists lie apart is said in two layers: each place that moves a list to another name says that both names
  are one list, and a net under them joins whatever a move connects in the finished function. Six such places
  were taken out one at a time: with the net the test `moved` still passes, and without the net it fails for each
  of the six. It also fails without the claim for a call that gives nothing back, and without the declaration that
  a claim holds for one call of its function.
  The step of `ends` that does again what follows a call had 7: the tests found 5. One of the other two showed that
  a condition was not needed, and it is gone. The last one copies more kinds of instructions than the step was
  measured with, which gives the same results.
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
- **Searches** (the rule `scans`; milliseconds for a quicksort of 3 million numbers): one vector of 64 bytes in front of
  the loop instead of six single comparisons was good with AVX-512 (Intel Xeon 243 to 200) and bad without: AMD Zen 3
  261 to 274, Neoverse N2 177 to 231, because the result of a vector comparison takes long to reach the counter. In
  that form every round also waited for the one before, and a search through 2000 elements took 196 instead of 56 ms
  on an Apple M5. A second look of eight elements behind the first: 4% slower. Vectors from the 16th element on instead
  of the 64th: 3 to 6% slower. Leaving the comparisons of the look to LLVM's SLP pass: 226 instead of 158 on a Xeon.
- **quicksort:** a test in front of each call of itself, whether there is anything to sort: Intel 250 to 243, AMD
  Zen 3 and Zen 4 two to three percent slower.
- **Vector loops with checks:** 256 bytes of each list a round instead of 128: the same on AMD and Intel, and on a
  Neoverse N2 110 instead of 93 ms for the knapsack loop. SVE for the larger of two numbers: LLVM 20 does not use it
  for vectors of a fixed 16 bytes.
