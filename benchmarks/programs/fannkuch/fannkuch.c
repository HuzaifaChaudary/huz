// Fannkuch-redux: over all permutations of 1..=N, the most prefix reversals needed to bring 1 to
// the front, and the alternating-sign checksum of all of them.
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>

#ifndef N
#define N 10
#endif

int main(void) {
  int32_t perm1[N], perm[N], count[N];
  int32_t max_flips = 0, checksum = 0, r = N, nperm = 0;
  for (int32_t i = 0; i < N; i++) perm1[i] = i;
  for (;;) {
    while (r != 1) {
      count[r - 1] = r;
      r--;
    }
    for (int32_t i = 0; i < N; i++) perm[i] = perm1[i];
    // The first element is kept in a variable, so that no round has to wait for the array.
    int32_t head = perm[0], flips = 0;
    while (head != 0) {
      flips++;
      const int32_t next = perm[head];
      if (next == 0) break;
      perm[head] = head;
      int32_t lo = 1, hi = head - 1;
      while (lo < hi) {
        const int32_t t = perm[lo];
        perm[lo] = perm[hi];
        perm[hi] = t;
        lo++;
        hi--;
      }
      head = next;
    }
    if (flips > max_flips) max_flips = flips;
    checksum += (nperm & 1) == 0 ? flips : -flips;
    // Next permutation in the standard order.
    for (;;) {
      if (r == N) {
        printf("%d\nPfannkuchen(%d) = %d\n", checksum, N, max_flips);
        return 0;
      }
      const int32_t first = perm1[0];
      for (int32_t i = 0; i < r; i++) perm1[i] = perm1[i + 1];
      perm1[r] = first;
      count[r]--;
      if (count[r] > 0) break;
      r++;
    }
    nperm++;
  }
}
