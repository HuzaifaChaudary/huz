// pack.c - puts files into one compressed file, which becomes part of the compiler: the library, lib/*.huz (library.c),
// and the runtimes for other systems (runtime.c).
//
//   pack OUT FILE...
//
// A program of its own that runs while huz is built. The tests of library files are left out: nobody can run them from
// inside the compiler. Their lines stay, empty, so that messages name the lines of the files in lib/.
#include "packed.h"
#include <stdbool.h>

static _Noreturn void die(const char *what, const char *name) {
  fprintf(stderr, "pack: %s %s\n", what, name);
  exit(1);
}

static void *need(void *p) {
  if (!p) die("out of", "memory");
  return p;
}

static uint8_t *read_file(const char *path, uint32_t *size) {
  FILE *f = fopen(path, "rb");
  if (!f || fseek(f, 0, SEEK_END)) die("cannot read", path);
  const long n = ftell(f);
  if (n < 0 || n > 1 << 24 || fseek(f, 0, SEEK_SET)) die("cannot read", path);
  uint8_t *b = need(calloc(1, (size_t)n + 64));
  if (fread(b, 1, (size_t)n, f) != (size_t)n) die("cannot read", path);
  fclose(f);
  *size = (uint32_t)n;
  return b;
}

static int is_word(const uint8_t *p, const char *w) {
  const size_t n = strlen(w);
  const uint8_t c = p[n];
  return !memcmp(p, w, n) && !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_');
}

// What starts at the left edge is a new declaration (decl.c, line_start). Comments there are kept: they may speak of
// what follows.
static uint32_t without_tests(uint8_t *b, uint32_t n) {
  uint32_t to = 0;
  int test = 0;
  for (uint32_t i = 0, end; i < n; i = end) {
    const uint8_t *p = b + i;
    for (end = i; end < n && b[end] != '\n'; end++) {
    }
    end += end < n;
    if (!strchr(" \n\r#)]}", *p) && !is_word(p, "else") && !is_word(p, "elif")) test = is_word(p, "test");
    if (test && *p != '#') {
      if (b[end - 1] == '\n') b[to++] = '\n';
    } else {
      memmove(b + to, p, end - i);
      to += end - i;
    }
  }
  while (to > 1 && b[to - 1] == '\n' && b[to - 2] == '\n') to--;
  memset(b + to, 0, n - to);
  return to;
}

// ---------------------------------------------------------------- compressing
// What packed.h reads: a byte with two counts of 4 bits, literal bytes, the distance of a copy in two bytes, and so on.
// The first count is the number of literal bytes, the second the length of the copy less 4. 15 means that more follows:
// bytes that are added up to the first one that is not 255.
typedef struct {
  uint32_t len, back;
} Match;

static uint32_t more(uint32_t n) { return n < 15 ? 0 : (n - 15) / 255 + 1; } // bytes for a count besides its 4 bits

static uint8_t *put_more(uint8_t *to, uint32_t n) {
  if (n < 15) return to;
  for (n -= 15; n >= 255; n -= 255) *to++ = 255;
  *to++ = (uint8_t)n;
  return to;
}

static uint32_t pack(const uint8_t *b, uint32_t n, uint8_t *out) {
  enum { TRIES = 400 }; // how many earlier places with the same four bytes are looked at

  uint32_t *last = need(malloc(sizeof *last << 16)), *before = need(malloc((n + 1) * sizeof *before));
  uint32_t *cost = need(malloc((n + 1) * sizeof *cost));
  Match *m = need(calloc(n + 1, sizeof *m));
  memset(last, 255, sizeof *last << 16);
  for (uint32_t i = 0; i + 4 <= n; i++) { // the longest copy that could start at i
    uint32_t v;
    memcpy(&v, b + i, 4);
    const uint32_t h = v * 2654435761u >> 16;
    int tries = TRIES;
    for (uint32_t k = last[h]; k != UINT32_MAX && i - k < 65536 && tries--; k = before[k]) {
      uint32_t len = 0;
      while (i + len < n && b[k + len] == b[i + len]) len++;
      if (len >= 4 && len > m[i].len) m[i] = (Match){len, i - k};
    }
    before[i] = last[h], last[h] = i;
  }
  cost[n] = 0;
  for (uint32_t i = n; i-- > 0;) { // from the end: what costs least from here on?
    cost[i] = cost[i + 1] + 1;
    uint32_t best = 0;
    const uint32_t longest = m[i].len;
    for (uint32_t len = longest; len >= 4; len = len > 300 ? 300 : len - 1) {
      const uint32_t c = 3 + more(len - 4) + cost[i + len];
      if (c < cost[i]) cost[i] = c, best = len;
    }
    m[i].len = best;
  }
  uint8_t *to = out;
  for (uint32_t i = 0; i < n;) {
    uint32_t from = i;
    while (i < n && !m[i].len) i++;
    const uint32_t lit = i - from, len = i < n ? m[i].len - 4 : 0;
    *to++ = (uint8_t)((lit < 15 ? lit : 15) << 4 | (len < 15 ? len : 15));
    to = put_more(to, lit);
    memcpy(to, b + from, lit), to += lit;
    if (i == n) break;
    *to++ = (uint8_t)m[i].back, *to++ = (uint8_t)(m[i].back >> 8);
    to = put_more(to, len);
    i += m[i].len;
  }
  free(last), free(before), free(cost), free(m);
  return (uint32_t)(to - out);
}

int main(int argc, char **argv) {
  if (argc < 2) die("usage:", "pack OUT FILE...");
  const uint32_t n = (uint32_t)argc - 2;
  PackedFile *file = need(calloc(n + 1, sizeof *file)); // one more with zeros marks the end
  uint8_t *all = NULL;
  uint32_t at = 0;
  for (uint32_t i = 0; i < n; i++) {
    const char *path = argv[i + 2], *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    const char *ending = strchr(name, '.');
    const bool huz = ending && !strcmp(ending, ".huz");
    const size_t len = strspn(name, huz ? "abcdefghijklmnopqrstuvwxyz0123456789" : "abcdefghijklmnopqrstuvwxyz0123456789-");
    if (!len || (name[len] && name + len != ending) || len >= sizeof file->name)
      die("a library is named with up to 23 small letters and digits, and .huz, not", name);
    memcpy(file[i].name, name, len);
    uint32_t size;
    uint8_t *b = read_file(path, &size);
    if (huz) size = without_tests(b, size);
    all = need(realloc(all, at + size + size / 128 + 64));
    file[i].at = at, file[i].size = size;
    at += file[i].packed = pack(b, size, all + at);
    free(b);
  }
  FILE *o = fopen(argv[1], "wb");
  static const uint8_t behind[16]; // packed.h reads 16 bytes at a time
  if (!o || fwrite(file, sizeof *file, n + 1, o) != n + 1 || (at && fwrite(all, 1, at, o) != at) ||
      fwrite(behind, 1, sizeof behind, o) != sizeof behind || fclose(o))
    die("cannot write", argv[1]);
  return 0;
}
