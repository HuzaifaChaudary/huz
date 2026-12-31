# Ask your documents

A web app that finds the sections of your documents that fit a question. With `--claude`, Claude reads those sections
and writes an answer.

![The app shows the section that answers the question](screen.png)

```sh
make                                                    # in the main folder, once: builds huz
python3 examples/ai_search/server.py                    # the documentation of huz, http://localhost:8000
python3 examples/ai_search/server.py notes/*.md         # your own Markdown files
```

For written answers, which cost money and send the question and the sections that were found to Anthropic:

```sh
pip install anthropic
ant auth login   # or set ANTHROPIC_API_KEY, ant CLI: https://platform.claude.com/docs/en/cli-sdks-libraries/cli/quickstart
python3 examples/ai_search/server.py --claude
```

It uses the model Claude Opus 5.6, for which Anthropic keeps the data for 30 days.

## How the work is shared

| part | language | why |
|---|---|---|
| [search.huz](search.huz): read the files, cut them into sections, rank them | huz | the slow part |
| [server.py](server.py): web server, talking to Claude | Python | huz has no network, Python has the libraries |
| [page.html](page.html) | JavaScript | runs in the browser |

Python starts the huz program for each question and reads JSON from its output. The program reads all files again each
time, so there is no index or database to build, and a changed document counts at once.

It is a search for words: it does not know that "too big" and "overflow" can mean the same. The server is an example
for your own computer. It has no users, no login and no limit on questions, so do not put it on the internet.

## The same search in three languages

[compare/](compare) has the search in C and in Python as well, with the same output, and `compare.py` times all three on
10 MB of generated documents (Apple M5):

| | time per question | lines of code |
|---|---:|---:|
| huz | 20 ms | 93 |
| C | 20 ms | 182 |
| Python | 191 ms | 50 |

As fast as C with half the code, nine times faster than Python with twice the code. For a few small files, Python alone
would do. For very large collections, an index is faster in any language.
