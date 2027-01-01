#!/usr/bin/env python3
"""Checks the files in editors/: python3 tests/editors/run.py

1. The words in the grammar and in the files for Vim and Emacs are those of the compiler (src/decl.c, src/types.c).
2. Every .huz file of the repository is coloured by the grammar, with the small engine below, and compared with what a
   reader of huz that is written here in Python says about each word, number, text and comment.
3. tests/editors/sample.huz holds what the other files do not: words that are keywords in some places only, and texts
   that are still being typed. SAMPLE below says what must come out.
"""
import glob, json, os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
failures = []


def read(*path):
    with open(os.path.join(ROOT, *path), encoding="utf-8") as f:
        return f.read()


def expect(ok, message):
    if not ok:
        failures.append(message)


# ---- the words ----

def words_of_the_compiler():
    decl, types = read("src", "decl.c"), read("src", "types.c")
    table = lambda name: set(re.findall(r'\{"(\w+)"', re.search(r"\b%s\[\] = (\{.*?\}\});" % name, decl, re.S)[1]))
    prims = re.search(r"PRIMS\[P_COUNT\] = (\{.*?\}\});", types, re.S)[1]
    names = set(re.findall(r'= \{"(\w+)"', prims)) | set(re.findall(r'sym_c\("(\w+)"\)->prim', types))
    return table("KW"), {w for w in table("BI") if not w.endswith("_")}, names


def check_words(keywords, functions, types):
    # Words that the compiler learns next.
    more = {"ptr"}
    grammar = read("editors", "huz.tmLanguage.json")
    lists = [set(m.split("|")) for m in re.findall(r"\(\?:((?:\w+\|)+\w+)\)", grammar)]
    have = {"keywords": set(re.findall(r"\w+", " ".join(re.findall(r'\\\\b\(?(?:\?:)?([a-z|]+)\)', grammar)))),
            "functions": next((x for x in lists if "sqrt" in x), set()), "types": next((x for x in lists if "i64" in x), set())}
    vim = read("editors", "vim", "syntax", "huz.vim")
    emacs = read("editors", "emacs", "huz-mode.el")
    lisp = lambda name: set(re.findall(r'"(\w+)"', re.search(r"defconst huz--%s\s+'\((.*?)\)\)" % name, emacs, re.S)[1]))
    constants = {"true", "false", "none"}
    files = {
        "editors/huz.tmLanguage.json": have,
        "editors/vim/syntax/huz.vim": {
            "keywords": set(re.findall(r"\w+", " ".join(re.findall(r"^syn keyword huz(?!Type |Todo)\w+ (.*)$", vim, re.M)))),
            "functions": set(re.search(r"huzBuiltin /\\<\\%\((.*?)\\\)", vim)[1].split("\\|")),
            "types": set(re.search(r"^syn keyword huzType (.*)$", vim, re.M)[1].split())},
        "editors/emacs/huz-mode.el": {"keywords": lisp("words") | constants, "functions": lisp("functions"), "types": lisp("types")},
    }
    for file, groups in files.items():
        for name, want in (("keywords", keywords), ("functions", functions), ("types", types)):
            missing = want - groups[name]
            expect(not missing, f"{file}: the compiler has these {name}, too: {', '.join(sorted(missing))}")
            if name != "keywords":
                extra = groups[name] - want - more
                expect(not extra, f"{file}: the compiler does not have these {name}: {', '.join(sorted(extra))}")


# ---- a small engine for TextMate grammars: what this grammar uses of them ----

