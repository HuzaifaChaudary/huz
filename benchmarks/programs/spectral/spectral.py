# Spectral norm of the infinite matrix A[i][j] = 1 / ((i+j)(i+j+1)/2 + i + 1), cut to N x N,
# by 10 rounds of the power method on A^T A.
from math import sqrt

N = 2400


def mul_av(v):
    out = []
    for i in range(N):
        total = 0.0
        d = i * (i + 1) // 2 + i + 1  # the denominator, which grows by i + j + 1 from one j to the next
        for step, x in enumerate(v, i + 1):
            total += x / d
            d += step
        out.append(total)
    return out


def mul_atv(v):
    out = []
    for i in range(N):
        total = 0.0
        d = i * (i + 1) // 2 + 1
        for step, x in enumerate(v, i + 2):
            total += x / d
            d += step
        out.append(total)
    return out


def main():
    u = [1.0] * N
    for _ in range(10):
        v = mul_atv(mul_av(u))
        u = mul_atv(mul_av(v))
    vbv = sum(a * b for a, b in zip(u, v))
    vv = sum(b * b for b in v)
    print(f"{sqrt(vbv / vv):.9f}")


main()
