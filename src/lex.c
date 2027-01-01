// lex.c - arenas, names, errors and the lexer.
#include "front.h"
#include "simd.h"
#include <stdarg.h>

// ---------------------------------------------------------------- arenas
void *arena_more(Arena *a, size_t n) {
  size_t size = a->next ? a->next : 1 << 16;
  while (size < n) size *= 2;
  a->next = size < (1u << 24) ? size * 2 : size;
  char *b = os_pages(size);
  a->base = b; // older blocks stay valid until the process ends
  a->p = b + n;
  a->end = b + size;
  return b;
}

void arena_reset(Arena *a) { a->p = a->base; }

// ---------------------------------------------------------------- names
// One table for all threads: open addressing, slots claimed with compare-and-swap. It can grow until the other threads
// start, because the main file, whose size it gets first, may use many others.
static _Atomic(Sym *) *tab;
static size_t tab_mask;
static bool tab_shared;
_Atomic u32 g_nsyms = 1;

static void syms_room(size_t source_bytes) {
  size_t cap = 1 << 12;
  while (cap < source_bytes / 4) cap *= 2;
  if (tab && cap <= tab_mask + 1) return;
  _Atomic(Sym *) *old = tab;
  const size_t n = tab ? tab_mask + 1 : 0;
  tab = os_pages(cap * sizeof *tab);
  tab_mask = cap - 1;
  for (size_t k = 0; k < n; k++) {
    Sym *y = old[k];
    if (!y) continue;
    size_t i = y->hash & tab_mask;
    while (tab[i]) i = (i + 1) & tab_mask;
    tab[i] = y;
  }
}

void syms_init(size_t source_bytes) { syms_room(source_bytes); }

void syms_share(size_t source_bytes) {
  syms_room(source_bytes);
  tab_shared = true;
}

static inline u32 hash16(uint8x16_t v, u32 len) {
  uint64x2_t w = vreinterpretq_u64_u8(v);
  u64 a = vgetq_lane_u64(w, 0) ^ 0x9e3779b97f4a7c15ull, b = vgetq_lane_u64(w, 1) ^ (0xd6e8feb86659fd93ull + len);
  __uint128_t r = (__uint128_t)a * b;
  u64 h = (u64)r ^ (u64)(r >> 64);
  return (u32)(h ^ h >> 32);
}

static const u8 MASK[32] = {255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255};

u32 sym_hash(const char *s, u32 len) {
  u32 h = 0;
  while (len > 16) {
    h = h * 0x9e3779b1u ^ hash16(vld1q_u8((const u8 *)s), 16);
    s += 16;
    len -= 16;
  }
  return h * 0x9e3779b1u ^ hash16(vandq_u8(vld1q_u8((const u8 *)s), vld1q_u8(MASK + 16 - len)), len);
}

Sym *sym_intern(Arena *a, const char *s, u32 len, u32 hash) {
  size_t i = hash & tab_mask;
  Sym *mine = NULL;
  for (;;) {
    Sym *y = atomic_load_explicit(&tab[i], memory_order_acquire);
    if (!y) {
      if (!mine) {
        mine = arena_alloc(a, sizeof *mine);
        memset(mine, 0, sizeof *mine);
        mine->s = s;
        mine->len = len;
        mine->hash = hash;
        mine->id = atomic_fetch_add_explicit(&g_nsyms, 1, memory_order_relaxed);
      }
      if (mine->id > tab_mask / 2) {
        if (tab_shared) {
          fputs("huz: too many different names\n", stderr);
          exit(1);
        }
        syms_room((tab_mask + 1) * 16); // four times as large
        i = hash & tab_mask;
        continue;
      }
      if (atomic_compare_exchange_strong(&tab[i], &y, mine)) return mine;
    }
    if (y->hash == hash && y->len == len && memcmp(y->s, s, len) == 0) return y;
    i = (i + 1) & tab_mask;
  }
}

Sym *sym_c(const char *s) {
  static Arena a;
  static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
  char buf[96] = {0};
  u32 n = (u32)strlen(s);
  memcpy(buf, s, n);
  u32 h = sym_hash(buf, n);
  pthread_mutex_lock(&mu);
  Sym *y = sym_intern(&a, s, n, h);
  pthread_mutex_unlock(&mu);
  return y;
}

