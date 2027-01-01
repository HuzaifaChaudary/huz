# Files, programs, input

Three files of the library connect a program with the system it runs on: `files`, `input` and `os`. They work the same on
macOS, Linux and Windows, in `huz run`, `huz build` and `huz build -O`, and a program that uses none of them carries
nothing of them.

Every function says with its result whether it worked. Then `problem()` knows why not, in words:

```huz
use files

text := files.read("settings.json") else panic(files.problem())
# cannot open settings.json: there is no such file or folder
```

What a function opens or starts has to be closed: huz does not do that by itself.

## files

```huz
use files

check files.write("notes.txt", "buy milk\n")          # a new file, or over the old one
check files.append("notes.txt", "call ada\n")         # at its end
check files.replace("notes.txt", "all done\n")        # in one step: nobody ever sees a half of it
for e in files.walk(".") or []                        # sorted; folders first, then what is in them
  if files.ending(e.name) == ".huz": say e.name
if i := files.info("notes.txt"): say "{i.size} bytes, changed {i.changed}"
```

Paths have `/` between the folders, also on Windows. They start from the folder of the program.

| whole files | |
|---|---|
| `read(path)` | the text, or `none` |
| `write(path, text)`, `append(path, text)` | makes the file if it is not there |
| `replace(path, text)` | readers get the old text or the new one, also if the computer stops in the middle |
| `copy_to(path, to)` | a file, or a folder with everything in it |
| `rename(path, to)` | also to another disk; replaces a file that has this name |
| `remove(path)`, `remove_all(path)` | a file, link or empty folder; a folder with everything in it |

| what is there | |
|---|---|
| `exists(path)`, `is_folder(path)` | |
| `info(path)` | `Info?` with `folder`, `link`, `size`, `changed` (as `os.now()`), `mode` (as in `chmod`) |
| `list(path)`, `walk(path)` | `[Entry]?` with `name`, `folder`, `link`: what is in a folder, or everything below it |
| `space(path)` | free bytes on that disk |
| `real(path)`, `target(link)` | the whole path without links; where a link leads |

| changing it | |
|---|---|
| `make(path)` | a folder, and those above it |
| `link(to, at)`, `link(to, at, hard: true)` | a link, or a second name of the same file |
| `set_mode(path, 0o755)`, `set_changed(path, ns)` | |
| `temp_file(".txt")`, `temp_folder()` | a new path that only this user can read |

| parts of a file | |
|---|---|
| `f := files.open(path, write: true)` | a `File?`; without `write` only to read |
| `f.read_at(into!, at, most)` | adds to the text `into`; gives the number of bytes, 0 at the end |
| `f.write_at(data, at)`, `f.truncate(size)`, `f.size()` | |
| `f.lock()`, `f.lock(ms: 0)` | waits until no other program has the lock; until `close` |
| `f.sync()`, `f.close()` | the first returns when the disk has everything |

`join(a, b)`, `name(path)`, `parent(path)` and `ending(path)` work on the text of a path only.

## input

`input()` reads everything at once. The library file `input` reads line by line, so that the size of the input does not
matter:

```huz
use input

src := input.open("access.log") else panic(input.problem())
n := 0
while line := src.next()
  if " 404 " in line: n += 1
say n
```

`input.stdin()` does the same for the standard input. Each step waits until something is there, so programs can talk with
each other, or with a person: `name := src.ask("Your name? ") or ""`.

| | |
|---|---|
| `next()` | the next line as a text of its own, `none` at the end |
| `piece()` | as many whole lines as were read at once, for `for line in part.lines()`: more than twice as fast |
| `take(n)`, `rest()` | the next n bytes; everything that is left |

## os

```huz
use os

if done := os.run(["git", "log", "--oneline"], ms: 5000)
  say "{done.code}: {done.out.lines().len} commits"
say os.env("HOME") or "no home"
while not os.stopped()                                # until somebody presses Ctrl-C
  say os.now() / 1_000_000_000
  os.sleep(1000)
```

Programs are started without a shell: every argument arrives as it is, whatever is in it.

| other programs | |
|---|---|
| `run(command, input: "", ms: -1, folder: "")` | waits for the end; `Done?` with `code`, `out`, `err`. After `ms` the program is ended, and the code is -1 |
| `call(command)` | for programs that use the terminal, such as an editor; gives the code |
| `p := os.start(command)` | runs beside this program: `p.write(text)`, `p.read(into!)`, `p.finish()`, `p.wait(ms)`, `p.stop()`, `p.close()` |

| this program | |
|---|---|
| `env(name)`, `envs()`, `set_env(name, value)`, `remove_env(name)` | the variables of the environment |
| `folder()`, `enter(folder)` | the folder that paths start from |
| `program()`, `pid()` | its path and number |
| `stopped()` | has Ctrl-C been pressed, or another program asked for the end? From the first question on, Ctrl-C ends a wait instead of the program, and only the second one ends the program |
| `is_terminal()`, `width()`, `height()` | whether a person reads the output, and how much fits |
| `flush()` | writes out what has been said so far; happens by itself before every wait |

| the computer | |
|---|---|
| `now()`, `sleep(ms)` | nanoseconds since 1970; `clock()` is the one for measuring |
| `random(n)` | `n` bytes that nobody can foretell |
| `name()`, `processor()`, `computer()`, `cores()`, `memory()` | `"macos"`, `"linux"`, `"windows"`; `"arm64"`, `"x64"`; its name; numbers |
| `home()`, `temp()` | the folder of the user, the one for temporary files |
