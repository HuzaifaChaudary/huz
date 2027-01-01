// rt.c - the huz runtime: memory, buffered output, text, sorting and traps.
#include "rt.h"
#include "ir.h"
#include "simd.h"
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

#ifdef HUZ_MORE // their headers come at the end and say what they take, so here are only their names for the linker
#define TEXT_OF(x) #x
#define SYMBOL(prefix, name) TEXT_OF(prefix) name
#define X(n, r, a) extern const char more_##n[] __asm__(SYMBOL(__USER_LABEL_PREFIX__, "huz_" #n));
HUZ_RT_MORE(X)
#undef X
_Static_assert(offsetof(HuzCtx, more) == HUZ_OFF_MORE, "compiled code looks for them there");
_Static_assert(offsetof(HuzCtx, cfun) == HUZ_OFF_CFUN, "and there for functions of other libraries");
#endif

HuzCtx huz_ctx = {.fn = {
#define X(n, r, a) (void *)huz_##n,
                      HUZ_RT_BASE(X)
#undef X
                  },
#ifdef HUZ_MORE
                  .more = {
#define X(n, r, a) (void *)(uintptr_t)more_##n,
                      HUZ_RT_MORE(X)
#undef X
                  }
#endif
};
#ifdef HUZ_NO_LIBC
#include "rt_mem.h"
#endif
#include "rt_os.h"
#include "rt_num.h"
#include "rt_text.h"

void *huz_test_jmp;
char huz_test_message[512];
int huz_outside;
static int g_argc;
static char **g_argv;

// ---------------------------------------------------------------- output
#define OUT_CAP (1 << 16)
static char out_buf[OUT_CAP];
static int64_t out_len;

static void write_all(int fd, const char *p, int64_t n) {
  while (n > 0) {
    huz_outside = 1;
    int64_t k = sys_write(fd, p, n);
    if (k <= 0) return;
    p += k;
    n -= k;
  }
}

void huz_rt_flush(void) {
  write_all(1, out_buf, out_len);
  out_len = 0;
}

void huz_out_str(const char *p, int64_t n) {
  if (UNLIKELY(out_len + n > OUT_CAP)) {
    huz_rt_flush();
    if (n > OUT_CAP) {
      write_all(1, p, n);
      return;
    }
  }
  memcpy(out_buf + out_len, p, (size_t)n);
  out_len += n;
}

static inline char *out_room(int64_t n) {
  if (UNLIKELY(out_len + n > OUT_CAP)) huz_rt_flush();
  return out_buf + out_len;
}

void huz_out_int(int64_t v) {
  char *p = out_room(24);
  out_len += huz_fmt_int(p, v);
}

void huz_out_uint(uint64_t v) {
  char *p = out_room(24);
  out_len += huz_fmt_uint(p, v);
}

void huz_out_f64(double v) {
  char *p = out_room(32);
  out_len += fmt_float(p, v, false);
}

void huz_out_f32(double v) {
  char *p = out_room(32);
  out_len += fmt_float(p, v, true);
}

void huz_out_fix(double v, int64_t d) {
  char *p = out_room(360);
  out_len += huz_fmt_fix(p, v, d);
}

void huz_out_byte(int64_t v) {
  char *p = out_room(1);
  *p = (char)v;
  out_len++;
}

void huz_out_bool(int64_t v) { huz_out_str(v ? "true" : "false", v ? 4 : 5); }

// ---------------------------------------------------------------- traps
static const char *TRAP_TEXT[TRAP_COUNT] = {
    [TRAP_OVERFLOW] = "integer overflow",
    [TRAP_BOUNDS] = "index out of range",
    [TRAP_DIVZERO] = "division by zero",
    [TRAP_SHIFT] = "shift count out of range",
    [TRAP_CAST] = "number does not fit the target type",
    [TRAP_NONE] = "value is none",
    [TRAP_UNREACHABLE] = "unreachable code reached",
    [TRAP_NEGLEN] = "negative length",
    [TRAP_MEMORY] = "out of memory",
    [TRAP_STACK] = "stack overflow",
    [TRAP_NULL] = "a function of another library gave null; write ptr? as its result",
};

typedef struct { // a line of text for the standard error output
  char s[512];
  int64_t n;
} Line;

static void add_text(Line *l, const char *p, int64_t n) {
  const int64_t left = (int64_t)sizeof l->s - 1 - l->n;
  if (n > left) n = left;
  memcpy(l->s + l->n, p, (size_t)n);
  l->n += n;
}

static void add_word(Line *l, const char *p) { add_text(l, p, (int64_t)strlen(p)); }

static void add_number(Line *l, int64_t v) {
  char b[32];
  add_text(l, b, huz_fmt_int(b, v));
}

static void flush_all(void) { // before the program stops somewhere else than at its end
  huz_rt_flush();
#ifdef HUZ_CFUNS
  huz_rt_flush_c();
#endif
}

_Noreturn void huz_rt_message(const char *text) {
  write_all(2, text, (int64_t)strlen(text));
  sys_exit(1);
}

static _Noreturn void die(const char *what, int64_t n, int64_t line) {
  Line l = {.n = 0};
  add_text(&l, what, n < 380 ? n : 380);
  if (line & 0x3fffff) {
    const char *file = huz_ctx.files ? huz_ctx.files : "";
    for (int64_t i = (uint32_t)line >> 22; i > 0 && *file; i--) file += strlen(file) + 1;
    const int64_t name = (int64_t)strlen(file);
    add_word(&l, " at ");
    add_text(&l, file, name < 110 ? name : 110);
    add_word(&l, ":");
    add_number(&l, line & 0x3fffff);
  }
#ifndef HUZ_NO_LIBC
  if (huz_test_jmp) {
    memcpy(huz_test_message, l.s, (size_t)l.n);
    huz_test_message[l.n] = 0;
    longjmp(*(jmp_buf *)huz_test_jmp, 1);
  }
#endif
  flush_all();
  write_all(2, "huz: ", 5);
  write_all(2, l.s, l.n);
  write_all(2, "\n", 1);
  sys_exit(101);
}

