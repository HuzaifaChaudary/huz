// decl.c - from files to a table of declarations and functions.
//
// A line that starts at the left edge starts a new declaration. That makes splitting a file a
// matter of finding line starts, and every declaration can then be handled on its own.
#include "library.h"
#include "lower.h"
#include "simd.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

Names S;
Module **g_mods, *g_prelude;
u32 g_nmods;
Decl **g_decls;
u32 g_ndecls;
bool g_test_mode, g_check_only, g_optimise;
static u32 cap_decls;
static Arena keep; // declarations and their syntax, for the whole run

// ---------------------------------------------------------------- names the compiler knows
void names_init(void) {
  static const struct {
    const char *s;
    u8 k;
  } KW[] = {{"use", TK_USE},
            {"const", TK_CONST},
            {"rec", TK_REC},
            {"kind", TK_KIND},
            {"fun", TK_FUN},
            {"test", TK_TEST},
            {"if", TK_IF},
            {"then", TK_THEN},
            {"elif", TK_ELIF},
            {"else", TK_ELSE},
            {"while", TK_WHILE},
            {"for", TK_FOR},
            {"in", TK_IN},
            {"rev", TK_REV},
            {"ret", TK_RET},
            {"break", TK_BREAK},
            {"continue", TK_CONTINUE},
            {"pick", TK_PICK},
            {"and", TK_KAND},
            {"or", TK_KOR},
            {"not", TK_KNOT},
            {"true", TK_TRUE},
            {"false", TK_FALSE},
            {"none", TK_NONE},
            {"copy", TK_COPY},
            {"box", TK_BOX},
            {"check", TK_CHECK},
            {"say", TK_SAY},
            {"put", TK_PUT},
            {"own", TK_OWN},
            {"inline", TK_INLINE}};

  static const struct {
    const char *s;
    u8 b;
  } BI[] = {{"sqrt", BI_SQRT},
            {"abs", BI_ABS},
            {"min", BI_MIN},
            {"max", BI_MAX},
            {"floor", BI_FLOOR},
            {"ceil", BI_CEIL},
            {"trunc", BI_TRUNC},
            {"sin", BI_SIN},
            {"cos", BI_COS},
            {"tan", BI_TAN},
            {"atan2", BI_ATAN2},
            {"exp", BI_EXP},
            {"log", BI_LOG},
            {"pow", BI_POW},
            {"clock", BI_CLOCK},
            {"args", BI_ARGS},
            {"read", BI_READ},
            {"write", BI_WRITE},
            {"input", BI_INPUT},
            {"exit", BI_EXIT},
            {"must", BI_MUST},
            {"panic", BI_PANIC},
            {"swap", BI_SWAP},
            {"popcount", BI_POPCOUNT},
            {"clz", BI_CLZ},
            {"ctz", BI_CTZ},
            {"mulhi", BI_MULHI},
            {"bits", BI_BITS},
            {"from_bits", BI_FROM_BITS},
            {"hash", BI_HASH},
            {"arg_count_", BI_ARGC},
            {"arg_", BI_ARGV}};

  for (u32 i = 0; i < sizeof KW / sizeof *KW; i++) sym_c(KW[i].s)->kw = KW[i].k;
  for (u32 i = 0; i < sizeof BI / sizeof *BI; i++) {
    Sym *s = sym_c(BI[i].s);
    s->bi = BI[i].b;
    s->pure = BI[i].b != BI_SWAP;
  }
#define N(f) S.f = sym_c(#f)
  N(by);
  N(len);
  N(push);
  N(pop);
  N(clear);
  N(insert);
  N(remove);
  N(reverse);
  N(sort);
  N(swap);
  N(reserve);
  N(truncate);
  N(fill);
  N(last);
  N(first);
  N(find);
  N(starts);
  N(ends);
  N(trim);
  N(to_int);
  N(to_u64);
  N(to_f64);
  N(main);
  N(it);
  N(has);
  N(keys);
  N(values);
  N(sum);
  N(index);
  N(join);
  N(bytes);
  N(cap);
  N(append);
  N(split);
  N(lines);
  N(valid);
  N(hex);
  N(unhex);
  N(pack);
  N(unpack);
#undef N
  S.under = sym_c("_");
  Sym *pure[] = {S.len,    S.cap,    S.last, S.first, S.find,  S.starts, S.ends,  S.to_int,
                 S.to_u64, S.to_f64, S.has,  S.bytes, S.valid, S.hex,    S.unhex, S.unpack};
  for (u32 i = 0; i < sizeof pure / sizeof *pure; i++) pure[i]->pure = 1;
}

