# Build one large string from text pieces and decimal integers, then hash its bytes with FNV-1a.
N = 3000000
MASK = 2**64 - 1


def fnv1a(s):
    h = 14695981039346656037
    for b in s.encode():
        h = (h ^ b) * 1099511628211 & MASK
    return h


def main():
    parts = []
    x = 42
    for i in range(N):
        x = (x * 6364136223846793005 + 1442695040888963407) & MASK
        parts.append(f"id={i},x={x >> 44},y={(x >> 20) & 1023}\n")
    t = "".join(parts)
    print(f"strbuild {N}: bytes {len(t)} hash {fnv1a(t)}")


main()