void huz_trap(int64_t kind, int64_t line) {
  const char *t = kind > 0 && kind < TRAP_COUNT ? TRAP_TEXT[kind] : "trap";
  die(t, (int64_t)strlen(t), line);
}

void huz_check_fail(const char *p, int64_t n, int64_t line) { die(p, n, line); }

static void on_fault(void) {
  static const char m[] = "huz: stack overflow or invalid memory access\n";
  huz_rt_flush();
  write_all(2, m, sizeof m - 1);
  sys_exit(101);
}

// ---------------------------------------------------------------- memory
#ifdef HUZ_RT_DEBUG
// The checking runtime, for tests (build it with -DHUZ_SMALL_MAX=0 -DHUZ_RT_DEBUG). Every block comes
// from malloc with its size in front and a guard behind. Freed blocks are filled with garbage and kept
// for a while, so that late reads give nonsense and late writes are noticed.
typedef struct Block {
  struct Block *prev, *next;
  int64_t size, serial;
  uint64_t state;
  void *by;
} Block;

static const uint64_t LIVE = 0x4c49564542554c4bull, DEAD = 0x4445414442554c4bull, GUARD = 0x4755415244475244ull;
static Block live = {.prev = &live, .next = &live}, dead = {.prev = &dead, .next = &dead};
static int64_t dead_bytes, serial;

#ifdef HUZ_NO_LIBC
static void *debug_new(size_t n) { // tests are small: nothing is ever given back
  static char *at, *end;
  n = (n + 15) & ~(size_t)15;
  if ((size_t)(end - at) < n) {
    const size_t chunk = n > 16 << 20 ? n : 16 << 20;
    if (!(at = sys_pages(chunk)) || !sys_commit(at, chunk)) return at = end = NULL;
    end = at + chunk;
  }
  return (at += n) - n;
}

static void debug_free(void *p) { (void)p; }
#else
static void *debug_new(size_t n) { return malloc(n); }

static void debug_free(void *p) { free(p); }
#endif

static void add_block(Line *l, const Block *b) {
  add_word(l, "block ");
  add_number(l, b ? b->serial : -1);
  add_word(l, " of ");
  add_number(l, b ? b->size : -1);
  add_word(l, " bytes, code near ");
  add_number(l, b ? (int64_t)b->by : 0);
}

static _Noreturn void broken(const char *what, const Block *b, int64_t n) {
  Line l = {.n = 0};
  add_word(&l, "huz-debug: ");
  add_word(&l, what);
  add_word(&l, ": ");
  add_block(&l, b);
  add_word(&l, ", given size ");
  add_number(&l, n);
  add_word(&l, "\n");
  huz_rt_flush();
  write_all(2, l.s, l.n);
  sys_exit(134);
}

static void link_in(Block *b, Block *head) {
  b->next = head;
  b->prev = head->prev;
  head->prev->next = b;
  head->prev = b;
}

static void link_out(Block *b) {
  b->prev->next = b->next;
  b->next->prev = b->prev;
}

static void check_dead(const Block *b) {
  const uint8_t *p = (const uint8_t *)(b + 1);
  for (int64_t i = 0; i < b->size; i++)
    if (p[i] != 0xdb) broken("write to freed memory", b, i);
}

void *huz_alloc(int64_t n) {
  if (n < 0) huz_trap(TRAP_NEGLEN, 0);
  if (!n) return (void *)HUZ_EMPTY;
  Block *b = n < 1ll << 40 ? debug_new(sizeof *b + (size_t)n + 8) : NULL;
  if (!b) huz_trap(TRAP_MEMORY, 0);
  *b = (Block){.size = n, .serial = ++serial, .state = LIVE, .by = __builtin_return_address(0)};
  link_in(b, &live);
  memset(b + 1, 0xa5, (size_t)n);
  memcpy((char *)(b + 1) + n, &GUARD, 8);
  return b + 1;
}

void *huz_zalloc(int64_t n) { return memset(huz_alloc(n), 0, (size_t)n); }

void huz_free(void *p, int64_t n) {
  if (!n) return;
  Block *b = (Block *)p - 1;
  if (b->state == DEAD) broken("freed twice", b, n);
  if (b->state != LIVE) broken("free of something that is no block", NULL, n);
  if (b->size != n) broken("freed with another size", b, n);
  if (memcmp((char *)p + n, &GUARD, 8)) broken("write behind the end", b, n);
  b->state = DEAD;
  memset(p, 0xdb, (size_t)n);
  link_out(b);
  link_in(b, &dead);
  for (dead_bytes += n; dead_bytes > 64 << 20;) {
    Block *old = dead.next;
    check_dead(old);
    dead_bytes -= old->size;
    link_out(old);
    debug_free(old);
  }
}

int huz_rt_leaks(void) {
  for (Block *b = dead.next; b != &dead; b = b->next) check_dead(b);
  int64_t n = 0, bytes = 0;
  for (Block *b = live.next; b != &live; b = b->next) {
    if (memcmp((char *)(b + 1) + b->size, &GUARD, 8)) broken("write behind the end", b, b->size);
    bytes += b->size;
    if (n++ >= 5) continue;
    Line l = {.n = 0};
    add_word(&l, "huz-debug: never freed: ");
    add_block(&l, b);
    add_word(&l, "\n");
    write_all(2, l.s, l.n);
  }
  if (n) {
    Line l = {.n = 0};
    add_word(&l, "huz-debug: ");
    add_number(&l, n);
    add_word(&l, " blocks (");
    add_number(&l, bytes);
    add_word(&l, " bytes) were never freed\n");
    write_all(2, l.s, l.n);
  }
  return n ? 99 : 0;
}
#else
// Blocks of up to 512 bytes: one free list per 16-byte class. Compiled code pops and pushes them itself.
// Up to 64 KB: four classes for each doubling. Both are refilled one block at a time from a bump
// region, so that fresh neighbours sit next to each other.
//
// A bigger block gets an address range of its own, at least four times as long as the block. Addresses
// without memory cost nothing, so a growing list stays where it is and its elements are not copied.
// Freed ranges are kept together with their memory, since a fresh page costs three times as much as
// filling an old one with zeros.
#define MEDIUM_MAX (64 << 10)
#define KEEP (256ll << 20)   // freed big blocks hold no more memory than this
#define HEAD 64              // bytes in front of a big block