// ---------------------------------------------------------------- functions to compile
#define FCHUNK 4096
static FnInst *fchunks[1 << 12];
_Atomic u32 g_nfns;
static pthread_mutex_t fmu = PTHREAD_MUTEX_INITIALIZER;

FnInst *fn_at(u32 i) { return &fchunks[i / FCHUNK][i % FCHUNK]; }

static u32 fn_add_locked(FnInst *f) {
  u32 i = atomic_load_explicit(&g_nfns, memory_order_relaxed);
  if (!fchunks[i / FCHUNK]) fchunks[i / FCHUNK] = calloc(FCHUNK, sizeof(FnInst));
  fchunks[i / FCHUNK][i % FCHUNK] = *f;
  atomic_store_explicit(&g_nfns, i + 1, memory_order_release);
  return i;
}

u32 fn_add(FnInst *f) {
  pthread_mutex_lock(&fmu);
  u32 i = fn_add_locked(f);
  pthread_mutex_unlock(&fmu);
  return i;
}

static char *dup_name(const char *s) {
  size_t n = strlen(s) + 1;
  char *d = malloc(n);
  memcpy(d, s, n);
  return d;
}

u32 fn_helper(int kind, Type *t) {
  _Atomic u32 *slot = &t->helper_fn[kind];
  u32 i = atomic_load_explicit(slot, memory_order_acquire);
  if (LIKELY(i)) return i - 1;
  static const char *WHAT[] = {
      [FK_DROP] = "drop", [FK_COPY] = "copy",     [FK_EQ] = "equal",         [FK_ORDER] = "order",
      [FK_HASH] = "hash", [FK_FIND] = "find",     [FK_FINDANY] = "find any", [FK_ADD] = "add",
      [FK_GROW] = "grow", [FK_REMOVE] = "remove", [FK_SAY] = "say",          [FK_TEXT] = "text"};
  char b[600];
  snprintf(b, sizeof b, "%s %.500s #%x", WHAT[kind], ty_name(t), ty_key(t));
  pthread_mutex_lock(&fmu);
  if (!(i = atomic_load(slot))) {
    i = fn_add_locked(&(FnInst){.kind = (u8)kind, .ty = t, .name = dup_name(b)}) + 1;
    atomic_store_explicit(slot, i, memory_order_release);
  }
  pthread_mutex_unlock(&fmu);
  return i - 1;
}

static struct {
  Decl *d;
  Type **targs;
  u32 fn;
} *gens;

static u32 ngens, cap_gens;

u32 fn_generic(Decl *d, Type **targs, Type **ptys, Type *ret) {
  u32 n = d->ntparams;
  u64 h = (u64)(uintptr_t)d * 0x9e3779b97f4a7c15ull;
  for (u32 i = 0; i < n; i++) h = (h ^ targs[i]->id) * 0xd6e8feb86659fd93ull;
  h ^= h >> 32;
  pthread_mutex_lock(&fmu);
  if (ngens * 2 >= cap_gens) {
    u32 cap = cap_gens ? cap_gens * 2 : 256;
    __typeof__(gens) old = gens;
    gens = calloc(cap, sizeof *gens);
    for (u32 i = 0; i < cap_gens; i++) {
      if (!old[i].d) continue;
      u64 g = (u64)(uintptr_t)old[i].d * 0x9e3779b97f4a7c15ull;
      for (u32 k = 0; k < old[i].d->ntparams; k++) g = (g ^ old[i].targs[k]->id) * 0xd6e8feb86659fd93ull;
      g ^= g >> 32;
      u32 j = (u32)g & (cap - 1);
      while (gens[j].d) j = (j + 1) & (cap - 1);
      gens[j] = old[i];
    }
    free(old);
    cap_gens = cap;
  }
  u32 j = (u32)h & (cap_gens - 1);
  for (; gens[j].d; j = (j + 1) & (cap_gens - 1))
    if (gens[j].d == d && !memcmp(gens[j].targs, targs, n * sizeof *targs)) {
      u32 f = gens[j].fn;
      pthread_mutex_unlock(&fmu);
      return f;
    }
  Type **ta = malloc(n * sizeof *ta), **pa = malloc(d->nparams * sizeof *pa + 8);
  memcpy(ta, targs, n * sizeof *ta);
  memcpy(pa, ptys, d->nparams * sizeof *pa);
  char b[600];
  int k = d->m->index ? snprintf(b, sizeof b, "%.*s.%.*s[", SV(d->m->name), SV(d->name))
                      : snprintf(b, sizeof b, "%.*s[", SV(d->name));
  u32 key = 0;
  for (u32 i = 0; i < n; i++) {
    key = key * 31 + ty_key(ta[i]);
    if (k < 500) k += snprintf(b + k, sizeof b - (size_t)k, "%s%s", i ? "," : "", ty_name(ta[i]));
  }
  if (k > 570) k = 570;
  snprintf(b + k, sizeof b - (size_t)k, "] #%x", key);
  u32 f = fn_add_locked(&(FnInst){.kind = FK_USER, .d = d, .targs = ta, .ptys = pa, .ret = ret, .name = dup_name(b)});
  gens[j].d = d;
  gens[j].targs = ta;
  gens[j].fn = f;
  ngens++;
  pthread_mutex_unlock(&fmu);
  return f;
}