// ---------------------------------------------------------------- errors
void fail_at(Diags *d, Module *m, u32 line, u32 col, const char *fmt, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  if (n >= (int)sizeof buf) n = sizeof buf - 1;
  char *s = malloc((size_t)n + 1);
  memcpy(s, buf, (size_t)n + 1);
  vec_push(&d->list, ((Diag){m ? m->index : 0, line & 0x3fffff, col, s}));
  longjmp(*d->out, 1);
}

// ---------------------------------------------------------------- lexer
enum { C_BAD, C_SPACE, C_ID, C_DIGIT, C_NL, C_OP };

static const u8 CLASS[256] = {[' '] = C_SPACE,
                              ['\r'] = C_SPACE,
                              ['\n'] = C_NL,
                              ['_'] = C_ID,
                              ['a' ... 'z'] = C_ID,
                              ['A' ... 'Z'] = C_ID,
                              ['0' ... '9'] = C_DIGIT,
                              ['!'] = C_OP,
                              ['"'] = C_OP,
                              ['#'] = C_OP,
                              ['%'] = C_OP,
                              ['&'] = C_OP,
                              ['\''] = C_OP,
                              ['('] = C_OP,
                              [')'] = C_OP,
                              ['*'] = C_OP,
                              ['+'] = C_OP,
                              [','] = C_OP,
                              ['-'] = C_OP,
                              ['.'] = C_OP,
                              ['/'] = C_OP,
                              [':'] = C_OP,
                              ['<'] = C_OP,
                              ['='] = C_OP,
                              ['>'] = C_OP,
                              ['?'] = C_OP,
                              ['['] = C_OP,
                              [']'] = C_OP,
                              ['^'] = C_OP,
                              ['{'] = C_OP,
                              ['|'] = C_OP,
                              ['}'] = C_OP,
                              ['~'] = C_OP,
                              [0] = C_OP};

// Length of the identifier characters at p, looking at 16 bytes at a time.
static inline u32 ident_len(const char *p) {
  u32 n = 0;
  for (;;) {
    uint8x16_t v = vld1q_u8((const u8 *)p + n);
    uint8x16_t lower = vorrq_u8(v, vdupq_n_u8(0x20));
    uint8x16_t ok = vcltq_u8(vsubq_u8(lower, vdupq_n_u8('a')), vdupq_n_u8(26));
    ok = vorrq_u8(ok, vcltq_u8(vsubq_u8(v, vdupq_n_u8('0')), vdupq_n_u8(10)));
    ok = vorrq_u8(ok, vceqq_u8(v, vdupq_n_u8('_')));
    u64 bad = ~nibbles(ok);
    if (bad) return n + ((u32)__builtin_ctzll(bad) >> 2);
    n += 16;
  }
}

typedef struct {
  Diags *d;
  Module *m;
  const char *line_start;
  u32 line;
} Lx;

static NORETURN void lx_fail(Lx *l, const char *p, const char *msg) {
  fail_at(l->d, l->m, l->line, (u32)(p - l->line_start) + 1, "%s", msg);
}

static const char *scan_string(Lx *l, const char *p, const char *e, bool *special);

// p is just past the { of an interpolation. Returns the position of its }.
static const char *scan_braces(Lx *l, const char *p, const char *e) {
  const char *open = p - 1;
  for (int depth = 1;; p++) {
    if (p >= e || *p == '\n') lx_fail(l, open, "this { has no matching }");
    if (*p == '"') {
      bool x = false;
      p = scan_string(l, p + 1, e, &x);
    } else if (*p == '\'' && p[1] == '\\' && p[2] != '\n' && p[3] == '\'')
      p += 3;
    else if (*p == '\'' && p[1] != '\n' && p[2] == '\'')
      p += 2;
    else if (*p == '{')
      depth++;
    else if (*p == '}' && --depth == 0)
      return p;
  }
}

const char *brace_end(const char *p) {
  return scan_braces(NULL, p, (const char *)UINTPTR_MAX);
} // in a string that lex accepted

