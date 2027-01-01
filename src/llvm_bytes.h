// llvm_bytes.h - loops that move the bits of bytes about and look them up in small tables. Included by llvm.c.
//
//   for i in 0..data.len / 3
//     v := int(data[3 * i]) << 16 | int(data[3 * i + 1]) << 8 | int(data[3 * i + 2])
//     text[4 * i] = digits[v >> 18]
//     text[4 * i + 1] = digits[v >> 12 & 63]
//     ...
//
// LLVM runs such a loop one round at a time: it has no vectors for a look into a table. But processors have an
// instruction that looks up every byte of a vector in a small table: TBL on ARM, with up to 64 bytes in the table,
// and PSHUFB on Intel and AMD (AVX2), with 16. And a table is often that small and known to the compiler. So 16
// rounds (ARM) or 32 are made at once here, in a new loop in front of the old one, which does what is left. For
// 12 MB the loop above takes 2.5 ms instead of 11.9 on an Apple M5, and 5.4 ms instead of 32 on an AMD Zen 3.
//
// What a round computes is followed bit by bit: every bit of every value is 0, 1 or one bit of a byte that the
// round has read or looked up. Shifts, masks and joins of such values only move bits, so every byte that the round
// stores or looks up is made of a few shifted pieces of other bytes, and those pieces are computed on vectors of
// bytes. (With the 64-bit numbers of the program, LLVM would use four vectors for sixteen of them.) A loop whose
// round does anything else stays as it is.
//
// The new loop always leaves at least one round to the old one. So every variable of the round has its last value
// after the loop, and a vector may read a few bytes further than its rounds do: they lie in front of a byte that a
// later round reads.

#if defined __aarch64__
enum { BY_LANES = 16, BY_INDEX = 8 }; // rounds at once; a table has up to 2^BY_INDEX bytes
#else
enum { BY_LANES = 32, BY_INDEX = 6 };
#endif

enum {
  BY_MOST = 160,   // instructions of a loop
  BY_SOURCES = 24, // bytes that a round reads or looks up
  BY_STORES = 8,
  BY_STRIDE = 4, // a round may take up to four bytes of a list
  BY_ROUNDS = 40 // no more than 2^40 rounds: then no place overflows
};

typedef struct {
  uint8_t src, bit; // src 0: the bit is `bit` in every round. Else it is bit `bit` of source src - 1.
} ByBit;

typedef enum { BY_NONE, BY_COUNT, BY_BITS } ByHow;

typedef struct {
  uint8_t how;
  int64_t by, off; // BY_COUNT: the counter * by + off
  ByBit bit[64];   // BY_BITS: the 64 bits of the value, as a register holds it
} ByValue;

typedef struct {
  bool table;        // looked up in a table; else read from a list
  uint8_t cls, bits; // the alias class of the load. table: so many bits of the index may be set
  uint32_t base;     // vreg of the list
  uint32_t ins;
  int64_t by, off;   // list: the place is the counter * by + off,
  int64_t start;     //   which lies in the bytes that start at the counter * by + start,
  uint32_t pos;      //   as the byte with this number of every `by`
  ByBit index[8];    // table: the place
  uint32_t at, size; // table: its bytes in the data of the module
  uint32_t reg;      // the sixteen bytes, once they are printed
} BySource;

typedef struct {
  uint8_t cls;
  bool done;
  uint32_t base, ins;
  int64_t by, off;
  ByBit bit[8];
} ByStore;

typedef struct {
  const IrFunc *f;
  uint32_t loop, end, counter, nsrc, nst;
  const Ins *test;
  ByValue val[BY_MOST];
  BySource src[BY_SOURCES];
  ByStore st[BY_STORES];
} ByLoop;

typedef struct { // a vector of bytes: a register, or the number k in each of them
  bool fixed;
  uint8_t k;
  uint32_t reg;
} ByReg;

#if defined __aarch64__ || defined __x86_64__
static inline bool by_is(ByBit a, int k) { return !a.src && a.bit == k; }

static inline bool by_same(ByBit a, ByBit b) { return a.src == b.src && a.bit == b.bit; }

