# The huz language

huz is a small compiled language: indentation instead of braces, inferred types, one owner per
value, no garbage collector. This page describes all of it.

```huz
rec Account
  name: str
  cents: int

fun total(all: [Account]) int
  t := 0
  for a in all
    t += a.cents
  ret t

accounts := [Account("ada", 1250), Account("bob", 300)]
accounts[1].cents += 50
say "{accounts.len} accounts hold {f64(total(accounts)) / 100.0:.2}"
```

Run it with `huz run file.huz`. The other commands are `huz build file.huz` (an executable in
milliseconds), `huz build -O file.huz` (a fully optimised one), `huz check` and `huz test`. With `--target windows-x64`,
`huz build` writes a program for another system; `huz targets` lists them.

## Files and layout

- `#` starts a comment.
- Blocks are indented by spaces. Tabs are not allowed.
- A line that starts at the left edge starts a new declaration or statement. Only `else`, `elif`
  and closing brackets may stand at the left edge and still belong to what is above them.
- Inside brackets, line ends do not matter.
- A block of one simple statement can follow a colon on the same line: `if x < 0: x = 0`.
- Declarations can come in any order.
- Reserved words: `and box break check const continue copy elif else false for fun if in inline
  kind none not or own pick put rec ret rev say test then true use while`.
- `use shapes` makes the declarations of `shapes.huz` in the same folder available, as `area(...)`
  or, spelled out, `shapes.area(...)`. `use a, b` works too. If there is no such file, `use` looks in the
  library that comes with huz: `use json`, then `json.parse(text)`.
- A name stands for a declaration of the file itself, or else a built-in function, or else a declaration
  of a used file. So `use` never changes what `text.split(",")` means. A name that is built in or that two used
  files declare must be spelled out. `x.area()` also finds the `area` in the file that declares the type of `x`.

Statements at the top of the file you run are the program. Alternatively, write `fun main()`; if it
returns an `int`, that is the exit code. Top-level statements of other files are not run.
Functions do not see the variables of top-level statements.

## Values and types

| type | meaning |
|---|---|
| `int` | 64-bit signed whole number, the default |
| `i8 i16 i32`, `u8 u16 u32 u64` | the other sizes; `i64` is another name for `int` |
| `f64`, `f32` | floating point; `f64` is the default |
| `bool` | `true` or `false` |
| `str` | bytes of text, normally UTF-8; `s.len` counts bytes, `s[i]` is a `u8` |
| `[T]` | list |
| `{K: V}` | map; keys can be anything but floats and maps |
| `T?` | a `T` or `none` |
| `^T` | box: a `T` in its own memory, for recursive types |
| `(A, B)` | tuple |
| `Name`, `Name[T]`, `file.Name` | your records and kinds |

`^` binds tighter than `?`: `^Node?` is an optional box.

Literals: `42`, `1_000_000`, `0xff`, `0b1010`, `0o17`, `3.5`, `1e-9`, `'a'` (a `u8`), `"text"`,
`[1, 2, 3]`, `{"a": 1, "b": 2}`, `(1, "x")`. Arithmetic on literals alone is done by the compiler,
with floats as `f64`, and the result is rounded once. A number literal takes the type its place needs:
`x: u8 = 200`. An empty `[]` or `{}` needs a type from its place: `xs: [int] = []`.

- `[0: 100]` is a list of 100 zeros: value, colon, count.
- `[x * x for x in 0..10 if x % 2 == 0]` builds a list from a loop.
- Escapes in text: `\n \t \r \0 \\ \" \' \{ \}` and `\xNN`.

## Variables

```huz
x := 5             # new variable, type from the value
y: f64 = 5         # new variable with a type
a, b := 1, 2       # two at once
lo, hi: u64 = 0, 9 # two of one type
x = 6              # change it
a, b = b, a        # both sides are evaluated first
x += 1             # also - * / % & | ^ << >> and the % and ~ forms below
_ := f()           # evaluate and ignore
```

A new variable may reuse the name of an outer one; it hides it until its block ends.

`const LIMIT = 100` at the left edge is a constant. Its value must be computable by the compiler:
numbers, bools, text, and lists of numbers.

## Arithmetic

- Whole numbers never overflow silently: `+ - *`, negation and `/` stop the program with a message
  and the line number if the result does not fit. So do division by zero and an index outside a
  list.
- `+% -% *%` wrap around instead.
- `/` on whole numbers rounds towards zero; `%` has the sign of the left side.
- `& | ^ ~ << >>` work on whole numbers. A shift count outside the width of the type stops the
  program. `>>` keeps the sign of signed numbers.
- Both sides must have the same type; literals adapt. Convert with the type's name: `f64(n)`,
  `int(x)`, `u8(n)`. Conversions stop the program if the value does not fit; float to whole number
  cuts off the fraction. `u8%(n)` keeps the low bits instead, and for floats goes to the nearest
  value that fits.
- Floats follow IEEE 754, with one freedom: a product and a sum written in one expression, such as
  `a * b + c` or `t = t + a * b`, are computed as one step with one rounding. `t += a * b` rounds the
  product first, because the right side of `+=` is a value of its own; so does a product in a variable.
  Which one is faster depends on the loop: `+=` for sums where each step waits for the one before it,
  the fused form where many independent elements are updated. Both give the same result in every build.
