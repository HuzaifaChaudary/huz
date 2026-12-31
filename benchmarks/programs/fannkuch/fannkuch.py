# Fannkuch-redux: over all permutations of 1..=N, the most prefix reversals needed to bring 1 to
# the front, and the alternating-sign checksum of all of them.
N = 10


def main():
    perm1 = list(range(N))
    count = [0] * N
    max_flips = checksum = nperm = 0
    r = N
    while True:
        while r != 1:
            count[r - 1] = r
            r -= 1
        first = perm1[0]
        flips = 0
        if first:
            perm = perm1[:]
            while first:
                perm[: first + 1] = perm[first::-1]
                flips += 1
                first = perm[0]
            if flips > max_flips:
                max_flips = flips
            checksum += -flips if nperm & 1 else flips
        # Next permutation in the standard order.
        while True:
            if r == N:
                print(f"{checksum}\nPfannkuchen({N}) = {max_flips}")
                return
            perm1.insert(r, perm1.pop(0))
            count[r] -= 1
            if count[r] > 0:
                break
            r += 1
        nperm += 1


main()
