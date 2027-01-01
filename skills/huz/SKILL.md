---
name: huz
description: Write, check and run programs in huz, a small compiled language with instant feedback. Use when a task asks for huz or a .huz file, or needs a fast command line tool, text or number crunching, or a fast part for a Python program. Runs on macOS, Linux and Windows.
---

# Writing huz

huz reads like Python, is compiled, has static types and no garbage collector. The complete language is one page:
[docs/language.md](https://raw.githubusercontent.com/HuzaifaChaudary/huz/main/docs/language.md). Read it before the first
program; do not guess syntax from other languages.

## The loop

1. Write the file, with `test` blocks for every function that computes something.
2. `huz check FILE` (2 ms) reports mistakes in types and ownership as `file:line:column: error: what is wrong`. Several
   independent mistakes come at once. Fix all of them, then check again.
3. `huz test FILE` runs the tests, `huz run FILE ARGUMENTS` the program. Exit code 0 means success.
4. `huz build -O FILE -o NAME` makes the final, fully optimised program.

Checking costs nothing, so check after every edit instead of reasoning about whether the code is right.

## A complete program

```huz
# The longest words of a text: huz run longest.huz FILE COUNT
rec Word
  text: str
  line: int

fun words(text: str) [Word]
  out: [Word] = []
  for i, line in text.lines()
    for word in line.split(" ")
      if word.len > 0: out.push(Word(copy word, i + 1))
  ret out

fun longest(all: [Word], n: int) [Word]
  order := [(-w.text.len, i) for i, w in all]
  order.sort()
  ret [copy all[o.1] for o in order[..min(n, order.len)]]

fun fail(message: str) int
  say message
  ret 1

fun main() int
  a := args()
  if a.len != 2: ret fail("usage: longest FILE COUNT")
  text := read(a[0]) else ret fail("cannot read {a[0]}")
  n := a[1].to_int() else ret fail("{a[1]} is no number")
  for w in longest(words(text), n): say "{w.text} (line {w.line})"
  ret 0

test "longest first, equal ones in the order of the text"
  found := longest(words("a bird\nand two cats"), 2)
  check [copy w.text for w in found] == ["bird", "cats"]
test "asking for too many gives all"
  check longest(words("one two"), 9).len == 2
```

## If you know Python

| Python | huz |
|---|---|
| `x = 5` (new), `x = 6` (change) | `x := 5`, `x = 6` |
| `def f(a: int) -> int:` … `return a` | `fun f(a: int) int` … `ret a` |
| `print(x)`, `f"{x:.2f}"`, `str(x)` | `say x`, `"{x:.2}"`, `"{x}"` |
| `len(xs)`, `xs.append(x)`, `xs[-1]` | `xs.len`, `xs.push(x)`, `xs.last()` (gives `T?`) |
| `d.get(k, 0)`, `d[k] = d.get(k, 0) + 1` | `d[k] or 0`, `d[k] += 1` |
| `None`, `Optional[int]` | `none`, `int?` |
| `a // b` | `a / b` on whole numbers, rounds towards zero |
| `match`, `@dataclass`, `Enum` | `pick`, `rec`, `kind` |
| `while True:`, `lo <= x < hi` | `while true`, `x in lo..hi` |
| `"a"` as a character, `ord("a")` | `'a'` is a byte (`u8`); `s[i]` gives one |

There are no classes, exceptions, function values, threads, packages, network or dates. If a task needs one of these, let
another language do that part and start the huz program from there, with arguments, standard input and standard output.

## The library

`use NAME` at the top of a file, then `NAME.function(...)`. What fails gives `none` or `false`, and `NAME.problem()` says why.

| | |
|---|---|
| `use files` | `read write append replace exists info list walk make remove remove_all rename copy_to join name ending temp_file`; parts of files with `open`, `read_at`, `write_at` |
| `use input` | line by line: `src := input.open(path) else panic(input.problem())`, or `input.stdin()`, then `while line := src.next()` |
| `use os` | `run(["git", "status"], ms: 5000)` gives `Done?` with `code`, `out`, `err`; `env folder now sleep random stopped name cores` |

More in [docs/system.md](../../docs/system.md). Starting a program uses no shell, so nothing needs to be quoted.

## What goes wrong most often

- **"only borrows this"**: loop variables, `xs[i]`, slices and parameters are borrowed. To store or return one, write
  `copy`: `out.push(copy word)`, `[copy l for l in text.lines()]`.
- **"was moved away"**: `b := a`, `[a]`, `Record(a)` and `f(a)` with an `own` parameter hand text, lists, maps and
  records over. Write `copy a` if you need `a` afterwards.
- **"declare the parameter as xs! to change it"**: a function that changes an argument says `xs!: [int]`, and the call
  says `f(xs!)`.
- **"cannot change here: … still borrows from it"**: finish with the borrowed part first, or `copy` it. To remove
  elements in a loop, build a new list instead.
- **Optionals:** `x := find() else ret none` works only as a statement of its own, with `ret`, `break`, `continue`,
  `exit` or `panic` after `else`. Inside an expression use `find() or 0` or `must(find())`.
- **Empty lists and maps** need a type: `xs: [int] = []`.
- **Numbers of different types** do not mix: `f64(n) * 0.5`, `u8(n)`. Overflow stops the program; for hashes use
  `*%` and `+%`.
- **A line end ends the expression**, except inside brackets. Put long ones into `( )`.
- **Braces in text** are escaped: `"\{\"a\": 1\}"`.
- **Input from files:** `lines()` also understands the `\r\n` of Windows files. `trim()` removes all bytes from 0 to 32.
- **Skipping bad input in a loop:** put the parsing into a function that returns `T?`, then `if r := parse(line)` …
  `else` ….
- **Error messages** go to standard output with `say`, followed by `ret 1` from `main`. Only `panic` writes to standard
  error, with exit code 101.
- **A map has no useful order.** Sort `keys()` before you print them.