// One bit of a & b, a | b, a ^ b or a + b. The sum is known only where no bit is set in both.
static bool by_join(int op, ByBit a, ByBit b, ByBit *r) {
  switch (op) {
  case IR_AND:
    if (by_is(a, 0) || by_is(b, 0)) return *r = (ByBit){0, 0}, true;
    if (by_is(a, 1)) return *r = b, true;
    if (by_is(b, 1) || by_same(a, b)) return *r = a, true;
    return false;
  case IR_OR:
    if (by_is(a, 1) || by_is(b, 1)) return *r = (ByBit){0, 1}, true;
    if (by_is(a, 0)) return *r = b, true;
    if (by_is(b, 0) || by_same(a, b)) return *r = a, true;
    return false;
  case IR_XOR:
    if (by_is(a, 0)) return *r = b, true;
    if (by_is(b, 0)) return *r = a, true;
    if (by_same(a, b)) return *r = (ByBit){0, 0}, true;
    return false;
  default:
    if (by_is(a, 0)) return *r = b, true;
    if (by_is(b, 0)) return *r = a, true;
    return false;
  }
}

// As a register holds a value of this type: above its width are zeros, or copies of its sign.
static void by_fit(ByValue *v, int ty) {
  const int w = BITS[ty];
  for (int j = w; j < 64; j++) v->bit[j] = ty_is_signed(ty) ? v->bit[w - 1] : (ByBit){0, 0};
}

static ByValue by_known(uint64_t x) {
  ByValue v = {.how = BY_BITS};
  for (int j = 0; j < 64; j++) v.bit[j].bit = x >> j & 1;
  return v;
}

// What v is at instruction i of a round, or NULL if the round does not say.
static const ByValue *by_value(const ByLoop *B, uint32_t i, uint32_t v) {
  static const ByValue COUNTER = {.how = BY_COUNT, .by = 1};
  if (v == B->counter) return &COUNTER;
  const Ins *c = B->f->code;
  for (uint32_t k = i; k-- > B->loop + 2;)
    if (OPND[c[k].op] & DD && c[k].dst == v) return B->val[k - B->loop].how ? &B->val[k - B->loop] : NULL;
  return NULL;
}

static bool by_fixed(const ByLoop *B, uint32_t v) { // the loop does not change it
  const Ins *c = B->f->code;
  for (uint32_t k = B->loop + 1; k < B->end; k++)
    if (OPND[c[k].op] & DD && c[k].dst == v) return false;
  return true;
}

// The instruction that made the table v, if it is data of the module and nothing else is ever assigned to v.
static const Ins *by_table(const ByLoop *B, uint32_t v) {
  const IrFunc *f = B->f;
  const Ins *made = NULL;
  for (uint32_t p = 0; p < f->nparams; p++)
    if (f->params[p] == v) return NULL;
  for (uint32_t k = 0; k < f->ncode; k++) {
    uint32_t w[8], n = writes(f, &f->code[k], w, 8);
    if (n > 8) return NULL;
    while (n-- > 0) {
      if (w[n] != v) continue;
      if (made) return NULL;
      made = &f->code[k];
    }
  }
  return made && made->op == IR_DATA ? made : NULL;
}

// A place in a list: the counter times 1 to 4, plus a small number.
static bool by_place(const ByValue *at) {
  return at && at->how == BY_COUNT && at->by >= 1 && at->by <= BY_STRIDE && at->off >= -(1 << 20) && at->off <= 1 << 20;
}