class Grammar:
    def __init__(self, text):
        self.g = json.loads(text)
        self.flat = {}
        self.seen = {}

    def rules(self, rule):
        """The rules with a pattern of their own that are tried inside this rule, in their order."""
        key = id(rule)
        if key not in self.flat:
            out, todo = [], list(rule.get("patterns", []))
            visited = set()
            while todo:
                r = todo.pop(0)
                if "include" in r:
                    if r["include"] not in visited:
                        visited.add(r["include"])
                        todo[0:0] = [self.g["repository"][r["include"][1:]]] if self.pattern(self.g["repository"][r["include"][1:]]) \
                            else self.g["repository"][r["include"][1:]]["patterns"]
                elif self.pattern(r):
                    out.append((re.compile(self.pattern(r)), r))
                else:
                    todo[0:0] = r["patterns"]
            self.flat[key] = (re.compile(rule["end"]) if "end" in rule else None, out)
        return self.flat[key]

    @staticmethod
    def pattern(r):
        return r.get("match") or r.get("begin")

    def captures(self, m, caps, scopes, out):
        for n, c in sorted((caps or {}).items(), key=lambda x: int(x[0])):
            if m.start(int(n)) < 0:
                continue
            a, b = m.span(int(n))
            if "name" in c:
                out.append((a, b, scopes + [c["name"]]))
            for p in c.get("patterns", []):
                out += [(x.start(), x.end(), scopes + [p["name"]]) for x in re.compile(p["match"]).finditer(m.string, a, b)]

    def line(self, text, stack):
        """Parts (from, to, scopes) of one line; later ones lie inside earlier ones. The stack goes on to the next line."""
        text, pos, out = text + "\n", 0, []
        found = {}
        while True:
            rule, scopes = stack[-1]
            end, rules = self.rules(rule)
            best, which = (end.search(text, pos) if end else None), None
            for pattern, r in rules:
                m = found.get(pattern)
                if pattern not in found or (m and m.start() < pos):
                    m = found[pattern] = pattern.search(text, pos)
                if m and (best is None or m.start() < best.start()):
                    best, which = m, r
            if best is None:
                return out
            if which is None:
                self.captures(best, rule.get("endCaptures"), scopes, out)
                stack.pop()
            elif "match" in which:
                inner = scopes + [which["name"]] if "name" in which else scopes
                out.append((best.start(), best.end(), inner))
                self.captures(best, which.get("captures"), inner, out)
            else:
                inner = scopes + [which["name"]] if "name" in which else scopes
                out.append((best.start(), len(text), inner))  # until the end rule, which cuts it
                self.captures(best, which.get("beginCaptures"), inner, out)
                stack.append((which, inner))
            if best.end() == pos and which is not None:
                pos += 1  # an empty match must not stop the line
            pos = max(pos, best.end())
            if which is None:
                out.append((best.end(), len(text), stack[-1][1]))

    def colours(self, source):
        """For each line the scopes of each of its characters."""
        stack = [({"patterns": self.g["patterns"]}, [])]
        for text in source.split("\n"):
            chars = [stack[-1][1]] * (len(text) + 1)
            for a, b, scopes in self.line(text, stack):
                chars[a:b] = [scopes] * (min(b, len(chars)) - a)
            yield text, chars
        self.left = len(stack) - 1


# ---- another reader of huz ----

TOKEN = re.compile(r"""(?P<space>\s+)|(?P<comment>\#.*)|(?P<byte>'(?:\\x..|\\.|[^'\\])')|(?P<number>0[xbo][0-9A-Fa-f_]+|\d[\d_]*(?:\.\d[\d_]*)?(?:[eE][-+]?\d+)?)|
(?P<word>[A-Za-z_]\w*)|(?P<text>")|(?P<sign>.)""", re.X)


def tokens(line, pos=0, depth=None):
    """(kind, from, to) of the words, numbers, texts and comments of a line. Inside a text: until its value ends."""
    after_dot = False
    while pos < len(line):
        m = TOKEN.match(line, pos)
        if m.lastgroup == "number" and after_dot:
            m = re.compile(r"(?P<number>\d+)").match(line, pos)  # t.1.0 is a field of a field
        kind, pos = m.lastgroup, m.end()
        if kind == "text":
            start = m.start()
            while pos < len(line) and line[pos] != '"':
                if line[pos] == "{":
                    yield "text", start, pos
                    pos = yield from tokens(line, pos + 1, 0)
                    start = pos
                pos += 2 if line[pos:pos + 1] == "\\" else 1 if line[pos:pos + 1] not in ('"', "{") else 0
            pos += 1
            yield "text", start, min(pos, len(line))
        elif kind == "sign":
            if depth is not None and m[0] in "{}":
                depth += 1 if m[0] == "{" else -1
                if depth < 0:
                    return pos
            if depth == 0 and m[0] == ":" and re.match(r"\s*\.\d+\s*\}", line[pos:]):
                pos = line.index("}", pos)  # how many digits
        elif kind != "space":
            yield "member" if kind == "word" and after_dot else kind, m.start(), m.end()
        after_dot = kind == "sign" and m[0] == "." and line[m.start() - 1:m.start()] != "."
    return pos


CONTROL = set("if then elif else while for rev ret break continue pick".split())
SCOPES = {**{w: "keyword.control" for w in CONTROL}, **{w: "keyword.operator.wordlike" for w in "and or not".split()},
          **{w: "keyword.other" for w in "say put check copy box".split()}, **{w: "constant.language" for w in "true false none".split()},
          **{w: "storage.type" for w in "fun rec kind const test".split()}, **{w: "storage.modifier" for w in "own inline".split()},
          "in": "keyword", "use": "keyword.control.import"}