typedef struct Big {
  struct Big *next;
  int64_t room, used;
} Big; // everything behind `used` bytes is zero

// If two lists lie at the same distance from the start of a page, a[i] and b[i] have the same last 12 bits in their
// addresses. Processors compare those first: reading a[i + 1] waits for the write to b[i], and both want the same
// places in the cache. So every block starts elsewhere in its first page.
#define SHIFT_STEP (41 * 64) // measured on Intel and AMD: jacobi 1.15 and unionfind 1.6 times faster than without
static int shifts;

static inline char *big_start(const Big *b) { return (char *)((uintptr_t)b & ~(uintptr_t)4095); }

static inline size_t big_range(const Big *b) { return (size_t)((char *)b + HEAD + b->room - big_start(b)); }

static size_t chunk_size = 1 << 20;
static void *free_medium[28];
static Big *free_big[4]; // ranges of 1 MB, 64 MB, 4 GB and 256 GB (or more)
static int64_t kept;

static inline int medium_class(int64_t n) {
  int k = 61 - __builtin_clzll((uint64_t)n - 1);
  return (k - 7) * 4 + (int)((n - 1) >> k & 3);
}

static inline int64_t medium_size(int c) { return (int64_t)(5 + c % 4) << (7 + c / 4); }

static void *big_alloc(int64_t n, bool zero) {
  int c = n <= 256 << 10 ? 0 : n <= 16 << 20 ? 1 : n <= 1 << 30 ? 2 : 3;
  Big **best = NULL, *b;
  int look = 8;
  for (Big **at = &free_big[c]; *at && look--;
       at = &(*at)->next) { // the smallest with enough memory, or else the largest
    int64_t u = (*at)->used, v = best ? (*best)->used : -1;
    if (v < n ? u > v : u >= n && u < v) best = at;
  }
  if (best && (*best)->room >= n) {
    b = *best;
    *best = b->next;
    kept -= b->used;
    if (n > b->used && !sys_commit(b, (size_t)(HEAD + n))) huz_trap(TRAP_MEMORY, 0);
    if (zero) memset((char *)b + HEAD, 0, (size_t)(n < b->used ? n : b->used));
    return (char *)b + HEAD;
  }
  const int64_t shift = shifts++ * SHIFT_STEP & 4095;
  const int64_t exact = n < 1ll << 46 ? (n + HEAD + shift + 16383) & ~16383ll : 1ll << 62;
  for (int64_t range = 1ll << (20 + 6 * c);; range = exact) {
    if (range < exact) range = exact;
    char *start = sys_pages((size_t)range);
    if (start) {
      b = (Big *)(void *)(start + shift);
      if (!sys_commit(b, (size_t)(HEAD + n))) huz_trap(TRAP_MEMORY, 0);
      b->room = range - HEAD - shift;
      b->used = 0;
      return (char *)b + HEAD;
    }
    if (range == exact) huz_trap(TRAP_MEMORY, 0);
  }
}

static void big_free(void *p, int64_t n) {
  Big *b = (Big *)((char *)p - HEAD);
  if (b->used < n) b->used = n;
  if (kept + b->used > KEEP) { // better the old ones than this one, which may be needed again soon
    for (int c = 0; c < 4; c++)
      for (Big *x; (x = free_big[c]);) {
        free_big[c] = x->next;
        sys_unpages(big_start(x), big_range(x));
      }
    kept = 0;
    if (b->used > KEEP) {
      sys_unpages(big_start(b), big_range(b));
      return;
    }
  }
  int c = (43 - __builtin_clzll(big_range(b))) / 6;
  if (c > 3) c = 3;
  b->next = free_big[c];
  free_big[c] = b;
  kept += b->used;
}

static __attribute__((noinline)) void *fresh(size_t bytes) {
  if (UNLIKELY((size_t)(huz_ctx.bump_end - huz_ctx.bump) < bytes + 48)) {
    char *p = sys_pages(chunk_size);
    if (!p || !sys_commit(p, chunk_size)) huz_trap(TRAP_MEMORY, 0);
    huz_ctx.bump = p;
    huz_ctx.bump_end = p + chunk_size;
    if (chunk_size < (64u << 20)) chunk_size *= 2;
  }
  // Short texts are written and read eight bytes at a time, at any place. That is slow across the border of a
  // cache line (64 bytes), so their blocks do not lie across one. The space in between is not lost.
  if (bytes == 32 || bytes == 64)
    for (size_t gap; (gap = (uintptr_t)huz_ctx.bump & (bytes - 1));) {
      gap &= -gap;
      *(void **)huz_ctx.bump = huz_ctx.free_small[gap / 16];
      huz_ctx.free_small[gap / 16] = huz_ctx.bump;
      huz_ctx.bump += gap;
    }
  void *p = huz_ctx.bump;
  huz_ctx.bump += bytes;
  return p;
}

