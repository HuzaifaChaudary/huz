# huz

**The world's fastest programming language? We raced it to find out.**

huz reads like Python and beat C in 18 of 21 races; the other three were level. Eight programs that take Python 29 seconds
take huz half a second. It also catches mistakes that C and Python let through, in 3 milliseconds, which makes it a good
fit for AI agents.

![A short film: huz, C and Python race through eight programs. huz needs 0.5 seconds, C 0.8 and Python 28.7. In 21 races against C, huz wins 18 and three are level.](docs/images/huz.gif)

*20 seconds, [with sound](docs/images/huz.mp4). The race is true to scale, and [the numbers](benchmarks/README.md) can be repeated.*

```huz
fun count_words(text: str) {str: int}
  counts: {str: int} = {}
  for line in text.lines()
    for word in line.split(" ")
      if word.len > 0: counts[word] += 1
  ret counts

for word, times in count_words(input())
  if times > 100: say "{times} {word}"

test "blank text has no words"
  check count_words("  \n\n ").len == 0
```

> **Status: experimental.** It runs on macOS, Linux and Windows, and the language may still change.
> Try it, learn from it, help build it. Do not put it into production yet.

## Compared with C and Python

| | huz | C | Python |
|---|---:|---:|---:|
| [eight programs](benchmarks/README.md) that exist in all three, total time | 0.5 s | 0.8 s | 28.7 s |
| [search in 10 MB of documents](examples/ai_search) for an AI app | 20 ms | 20 ms | 191 ms |
| lines of code for that search | 93 | 182 | 50 |
| from a changed file to [the result of its tests](docs/ai-agents.md#what-comes-back) | 3 ms | 37 ms | 53 ms |
| of [eight typical mistakes](docs/ai-agents.md#what-comes-back), stay without a message | 0 | 5 | 5 |
| libraries | none yet | very many | very many |
| runs on | [five systems](#where-it-runs) | everything | everything |

Measured on an Apple M5, where huz is faster than C in 18 of 21 programs and level in 3. On
[Linux, Windows and an older Mac](benchmarks/README.md#on-other-systems) it is faster in 17 to 21 of the 21, and C won one
race of 252.

## For AI agents

An agent writes code by trying, so it needs quick and clear answers. `huz check` takes 2 ms, names the line and says what
is wrong. The whole language fits on one page, and [a skill](skills/huz/SKILL.md) teaches it to Claude Code and others:

```sh
mkdir -p ~/.claude/skills && cp -R skills/huz ~/.claude/skills/
```

In a small trial, an agent that had never seen huz wrote three working programs with it, 276 lines, without one compiler
error. [huz for AI agents](docs/ai-agents.md) has the details, also about what did go wrong.

[examples/ai_search](examples/ai_search) is an AI web app to start from: huz searches your documents, Python serves the
page, and Claude writes the answer if you want.

![The web app shows the section that answers a question](examples/ai_search/screen.png)

## Why huz

- **No waiting.** `huz run` and `huz build` need 2 to 3 ms for a small program and about 7 ms for 25,000 lines
  (Apple M5). `huz build -O` takes longer and optimises fully, with LLVM.
- **Fast programs.** They use the memory and the processor as C does, without a garbage collector.
  [Benchmarks](benchmarks/README.md) show where that works well and where it does not.
- **Mistakes do not stay silent.** Overflow, a bad index or a failed conversion stop the program with file and line.
  Use of freed memory and forgotten `none` values do not compile.
- **Little to learn.** [One page](docs/language.md) describes the whole language. Tests are part of it.
- **Little to install.** The compiler is one file without dependencies, and so is every program it makes: hello world has
  about 70 KB on Linux. Only `-O` needs clang.

## Where it runs

| | `run`, `test`, `build` | `build -O` | tested |
|---|---|---|---|
| macOS, Apple silicon | yes | yes | with every change |
| Linux, Intel or AMD | yes | yes | with every change |
| Linux, ARM | yes | yes | with every change |
| Windows, Intel or AMD | yes | yes | with every change |
| macOS, Intel | yes | yes | with every change |

Intel and AMD processors need AVX2, which came in 2013 to 2017, depending on the model.

Each of them builds programs for all of them, without any other tool: hello world for Windows from a Mac takes two
milliseconds and has 16 KB. They also build programs for systems that huz itself does not run on yet:

| | `build` | `build -O` | tested |
|---|---|---|---|
| Windows, ARM | yes | yes | with every change, with the huz for Intel processors, which runs there too |
| Linux, 64-bit RISC-V | with clang | yes | with every change, in an emulator |
| Android, ARM | yes | yes | on Linux, never on a phone. Programs for its command line, no apps |

```sh
huz targets                                       # lists the systems
huz build --target windows-x64 hello.huz          # writes hello.exe
huz build -O --target linux-arm64 hello.huz       # the same with LLVM
```

## Getting started

macOS and Linux:

```sh
curl -fsSL https://raw.githubusercontent.com/HuzaifaChaudary/huz/main/install.sh | sh
```

Windows, in PowerShell:

```powershell
irm https://raw.githubusercontent.com/HuzaifaChaudary/huz/main/install.ps1 | iex
```

This downloads one file from the [releases](https://github.com/HuzaifaChaudary/huz/releases), checks it and needs no
administrator rights. Save `say "hello, world"` as `hello.huz`, then: `huz run hello.huz`.
Only `huz build -O` needs another program, clang 16 or newer.

### Build it yourself

You need clang, make and xxd:

| system | |
|---|---|
| macOS | `xcode-select --install`, Apple's command line tools |
| Linux | clang 16 or newer, for example `sudo apt install clang make xxd` |
| Windows | [LLVM](https://github.com/llvm/llvm-project/releases), [mingw-w64](https://www.mingw-w64.org) and [Git](https://git-scm.com). In Git's shell, say `mingw32-make CC="clang -target x86_64-w64-windows-gnu"` instead of `make` |

In a copy of this repository:

```sh
make -j4                                          # builds build/huz
build/huz run examples/hello.huz
build/huz run examples/calc.huz "2 * (3 + 4)"
build/huz test examples/calc.huz
make install PREFIX=$HOME/.local                  # optional: copies huz to ~/.local/bin
```

| command | |
|---|---|
| `huz run FILE` | compile in memory and run |
| `huz test FILE` | run the tests in a file |
| `huz check FILE` | only report mistakes |
| `huz build FILE` | write an executable at once |
| `huz build -O FILE` | write a fully optimised executable |
| `huz build --target NAME FILE` | write one for [another system](#where-it-runs) |

## What it is good for

| good for | not possible yet |
|---|---|
| command line tools, also for AI agents | web servers and anything on a network, except behind Python or another language |
| working through text, logs, CSV and JSON | web pages with behaviour, phone and desktop apps |
| calculations, simulations, puzzles | several threads |
| generating files: reports, HTML, pictures | calling C libraries, packages from others, training or running AI models |
| the slow part of a program in [another language](examples/with_python) | |

The [examples](examples/README.md) show most of the left column. This picture is from
[raytrace.huz](examples/raytrace.huz), which writes the PNG file itself, in about 160 lines:

![Five reflecting balls on a chequered floor](docs/images/raytrace.png)

## Documentation

- [The language](docs/language.md)
- [huz for AI agents](docs/ai-agents.md)
- [huz in your editor](editors/README.md): VS Code, Vim, Neovim, Emacs, Sublime Text
- [How the compiler works](docs/internals.md)
- [Benchmarks](benchmarks/README.md)
- [Changes](CHANGELOG.md)

## Contributing

Contributions are welcome, also small ones: a bug report, a better error message, an example.
[CONTRIBUTING.md](CONTRIBUTING.md) explains how to build, test and find your way around.

## License

[MIT](LICENSE)
