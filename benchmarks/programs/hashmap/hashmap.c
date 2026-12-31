// A u64 -> u64 hash map: insert N keys, then ROUNDS times add to the value of every key and look
// up every key, in scrambled order, together with a key that is absent. The keys are mix(0..N).
// C has no standard map, so this one is a pre-sized open-addressing table with linear probing and
// at most half of its slots in use.
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef N
#define N 1048576 // a power of two, so that i * odd % N visits every index once
#endif
#ifndef ROUNDS
#define ROUNDS 4
#endif

typedef struct {
  uint64_t key; // 0 = empty; mix(0) is 0, so keys start at mix(1)
  uint64_t value;
} Slot;

typedef struct {
  Slot *slots;
  uint64_t mask, shift, len;
} Map;

static int map_init(Map *m, uint64_t capacity) {
  uint64_t bits = 4;
  while (((uint64_t)1 << bits) < capacity * 2) bits++;
  m->slots = calloc((uint64_t)1 << bits, sizeof(Slot));
  m->mask = ((uint64_t)1 << bits) - 1;
  m->shift = 64 - bits;
  m->len = 0;
  return m->slots != NULL;
}

// The slot that holds `key`, or the empty one where it belongs.
static inline Slot *map_slot(const Map *m, uint64_t key) {
  uint64_t i = (key * 0x9E3779B97F4A7C15u) >> m->shift;
  while (m->slots[i].key != key && m->slots[i].key != 0) i = (i + 1) & m->mask;
  return &m->slots[i];
}

// The splitmix64 finalizer: a one-to-one scramble of u64.
static inline uint64_t mix(uint64_t x) {
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9u;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBu;
  return x ^ (x >> 31);
}

int main(void) {
  const uint64_t n = N;
  Map m;
  if (!map_init(&m, n)) return 1;

  for (uint64_t i = 0; i < n; i++) { // insert
    const uint64_t key = mix(i + 1);
    Slot *s = map_slot(&m, key);
    if (s->key == 0) {
      s->key = key;
      m.len++;
    }
    s->value = i;
  }

  uint64_t hits = 0, sum = 0;
  for (uint64_t r = 0; r < ROUNDS; r++) {
    for (uint64_t i = 0; i < n; i++) { // update
      const uint64_t j = i * 611953 % n;
      map_slot(&m, mix(j + 1))->value += i & 7;
    }
    for (uint64_t i = 0; i < n; i++) { // look up a present key and an absent one
      const uint64_t j = i * 350377 % n;
      const Slot *s = map_slot(&m, mix(j + 1));
      if (s->key != 0) {
        hits++;
        sum += s->value;
      }
      s = map_slot(&m, mix(j + 1 + n));
      if (s->key != 0) {
        hits++;
        sum += s->value;
      }
    }
  }
  printf("hashmap %" PRIu64 ": len %" PRIu64 " hits %" PRIu64 " sum %" PRIu64 "\n", n, m.len, hits, sum);
  free(m.slots);
  return 0;
}
