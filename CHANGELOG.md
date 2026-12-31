# Changes

huz follows [semantic versioning](https://semver.org). Before 1.0, every 0.x version may change the language.

## Not released yet

- `sin`, `cos`, `tan`, `atan2`, `exp`, `log`, `pow` and `%` on floats are written in huz. They give the same digits on every
  system and are never further than 0.51 units in the last place from the exact value in our tests. The last digit of a
  result can differ from that of 0.1.0, which used the C library of macOS

## 0.1.0

The first version.

- The language: records, kinds, optionals, generics, lists, maps, ownership without a garbage collector, tests
- `huz run`, `check`, `test` and `build` with an own back end for arm64, `huz build -O` with LLVM
- macOS on Apple silicon
- A skill that teaches huz to AI agents