// ---------------------------------------------------------------- data of the program
u8 *g_data;
_Atomic u32 g_ndata;
static _Atomic u32 data_ready; // so much of it can be used
u32 g_masks;
#define DATA_MAX (1u << 30)

void data_init(void) {
  g_data = os_range(DATA_MAX);
  for (u32 i = 0; i < g_nmods; i++) data_add(g_mods[i]->path, (u32)strlen(g_mods[i]->path) + 1, 1);
  data_add("", 1, 1);
  u8 masks[32] = {0};
  memset(masks, 255, 16);
  g_masks = data_add(masks, 32, 16);
}

u32 data_add(const void *p, u32 n, u32 align) {
  u32 at = atomic_load_explicit(&g_ndata, memory_order_relaxed), s;
  do {
    s = (at + align - 1) & ~(align - 1);
    if ((u64)s + n > DATA_MAX) {
      fputs("huz: the constants of this program are too large\n", stderr);
      exit(1);
    }
  } while (!atomic_compare_exchange_weak(&g_ndata, &at, s + n));
  if (s + n > atomic_load(&data_ready)) {
    const u32 step = 1 << 22, to = (s + n + step - 1) & ~(step - 1);
    os_range_use(g_data, to);
    for (u32 was = atomic_load(&data_ready); was < to && !atomic_compare_exchange_weak(&data_ready, &was, to);) {
    }
  }
  memcpy(g_data + s, p, n);
  return s;
}

// ---------------------------------------------------------------- files
static Module *add_module(const char *path, Sym *name, const char *src, u32 len) {
  if (g_nmods == 1 << 10) { // line numbers carry the number of the file in 10 bits
    fputs("huz: too many files\n", stderr);
    exit(1);
  }
  Module *m = calloc(1, sizeof *m);
  m->name = name;
  m->path = path;
  m->src = src;
  m->len = len;
  m->index = g_nmods;
  g_mods = realloc(g_mods, (g_nmods + 1) * sizeof *g_mods);
  g_mods[g_nmods++] = m;
  return m;
}

Module *module_text(const char *name, const char *src, u32 len) {
  char *b = calloc(1, len + 64);
  memcpy(b, src, len);
  Module *m = add_module(name, sym_c(name), b, len);
  m->lib = true;
  return m;
}

static Module *module_library(const char *name, u32 len) { // one of the files in lib/
  const LibraryFile *f = library_find(name, len);
  if (!f) return NULL;
  for (u32 i = 0; i < g_nmods; i++)
    if (g_mods[i]->std && !strcmp(g_mods[i]->name->s, f->name)) return g_mods[i];
  char path[sizeof f->name + 16];
  snprintf(path, sizeof path, "huz/lib/%s.huz", f->name); // messages name it so
  Module *m = add_module(dup_name(path), sym_c(f->name), library_text(f), f->size);
  m->lib = m->std = true;
  return m;
}