void *huz_alloc(int64_t n) {
  if (LIKELY((uint64_t)n <= HUZ_SMALL_MAX)) {
    size_t k = ((size_t)n + 15) / 16;
    void *p = huz_ctx.free_small[k];
    if (LIKELY(p != NULL)) {
      huz_ctx.free_small[k] = *(void **)p;
      return p;
    }
    return k ? fresh(k * 16) : (void *)HUZ_EMPTY;
  }
  if (n < 0) huz_trap(TRAP_NEGLEN, 0);
  if (n > MEDIUM_MAX) return big_alloc(n, false);
  int c = medium_class(n);
  void *p = free_medium[c];
  if (LIKELY(p != NULL)) {
    free_medium[c] = *(void **)p;
    return p;
  }
  return fresh((size_t)medium_size(c));
}

void *huz_zalloc(int64_t n) {
  if ((uint64_t)n <= HUZ_SMALL_MAX) {
    void *p = huz_alloc(n);
    memset(p, 0, ((size_t)n + 15) & ~(size_t)15);
    return p;
  }
  if (n > MEDIUM_MAX) return big_alloc(n, true);
  return memset(huz_alloc(n), 0, (size_t)n);
}

void huz_free(void *p, int64_t n) {
  if (LIKELY((uint64_t)n <= HUZ_SMALL_MAX)) {
    size_t k = ((size_t)n + 15) / 16;
    if (UNLIKELY(!k)) return;
    *(void **)p = huz_ctx.free_small[k];
    huz_ctx.free_small[k] = p;
    return;
  }
  if (n > MEDIUM_MAX) {
    big_free(p, n);
    return;
  }
  int c = medium_class(n);
  *(void **)p = free_medium[c];
  free_medium[c] = p;
}
#endif
HuzPN huz_reserve(void *p, int64_t cap, int64_t len, int64_t extra, int64_t elem) {
  int64_t need;
  if (extra < 0) huz_trap(TRAP_NEGLEN, 0);
  if (__builtin_add_overflow(len, extra, &need)) huz_trap(TRAP_MEMORY, 0);
  if (need <= cap) return (HuzPN){p, cap};
  int64_t nc = cap * 2, bytes;
  if (nc < need) nc = need;
  if (nc < 4 && elem <= 256) nc = 4; // the first block of a list: growing from 1 or 2 elements is hardly ever the end
  if (__builtin_mul_overflow(nc, elem, &bytes)) huz_trap(TRAP_MEMORY, 0);
#ifndef HUZ_RT_DEBUG
  const int64_t old = cap * elem;
  if (old > MEDIUM_MAX && need * elem <= ((Big *)((char *)p - HEAD))->room) { // stays where it is
    const int64_t room = ((Big *)((char *)p - HEAD))->room;
    bytes =
        old + (old >> 3) + MEDIUM_MAX; // in small steps: they are free, and memory that is not needed is not touched
    if (bytes < need * elem) bytes = need * elem;
    bytes = ((bytes + HEAD + 16383) & ~16383ll) - HEAD;
    if (bytes > room) bytes = room;
    // Only what is new: Windows takes time for every page of the range, also for those that it has given before.
    if (!sys_commit((char *)p + old, (size_t)(bytes - old))) huz_trap(TRAP_MEMORY, 0);
    return (HuzPN){p, bytes / elem};
  }
  if (bytes > MEDIUM_MAX)
    bytes = bytes < 1ll << 46 ? ((bytes + HEAD + 16383) & ~16383ll) - HEAD : bytes;
  else if (bytes > HUZ_SMALL_MAX)
    bytes = medium_size(medium_class(bytes));
#endif
  if (bytes < 64) bytes = 64;
  if (bytes <= HUZ_SMALL_MAX) bytes = (bytes + 15) & ~15ll;
  nc = bytes / elem;
  void *q = huz_alloc(nc * elem);
  memcpy(q, p, (size_t)(len * elem));
  if (cap) huz_free(p, cap * elem); // cap 0 means static or borrowed data: copy, never free
  return (HuzPN){q, nc};
}

HuzPN huz_grow(void *p, int64_t cap, int64_t len, int64_t elem) { return huz_reserve(p, cap, len, 1, elem); }

HuzPN huz_append(void *p, int64_t cap, int64_t len, const void *s, int64_t n) {
  if (cap - len < n) {
    HuzPN g = huz_reserve(p, cap, len, n, 1);
    p = g.p, cap = g.n;
  }
  memcpy((char *)p + len, s, (size_t)n);
  return (HuzPN){p, cap};
}

void *huz_items(int64_t n, int64_t size) {
  int64_t bytes;
  if (n < 0 || __builtin_mul_overflow(n, size, &bytes)) huz_trap(TRAP_MEMORY, 0);
  return huz_alloc(bytes);
}

void *huz_dup(const void *p, int64_t n) { return memcpy(huz_alloc(n), p, (size_t)n); }

void huz_copy(void *d, const void *s, int64_t n) { memcpy(d, s, (size_t)n); }

void huz_move(void *d, const void *s, int64_t n) { memmove(d, s, (size_t)n); }

void huz_fill(void *d, int64_t v, int64_t n) { memset(d, (int)v, (size_t)n); }

// ---------------------------------------------------------------- text
int64_t huz_str_eq(const char *a, int64_t n, const char *b, int64_t m) { return n == m && same(a, b, n); }

int64_t huz_str_cmp(const char *a, int64_t n, const char *b, int64_t m) {
  int c = memcmp(a, b, (size_t)(n < m ? n : m));
  if (c) return c < 0 ? -1 : 1;
  return n == m ? 0 : n < m ? -1 : 1;
}

static inline uint64_t fold(uint64_t a, uint64_t b) {
  __uint128_t r = (__uint128_t)a * b;
  return (uint64_t)r ^ (uint64_t)(r >> 64);
}

#define K1 0x9e3779b97f4a7c15ull
#define K2 0xd6e8feb86659fd93ull

// Compiled code hashes text of up to 16 bytes itself, from the same two words (glue.c, short_text).
HuzII huz_words(const char *p, int64_t n) {
  char w[16] = {0};
  memcpy(w, p, (size_t)n);
  return (HuzII){(int64_t)rd8(w), (int64_t)rd8(w + 8)};
}

