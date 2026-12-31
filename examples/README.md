# Examples

Each example has its own tests: `huz test FILE`. `make test` runs them all.

| file | what it does | what it shows |
|---|---|---|
| [hello.huz](hello.huz) | greets | arguments, text |
| [words.huz](words.huz) | the most frequent words of a text | maps, lists |
| [calc.huz](calc.huz) | a calculator for `2 * (3 + 4)` | recursive types, optionals |
| [life.huz](life.huz) | Conway's Game of Life | records, nested loops |
| [csv_report.huz](csv_report.huz) | adds up a table of sales by a column | reading files, sorting |
| [json.huz](json.huz) | formats JSON | a parser, error handling with `else ret` |
| [markdown.huz](markdown.huz) | turns Markdown into a web page | building text |
| [raytrace.huz](raytrace.huz) | draws the picture in the README | floating point, writing a binary file |
| [ai_search](ai_search) | a web app that answers questions about documents, optionally with Claude | huz as the engine behind Python |
| [with_python](with_python) | Python calls huz for the slow part | standard input and output |

```sh
huz run csv_report.huz data/sales.csv region
huz run markdown.huz ../README.md > readme.html
huz build -O raytrace.huz && ./raytrace picture.png
python3 with_python/report.py
python3 ai_search/server.py
```