static bool by_compute(ByLoop *B, uint32_t i, ByValue *r) {
  const Ins *n = &B->f->code[i];
  const int w = BITS[n->ty];
  const int64_t k = (int32_t)n->b;
  const ByValue *a = n->op == IR_ICONST ? NULL : by_value(B, i, n->a);
  if (n->op != IR_ICONST && !a) return false;
  if (a && a->how == BY_COUNT) { // a place
    *r = *a;
    switch (n->op) {
    case IR_MOV: return true;
    case IR_CAST: return n->fl & F_SAFE && n->x < T_BOOL;
    case IR_ADD:
    case IR_SUB:
      if (!(n->fl & F_IMM) || !(n->fl & F_SAFE)) return false;
      r->off += n->op == IR_ADD ? k : -k;
      return r->off >= -(1 << 20) && r->off <= 1 << 20;
    case IR_MUL:
    case IR_SHL: {
      if (!(n->fl & F_IMM) || (n->op == IR_MUL && !(n->fl & F_SAFE)) || k < 0 || k > 64) return false;
      const int64_t times = n->op == IR_MUL ? k : k < 7 ? 1 << k : 0;
      r->by *= times, r->off *= times;
      return r->by >= 1 && r->by <= 64 && r->off >= -(1 << 20) && r->off <= 1 << 20;
    }
    default: return false;
    }
  }
  r->how = BY_BITS;
  switch (n->op) {
  case IR_ICONST: *r = by_known((uint64_t)n->c << 32 | n->b); break;
  case IR_MOV: *r = *a; break;
  case IR_CAST: // the same number if it is safe, its low bits if it wraps; else it might fail
    if (!(n->fl & (F_SAFE | F_WRAP)) || n->x >= T_BOOL) return false;
    *r = *a;
    break;
  case IR_MUL: // by a power of two
  case IR_SHL: {
    if (!(n->fl & F_IMM) || k < 0 || (n->op == IR_MUL && (!(n->fl & F_SAFE) || k < 1 || k & (k - 1)))) return false;
    const int s = n->op == IR_MUL ? __builtin_ctzll((uint64_t)k) : (int)k;
    if (s >= w) return false;
    for (int j = 0; j < 64; j++) r->bit[j] = j >= s ? a->bit[j - s] : (ByBit){0, 0};
    break;
  }
  case IR_SHR:
    if (!(n->fl & F_IMM) || k < 0 || k >= w) return false;
    for (int j = 0; j < 64; j++)
      r->bit[j] = j + k < 64 ? a->bit[j + k] : ty_is_signed(n->ty) ? a->bit[63] : (ByBit){0, 0};
    break;
  case IR_ADD: // known only where no bit is set in both: nothing is carried then, so it cannot overflow either
  case IR_AND:
  case IR_OR:
  case IR_XOR: {
    ByValue other;
    const ByValue *b = &other;
    if (n->fl & F_IMM)
      other = by_known((uint64_t)k);
    else if (!(b = by_value(B, i, n->b)) || b->how != BY_BITS)
      return false;
    for (int j = 0; j < 64; j++)
      if (!by_join(n->op, a->bit[j], b->bit[j], &r->bit[j])) return false;
    break;
  }
  default: return false;
  }
  by_fit(r, n->ty);
  return true;
}

