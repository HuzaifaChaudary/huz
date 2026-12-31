# The standard 5-body simulation (Sun and the four giant planets), symplectic step of 0.01 days.
from itertools import combinations
from math import pi, sqrt

STEPS = 5000000
SOLAR_MASS = 4 * pi * pi
DAYS = 365.24

# Position, speed, mass
BODIES = [
    ([0.0, 0.0, 0.0], [0.0, 0.0, 0.0], SOLAR_MASS),
    ([4.84143144246472090e00, -1.16032004402742839e00, -1.03622044471123109e-01],
     [1.66007664274403694e-03 * DAYS, 7.69901118419740425e-03 * DAYS, -6.90460016972063023e-05 * DAYS],
     9.54791938424326609e-04 * SOLAR_MASS),
    ([8.34336671824457987e00, 4.12479856412430479e00, -4.03523417114321381e-01],
     [-2.76742510726862411e-03 * DAYS, 4.99852801234917238e-03 * DAYS, 2.30417297573763929e-05 * DAYS],
     2.85885980666130812e-04 * SOLAR_MASS),
    ([1.28943695621391310e01, -1.51111514016986312e01, -2.23307578892655734e-01],
     [2.96460137564761618e-03 * DAYS, 2.37847173959480950e-03 * DAYS, -2.96589568540237556e-05 * DAYS],
     4.36624404335156298e-05 * SOLAR_MASS),
    ([1.53796971148509165e01, -2.59193146099879641e01, 1.79258772950371181e-01],
     [2.68067772490389322e-03 * DAYS, 1.62824170038242295e-03 * DAYS, -9.51592254519715870e-05 * DAYS],
     5.15138902046611451e-05 * SOLAR_MASS),
]
PAIRS = list(combinations(BODIES, 2))


def energy():
    e = sum(0.5 * m * (vx * vx + vy * vy + vz * vz) for _, (vx, vy, vz), m in BODIES)
    for ((x1, y1, z1), _, m1), ((x2, y2, z2), _, m2) in PAIRS:
        e -= m1 * m2 / sqrt((x1 - x2) ** 2 + (y1 - y2) ** 2 + (z1 - z2) ** 2)
    return e


def advance(dt, steps):
    for _ in range(steps):
        for ((x1, y1, z1), v1, m1), ((x2, y2, z2), v2, m2) in PAIRS:
            dx = x1 - x2
            dy = y1 - y2
            dz = z1 - z2
            d2 = dx * dx + dy * dy + dz * dz
            mag = dt / (d2 * sqrt(d2))
            mi = m1 * mag
            mj = m2 * mag
            v1[0] -= dx * mj
            v1[1] -= dy * mj
            v1[2] -= dz * mj
            v2[0] += dx * mi
            v2[1] += dy * mi
            v2[2] += dz * mi
        for p, (vx, vy, vz), _ in BODIES:
            p[0] += dt * vx
            p[1] += dt * vy
            p[2] += dt * vz


def main():
    sun = BODIES[0][1]
    for axis in range(3):
        sun[axis] = -sum(v[axis] * m for _, v, m in BODIES) / SOLAR_MASS
    print(f"{energy():.9f}")
    advance(0.01, STEPS)
    print(f"{energy():.9f}")


main()