int64_t huz_str_hash(const char *p, int64_t n) {
  if (LIKELY(n <= 16)) { // words_hash in glue.c does the same
    HuzII w = huz_words(p, n);
    return (int64_t)fold((uint64_t)w.a ^ K2, (uint64_t)w.b ^ (uint64_t)n ^ K1);
  }
  uint64_t h = (uint64_t)n ^ K1;
  if (n > 64) { // four lanes, because a multiplication takes longer than it blocks the next one
    uint64_t a = K1, b = K2, c = h, d = ~h;
    for (; n > 64; p += 64, n -= 64) {
      a = fold(rd8(p) ^ K2, rd8(p + 8) ^ a);
      b = fold(rd8(p + 16) ^ K1, rd8(p + 24) ^ b);
      c = fold(rd8(p + 32) ^ K2, rd8(p + 40) ^ c);
      d = fold(rd8(p + 48) ^ K1, rd8(p + 56) ^ d);
    }
    h ^= fold(a ^ K1, b) ^ fold(c ^ K2, d ^ K1);
  }
  for (; n > 16; p += 16, n -= 16) h = fold(rd8(p) ^ K2, rd8(p + 8) ^ h);
  return (int64_t)fold(rd8(p + n - 16) ^ K2, rd8(p + n - 8) ^ h);
}

// Bit i is set if p[i] == c, for the first 64 bytes of a text that goes on for n bytes.
int64_t huz_byte_mask(const char *p, int64_t n, int64_t c) {
  char tail[64];
  if (UNLIKELY(n < 64)) {
    if (n <= 0) return 0;
    memcpy(tail, p, (size_t)n);
    p = tail;
  }
  uint64_t m = equal64((const uint8_t *)p, (uint8_t)c);
  return (int64_t)(n < 64 ? m & ((1ull << n) - 1) : m);
}

static inline int64_t same_bytes(const char *a, const char *b, int64_t n) { // before the first difference
  int64_t i = 0;
  for (; i + 8 <= n; i += 8) {
    uint64_t d = rd8(a + i) ^ rd8(b + i);
    if (d) return i + (__builtin_ctzll(d) >> 3);
  }
  while (i < n && a[i] == b[i]) i++;
  return i;
}

// Knuth, Morris and Pratt: never looks at a byte of a twice. The memory comes straight from the system, because
// compiled code relies on this function to leave huz's own memory lists alone.
static int64_t find_steady(const char *a, int64_t n, const char *b, int64_t m) {
  const size_t size = (size_t)m * sizeof(int64_t);
  int64_t *back = sys_pages(size), at = -1; // how much of b still fits after a difference
  if (!back || !sys_commit(back, size)) huz_trap(TRAP_MEMORY, 0);
  back[0] = 0;
  for (int64_t i = 1, k = 0; i < m; i++) {
    while (k && b[i] != b[k]) k = back[k - 1];
    back[i] = k += b[i] == b[k];
  }
  for (int64_t i = 0, k = 0; i < n; i++) {
    while (k && a[i] != b[k]) k = back[k - 1];
    k += a[i] == b[k];
    if (k == m) {
      at = i - m + 1;
      break;
    }
  }
  sys_unpages(back, size);
  return at;
}

// Looks for the first and the last byte of b at 16 places at once and compares the rest where both fit.
int64_t huz_str_find(const char *a, int64_t n, const char *b, int64_t m) {
  if (m == 0) return 0;
  if (m > n) return -1;
  const uint8x16_t first = vdupq_n_u8((uint8_t)b[0]), last = vdupq_n_u8((uint8_t)b[m - 1]);
  const uint8_t *p = (const uint8_t *)a, *q = p + m - 1;
  int64_t end = n - m, i = 0, vain = 4096; // compared in vain
  for (; i + 15 <= end; i += 16) {
    uint8x16_t e = vandq_u8(vceqq_u8(vld1q_u8(p + i), first), vceqq_u8(vld1q_u8(q + i), last));
    uint64_t w = nibbles(e); // 4 bits for each place
    for (; w; w &= ~(15ull << (__builtin_ctzll(w) & 60))) {
      int64_t at = i + (__builtin_ctzll(w) >> 2), k = same_bytes(a + at, b, m);
      if (k == m) return at;
      vain -= k;
    }
    if (UNLIKELY(vain + 8 * i < 0)) {
      int64_t at = find_steady(a + i + 16, n - i - 16, b, m);
      return at < 0 ? -1 : i + 16 + at;
    }
  }
  for (; i <= end; i++)
    if (a[i] == b[0] && same_bytes(a + i, b, m) == m) return i;
  return -1;
}

// ---------------------------------------------------------------- the outside world
static HuzPN slurp(int fd, int64_t hint) {
  int64_t cap = hint > 0 ? hint + 1 : 65536, len = 0;
  char *b = huz_alloc(cap);
  for (;;) {
    if (len == cap) {
      HuzPN g = huz_reserve(b, cap, len, 1, 1);
      b = g.p;
      cap = g.n;
    }
    int64_t k = sys_read(fd, b + len, cap - len);
    if (k < 0) {
      huz_free(b, cap);
      return (HuzPN){NULL, 0};
    }
    if (k == 0) break;
    len += k;
  }
  // Callers treat the length as the capacity, so give back a block of exactly that size.
  char *e = huz_alloc(len);
  memcpy(e, b, (size_t)len);
  huz_free(b, cap);
  return (HuzPN){e, len};
}

static bool c_path(char *buf, size_t cap, const char *p, int64_t n) {
  if (n <= 0 || (size_t)n >= cap || memchr(p, 0, (size_t)n)) return false;
  memcpy(buf, p, (size_t)n);
  buf[n] = 0;
  return true;
}