// Does the loop that starts at instruction `loop` only move bits of bytes, with a table on their way?
static bool plan_bytes(const Em *e, ByLoop *B, uint32_t loop) {
  const IrFunc *f = e->f;
  const Ins *c = f->code;
  uint32_t end = loop + 1;
  for (; c[end].op != IR_ENDLOOP; end++)
    if (c[end].op == IR_LOOP || end - loop >= BY_MOST) return false;
  const Ins *test = &c[end - 1], *step = &c[end - 2];
  if (c[loop].a || end - loop < 6 || c[loop + 1].op != IR_LABEL) return false;
  if (test->op != IR_JCC || test->x != CC_LT || test->fl & F_NOT || test->ty != T_I64 || test->c != c[loop + 1].a)
    return false;
  if (step->op != IR_ADD || step->ty != T_I64 || step->dst != test->a || step->a != test->a || step->b != 1 ||
      (step->fl & (F_IMM | F_SAFE)) != (F_IMM | F_SAFE))
    return false;
  B->f = f, B->loop = loop, B->end = end, B->counter = test->a, B->test = test, B->nsrc = B->nst = 0;
  memset(B->val, 0, (end - loop) * sizeof *B->val);
  if (f->vty[B->counter] != T_I64 || !e->slot[B->counter]) return false;
  if (!(test->fl & F_IMM) && (test->b == B->counter || !by_fixed(B, test->b))) return false;
  bool table = false;
  for (uint32_t i = loop + 2; i < end - 2; i++) {
    const Ins *n = &c[i];
    ByValue *r = &B->val[i - loop];
    if (n->op == IR_LABEL || n->op == IR_NOP) continue;
    if (n->ty > T_U8) return false;
    const ByValue *at = n->op == IR_LDX || n->op == IR_STX ? by_value(B, i, n->b) : NULL;
    if (n->op == IR_STX) {
      const ByValue *x = by_value(B, i, n->c);
      if (n->fl & F_IMM || n->ty < T_I8 || !by_place(at) || !x || x->how != BY_BITS || B->nst == BY_STORES ||
          n->a == B->counter || !by_fixed(B, n->a))
        return false;
      ByStore *s = &B->st[B->nst++];
      *s = (ByStore){.cls = n->x, .base = n->a, .ins = i, .by = at->by, .off = at->off};
      memcpy(s->bit, x->bit, sizeof s->bit);
      continue;
    }
    if (n->dst == B->counter) return false;
    if (n->op != IR_LDX) {
      if (!by_compute(B, i, r)) return false;
      continue;
    }
    if (n->fl & F_IMM || n->ty < T_I8 || !at || B->nsrc == BY_SOURCES || n->a == B->counter || !by_fixed(B, n->a))
      return false;
    BySource *s = &B->src[B->nsrc];
    *s = (BySource){.cls = n->x, .base = n->a, .ins = i};
    if (at->how == BY_BITS) { // a table: all of it can be reached by the bits of the index that may be set
      const Ins *made = by_table(B, n->a);
      int bits = 64;
      while (bits && by_is(at->bit[bits - 1], 0)) bits--;
      if (!made || bits > BY_INDEX || 1u << bits > made->c || (uint64_t)made->b + made->c > e->mod->m->ndata)
        return false;
      s->table = table = true, s->bits = (uint8_t)bits, s->at = made->b, s->size = made->c;
      memcpy(s->index, at->bit, sizeof s->index);
    } else if (by_place(at)) {
      s->by = at->by, s->off = at->off;
    } else {
      return false;
    }
    r->how = BY_BITS;
    for (int j = 0; j < 8; j++) r->bit[j] = (ByBit){(uint8_t)(B->nsrc + 1), (uint8_t)j};
    by_fit(r, n->ty);
    B->nsrc++;
  }
  if (!table || !B->nst) return false;

  // The rounds of a vector read everything first and store then. So nothing that they store may be read later,
  // and what is stored twice must be the same bytes in the same order.
  for (uint32_t k = 0; k < B->nst; k++) {
    const ByStore *s = &B->st[k];
    int64_t first = s->off;
    uint32_t count = 0, seen = 0;
    for (uint32_t q = 0; q < B->nst; q++) {
      const ByStore *o = &B->st[q];
      if (o->base != s->base) {
        if (!s->cls || !o->cls || s->cls == o->cls) return false; // other lists
        continue;
      }
      if (o->by != s->by) return false;
      if (o->off < first) first = o->off;
    }
    for (uint32_t q = 0; q < B->nst; q++) {
      const ByStore *o = &B->st[q];
      if (o->base != s->base) continue;
      if (o->off - first >= s->by) return false;
      count++, seen |= 1u << (o->off - first);
    }
    if (count != s->by || seen != (1u << s->by) - 1) return false; // every byte of the round, once
    for (uint32_t q = 0; q < B->nsrc; q++) {
      const BySource *o = &B->src[q];
      if (o->base != s->base) {
        if (!o->table && (!s->cls || !o->cls || s->cls == o->cls)) return false;
        continue;
      }
      // the same list: a round reads only its own bytes, before it stores any of them
      if (o->table || o->by != s->by || o->off < first || o->off - first >= s->by || o->ins > s->ins) return false;
    }
  }
  for (uint32_t k = 0; k < B->nsrc; k++) { // the bytes of a list that one vector takes
    BySource *s = &B->src[k];
    if (s->table) continue;
    int64_t first = s->off;
    for (uint32_t q = 0; q < B->nsrc; q++) {
      const BySource *o = &B->src[q];
      if (!o->table && o->base == s->base && o->by == s->by && o->off < first) first = o->off;
    }
    s->pos = (uint32_t)((s->off - first) % s->by), s->start = s->off - s->pos;
  }
  return true;
}