Module *module_load(Diags *d, const char *path, Sym *name, Module *user, u32 line, u32 col) {
  for (u32 i = 0; i < g_nmods; i++)
    if (!g_mods[i]->lib && !strcmp(g_mods[i]->path, path)) return g_mods[i];
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  struct stat st;
  if (fd < 0 || fstat(fd, &st) != 0 || S_ISDIR(st.st_mode)) {
    if (user) fail_at(d, user, line, col, "cannot read %s", path);
    fprintf(stderr, "huz: cannot read %s\n", path);
    exit(1);
  }
  if (st.st_size > 1 << 30) {
    fprintf(stderr, "huz: %s is too large\n", path);
    exit(1);
  }
  size_t n = (size_t)st.st_size;
  char *b = malloc(n + 64);
  if (!b) {
    fputs("huz: out of memory\n", stderr);
    exit(1);
  }
  size_t at = 0;
  while (at < n) {
    ssize_t k = read(fd, b + at, n - at);
    if (k <= 0) break;
    at += (size_t)k;
  }
  close(fd);
  memset(b + at, 0, 64);
  return add_module(path, name, b, (u32)at);
}

static const char *next_use(const char *p, const char *end) { // the next line that starts with "use "
  for (; p < end; p += 16) {
    uint8x16_t a = vceqq_u8(vld1q_u8((const u8 *)p), vdupq_n_u8('\n')),
               b = vceqq_u8(vld1q_u8((const u8 *)p + 1), vdupq_n_u8('u'));
    u64 m = nibbles(vandq_u8(a, b));
    for (; m; m &= ~(15ull << (__builtin_ctzll(m) & 60))) { // 4 bits for each byte
      const char *q = p + (__builtin_ctzll(m) >> 2) + 1;
      if (!memcmp(q, "use ", 4)) return q;
    }
  }
  return NULL;
}

static char *beside(Module *m, const char *name, u32 len) { // the path of a file in the same folder
  const size_t dir = (size_t)(os_file_name(m->path) - m->path);
  char *path = malloc(dir + len + 5);
  memcpy(path, m->path, dir);
  memcpy(path + dir, name, len);
  memcpy(path + dir + len, ".huz", 5);
  return path;
}

// `use json` looks next to the file first, then in the library. The library uses only itself, and no file itself: a
// program json.huz can use the library's json.
Module *module_used(Module *m, const char *name, u32 len) {
  if (!m->lib) {
    char *path = beside(m, name, len);
    if (strcmp(path, m->path) && access(path, F_OK) == 0) {
      char *id = calloc(1, len + 1);
      memcpy(id, name, len);
      return module_load(NULL, path, sym_c(id), NULL, 0, 0);
    }
    free(path);
  }
  return module_library(name, len);
}