HuzPN huz_read_file(const char *p, int64_t n) {
  huz_outside = 1;
  char path[4096];
  if (!c_path(path, sizeof path, p, n)) return (HuzPN){NULL, 0};
  int64_t size;
  int fd = sys_open(path, &size);
  if (fd < 0) return (HuzPN){NULL, 0};
  HuzPN r = slurp(fd, size);
  sys_close(fd);
  return r;
}

int64_t huz_write_file(const char *p, int64_t n, const char *d, int64_t m) {
  huz_outside = 1;
  char path[4096];
  if (!c_path(path, sizeof path, p, n)) return 0;
  int fd = sys_create(path);
  if (fd < 0) return 0;
  while (m > 0) {
    int64_t k = sys_write(fd, d, m);
    if (k <= 0) {
      sys_close(fd);
      return 0;
    }
    d += k;
    m -= k;
  }
  return sys_close(fd);
}

HuzPN huz_read_in(void) {
  huz_outside = 1;
  huz_rt_flush();
  return slurp(0, 0);
}

int64_t huz_arg_count(void) {
  huz_outside = 1;
  return g_argc;
}

HuzPN huz_arg(int64_t i) {
  huz_outside = 1;
  if (i < 0 || i >= g_argc) return (HuzPN){NULL, 0};
  return (HuzPN){g_argv[i], (int64_t)strlen(g_argv[i])};
}

int64_t huz_clock_ns(void) {
  huz_outside = 1;
  return sys_clock();
}

void huz_exit(int64_t code) {
  flush_all();
  sys_exit((int)code);
}

// ---------------------------------------------------------------- sorting
#define SHORT 20 // lists up to this length
#define DIGIT 11 // bits per round, at most
#define EXTRA 4  // bits beyond those that would do if the keys were spread evenly

// Whole numbers. Every key is looked at once to see what there is to do. A list that consists of a few
// sorted stretches is merged. Otherwise the keys are distributed by their leading bits only: by so many
// of those that differ at all that few keys stay equal. Neighbours that are still in the wrong order are
// put right afterwards, stretch by stretch.
// A few keys: the place of each is the number of keys that come before it. No branch depends on the keys.
static void sort_few(uint64_t *p, int64_t n) {
  uint64_t q[SHORT], place[SHORT];
  int64_t s = 1;
  while (s < n && p[s - 1] <= p[s]) s++;
  if (s >= n) return;
  for (int64_t i = 0; i < n; i++) {
    uint64_t v = q[i] = p[i], before = 0;
    for (int64_t j = 0; j < i; j++) {
      uint64_t c = q[j] <= v;
      before += c;
      place[j] += 1 - c;
    }
    place[i] = before;
  }
  for (int64_t i = 0; i < n; i++) p[place[i]] = q[i];
}

// The sorted stretches p[0..h] and p[h..n] become one. t has room for h keys.
static void merge_two(uint64_t *p, int64_t h, int64_t n, uint64_t *t) {
  int64_t i = 0, j = h, k = 0;
  if (p[h - 1] <= p[h]) return;
  memcpy(t, p, (size_t)h * 8);
  while (i < h && j < n) {
    uint64_t a = t[i], b = p[j];
    bool r = b < a;
    p[k++] = r ? b : a;
    j += r;
    i += !r;
  }
  memcpy(p + k, t + i, (size_t)(h - i) * 8);
}

static void merge_stretches(uint64_t *p, int64_t n, uint64_t *t) { // at most 8 of them
  int64_t from[9] = {0}, k = 0;
  for (int64_t i = 1; i < n; i++)
    if (p[i - 1] > p[i]) from[++k] = i;
  for (from[++k] = n; k > 1;) { // neighbours in pairs
    int64_t m = 0;
    for (int64_t i = 0; i < k; i += 2) {
      if (i + 1 < k) merge_two(p + from[i], from[i + 1] - from[i], from[i + 2] - from[i], t);
      from[m++] = from[i];
    }
    from[k = m] = n;
  }
}

