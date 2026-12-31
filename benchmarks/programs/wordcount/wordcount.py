# Word count: write a text of N words picked from a skewed vocabulary, separated by one space, then
# ROUNDS times split it at the spaces and count each word in one map.
from collections import Counter

N = 1000000
ROUNDS = 8
VOCABULARY = 50000
MASK = 2**64 - 1


def fnv1a(s):
    h = 14695981039346656037
    for b in s.encode():
        h = (h ^ b) * 1099511628211 & MASK
    return h


def main():
    vocabulary = []
    for i in range(VOCABULARY):
        h = (i + 1) * 0x9E3779B97F4A7C15 & MASK
        w = []
        for _ in range(3 + (h >> 61)):
            w.append(chr(97 + (h & 0xFF) % 26))
            h >>= 5
        vocabulary.append("".join(w))

    words = []
    x = 42
    for _ in range(N):
        x = (x * 6364136223846793005 + 1442695040888963407) & MASK
        words.append(vocabulary[(((x >> 48) * ((x >> 32) & 0xFFFF)) >> 16) * VOCABULARY >> 16])
    text = " ".join(words)

    m = Counter()
    for _ in range(ROUNDS):
        m.update(text.split(" "))
    total = sum(fnv1a(w) * c for w, c in m.items()) & MASK
    print(f"wordcount {ROUNDS}x{N}: bytes {len(text)} distinct {len(m)} most {max(m.values())} sum {total}")


main()