# Names that other places may use as keywords: by, par, gpu, spawn, extern.
SOMETIMES = {"by", "par", "gpu", "spawn", "extern"}


def check_file(grammar, path, keywords, functions, types):
    source = read(path)
    for number, (line, chars) in enumerate(grammar.colours(source), 1):
        for kind, a, b in tokens(line):
            word = line[a:b]
            if kind == "comment":
                want = "comment"
            elif kind in ("text", "byte"):
                want = "string"
            elif kind == "number":
                want = "constant.numeric"
            elif kind == "member":
                want = ("variable.other", "entity.name", "variable.other.constant")
            elif word in keywords:
                want = SCOPES.get(word, "keyword")
            elif word in types:
                want = "support.type"
            elif word in functions and line[b:b + 1] == "(" and not re.search(r"\bfun\s+$", line[:a]):
                want = "support.function"
            elif word in SOMETIMES:
                continue
            else:
                want = ("variable.other.huz", "variable.other.constant", "variable.parameter", "entity.name")
            for c in range(a, b):
                scopes = [s for s in chars[c] if not s.startswith("meta.")]
                inside = [s for s in scopes if not s.startswith("punctuation")]
                last = inside[-1] if inside else ""
                if kind == "text" and last.startswith(("constant.character.escape", "string")):
                    continue
                if kind == "byte" and last.startswith(("constant.character.escape", "string")):
                    continue
                if not last.startswith(want):
                    failures.append(f"{path}:{number}:{a + 1}: `{word}` has the scopes {chars[c]}, expected {want}")
                    break
            if len(failures) > 20:
                return
    expect(grammar.left == 0, f"{path}: {grammar.left} rules are still open at the end of the file")


# Words of sample.huz, by line, and the start of the innermost scope that they must have.
SAMPLE = """
3 extern storage.modifier | 4 path variable.parameter | 4 ! storage.modifier.change | 4 ptr support.type | 4 ? keyword.operator.optional
6 getpid entity.name.function | 8 T entity.name.type.parameter | 11 ys variable.parameter | 11 f variable.parameter | 11 int support.type
11 T entity.name.type | 11 at variable.parameter | 11 ^ keyword.operator | 13 by keyword.control | 13 .2 constant.other.placeholder
13 \\q invalid.illegal | 14 par keyword.control | 14 +~= keyword.operator.assignment | 15 par keyword.control | 16 spawn keyword.control
16 render entity.name.function.call | 17 map entity.name.function.call | 17 y variable.parameter | 18 u8 support.type | 20 ? keyword.operator.optional
24 Kind entity.name.type | 24 Red entity.name.type | 25 swap support.function | 25 ! storage.modifier.change | 26 by variable.other
27 test entity.name.function.call | 27 len variable.other.property | 29 spawn variable.other | 29 check keyword.other | 31 y variable.other
32 by variable.other | 7 LIMIT variable.other.constant | 7 0xff constant.numeric.hex | 19 1.5e-9 constant.numeric.float | 13 join entity.name.function.call
"""


def check_sample(grammar):
    lines = list(grammar.colours(read("tests", "editors", "sample.huz")))
    for item in re.split(r"\s*[|\n]\s*", SAMPLE.strip()):
        number, word, want = item.split()
        text, chars = lines[int(number) - 1]
        at = [m.start() for m in re.finditer(r"(?<!\w)%s(?!\w)" % re.escape(word) if word[0].isalnum() else re.escape(word), text)]
        expect(any(chars[a] and chars[a][-1].startswith(want) for a in at),
               f"tests/editors/sample.huz:{number}: `{word}` has {[chars[a] for a in at]}, expected {want}")
    expect(grammar.left == 0, "tests/editors/sample.huz: a text that does not end colours the next line")


def main():
    words = words_of_the_compiler()
    check_words(*words)
    grammar = Grammar(read("editors", "huz.tmLanguage.json"))
    files = [os.path.relpath(f, ROOT) for d in ("src", "examples", "lib", "benchmarks", "tests/lang", "tests/check", "tests/math")
             for f in glob.glob(os.path.join(ROOT, d, "**", "*.huz"), recursive=True)]
    for f in sorted(files):
        check_file(grammar, f, *words)
    check_sample(grammar)
    for f in failures[:20]:
        print(f)
    print(f"{len(files)} files, {len(failures)} failures")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