static void sort_keys(uint64_t *p, int64_t n, uint64_t *t) { // t: room for n keys
  if (n <= SHORT) {
    sort_few(p, n);
    return;
  }
  uint64_t any = p[0], all = p[0], down = 0;
  for (int64_t i = 1; i < n; i++) {
    any |= p[i];
    all &= p[i];
    down += p[i - 1] > p[i];
  }
  if (!down) return;
  if (down < 8) {
    merge_stretches(p, n, t);
    return;
  }
  if (n >> 31) {
    sort_keys(p, n / 2, t);
    sort_keys(p + n / 2, n - n / 2, t);
    merge_two(p, n / 2, n, t);
    return;
  }
  // The rounds: windows of w bits, from the top down. Bits that are the same in all keys are left out.
  uint64_t differ = any ^ all;
  int want = 64 - __builtin_clzll((uint64_t)n) + EXTRA, w = (want + 1) / 2, rounds = 0, at[8];
  if (w > DIGIT) w = DIGIT;
  for (int have = 0; differ && have < want && rounds < 8;) {
    int top = 64 - __builtin_clzll(differ), low = top > w ? top - w : 0;
    have += __builtin_popcountll(differ >> low);
    differ &= (1ull << low) - 1;
    at[rounds++] = low;
  }
  uint32_t count[2][1 << DIGIT], mask = (1u << w) - 1;
  uint64_t *from = p, *into = t;
  for (int r = rounds; r > 0; r -= 2) {
    int a = at[r - 1], b = r > 1 ? at[r - 2] : 0;
    memset(count[0], 0, (size_t)4 << w);
    if (r > 1) memset(count[1], 0, (size_t)4 << w);
    if (r > 1)
      for (int64_t i = 0; i < n; i++) {
        uint64_t v = from[i];
        count[0][v >> a & mask]++;
        count[1][v >> b & mask]++;
      }
    else
      for (int64_t i = 0; i < n; i++) count[0][from[i] >> a & mask]++;
    if (r == rounds && r <= 2 && n > 64) { // nearly all keys begin alike? then the others are taken out first
      uint64_t m = p[n / 2] >> at[0];
      if (count[r - 1][m & mask] > n - n / 8 && at[0]) {
        int64_t k = 0, o = 0, less = 0;
        for (int64_t i = 0; i < n; i++) {
          uint64_t v = p[i];
          if (LIKELY(v >> at[0] == m))
            p[k++] = v;
          else {
            t[o++] = v;
            less += v >> at[0] < m;
          }
        }
        memmove(p + less, p, (size_t)k * 8);
        for (int64_t i = 0, x = 0, y = less + k; i < o; i++) p[t[i] >> at[0] < m ? x++ : y++] = t[i];
        sort_keys(p, less, t);
        sort_keys(p + less, k, t);
        sort_keys(p + less + k, o - less, t);
        return;
      }
    }
    for (int z = 0; z < 2 && z < r; z++) {
      uint32_t *c = count[z], sum = 0;
      for (uint32_t v = 0; v <= mask; v++) {
        uint32_t k = c[v];
        c[v] = sum;
        sum += k;
      }
      int sh = z ? b : a;
      for (int64_t i = 0; i < n; i++) {
        uint64_t v = from[i];
        into[c[v >> sh & mask]++] = v;
      }
      uint64_t *x = from;
      from = into;
      into = x;
    }
  }
  if (from != p) memcpy(p, from, (size_t)n * 8);
  if (!differ) return;
  const int low = at[rounds - 1];
  for (int64_t i = 1; i < n; i++) { // what the leading bits did not decide
    if (LIKELY(p[i - 1] <= p[i])) continue;
    uint64_t same = p[i] >> low;
    int64_t a = i - 1, b = i + 1;
    while (a > 0 && p[a - 1] >> low == same) a--;
    while (b < n && p[b] >> low == same) b++;
    sort_keys(p + a, b - a, t);
    i = b;
  }
}

void huz_sort_u64(uint64_t *p, int64_t n) {
  if (n < 2) return;
  if (n <= SHORT) {
    sort_few(p, n);
    return;
  }
  uint64_t *t = huz_alloc(n * 8);
  sort_keys(p, n, t);
  huz_free(t, n * 8);
}

void huz_sort_i64(int64_t *p, int64_t n) {
  uint64_t *u = (uint64_t *)p;
  for (int64_t i = 0; i < n; i++) u[i] ^= 1ull << 63;
  huz_sort_u64(u, n);
  for (int64_t i = 0; i < n; i++) u[i] ^= 1ull << 63;
}

// -inf < ... < -0.0 < 0.0 < ... < inf < nan. The sign of a NaN does not count, because processors do not agree on it:
// 0.0 / 0.0 has none on arm64 and one on x86-64.
void huz_sort_f64(double *p, int64_t n) {
  uint64_t *u = (uint64_t *)p;
  for (int64_t i = 0; i < n; i++) {
    uint64_t x = u[i] << 1 > 0x7ffull << 53 ? 0x7ff8ull << 48 : u[i];
    u[i] = x ^ ((uint64_t)((int64_t)x >> 63) | 1ull << 63);
  }
  huz_sort_u64(u, n);
  for (int64_t i = 0; i < n; i++) u[i] ^= ((u[i] >> 63) - 1) | 1ull << 63;
}

static inline uint64_t narrow_key(uint64_t v, int64_t bytes, int64_t kind, bool back) {
  const uint64_t sign = 1ull << (8 * bytes - 1);
  if (kind == 0) return v;
  if (kind == 1) return v ^ sign;
  if (!back && (v & (sign - 1)) > 0x7f800000) v = 0x7fc00000;   // any NaN
  return v ^ (((v & sign) != 0) != back ? 2 * sign - 1 : sign); // a negative float: all bits turn round
}

static inline __attribute__((always_inline)) void sort_narrow(void *list, int64_t n, int64_t bytes, int64_t kind,
                                                              uint64_t *k) {
  uint8_t *p = list;
  for (int64_t i = 0; i < n; i++) {
    uint32_t v = 0;
    memcpy(&v, p + i * bytes, (size_t)bytes);
    k[i] = narrow_key(v, bytes, kind, false);
  }
  huz_sort_u64(k, n);
  for (int64_t i = 0; i < n; i++) {
    uint32_t v = (uint32_t)narrow_key(k[i], bytes, kind, true);
    memcpy(p + i * bytes, &v, (size_t)bytes);
  }
}

void huz_sort_narrow(void *p, int64_t n,
                     int64_t how) { // how: bytes * 4 + 0 for unsigned, 1 for signed numbers, 2 for f32
  uint64_t few[64], *k = n <= 64 ? few : huz_alloc(n * 8);
  switch (how) {
  case 4: sort_narrow(p, n, 1, 0, k); break;
  case 5: sort_narrow(p, n, 1, 1, k); break;
  case 8: sort_narrow(p, n, 2, 0, k); break;
  case 9: sort_narrow(p, n, 2, 1, k); break;
  case 16: sort_narrow(p, n, 4, 0, k); break;
  case 17: sort_narrow(p, n, 4, 1, k); break;
  default: sort_narrow(p, n, 4, 2, k);
  }
  if (k != few) huz_free(k, n * 8);
}

// Texts: 8 bytes of each as a key, sorted together with the place of the text. Only where keys are
// equal the next 8 bytes are looked at. The texts themselves stay where they are.
typedef struct {
  char *p;
  int64_t n, cap;
} Str;

typedef struct {
  uint64_t key;
  int64_t at;
} Item;

