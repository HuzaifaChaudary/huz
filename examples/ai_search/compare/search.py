"""The same search as ../search.huz in Python: search.py QUESTION COUNT FILE..."""
import json
import math
import re
import sys

WORD = re.compile(rb"[a-z0-9]+")
# Words of a question that say nothing about its subject
COMMON = b"a an and are as at be by can did do does for from how i in is it my of on or the to what when where which who why you"


def cut(text):
    """Cuts a text at its headings. A # inside a block of code is no heading."""
    start = at = 0
    code = False
    for line in text.splitlines(keepends=True):
        if line.startswith(b"```"):
            code = not code
        if at > start and not code and line.startswith((b"# ", b"## ", b"### ")):
            yield text[start:at]
            start = at
        at += len(line)
    if start < len(text):
        yield text[start:]


def singular(word):
    """A plural counts as the same word: from four letters on, an s at the end is left out."""
    return word[:-1] if len(word) > 3 and word.endswith(b"s") else word


def search(sections, question, wanted):
    common = {singular(word) for word in COMMON.split()}
    terms = [w for w in dict.fromkeys(map(singular, WORD.findall(question.lower()))) if w not in common]
    forms = [[w for w in (term, term + b"s") if singular(w) == term] for term in terms]
    times, lengths, holding = [], [], [0] * len(terms)
    for _, text in sections:
        words = WORD.findall(text.lower())
        lengths.append(len(words))
        times.append([sum(map(words.count, both)) for both in forms])
        for t, n in enumerate(times[-1]):
            holding[t] += n > 0
    average = max(sum(lengths), 1) / max(len(sections), 1)
    rare = [math.log(1 + (len(sections) - h + 0.5) / (h + 0.5)) for h in holding]
    scores = [
        sum(r * n * 2.2 / (n + 1.2 * (0.25 + 0.75 * length / average)) for r, n in zip(rare, found) if n)
        for found, length in zip(times, lengths)
    ]
    best = sorted((s for s in range(len(sections)) if scores[s] > 0), key=lambda s: -scores[s])
    return [(scores[s], s) for s in best[:wanted]]


def main():
    if len(sys.argv) < 4:
        sys.exit("usage: search QUESTION COUNT FILE...")
    sections = []
    for path in sys.argv[3:]:
        with open(path, "rb") as f:
            sections += [(path, text) for text in cut(f.read())]
    for score, s in search(sections, sys.argv[1].encode(), int(sys.argv[2])):
        path, text = sections[s]
        print(f'{{"file": {json.dumps(path)}, "score": {score:.3f}, "text": {json.dumps(text.decode(), ensure_ascii=False)}}}')


main()
