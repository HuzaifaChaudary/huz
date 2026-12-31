// Word count: write a text of N words picked from a skewed vocabulary, separated by one space, then
// ROUNDS times split it at the spaces and count each word in one string-keyed hash map. Every
// (word, count) pair is folded into a sum that does not depend on the map's order. The text must be
// split again in every round; collecting a round's word slices before counting them is fine. C has no standard map, so this one is an open-addressing
// table with linear probing that doubles when half full, stores each word's hash, and keeps its own
// heap copy of every distinct word.
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef N
#define N 1000000
#endif
#ifndef ROUNDS
#define ROUNDS 8
#endif
#ifndef VOCABULARY
#define VOCABULARY 50000
#endif

typedef struct {
  char *word; // NULL = empty
  uint64_t len, hash, count;
} Slot;

typedef struct {
  Slot *slots;
  uint64_t mask, len;
} Map;

static uint64_t fnv1a(const char *s, uint64_t n) {
  uint64_t h = 14695981039346656037u;
  for (uint64_t i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 1099511628211u;
  return h;
}

static void grow(Map *m) {
  const uint64_t old = m->slots ? m->mask + 1 : 0, cap = old ? old * 2 : 16;
  Slot *slots = calloc(cap, sizeof(Slot));
  if (!slots) abort();
  for (uint64_t k = 0; k < old; k++) {
    if (!m->slots[k].word) continue;
    uint64_t i = m->slots[k].hash & (cap - 1);
    while (slots[i].word) i = (i + 1) & (cap - 1);
    slots[i] = m->slots[k];
  }
  free(m->slots);
  m->slots = slots;
  m->mask = cap - 1;
}

static void add(Map *m, const char *word, uint64_t len) {
  if (m->len * 2 >= m->mask) grow(m);
  const uint64_t hash = fnv1a(word, len);
  uint64_t i = hash & m->mask;
  for (;; i = (i + 1) & m->mask) {
    Slot *s = &m->slots[i];
    if (!s->word) {
      s->word = malloc(len);
      if (!s->word) abort();
      memcpy(s->word, word, len);
      s->len = len;
      s->hash = hash;
      s->count = 1;
      m->len++;
      return;
    }
    if (s->hash == hash && s->len == len && memcmp(s->word, word, len) == 0) {
      s->count++;
      return;
    }
  }
}

typedef struct {
  char text[16]; // 3 to 10 letters, then a space
  uint64_t len;  // with the space
} Word;

int main(void) {
  Word *vocabulary = malloc(VOCABULARY * sizeof(Word));
  char *text = malloc(N * 11);
  if (!vocabulary || !text) return 1;
  for (uint64_t id = 0; id < VOCABULARY; id++) {
    uint64_t h = (id + 1) * 0x9E3779B97F4A7C15u;
    const uint64_t len = 3 + (h >> 61);
    Word *w = &vocabulary[id];
    for (uint64_t k = 0; k < len; k++) {
      w->text[k] = (char)('a' + (h & 0xFF) % 26);
      h >>= 5;
    }
    w->text[len] = ' ';
    w->len = len + 1;
  }

  uint64_t x = 42, len = 0;
  for (uint64_t t = 0; t < N; t++) {
    x = x * 6364136223846793005u + 1442695040888963407u;
    // The product of two uniform 16-bit picks favours small ids.
    const uint64_t id = ((x >> 48) * (x >> 32 & 0xFFFF) >> 16) * VOCABULARY >> 16;
    const Word *w = &vocabulary[id];
    memcpy(text + len, w->text, w->len);
    len += w->len;
  }
  len--; // no space after the last word

  Map m = {0};
  for (uint64_t r = 0; r < ROUNDS; r++) {
    uint64_t start = 0;
    for (uint64_t i = 0; i < len; i++) {
      if (text[i] == ' ') {
        add(&m, text + start, i - start);
        start = i + 1;
      }
    }
    add(&m, text + start, len - start);
  }

  uint64_t sum = 0, most = 0;
  for (uint64_t i = 0; i <= m.mask; i++) {
    const Slot *s = &m.slots[i];
    if (!s->word) continue;
    sum += fnv1a(s->word, s->len) * s->count;
    if (s->count > most) most = s->count;
  }
  printf("wordcount %dx%d: bytes %" PRIu64 " distinct %" PRIu64 " most %" PRIu64 " sum %" PRIu64 "\n", ROUNDS, N, len,
         m.len, most, sum);
  for (uint64_t i = 0; i <= m.mask; i++) free(m.slots[i].word);
  free(m.slots);
  free(text);
  free(vocabulary);
  return 0;
}
