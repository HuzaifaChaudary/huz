# Sorts N random words of 3 to 14 letters and counts the different ones.
N = 600000
MASK = 2**64 - 1


def main():
    words = []
    x = 42
    for _ in range(N):
        x = (x * 6364136223846793005 + 1442695040888963407) & MASK
        word = []
        h = x >> 8
        for _ in range(3 + (x >> 40) % 12):
            word.append("abcdefghijklm"[h % 13])
            h = h // 13 + 5
        words.append("".join(word))
    words.sort()

    h = 14695981039346656037
    for w in words:
        h = (h ^ len(w) ^ ord(w[len(w) // 2])) * 1099511628211 & MASK
    print(f"sortwords {N}: first {words[0]} last {words[-1]} different {len(set(words))} hash {h}")


main()
