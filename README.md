# huz

huz is a small compiled language that reads like a script. It builds in milliseconds, checks your program for
mistakes that other languages find at run time, and runs in the speed range of C.

![Five reflecting balls on a chequered floor](docs/images/raytrace.png)

*[examples/raytrace.huz](examples/raytrace.huz): a ray tracer that writes its own PNG file, in about 160 lines.*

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

> **Status: experimental.** huz 0.1 runs on Macs with Apple silicon only, and the language may still change.
> Try it, learn from it, help build it. Do not put it into production yet.

## Why huz

- **No waiting.** `huz run` and `huz build` need 2 to 3 ms for a small program and about 7 ms for 25,000 lines
  (Apple M5). `huz build -O` takes longer and optimises fully, with LLVM.
- **Fast programs.** They use the memory and the processor as C does, without a garbage collector.
  [Benchmarks](benchmarks/README.md) show where that works well and where it does not.
- **Mistakes do not stay silent.** Overflow, a bad index or a failed conversion stop the program with file and line.
  Use of freed memory and forgotten `none` values do not compile.
- **Little to learn.** [One page](docs/language.md) describes the whole language. Tests are part of it.
- **Little to install.** The compiler is one file without dependencies. Only `-O` needs Apple's clang.

## Getting started

You need a Mac with Apple silicon and Apple's command line tools (`xcode-select --install`). In a copy of this repository:

```sh
make                                              # builds build/huz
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

## What it is good for

| good for | not possible yet |
|---|---|
| command line tools | web servers and anything on a network |
| working through text, logs, CSV and JSON | web pages with behaviour, phone and desktop apps |
| calculations, simulations, puzzles | several threads |
| generating files: reports, HTML, pictures | calling C libraries, packages from others |
| the slow part of a program in [another language](examples/with_python) | Windows, Linux and Intel Macs |

The [examples](examples/README.md) show most of the left column.

## Documentation

- [The language](docs/language.md)
- [How the compiler works](docs/internals.md)
- [Benchmarks](benchmarks/README.md)
- [Changes](CHANGELOG.md)

## Contributing

Contributions are welcome, also small ones: a bug report, a better error message, an example.
[CONTRIBUTING.md](CONTRIBUTING.md) explains how to build, test and find your way around.

## License

[MIT](LICENSE)