static inline uint64_t key_at(const Str *s,
                              int64_t d) { // the bytes from d on, the first one on top, zeros behind the end
  int64_t n = s->n - d;
  const char *p = s->p + d;
  if (n >= 8) return __builtin_bswap64(rd8(p));
  if (n <= 0) return 0;
  if (n >= 4)
    return (uint64_t)__builtin_bswap32(rd4(p)) << 32 | (uint64_t)__builtin_bswap32(rd4(p + n - 4)) << (8 * (8 - n));
  return (uint64_t)(uint8_t)p[0] << 56 | (uint64_t)(uint8_t)p[n / 2] << (56 - n / 2 * 8) |
         (uint64_t)(uint8_t)p[n - 1] << (64 - n * 8);
}

static void merge_items(Item *p, int64_t n, Item *t) { // stable
  if (n <= 12) {
    for (int64_t i = 1; i < n; i++) {
      Item v = p[i];
      int64_t j = i;
      while (j > 0 && p[j - 1].key > v.key) {
        p[j] = p[j - 1];
        j--;
      }
      p[j] = v;
    }
    return;
  }
  int64_t h = n / 2, i = 0, j = h, k = 0;
  merge_items(p, h, t);
  merge_items(p + h, n - h, t);
  if (p[h - 1].key <= p[h].key) return;
  memcpy(t, p, (size_t)h * sizeof *p);
  while (i < h && j < n) {
    bool r = p[j].key < t[i].key;
    p[k++] = *(r ? &p[j] : &t[i]);
    j += r;
    i += !r;
  }
  memcpy(p + k, t + i, (size_t)(h - i) * sizeof *p);
}

static void sort_items(Item *p, int64_t n, Item *t) {
  uint64_t differ = 0;
  bool sorted = true;
  for (int64_t i = 1; i < n; i++) {
    differ |= p[i].key ^ p[0].key;
    sorted &= p[i - 1].key <= p[i].key;
  }
  if (sorted) return;
  if (n < 1024 || n > 0xffffffffll) {
    merge_items(p, n, t);
    return;
  }
  Item *src = p, *dst = t;
  for (int sh = 0; sh < 64; sh += 8) {
    if (!(differ >> sh & 255)) continue;
    uint32_t to[256] = {0}, at = 0;
    for (int64_t i = 0; i < n; i++) to[src[i].key >> sh & 255]++;
    for (int v = 0; v < 256; v++) {
      uint32_t c = to[v];
      to[v] = at;
      at += c;
    }
    for (int64_t i = 0; i < n; i++) dst[to[src[i].key >> sh & 255]++] = src[i];
    Item *x = src;
    src = dst;
    dst = x;
  }
  if (src != p) memcpy(p, src, (size_t)n * sizeof *p);
}

// All texts of p begin with the same d bytes.
static void sort_from(const Str *s, Item *p, int64_t n, int64_t d, Item *t) {
  while (n > 1) {
    int64_t same = INT64_MAX; // how much more they have in common
    const Str *f = &s[p[0].at];
    for (int64_t i = 1; i < n && same > 0; i++) {
      const Str *g = &s[p[i].at];
      int64_t m = (f->n < g->n ? f->n : g->n) - d;
      same = same_bytes(f->p + d, g->p + d, m < same ? m : same);
    }
    d += same;
    for (int64_t i = 0; i < n; i++) p[i].key = key_at(&s[p[i].at], d);
    sort_items(p, n, t);
    int64_t from = 0, long_from = 0, long_n = 0;
    for (int64_t i = 1; i <= n; i++) {
      if (i < n && p[i].key == p[from].key) continue;
      if (i - from > 1) { // equal keys: first the texts that end here, by length
        int64_t k = from;
        for (int64_t len = d; len <= d + 8 && k < i; len++)
          for (int64_t j = k; j < i; j++)
            if (s[p[j].at].n <= len) {
              Item x = p[j];
              p[j] = p[k];
              p[k++] = x;
            }
        if (i - k > 1) {
          if (i - k > long_n) { // the longest run last, without a call
            if (long_n) sort_from(s, p + long_from, long_n, d + 8, t);
            long_from = k, long_n = i - k;
          } else
            sort_from(s, p + k, i - k, d + 8, t);
        }
      }
      from = i;
    }
    p += long_from, n = long_n, d += 8;
  }
}

void huz_sort_str(void *list, int64_t n) {
  Str *s = list;
  if (n < 2) return;
  int64_t bytes = n * (int64_t)sizeof(Item);
  Item *p = huz_alloc(2 * bytes);
  for (int64_t i = 0; i < n; i++) p[i] = (Item){0, i};
  sort_from(s, p, n, 0, p + n);
  Str *t = (Str *)huz_alloc(n * (int64_t)sizeof *t);
  for (int64_t i = 0; i < n; i++) t[i] = s[p[i].at];
  memcpy(s, t, (size_t)n * sizeof *t);
  huz_free(t, n * (int64_t)sizeof *t);
  huz_free(p, 2 * bytes);
}

#ifdef HUZ_MORE
#include "rt_proc.h"
#endif
#ifdef HUZ_CFUNS
#include "rt_extern.h"
#endif

// ---------------------------------------------------------------- start
void huz_rt_init(int argc, char **argv, const char *files) {
  g_argc = argc;
  g_argv = argv;
  huz_ctx.files = files;
  sys_on_fault(on_fault);
}

#ifdef HUZ_LLVM_MAIN // programs built with -O link this file and provide huz_main and huz_files
extern void huz_main(void);
extern const char huz_files[];

int main(int argc, char **argv) {
  huz_rt_init(argc - 1, argv + 1, huz_files);
#ifdef HUZ_CFUNS
  const char *list = huz_files; // they end with an empty name, and the list follows
  while (*list) list += strlen(list) + 1;
  huz_find_cfuns(list + 1);
#endif
  huz_main();
  flush_all();
#ifdef HUZ_RT_DEBUG
  return huz_rt_leaks();
#endif
  return 0;
}
#endif