// p is just past an opening quote. Returns the position of the closing quote.
static const char *scan_string(Lx *l, const char *p, const char *e, bool *special) {
  const char *start = p;
  for (;; p++) {
    if (p >= e || *p == '\n') lx_fail(l, start - 1, "this string never ends (strings stay on one line)");
    if (*p == '"') return p;
    if (*p == '\\') {
      *special = true;
      p++;
      continue;
    }
    if (*p == '{') {
      *special = true;
      p = scan_braces(l, p + 1, e);
    }
  }
}

static const double P10[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                             1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};

static const char *number(Lx *l, Tok *t, const char *p, bool field) { // field: t.0.1 is two fields, not a fraction
  const char *s = p;
  u64 v = 0;
  if (p[0] == '0' && !field && (p[1] == 'x' || p[1] == 'o' || p[1] == 'b')) {
    int bits = p[1] == 'x' ? 4 : p[1] == 'o' ? 3 : 1;
    int digits = 0;
    for (p += 2;; p++) {
      int d;
      if (*p == '_') continue;
      if (*p >= '0' && *p <= '9')
        d = *p - '0';
      else if ((*p | 32) >= 'a' && (*p | 32) <= 'f')
        d = (*p | 32) - 'a' + 10;
      else
        break;
      if (d >> bits) lx_fail(l, p, "this digit does not belong in the number");
      if (v >> (64 - bits)) lx_fail(l, s, "this number needs more than 64 bits");
      v = v << bits | (u64)d;
      digits++;
    }
    if (!digits) lx_fail(l, s, "digits expected after 0x, 0o or 0b");
    goto integer;
  }
  bool over = false;
  for (;; p++) {
    if (*p == '_') continue;
    unsigned d = (unsigned)(*p - '0');
    if (d > 9) break;
    over |= __builtin_mul_overflow(v, 10, &v);
    over |= __builtin_add_overflow(v, d, &v);
  }
  bool frac = !field && p[0] == '.' && p[1] >= '0' && p[1] <= '9';
  bool ex = !field && (*p | 32) == 'e' &&
            ((p[1] >= '0' && p[1] <= '9') || ((p[1] == '-' || p[1] == '+') && p[2] >= '0' && p[2] <= '9'));
  if (frac || ex) {
    int e10 = 0;
    if (frac)
      for (p++;; p++) {
        if (*p == '_') continue;
        unsigned d = (unsigned)(*p - '0');
        if (d > 9) break;
        over |= __builtin_mul_overflow(v, 10, &v);
        over |= __builtin_add_overflow(v, d, &v);
        e10--;
      }
    if ((*p | 32) == 'e') {
      int sign = 1, x = 0;
      p++;
      if (*p == '-') {
        sign = -1;
        p++;
      } else if (*p == '+')
        p++;
      if (!(*p >= '0' && *p <= '9')) lx_fail(l, p, "digits expected in the exponent");
      for (; *p >= '0' && *p <= '9'; p++)
        if (x < 100000) x = x * 10 + (*p - '0');
      e10 += sign * x;
    }
    t->k = TK_FLT;
    if (!over && v < (1ull << 53) && e10 >= -22 && e10 <= 22) {
      t->f = e10 < 0 ? (double)v / P10[-e10] : (double)v * P10[e10]; // exact inputs, one rounding
    } else {
      char buf[512];
      int n = 0;
      for (const char *q = s; q < p; q++)
        if (*q != '_' && n < 510) buf[n++] = *q;
      HuzII r = huz_parse_f64(buf, n);
      memcpy(&t->f, &r.a, 8);
    }
    return p;
  }
  if (over) lx_fail(l, s, "this number needs more than 64 bits");
integer:
  if (CLASS[(u8)*p] == C_ID) lx_fail(l, p, "a number cannot run into a name");
  t->k = TK_INT;
  t->u = v;
  t->flag = v > INT64_MAX;
  return p;
}

