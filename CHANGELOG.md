# Changes

huz follows [semantic versioning](https://semver.org). Before 1.0, every 0.x version may change the language.

## Not released yet

- Linux: programs with large lists and maps are up to 1.4 times faster, because they ask for memory pages of 2 MB
- Large lists do not start at the same place of a page any more. Loops over several of them are up to 1.6 times faster on
  Intel and AMD processors
- `build -O` on Intel and AMD processors: loops that look things up in a table are up to 1.5 times faster
- `build -O` with clang 20 on Intel and AMD processors compiled every part of a program twice, and the second time without
  huz's own settings. A long list of processor features did not fit into the command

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
