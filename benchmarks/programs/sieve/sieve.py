# Sieve of Eratosthenes: one byte per number 0..=N, 0 = prime so far, 1 = composite.
from itertools import compress

N = 50000000


def main():
    prime = bytearray([1]) * (N + 1)
    prime[0] = prime[1] = 0
    i = 2
    while i * i <= N:
        if prime[i]:
            prime[i * i :: i] = bytes((N - i * i) // i + 1)
        i += 1
    print(f"primes <= {N}: count {prime.count(1)} sum {sum(compress(range(N + 1), prime))}")


main()
