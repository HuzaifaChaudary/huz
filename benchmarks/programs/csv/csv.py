# Builds a table as text, LINES lines of "number,city,amount", and adds up the amounts of each city.
LINES = 1500000
CITIES = 800
MASK = 2**64 - 1


def main():
    names = [f"city {i * 7919 % 100003}" for i in range(CITIES)]
    rows = []
    x = 42
    for i in range(LINES):
        x = (x * 6364136223846793005 + 1442695040888963407) & MASK
        rows.append(f"{i},{names[(x >> 40) % 800]},{(x >> 20) % 100000}\n")
    text = "".join(rows)

    counts, cents = {}, {}
    for line in text.splitlines():
        _, city, amount = line.split(",")
        counts[city] = counts.get(city, 0) + 1
        cents[city] = cents.get(city, 0) + int(amount)
    total = sum(cents[city] * counts[city] * len(city) for city in cents)
    print(f"csv {LINES}: bytes {len(text)} cities {len(cents)} most {max(cents.values())} sum {total}")


main()