static int hex_digit(char c) {
  return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

int escape(const char *s, u32 n, u32 *len) { // the byte that s, just past a backslash, stands for, or -1
  *len = 1;
  if (!n) return -1;
  switch (*s) {
  case 'n': return '\n';
  case 't': return '\t';
  case 'r': return '\r';
  case '0': return 0;
  case '\\':
  case '"':
  case '\'':
  case '{':
  case '}': return *s;
  case 'x':
    if (n < 3 || hex_digit(s[1]) < 0 || hex_digit(s[2]) < 0) return -1;
    *len = 3;
    return hex_digit(s[1]) << 4 | hex_digit(s[2]);
  }
  return -1;
}

// Tokens of src[pos, end). `nested` is for the inside of "{...}": no newline or indent tokens.
void lex(Toks *o, Diags *d, Arena *syms, Module *m, u32 pos, u32 end, u32 line, bool nested) {
  u32 need = (end - pos) * 2 + 16;
  if (o->cap < need) {
    free(o->p);
    o->cap = need + need / 2;
    o->p = malloc(o->cap * sizeof(Tok));
  }
  Tok *t = o->p;
  const char *p = m->src + pos, *e = m->src + end;
  const char *ls = p;
  while (ls > m->src && ls[-1] != '\n') ls--;
  Lx l = {d, m, ls, line};
  u32 file = m->index << 22;
  int stack[128], top = 0, depth = 0;
  stack[0] = 0;
  bool bol = !nested;
#define EMIT(kind) (t->k = (kind), t->flag = 0, t->col = (u16)(p - ls + 1), t->line = file | line)
  for (;;) {
    if (bol) { // measure the indentation of the next line that holds code
      const char *q = p;
      while (*q == ' ') q++;
      if (*q == '\t') {
        l.line = line;
        l.line_start = ls;
        lx_fail(&l, q, "indent with spaces, not tabs");
      }
      if (*q == '\r') q++;
      if (q < e && *q == '#') {
        q = memchr(q, '\n', (size_t)(e - q));
        if (!q) q = e;
      }
      if (q >= e) {
        p = e;
        break;
      }
      if (*q == '\n') {
        p = ls = q + 1;
        line++;
        continue;
      }
      int ind = (int)(q - p);
      p = q;
      bol = false;
      if (ind > stack[top]) {
        l.line = line;
        l.line_start = ls;
        if (top == 126) lx_fail(&l, p, "blocks are nested too deeply");
        stack[++top] = ind;
        EMIT(TK_INDENT);
        t++;
      } else {
        while (ind < stack[top]) {
          top--;
          EMIT(TK_DEDENT);
          t++;
        }
        if (ind != stack[top]) {
          l.line = line;
          l.line_start = ls;
          lx_fail(&l, p, "this indentation matches no open block");
        }
      }
    }
    while (*p == ' ' || *p == '\r') p++;
    if (p >= e) break;
    u8 c = (u8)*p;
    switch (CLASS[c]) {
    case C_ID: {
      u32 n = ident_len(p);
      u32 h = n <= 16 ? 0 * 0x9e3779b1u ^ hash16(vandq_u8(vld1q_u8((const u8 *)p), vld1q_u8(MASK + 16 - n)), n)
                      : sym_hash(p, n);
      Sym *s = sym_intern(syms, p, n, h);
      EMIT(s->kw ? s->kw : TK_ID);
      t->sym = s;
      t++;
      p += n;
      continue;
    }
    case C_DIGIT:
      EMIT(TK_INT);
      l.line = line;
      l.line_start = ls;
      p = number(&l, t, p, t > o->p && t[-1].k == TK_DOT);
      t++;
      continue;
    case C_NL:
      if (depth == 0 && !nested) {
        if (t > o->p && t[-1].k != TK_NL && t[-1].k != TK_INDENT && t[-1].k != TK_DEDENT) {
          EMIT(TK_NL);
          t++;
        }
        bol = true;
      }
      p++;
      line++;
      ls = p;
      continue;
    case C_OP: break;
    default:
      l.line = line;
      l.line_start = ls;
      lx_fail(&l, p,
              c == '\t'  ? "use spaces, not tabs"
              : c >= 128 ? "only text in quotes and comments may use non-ASCII characters"
                         : "this character means nothing here");
    }
    int k = 0, w = 1;
#define OP3(base, with_eq) (p[1] == '=' ? (w = 2, with_eq) : base)
    switch (c) {
    case '#': {
      const char *q = memchr(p, '\n', (size_t)(e - p));
      p = q ? q : e;
      continue;
    }
    case '(':
      k = TK_LP;
      depth++;
      break;
    case '[':
      k = TK_LB;
      depth++;
      break;
    case '{':
      k = TK_LC;
      depth++;
      break;
    case ')':
      k = TK_RP;
      if (depth) depth--;
      break;
    case ']':
      k = TK_RB;
      if (depth) depth--;
      break;
    case '}':
      k = TK_RC;
      if (depth) depth--;
      break;
    case ',': k = TK_COMMA; break;
    case ':': k = OP3(TK_COLON, TK_DECL); break;
    case '?': k = TK_QUEST; break;
    case '.': k = p[1] == '.' ? (p[2] == '=' ? (w = 3, TK_DOTDOTEQ) : (w = 2, TK_DOTDOT)) : TK_DOT; break;
    case '=': k = OP3(TK_ASSIGN, TK_EQ); break;
    case '!': k = OP3(TK_BANG, TK_NE); break;
    case '<': k = p[1] == '<' ? (p[2] == '=' ? (w = 3, TK_SHL_A) : (w = 2, TK_SHL)) : OP3(TK_LT, TK_LE); break;
    case '>': k = p[1] == '>' ? (p[2] == '=' ? (w = 3, TK_SHR_A) : (w = 2, TK_SHR)) : OP3(TK_GT, TK_GE); break;
#define FAMILY(plain, wrap, relax)                         \
  if (p[1] == '%')                                         \
    k = p[2] == '=' ? (w = 3, wrap##_A) : (w = 2, wrap);   \
  else if (p[1] == '~')                                    \
    k = p[2] == '=' ? (w = 3, relax##_A) : (w = 2, relax); \
  else                                                     \
    k = OP3(plain, plain##_A);                             \
  break
    case '+': FAMILY(TK_ADD, TK_ADDW, TK_ADDR);
    case '-': FAMILY(TK_SUB, TK_SUBW, TK_SUBR);
    case '*': FAMILY(TK_MUL, TK_MULW, TK_MULR);
    case '/': k = OP3(TK_DIV, TK_DIV_A); break;
    case '%': k = OP3(TK_REM, TK_REM_A); break;
    case '&': k = OP3(TK_AND, TK_AND_A); break;
    case '|': k = OP3(TK_OR, TK_OR_A); break;
    case '^': k = OP3(TK_XOR, TK_XOR_A); break;
    case '~': k = TK_TILDE; break;
    case '"': {
      bool sp = false;
      l.line = line;
      l.line_start = ls;
      const char *q = scan_string(&l, p + 1, e, &sp);
      EMIT(TK_STR);
      t->flag = sp;
      t->pos = (u32)(p + 1 - m->src);
      t->len = (u32)(q - p - 1);
      t++;
      p = q + 1;
      continue;
    }
    case '\'': {
      int v = (u8)p[1];
      u32 n = 1;
      l.line = line;
      l.line_start = ls;
      if (v == '\\') {
        v = escape(p + 2, (u32)(e - p - 2), &n);
        n++;
      } else if (v > 127 || v == '\n' || v == '\'')
        v = -1;
      if (v < 0 || p[n + 1] != '\'')
        lx_fail(&l, p, "a character literal is one ASCII character or escape in single quotes");
      EMIT(TK_CHR);
      t->u = (u64)v;
      t++;
      p += n + 2;
      continue;
    }
    case 0:
      l.line = line;
      l.line_start = ls;
      lx_fail(&l, p, "the file contains a zero byte");
    }
    EMIT(k);
    t->u = 0;
    t++;
    p += w;
  }
  if (!nested) {
    if (t > o->p && t[-1].k != TK_NL && t[-1].k != TK_INDENT && t[-1].k != TK_DEDENT) {
      EMIT(TK_NL);
      t++;
    }
    while (top-- > 0) {
      EMIT(TK_DEDENT);
      t++;
    }
  }
  EMIT(TK_EOF);
  t++;
  o->n = (u32)(t - o->p);
}
