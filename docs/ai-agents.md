# huz for AI agents

An AI agent writes code by trying: it writes something, looks at what comes back, and corrects it. huz is well suited to
that, because the answer comes at once, names the line, and covers mistakes that other languages keep to themselves.

## Teach it to your agent

[skills/huz/SKILL.md](../skills/huz/SKILL.md) is everything an agent needs to start. Claude Code finds it after

```sh
mkdir -p ~/.claude/skills && cp -R skills/huz ~/.claude/skills/
```

For other agents, put the file into the instructions or the project. `huz` has to be on the `PATH`, see
[Getting started](../README.md#getting-started).

## What comes back

The same eight mistakes in three languages. The checks are the ones that come with each language: `huz check`,
`clang -Wall -Wextra` and `python3 -m py_compile`.

| mistake | huz | C | Python |
|---|---|---|---|
| a misspelled name in a branch that rarely runs | **before it runs** | **before it runs** | stays hidden |
| an index one past the end | stops, names the line | wrong, no message | stops, names the line |
| a sum too big for 32 bits | stops, names the line | wrong, no message | right, numbers have no limit |
| forgetting that a search can find nothing | **before it runs** | crashes, no message | wrong, no message |
| using memory after it was freed | **before it runs** | wrong, no message | cannot happen |
| a forgotten case | **before it runs** | **before it runs** | wrong, no message |
| text where a number belongs | **before it runs** | **before it runs** | wrong, no message |
| removing from a list while walking over it | **before it runs** | wrong, no message | wrong, no message |

| | huz | C | Python |
|---|---:|---:|---:|
| from a changed file to the result of its tests | 3 ms | 37 ms | 53 ms |

[benchmarks/agents.py](../benchmarks/agents.py) contains the programs and repeats the measurement. The mistakes were
chosen because they are common, by the authors of huz. More tools find more: type checkers for Python, sanitizers for C.

## A trial

A Claude agent that had never seen huz got the skill, the [language page](language.md) and three tasks: statistics of a
web log, a converter from INI to JSON, and a line-by-line `diff`. It wrote 276 lines, tests included. The compiler had
nothing to object to. One of the three programs had a bug, which came from a gap in the language page and which the agent
found by comparing with a version in Python; the page has been corrected. The finished programs then passed 1,100 random
tests that the agent did not know.

That is one agent with three small tasks, not a study. Reports of what goes wrong for yours are
[very welcome](https://github.com/HuzaifaChaudary/huz/issues).

## What to build with it

- **Tools that an agent writes for itself:** go through a large log, compare two exports, convert a file. They start in
  a few milliseconds.
- **The heavy part of an AI app:** cutting, searching and ranking documents before a model reads them.
  [examples/ai_search](../examples/ai_search) is a complete web app with Python and Claude.
- **Checked calculations:** a wrong index or an overflow stops the program instead of giving a wrong number.

huz is not for everything. It has no network, no packages and no database access, it does not train or run models, and it
only runs on Macs with Apple silicon. Agents also know Python far better, because they have seen so much of it. Use huz
for the part where speed or certainty counts, and let the other language do the rest.
