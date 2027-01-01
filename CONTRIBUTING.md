# Contributing to huz

Thank you for looking. Every kind of help counts: a report of something odd, a clearer error message, an example, a
fix in the documentation, code.

## Set up

You need clang, make and xxd, as [Getting started](README.md#getting-started) describes for each system, and Python 3.9 or
newer for the tests.

```sh
make -j4        # build/huz, a few seconds
make check      # the language tests, two seconds: run this often
make test       # everything, about a minute: run this before a pull request
```

## Find your way

| folder | |
|---|---|
| `lib/` | the library, in huz: what `use` finds when there is no such file. `huz test lib/NAME.huz` tests one |
| `src/` | the compiler and its runtime, in C. [docs/internals.md](docs/internals.md) says what each file does |
| `src/prelude.huz`, `src/math_*.huz` | the built-in functions that are written in huz itself |
| `tests/` | the tests, see below |
| `examples/` | small programs, each with its own tests |
| `benchmarks/` | programs in huz, C and Python that print the same, and a script that times them |
| `docs/` | the language and the compiler |
| `editors/` | colours and more for VS Code, Vim, Emacs and others |
| `skills/huz/` | what an AI agent needs to know to write huz |

## Good first contributions

- **A library function.** Many need no C. Add this to `src/prelude.huz`, run `make`, and `[1, 2, 1].count(1)` works:

  ```huz
  fun count[T](xs: [T], v: T) int
    n := 0
    for x in xs
      if x == v: n += 1
    ret n
  ```

- **An example** that shows something the others do not. Put `test` blocks into it.
- **A better error message.** If a message did not help you, that is a bug. Search for its text in `src/`.
- **Editor support:** [editors](editors/README.md) has files for five editors. Yours is missing, or it could do more?

Bigger ones, best discussed in an issue first: calling C functions, reading input piece by piece, threads, programs for
another system or processor (see [Programs for other systems](docs/internals.md#programs-for-other-systems)).

## Tests

| you changed | add |
|---|---|
| something a program can do | `tests/lang/NAME.huz` and `NAME.out`, what it must print. The top of [tests/run.py](tests/run.py) describes tests with input, arguments or an exit code |
| a mistake that the compiler reports | `tests/errors/NAME.huz`, which ends with `# error: LINE: the message` |
| `huz test` | `tests/check/` |
| a keyword, or the name of a built-in function or type | the word in `editors/`; `python3 tests/editors/run.py` says where |
| a math function | nothing, but `python3 tests/math/accuracy.py` must stay below its limits. It also takes a `--seed` and a `--count` |
| an optimisation | a test in `tests/lang`, and a run of `make fuzz`, see below |
| `a64.c`, `x64.c` or `native_regs.h` | a case in `tests/backend/ops.c` or `whole.c`, for every processor |

`python3 tests/run.py NAME` runs the tests whose path contains NAME. A test for a bug should fail before the fix.

`make fuzz` writes random programs, runs each of them in several ways and compares the results with a model in Python.
Use another `SEED` than the last person: `make fuzz SEED=4711 COUNT=1000`. It shortens what it finds before printing it.
Run it for changes in `src/ranges.c`, `choose.h`, `ahead.c`, `a64*`, `x64*`, `native*`, `llvm*` and `rt*`.

## Other systems

Every pull request is tested on macOS, Linux (ARM and Intel) and Windows, so you do not need all of them. What differs
between systems is in a few files: `os_unix.h` and `os_win.h` for the compiler, `rt_os.h` and `rt_win.h` for the programs it
makes, `exe_*.h`, `link_*.h` and `write_*.h` for the format of executables, `a64.c` and `x64.c` for the processors. Your
own system can build programs for all of them, `huz build --target windows-x64`, so a mistake in what the runtime says to
Windows shows up on a Mac, too: huz does not compile then. `python3 tests/numbers.py` compares what the runtime knows about
your system with its headers.

If a test fails on a system that you do not have:

- **Linux** runs in a virtual machine on a Mac, with [Lima](https://lima-vm.io) for example. Intel code then runs through
  Rosetta, slower but right. Only `exit_stack` fails there now and then, as C programs do that run out of stack.
- **Intel processors:** a Mac with Apple silicon runs that code, too:

  ```sh
  make -j4 CC="clang -arch x86_64" B=build/x86
  python3 tests/run.py --compiler build/x86/huz
  python3 tests/backend/run.py --cc "clang -arch x86_64" --build build/x86
  ```

- **Windows** programs run in [Wine](https://www.winehq.org): build with
  `make B=build/win CC="clang -target x86_64-w64-windows-gnu"` on Linux with mingw-w64, then
  `python3 tests/run.py --compiler build/win/huz.exe --under wine`.

## Rules for code

- Run `make format` before a commit. The style is in `.clang-format`.
- Compile without warnings.
- A comment says why, not what. Each file starts with a comment about its purpose.
- No dependencies in `src/`.
- A change that should make programs faster comes with numbers from before and after (`make bench`), also for the
  programs that became slower. A rule of the optimiser has to prove from the code that it is right. It must never look
  for a certain program.

## Pull requests

- One subject per pull request, small ones first.
- Say what changes for people who use huz. New syntax and new library functions also belong into
  [docs/language.md](docs/language.md), and every visible change into [CHANGELOG.md](CHANGELOG.md).
- Changes of the language itself start as an issue, with a program that is awkward today and how it would look.

By contributing you agree that your work is published under the [MIT license](LICENSE), and that you follow the
[code of conduct](CODE_OF_CONDUCT.md).