static void by_put(Em *e, ByReg r) {
  if (!r.fixed) {
    P("%", r.reg);
    return;
  }
  P("<");
  for (uint32_t j = 0; j < BY_LANES; j++) P(j ? ", i8 " : "i8 ", (uint32_t)r.k);
  P(">");
}

static void by_type(Em *e) { P("<", (uint32_t)BY_LANES, " x i8> "); }

static ByReg by_op(Em *e, const char *op, ByReg a, ByReg b) {
  room(&e->t, 1024);
  const uint32_t r = ssa(e);
  P(op, " "), by_type(e), by_put(e, a), P(", "), by_put(e, b), P("\n");
  return (ByReg){.reg = r};
}

// Bytes with these bits: the pieces of each source that move by the same number of bits go together.
static ByReg by_byte(Em *e, const ByLoop *B, const ByBit bit[8]) {
  ByReg all = {.fixed = true}, ones = {.fixed = true};
  bool any = false;
  for (int j = 0; j < 8; j++)
    if (by_is(bit[j], 1)) ones.k |= (uint8_t)(1 << j);
  for (uint32_t s = 0; s < B->nsrc; s++)
    for (int d = -7; d <= 7; d++) {
      uint8_t m = 0;
      for (int j = 0; j < 8; j++)
        if (j + d >= 0 && j + d < 8 && bit[j + d].src == s + 1 && bit[j + d].bit == j) m |= (uint8_t)(1 << j);
      if (!m) continue;
      ByReg t = {.reg = B->src[s].reg};
      if (m != (uint8_t)(d >= 0 ? 0xff >> d : 0xff << -d)) t = by_op(e, "and", t, (ByReg){true, m, 0});
      if (d > 0) t = by_op(e, "shl", t, (ByReg){true, (uint8_t)d, 0});
      if (d < 0) t = by_op(e, "lshr", t, (ByReg){true, (uint8_t)-d, 0});
      all = any ? by_op(e, "or", all, t) : t;
      any = true;
    }
  return !any ? ones : ones.k ? by_op(e, "or", all, ones) : all;
}

#if defined __aarch64__
// TBL gives 0 for a place that is not in its table. So a table of more than 64 bytes is looked up in parts of 64,
// each with the place counted from its own start, and the results are joined.
static ByReg by_lookup(Em *e, const BySource *s, ByReg index) {
  const uint8_t *bytes = e->mod->m->data + s->at;
  const uint32_t entries = 1u << s->bits;
  ByReg all = {0};
  for (uint32_t from = 0; from < entries; from += 64) {
    const uint32_t tables = entries - from >= 64 ? 4 : entries > 16 ? 2 : 1;
    const ByReg x = from ? by_op(e, "sub", index, (ByReg){true, (uint8_t)from, 0}) : index;
    room(&e->t, 2048);
    const uint32_t r = ssa(e);
    P("call <16 x i8> @llvm.aarch64.neon.tbl", tables, ".v16i8(");
    for (uint32_t t = 0; t < tables; t++) {
      P("<16 x i8> <");
      for (uint32_t j = 0; j < 16; j++) {
        const uint32_t k = from + t * 16 + j;
        P(j ? ", i8 " : "i8 ", (uint32_t)(k < s->size ? bytes[k] : 0));
      }
      P(">, ");
    }
    P("<16 x i8> "), by_put(e, x), P(")\n");
    e->used.tbl |= (uint8_t)(1 << (tables - 1));
    all = from ? by_op(e, "or", all, (ByReg){.reg = r}) : (ByReg){.reg = r};
  }
  return all;
}
#else
// PSHUFB takes the low four bits of a place, and gives 0 if its bit 7 is set. A table of more than 16 bytes is
// looked up in parts of 16: the place counted from the start of a part is below 16 only inside that part, and
// 0x70 added to it, without going round at 255, sets bit 7 everywhere else. The results are joined.
static ByReg by_lookup(Em *e, const BySource *s, ByReg index) {
  const uint8_t *bytes = e->mod->m->data + s->at;
  const uint32_t entries = 1u << s->bits;
  ByReg all = {0};
  for (uint32_t from = 0; from < entries; from += 16) {
    ByReg x = from ? by_op(e, "xor", index, (ByReg){true, (uint8_t)from, 0}) : index;
    room(&e->t, 2048);
    if (entries > 16) {
      const uint32_t y = ssa(e);
      P("call <32 x i8> @llvm.uadd.sat.v32i8(<32 x i8> "), by_put(e, x), P(", <32 x i8> ");
      by_put(e, (ByReg){true, 0x70, 0}), P(")\n");
      x = (ByReg){.reg = y};
      e->used.tbl |= 2;
    }
    const uint32_t r = ssa(e);
    P("call <32 x i8> @llvm.x86.avx2.pshuf.b(<32 x i8> <");
    for (uint32_t j = 0; j < 32; j++) { // the same 16 bytes for both halves of the vector
      const uint32_t k = from + j % 16;
      P(j ? ", i8 " : "i8 ", (uint32_t)(k < s->size ? bytes[k] : 0));
    }
    P(">, <32 x i8> "), by_put(e, x), P(")\n");
    e->used.tbl |= 1;
    all = from ? by_op(e, "or", all, (ByReg){.reg = r}) : (ByReg){.reg = r};
  }
  return all;
}
#endif