// Load all files that the program uses, before anything else in them is looked at. False if one is
// missing; program_declare can say where it is mentioned.
bool modules_follow(void) {
  for (u32 k = 0; k < g_nmods; k++) {
    Module *m = g_mods[k];
    const char *p = memcmp(m->src, "use ", 4) ? next_use(m->src, m->src + m->len) : m->src;
    for (; p; p = next_use(p, m->src + m->len)) {
      p += 3;
      do {
        p++;
        p += strspn(p, " ");
        size_t n = strspn(p, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_");
        if (!n || n > 60 || !module_used(m, p, (u32)n)) return false;
        p += n;
        p += strspn(p, " ");
      } while (*p == ',');
    }
  }
  return true;
}

// ---------------------------------------------------------------- splitting
Decl *new_decl(int kind, Module *m, u32 pos, u32 line) {
  Decl *d = arena_alloc(&keep, sizeof *d);
  memset(d, 0, sizeof *d);
  d->kind = (u8)kind;
  d->m = m;
  d->pos = pos;
  d->line = line;
  d->col = 1;
  if (g_ndecls == cap_decls) {
    cap_decls = cap_decls ? cap_decls * 2 : 256;
    g_decls = realloc(g_decls, cap_decls * sizeof *g_decls);
  }
  g_decls[g_ndecls++] = d;
  return d;
}

static bool word_is(const char *p, const char *w) {
  size_t n = strlen(w);
  char c = p[n];
  return !memcmp(p, w, n) && !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_');
}

static int decl_kind(const char *p, bool *inl) {
  switch (*p) {
  case 'f': return word_is(p, "fun") ? D_FUN : D_STMT;
  case 'r': return word_is(p, "rec") ? D_REC : D_STMT;
  case 'k': return word_is(p, "kind") ? D_KIND : D_STMT;
  case 'c': return word_is(p, "const") ? D_CONST : D_STMT;
  case 't': return word_is(p, "test") ? D_TEST : D_STMT;
  case 'u': return word_is(p, "use") ? D_USE : D_STMT;
  case 'e': return extern_starts(p) ? D_EXTERN : D_STMT;
  case 'i':
    if (word_is(p, "inline")) {
      *inl = true;
      return D_FUN;
    }
    return D_STMT;
  }
  return D_STMT;
}

typedef struct {
  Module *m;
  Decl *cur;
} Split;

static inline void line_start(Split *s, u32 pos, u32 line) {
  const char *p = s->m->src + pos;
  u8 c = (u8)*p;
  if (c == ' ' || c == '\n' || c == '#' || c == '\r' || c == 0 || c == ')' || c == ']' || c == '}') return;
  if (c == 'e' && (word_is(p, "else") || word_is(p, "elif"))) return;
  bool inl = false;
  int k = decl_kind(p, &inl);
  if (s->cur) {
    if (k == D_STMT && s->cur->kind == D_STMT) return; // neighbouring statements stay together
    s->cur->end = pos;
  }
  s->cur = new_decl(k, s->m, pos, line);
  s->cur->inl = inl;
}

static void split(Module *m) {
  Split s = {m, NULL};
  u32 line = 1, n = m->len, i = 0;
  line_start(&s, 0, 1);
  for (; i < n; i += 64) { // one bit per byte: is it a line end?
    u64 bits = equal64((const u8 *)m->src + i, '\n');
    while (bits) {
      u32 at = i + (u32)__builtin_ctzll(bits) + 1;
      bits &= bits - 1;
      line++;
      if (at < n && m->src[at] != ' ' && m->src[at] != '\n') line_start(&s, at, line);
    }
  }
  if (s.cur) s.cur->end = n;
}

// ---------------------------------------------------------------- headers
static void define(Diags *dg, Decl *d) {
  Sym *s = d->name;
  for (Decl *o = atomic_load(&s->decl); o; o = o->same)
    if (o->m == d->m)
      fail_at(dg, d->m, d->line, d->col, "%.*s is already defined in line %u", SV(s), o->line & 0x3fffff);
  if (s->prim) fail_at(dg, d->m, d->line, d->col, "%.*s is a built-in type", SV(s));
  d->same = atomic_load(&s->decl);
  atomic_store(&s->decl, d);
}

static Sym *need_name(Parser *p, const char *what) {
  if (p->t->k != TK_ID) parse_fail(p, what);
  return (p->t++)->sym;
}

static void need_tok(Parser *p, int k, const char *what) {
  if (p->t->k != k) parse_fail(p, what);
  p->t++;
}

static void type_params(Parser *p, Decl *d) {
  if (p->t->k != TK_LB) return;
  p->t++;
  Sym *v[16];
  u32 n = 0;
  do {
    if (n == 16) parse_fail(p, "at most 16 type parameters");
    v[n++] = need_name(p, "a type parameter");
  } while (p->t->k == TK_COMMA && p->t++);
  need_tok(p, TK_RB, "']'");
  d->tparams = arena_alloc(p->a, n * sizeof *v);
  memcpy(d->tparams, v, n * sizeof *v);
  d->ntparams = n;
}

// name: type, name!: type, own name: type, a, b: type, name: type = value. x: of a function that huz does not compile
static u32 params_until(Parser *p, Param *out, u32 max, int close, bool fun, Extern *x) {
  u32 n = 0, open = 0;
  while (p->t->k != close) {
    if (x && p->t->k == TK_DOTDOT && open == n && x->fixed == UINT32_MAX) { // from here on as C passes what stands for ...
      x->fixed = n;
      p->t++;
      if (p->t->k == TK_COMMA) p->t++;
      if (p->t->k == TK_NL) p->t++;
      continue;
    }
    if (n == max) parse_fail(p, "fewer fields or parameters");
    Param q = {.line = p->t->line & 0x3fffff, .col = p->t->col};
    if (fun && p->t->k == TK_OWN) {
      q.mode = M_OWN;
      p->t++;
    }
    q.name = need_name(p, fun ? "a parameter name" : "a field name");
    if (fun && p->t->k == TK_BANG) {
      q.mode = M_MUT;
      p->t++;
    }
    out[n++] = q;
    if (p->t->k == TK_COMMA && p->t[1].k != TK_NL) {
      p->t++;
      continue;
    } // a, b: type
    need_tok(p, TK_COLON, "':' and a type");
    Node *ty = parse_type(p), *def = NULL;
    if (p->t->k == TK_ASSIGN) {
      p->t++;
      def = parse_expr(p);
    }
    for (; open < n; open++) {
      out[open].tyn = ty;
      out[open].def = def;
    }
    if (p->t->k == TK_COMMA) {
      p->t++;
      if (p->t->k == TK_NL) p->t++;
      continue;
    }
    if (p->t->k == TK_NL) {
      p->t++;
      continue;
    }
    if (p->t->k != close) parse_fail(p, close == TK_RP ? "',' or ')'" : "the end of the line");
  }
  if (open < n) parse_fail(p, "':' and a type");
  p->t++;
  return n;
}

static void store_params(Parser *p, Decl *d, Param *v, u32 n) {
  d->params = arena_alloc(p->a, n * sizeof *v + 8);
  memcpy(d->params, v, n * sizeof *v);
  d->nparams = n;
}

// Where does a function's header end? At ':' or '=' outside brackets, or at the end of its line.
static u32 header_end(Decl *d) {
  const char *s = d->m->src;
  u32 i = d->pos;
  int depth = 0;
  for (; i < d->end; i++) {
    switch (s[i]) {
    case '(':
    case '[':
    case '{': depth++; break;
    case ')':
    case ']':
    case '}': depth--; break;
    case '"':
      for (i++; i < d->end && s[i] != '"' && s[i] != '\n'; i++)
        if (s[i] == '\\') i++;
      break;
    case '\'':
      if (s[i + 1] == '\\')
        i += 3;
      else if (s[i + 1] && s[i + 2] == '\'')
        i += 2;
      break;
    case ':':
    case '=':
    case '\n':
    case '#':
      if (depth <= 0) return i;
    }
  }
  return i;
}

static void parse_variants(Parser *p, Decl *d) {
  Decl *v[4096];
  u32 n = 0;
  bool block = p->t->k == TK_INDENT;
  if (block)
    p->t++;
  else
    need_tok(p, TK_COLON, "':' and the cases, or an indented list of cases");
  for (;;) {
    while (p->t->k == TK_NL || p->t->k == TK_OR) p->t++;
    if (p->t->k == TK_DEDENT || p->t->k == TK_EOF) break;
    if (n == 4096) parse_fail(p, "at most 4096 cases");
    Decl *w = arena_alloc(&keep, sizeof *w);
    memset(w, 0, sizeof *w);
    w->kind = D_VARIANT;
    w->m = d->m;
    w->line = p->t->line & 0x3fffff;
    w->col = p->t->col;
    w->name = need_name(p, "a case name");
    w->owner = d;
    w->tag = n;
    if (p->t->k == TK_LP) {
      p->t++;
      Param q[64];
      u32 k = 0;
      while (p->t->k != TK_RP) {
        if (k == 64) parse_fail(p, "at most 64 values");
        q[k] = (Param){.line = p->t->line & 0x3fffff, .col = p->t->col};
        if (p->t->k == TK_ID && p->t[1].k == TK_COLON) {
          q[k].name = p->t->sym;
          p->t += 2;
        }
        q[k].tyn = parse_type(p);
        if (!q[k].name) {
          char b[16];
          int z = snprintf(b, sizeof b, "_%u", k);
          (void)z;
        }
        k++;
        if (p->t->k != TK_COMMA) break;
        p->t++;
      }
      need_tok(p, TK_RP, "')'");
      store_params(p, w, q, k);
    }
    v[n++] = w;
  }
  if (!n) parse_fail(p, "at least one case");
  d->vars = arena_alloc(&keep, n * sizeof *v);
  memcpy(d->vars, v, n * sizeof *v);
  d->nvars = n;
}

static void parse_header(Lower *L, Diags *dg, Toks *tk, Decl *d) {
  Module *m = d->m;
  jmp_buf jb;
  if (setjmp(jb)) {
    d->bad = true;
    return;
  }
  dg->out = &jb;
  if (d->kind == D_EXTERN) {
    extern_split(dg, d);
    return;
  }
  u32 stop = d->kind == D_FUN || d->kind == D_TEST ? header_end(d) : d->end;
  lex(tk, dg, &L->syms, m, d->pos, stop, d->line, false);
  Parser ps = {.t = tk->p, .m = m, .a = &keep, .syms = &L->syms, .d = dg, .asg = L->asg, .epoch = UINT32_MAX}, *p = &ps;
  if (d->inl) p->t++;
  if (d->inl && p->t->k != TK_FUN) parse_fail(p, "'fun' after inline");
  p->t++; // the word that names the kind
  switch (d->kind) {
  case D_FUN: {
    d->col = p->t->col;
    d->name = need_name(p, "a function name");
    type_params(p, d);
    need_tok(p, TK_LP, "'(' and the parameters");
    Param v[64];
    u32 n = params_until(p, v, 64, TK_RP, true, d->ext);
    store_params(p, d, v, n);
    if (p->t->k != TK_NL && p->t->k != TK_EOF) d->retn = parse_type(p);
    if (p->t->k == TK_NL) p->t++;
    if (p->t->k != TK_EOF) parse_fail(p, "the function's body");
    d->body = stop;
    d->body_line = d->line;
    for (u32 i = d->pos; i < stop; i++) d->body_line += m->src[i] == '\n';
    if (m->src[stop] == '#')
      while (d->body < d->end && m->src[d->body] != '\n') d->body++;
    define(dg, d);
    if (d->ext) extern_rest(dg, tk, &L->syms, d);
    return;
  }
  case D_TEST:
    if (p->t->k != TK_STR) parse_fail(p, "the test's name in quotes");
    d->title = m->src + p->t->pos;
    d->title_len = p->t->len;
    d->body = stop;
    d->body_line = d->line;
    if (m->src[stop] == '#')
      while (d->body < d->end && m->src[d->body] != '\n') d->body++;
    return;
  case D_REC: {
    d->col = p->t->col;
    d->name = need_name(p, "a name for the record");
    type_params(p, d);
    static _Thread_local Param v[1024];
    u32 n = 0;
    if (p->t->k == TK_LP) {
      p->t++;
      n = params_until(p, v, 1024, TK_RP, false, NULL);
    } else {
      if (p->t->k == TK_NL) p->t++;
      if (p->t->k == TK_INDENT) {
        p->t++;
        n = params_until(p, v, 1024, TK_DEDENT, false, NULL);
      }
    }
    if (p->t->k == TK_NL) p->t++;
    if (p->t->k != TK_EOF) parse_fail(p, "the end of the record");
    store_params(p, d, v, n);
    for (u32 i = 0; i < n; i++)
      for (u32 j = 0; j < i; j++)
        if (n < 64 && v[i].name == v[j].name)
          fail_at(dg, m, v[i].line, v[i].col, "two fields are named %.*s", SV(v[i].name));
    define(dg, d);
    return;
  }
  case D_KIND:
    d->col = p->t->col;
    d->name = need_name(p, "a name for the kind");
    type_params(p, d);
    if (p->t->k == TK_NL) p->t++;
    parse_variants(p, d);
    define(dg, d);
    for (u32 i = 0; i < d->nvars; i++) define(dg, d->vars[i]);
    return;
  case D_CONST:
    d->col = p->t->col;
    d->name = need_name(p, "a name for the constant");
    if (p->t->k == TK_COLON) {
      p->t++;
      d->tyn = parse_type(p);
    }
    need_tok(p, TK_ASSIGN, "'=' and a value");
    d->init = parse_expr(p);
    if (p->t->k == TK_NL) p->t++;
    if (p->t->k != TK_EOF) parse_fail(p, "the end of the line");
    define(dg, d);
    return;
  case D_USE:
    do {
      Tok *t = p->t;
      Sym *name = need_name(p, "the name of a file without .huz");
      Module *u = module_used(m, name->s, name->len);
      if (!u)
        fail_at(dg, m, t->line, t->col, "there is no file %s, and no library named %.*s",
                os_file_name(beside(m, name->s, name->len)), SV(name));
      vec_push(&m->uses, u);
    } while (p->t->k == TK_COMMA && p->t++);
    if (p->t->k == TK_NL) p->t++;
    if (p->t->k != TK_EOF) parse_fail(p, "the end of the line");
    return;
  }
}

static void share_types(Decl *d) { // Add(a, b: u32): what is no type is a name, and has the type that follows
  for (u32 v = 0; v < d->nvars; v++) {
    Decl *w = d->vars[v];
    for (u32 k = w->nparams; k-- > 1;) {
      Param *q = &w->params[k - 1];
      if (!w->params[k].name || q->name || q->tyn->k != N_TNAME || q->tyn->a || q->tyn->b || q->tyn->sym->prim)
        continue;
      Decl *t = find_decl(q->tyn->sym, d->m);
      bool type = t && (t->kind == D_REC || t->kind == D_KIND);
      for (u32 g = 0; g < d->ntparams; g++) type |= d->tparams[g] == q->tyn->sym;
      if (!type) {
        q->name = q->tyn->sym;
        q->tyn = w->params[k].tyn;
      }
    }
  }
}

static void resolve(Diags *dg, Decl *d) {
  if (d->bad || d->ntparams) return;
  jmp_buf jb;
  if (setjmp(jb)) {
    d->bad = true;
    return;
  }
  dg->out = &jb;
  TyCtx c = {d->m, dg, NULL, 0};
  if (d->kind == D_FUN) {
    for (u32 i = 0; i < d->nparams; i++) d->params[i].ty = ty_resolve(&c, d->params[i].tyn);
    d->ret = d->retn ? ty_resolve(&c, d->retn) : ty_void;
    if (d->ext) extern_check(dg, d);
  } else if (d->kind == D_REC || d->kind == D_KIND) {
    u32 n = d->kind == D_REC ? 1 : d->nvars;
    for (u32 v = 0; v < n; v++) {
      Decl *w = d->kind == D_REC ? d : d->vars[v];
      for (u32 i = 0; i < w->nparams; i++) ty_resolve(&c, w->params[i].tyn);
    }
  }
}

void program_declare(Lower *L, Diags *dg) {
  Toks tk = {0};
  static jmp_buf jb;
  for (u32 mi = 0; mi < g_nmods; mi++) { // `use` adds files while this runs
    u32 from = g_ndecls;
    if (!g_mods[mi]->lib || g_mods[mi]->std) math_files(g_mods[mi]);
    split(g_mods[mi]);
    for (u32 i = from; i < g_ndecls; i++)
      if (g_decls[i]->kind != D_STMT) parse_header(L, dg, &tk, g_decls[i]);
  }
  free(tk.p);
  data_init();
  // A function name is free of side effects on its receiver unless some function says otherwise.
  Sym *changing[] = {S.push, S.pop,  S.clear,   S.insert,   S.remove, S.reverse,
                     S.sort, S.swap, S.reserve, S.truncate, S.fill,   S.append};
  for (u32 i = 0; i < g_ndecls; i++)
    if (g_decls[i]->kind == D_FUN && g_decls[i]->name) g_decls[i]->name->pure = 1;
  for (u32 i = 0; i < g_ndecls; i++) {
    Decl *d = g_decls[i];
    if (d->kind == D_FUN && d->name && d->nparams && d->params[0].mode == M_MUT) d->name->pure = 0;
  }
  for (u32 i = 0; i < sizeof changing / sizeof *changing; i++) changing[i]->pure = 0;
  for (u32 i = 0; i < g_ndecls; i++)
    if (g_decls[i]->kind == D_KIND && !g_decls[i]->bad) share_types(g_decls[i]);
  for (u32 i = 0; i < g_ndecls; i++) resolve(dg, g_decls[i]);
  if (dg->list.n) return;
  for (u32 i = 0; i < g_ndecls; i++) { // lay out every type once, so that mistakes show even if unused
    Decl *d = g_decls[i];
    if ((d->kind == D_REC || d->kind == D_KIND) && !d->ntparams && !d->bad) ty_need(ty_nominal(d, NULL, 0));
  }
  fn_add(&(FnInst){.kind = g_test_mode ? FK_TESTS : FK_MAIN, .name = "(main)"});
  for (u32 i = 0; i < g_ndecls; i++) {
    Decl *d = g_decls[i];
    if (d->kind != D_CONST || d->bad) continue;
    if (setjmp(jb)) {
      g_decls[i]->bad = true;
      continue;
    }
    dg->out = &jb;
    lower_const(L, d);
  }
  for (u32 i = 0; i < g_ndecls; i++) {
    Decl *d = g_decls[i];
    if (d->m->lib || d->bad || d->ext) continue;
    if (d->kind == D_FUN && !d->ntparams) {
      u32 z = d->name->len + (d->m->index ? d->m->name->len + 1 : 0) + 1;
      char *b = arena_alloc(&keep, z);
      if (d->m->index)
        snprintf(b, z, "%.*s.%.*s", SV(d->m->name), SV(d->name));
      else {
        memcpy(b, d->name->s, d->name->len);
        b[d->name->len] = 0;
      }
      d->fn = fn_add(&(FnInst){.kind = FK_USER, .d = d, .ret = d->ret, .name = b});
    } else if (d->kind == D_TEST && g_test_mode) {
      char *b = arena_alloc(&keep, 40);
      snprintf(b, 40, "test %u:%u", d->m->index, d->line);
      d->fn = fn_add(&(FnInst){.kind = FK_USER, .d = d, .ret = ty_void, .name = b});
    }
  }
}