- `+~ -~ *~` on floats let the compiler regroup the operations, which allows it to use vector
  instructions for sums: `total +~= x`.

Precedence, strongest first: calls, `.`, `[]`; unary `- ~`; `* / %`; `+ -`; `<< >>`; `&`; `^`; `|`;
`..`; `== != < <= > >= in`; `not`; `and`; `or`; `if … then … else`. Comparisons do not chain: write
`a < b and b < c`.

`and`, `or` and `not` work on bools and evaluate the right side only if needed. `x in a..b` means
`a <= x and x < b`; `x in a..=b` includes `b`.

## Text

`"{x}"` puts any value into text. `{x:.2}` shows a float with two digits after the point. Without it a
float gets exactly the digits it needs to be read back as the same number, from 1e16 on and below
0.0001 with an exponent. Lists, maps, tuples, records and kinds have a text form too. `say` prints a
line, `put` prints without ending the line; both take any value and write to standard output. Any expression can stand
between the braces, also one with quotes: `"{names.join(", ")}"`.

```huz
name := "ada"
name += " l."              # append
name.push('!')             # append one byte
if name.starts("ada") and "l" in name: say name.len
part := name[0..3]         # borrows, copies nothing
```

Comparisons `==` and `<` work on text byte by byte. The order of other values is described under [records](#records-kinds-pick).

## Lists and maps

```huz
xs := [3, 1, 2]
xs.push(4)
xs[0] = 9
last := xs.pop() or 0      # pop gives T?
for x in xs: say x
for i, x in xs: say "{i}: {x}"
for x! in xs: x *= 2       # change the elements in place
mid := xs[1..3]            # borrows; also xs[..n], xs[n..]

ages: {str: int} = {}
ages["ada"] = 36
ages["bob"] += 1           # a missing entry starts from 0
if a := ages["ada"]: say a # reading gives V?
n := ages["eve"] or 0
for name, age in ages: say "{name} {age}"
```

Compound assignment and changing methods on a missing map entry start from the empty value of the
type: `0`, `false`, `""`, `[]`, `{}` or `none`. So `groups[k].push(v)` works at once.

A map may not change while a loop walks over it, and neither may a list.

| on lists | |
|---|---|
| `xs.len` | number of elements |
| `push(v)`, `pop()` | add or take the last; `pop` gives `T?` |
| `insert(i, v)`, `remove(i)` | in the middle; `remove` gives the element |
| `first()`, `last()` | `T?` |
| `clear()`, `truncate(n)`, `reserve(n)` | `reserve` makes room for `n` more |
| `append(ys)` | add copies of all elements of another list |
| `swap(i, j)`, `reverse()`, `sort()`, `fill(v)` | equal elements keep their order when sorted |
| `sum()`, `index(v)`, `v in xs` | `index` gives `int?` |
| `join(sep)` | on `[str]` |
| `valid()`, `hex()`, `unhex()` | on `[u8]`, as on text |

| on text | |
|---|---|
| `s.len`, `s[i]`, `s[a..b]` | bytes |
| `push(byte)`, `pop()`, `clear()`, `truncate(n)`, `reserve(n)` | |
| `find(t)`, `t in s`, `starts(t)`, `ends(t)` | `find` gives `int?` |
| `split(sep)`, `upper()`, `lower()`, `repeat(n)` | |
| `lines()` | cuts at `\n` and `\r\n`; one at the end starts no further line |
| `trim()` | without the bytes 0 to 32 at both ends: spaces, tabs, line ends, but also control characters |
| `to_int()`, `to_u64()`, `to_f64()` | `int?`, `u64?`, `f64?`; `none` unless the whole text is a number that fits. `+9` and `007` are numbers, `" 9"` and `0x10` are not |
| `bytes()` | the same memory as a `[u8]` |
| `valid()` | whether the bytes are UTF-8 |
| `hex()`, `unhex()` | two digits for each byte, and back; `unhex` gives `[u8]?` |

| on maps | |
|---|---|
| `m.len`, `m[k]`, `k in m`, `m.has(k)` | |
| `remove(k)` | gives `V?` |
| `keys()`, `values()`, `clear()`, `reserve(n)` | |

Any function can be called like a method of its first argument: `xs.total()` is `total(xs)`.

Other built-in functions: `sqrt abs min max floor ceil trunc sin cos tan atan2 exp log pow`,
`popcount clz ctz mulhi bits from_bits hash`, `clock()` (nanoseconds), `args()` (`[str]`),
`input()` (all of standard input), `read(path)` (`str?`), `write(path, text)` (`bool`),
`exit(code)`, `panic(text)`, `must(optional)`, `swap(a!, b!)`.

The math functions do not come from the system's C library. They give the same digits on every computer, with and without
`-O`, and in constants such as `const LN2 = log(2.0)`. `sqrt` and `%` are exact in the sense of IEEE 754; the largest
error found in the others is 0.51 units in the last place, where 0.5 is the least possible. Zeros, infinities and numbers
that are none give what the C standard asks for: `pow(0.0, 0.0)` is 1, `log(-1.0)` is `nan`.

## Control flow

```huz
if x < 0
  say "negative"
elif x == 0
  say "zero"
else
  say "positive"

sign := if x < 0 then -1 elif x == 0 then 0 else 1

while x < 100: x *= 2

for i in 0..10          # 0 to 9
  if i == 3: continue
  if i == 7: break
  say i
for i in 0..=10 by 5: say i
for i in rev 0..10: say i
```

The loop variable of a range cannot be changed. `for` works on ranges, lists, text (bytes) and maps.

## Functions

```huz
fun area(w: f64, h: f64) f64
  ret w * h

fun double(x: int) int = 2 * x            # one expression
fun hello(name: str): say "hello {name}"  # one statement, no result
fun scale(w, h: f64, times: f64 = 2.0) f64 = w * h * times

scale(1.0, 2.0)
scale(1.0, 2.0, times: 3.0)
```

A parameter is one of three things:

- `xs: [int]` borrows: the function can read it, the caller keeps it. This never copies.
- `xs!: [int]` changes the caller's variable. The call says so too: `sort_twice(xs!)`,
  or `sort_twice(all[i]!)` for an element. In a method
  call `xs.sort_twice()` the `!` is left out.
- `own xs: [int]` takes the value over. The caller passes a value it owns, `copy xs`, or a variable
  that it does not use afterwards.

`inline fun` asks the optimiser to insert the function at its calls.

Functions can be generic. The types are found from the arguments:

```huz
fun biggest[T](xs: [T]) T?
  if xs.len == 0: ret none
  b := xs[0]
  for x in xs
    if x > b: b = x
  ret b
```

## Records, kinds, pick

```huz
rec Point(x, y: f64)

rec User
  name: str
  tags: [str] = []

kind Shape
  Circle(f64)
  Box(w: f64, h: f64)
  Empty

kind Color: Red | Green | Blue

p := Point(1.0, 2.0)
u := User("ada")
u2 := User(name: "bob", tags: ["new"])
s := Circle(2.0)

fun area(s: Shape) f64
  pick s
    Circle(r): ret 3.14159 * r * r
    Box(w, h): ret w * h
    Empty: ret 0.0
```

`pick` must cover every case, or have a `_` case. It also works on numbers, bools, text and
optionals, as a statement or as an expression, with several patterns, ranges, constants and
conditions:

```huz
word := pick n
  0: "none"
  1 | 2: "few"
  3..10: "some"
  _ if n < 0: "negative"
  _: "many"
```

Records, kinds, lists, tuples, maps and optionals can be compared with `==`. All but kinds and maps also
have an order, if their parts have one: the first difference decides, a list comes before a longer one that
begins with it, `none` before any value, `false` before `true`. So a list of tuples sorts by a key:

```huz
by_age := [(p.age, i) for i, p in people]
by_age.sort()
say people[by_age[0].1].name    # the youngest
```

## Optionals

```huz
v := find_it(key) else ret none   # leave if there is nothing
if v := find_it(key): say v       # only if there is something
while line := next(src!): say line
x := find_it(key) or 0            # a default
y := must(find_it(key))           # stop the program if there is nothing
if v! := user.tags.last(): v += "!"  # change the value in place
```

`none` is only possible where the type says `?`, and a `T?` must be unwrapped before use.

## Ownership

Every value has one owner: a variable, a field, an element. When the owner goes away, so does the
value; there is no garbage collector and no reference counting. Numbers, bools and records made only
of them are simply copied. For text, lists, maps, boxes and records that hold them:

- `b := a` moves the value of a whole variable; `a` cannot be used afterwards.
- `b := a.field`, `b := xs[i]`, slices, loop variables and the values that `if v := …` and `pick`
  take out *borrow*: no copy, and the lender cannot change while `b` is still used in its block.
- `copy e` makes an independent copy.
- `box e` puts a value into its own memory; `b.it` opens a box, and fields of the content can be
  used directly: `b.name`.
- Borrowed values cannot be stored, returned or passed to `own` parameters; write `copy`.
- A name that borrows can be set again to another part of the same variable. This walks along a
  list or down a tree without recursion:

```huz
fun total(list: ^Node?) int
  t := 0
  while n := list
    t += n.value
    list = n.next      # `list` moves on; the caller's list does not change
  ret t
```

The compiler checks all of this. Programs that would use freed memory do not compile.

## Tests

```huz
test "scale uses the default factor"
  check scale(1.0, 2.0) == 4.0
  check total([]) == 0, "an empty list has no money"
```

`huz test file.huz` runs the tests of the file and of the files it uses. `check` also works outside
tests and stops the program when its condition is false.

If nothing has changed since all tests passed, they are not run again. That only happens when they depend
on nothing else: no test read a file, input, an argument or the clock, or printed anything. With an empty
`HUZ_CACHE=` they always run.

## When a program stops

A failed check, an overflow, a bad index, `panic` and the like print a message with file and line to
standard error and end the program with exit code 101. Output written before is not lost.