static uint32_t by_address(Em *e, Val base, Val i, int64_t by, int64_t off) { // base + i * by + off
  Val x = i;
  if (by != 1) x = bin(e, "mul", x, v_int(by, T_I64));
  if (off) x = bin(e, "add", x, v_int(off, T_I64));
  const uint32_t p = ssa(e);
  P("getelementptr inbounds i8, ptr ", base, ", i64 ", x, "\n");
  return p;
}

// From two rows of `half` bytes one row of both, or their bytes in turn: a0 b0 a1 b1 ...
static uint32_t by_pair(Em *e, uint32_t half, bool turns, ByReg a, ByReg b, bool second) {
  room(&e->t, 2048);
  const uint32_t r = ssa(e);
  P("shufflevector <", half, " x i8> "), by_put(e, a), P(", <", half, " x i8> ");
  if (second)
    by_put(e, b);
  else
    P("poison");
  P(", <", half * 2, " x i32> <");
  for (uint32_t j = 0; j < half * 2; j++) {
    const uint32_t from = turns ? j / 2 + (j & 1) * half : j;
    if (from < half || second)
      P(j ? ", i32 " : "i32 ", from);
    else
      P(", i32 undef");
  }
  P(">\n");
  return r;
}

// The loop on vectors, in front of the old one, which starts at instruction `loop`.
static void put_byte_loop(Em *e, uint32_t loop) {
  ByLoop B;
  if (!e->open || !e->mod->tables || !plan_bytes(e, &B, loop)) return;
  const Ins *test = B.test;
  Val base[BY_SOURCES], to[BY_STORES];

  struct {
    uint32_t base, reg;
    int64_t by, start;
  } wide[BY_SOURCES];

  uint32_t nwide = 0;
  room(&e->t, 4096);
  P("  ; ", (uint32_t)BY_LANES, " rounds of a loop at once: bytes and tables\n");
  for (uint32_t k = 0; k < B.nsrc; k++)
    if (!B.src[k].table) base[k] = use_as(e, B.src[k].base, T_PTR);
  for (uint32_t k = 0; k < B.nst; k++) to[k] = use_as(e, B.st[k].base, T_PTR);
  room(&e->t, 4096);
  // More rounds are left than a vector takes, and the counter and its end are numbers that a list can have.
  const Val n = test->fl & F_IMM ? imm(test, T_I64) : use64(e, test->b), at = use64(e, B.counter),
            small = icmp(e, "ule", n, v_int((int64_t)1 << BY_ROUNDS, T_I64)), below = icmp(e, "ult", at, n),
            many = icmp(e, "ugt", bin(e, "sub", n, at), v_int(BY_LANES, T_I64)),
            go = bin(e, "and", bin(e, "and", small, below), many);
  P("  br i1 ", go, ", label %B", loop, ".go, label %B", loop, ".out\nB", loop, ".go:\n");
  e->epoch++;
  const Val i = use64(e, B.counter);
  for (uint32_t k = 0; k < B.nsrc; k++) {
    BySource *s = &B.src[k];
    room(&e->t, 4096);
    if (s->table) {
      s->reg = by_lookup(e, s, by_byte(e, &B, s->index)).reg;
      continue;
    }
    uint32_t w = 0;
    const uint32_t bytes = (uint32_t)(BY_LANES * s->by);
    while (w < nwide && (wide[w].base != s->base || wide[w].by != s->by || wide[w].start != s->start)) w++;
    if (w == nwide) {
      const uint32_t p = by_address(e, base[k], i, s->by, s->start);
      wide[nwide].base = s->base, wide[nwide].by = s->by, wide[nwide].start = s->start, wide[nwide++].reg = ssa(e);
      P("load <", bytes, " x i8>, ptr %", p, ", align 1, !tbaa " MD_HEAP), put_alias(e, s->cls), P("\n");
    }
    s->reg = wide[w].reg;
    if (s->by == 1) continue;
    room(&e->t, 2048);
    s->reg = ssa(e);
    P("shufflevector <", bytes, " x i8> %", wide[w].reg, ", <", bytes, " x i8> poison, <", (uint32_t)BY_LANES,
      " x i32> <");
    for (uint32_t j = 0; j < BY_LANES; j++) P(j ? ", i32 " : "i32 ", (uint32_t)(s->pos + j * s->by));
    P(">\n");
  }
  for (uint32_t k = 0; k < B.nst; k++) { // the bytes of a round side by side, as the old loop stores them
    ByStore *s = &B.st[k];
    if (s->done) continue;
    ByReg part[BY_STRIDE] = {{0}};
    int64_t first = s->off;
    for (uint32_t q = k; q < B.nst; q++)
      if (B.st[q].base == s->base && B.st[q].off < first) first = B.st[q].off;
    for (uint32_t q = k; q < B.nst; q++) {
      if (B.st[q].base != s->base) continue;
      part[B.st[q].off - first] = by_byte(e, &B, B.st[q].bit);
      B.st[q].done = true;
    }
    ByReg all = part[0];
    if (s->by == 2) all = (ByReg){.reg = by_pair(e, BY_LANES, true, part[0], part[1], true)};
    if (s->by > 2) {
      const ByReg low = {.reg = by_pair(e, BY_LANES, false, part[0], part[1], true)},
                  high = {.reg = by_pair(e, BY_LANES, false, part[2], part[3], s->by == 4)};
      const uint32_t two = 2 * BY_LANES, bytes = (uint32_t)(BY_LANES * s->by);
      room(&e->t, 8192);
      all.fixed = false, all.reg = ssa(e);
      P("shufflevector <", two, " x i8> %", low.reg, ", <", two, " x i8> %", high.reg, ", <", bytes, " x i32> <");
      for (uint32_t j = 0; j < bytes; j++) P(j ? ", i32 " : "i32 ", (uint32_t)(j % s->by * BY_LANES + j / s->by));
      P(">\n");
    }
    room(&e->t, 4096);
    const uint32_t p = by_address(e, to[k], i, s->by, first);
    if (s->by == 1)
      P("  store "), by_type(e), by_put(e, all);
    else
      P("  store <", (uint32_t)(BY_LANES * s->by), " x i8> %", all.reg);
    P(", ptr %", p, ", align 1, !tbaa " MD_HEAP), put_alias(e, s->cls), P("\n");
  }
  room(&e->t, 1024);
  const Val next = bin(e, "add", i, v_int(BY_LANES, T_I64));
  def(e, B.counter, next);
  const Val more = icmp(e, "ugt", bin(e, "sub", n, next), v_int(BY_LANES, T_I64));
  const uint32_t rules = loop_rules(e, ", !8"); // it is long enough: LLVM shall not make copies of it
  P("  br i1 ", more, ", label %B", loop, ".go, label %B", loop, ".out, !llvm.loop !", rules, "\nB", loop, ".out:\n");
  e->epoch++;
}
#else
static void put_byte_loop(Em *e, uint32_t loop) { (void)e, (void)loop; } // no such instruction is known here
#endif
