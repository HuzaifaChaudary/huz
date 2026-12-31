// llvm_jam.h - outer loops that run four rounds at once around their inner loop. Included by llvm.c.
//
//     for k in 0..n                                 for k in 0..n by 4
//       x := a[k]                                     x0, x1, x2, x3 := a[k], a[k + 1], a[k + 2], a[k + 3]
//       for j in 0..m: c[j] += x * b[k * m + j]  ->   for j in 0..m: load c[j], four products, store c[j]
//       rows += 1                                     rows += 1, four times
//
// The inner loop then loads and stores c a quarter as often, and strict sums, in which each step waits
// for the one before (s += a[k * m + j] * x[j]), run side by side. Every element and every sum still sees
// the same operations in the same order, so all results have the same bits. No size has to be known.
//
// It is done on huz's IR, before any text is made. The new loop stands in front of the old one, which does
// the last rounds. A round of the outer loop has three parts:
//   first  straight code that only computes. If a check fails there, or it jumps away (the inner loop has
//          no steps, or its checks have to be made one by one), nothing has been stored yet: the old loop
//          takes over at the first of the four rounds.
//   inner  a loop that counts the same steps in every round. It may store only at places that move with
//          the step and do not depend on the round, and no other access of the nest may touch that memory.
//          If it stores, it has no checks.
//   last   what is done with the results, one round after the other as before. The first two parts of the
//          next rounds have run by then, so they may not need anything of it.
// A check that fails in the last part stops the program after the inner loop has stored more than it used
// to. Nobody can see that: a program that stops leaves only its output.
//
// Four rounds of the loop around such a nest go together too, if they only differ in the row that they change:
//
//     for i in 0..n: for k in 0..n: ... for j in 0..m: c[i * m + j] += a[i * n + k] * b[k * m + j]
//
// Sixteen products then share four loads of b, which is read a quarter as often: if it is too large for the
// first cache, that decides. If that needs too many registers it is two rounds. If there are registers left,
// six rounds of k go together as long as ten are to come (SIX), then four: that saves loads and stores of c.
// The rows must not overlap, which is known if j goes from 0 to at most the factor of i.
// Whatever may fail is tried for all rounds of k before anything is stored. If something would, or the inner
// loop has no steps, the old loops go on at the first of these rounds.
//
// This rule and the one in llvm_lanes.h run parts of rounds which an earlier round may prevent. So what
// the front end calls safe must be safe there too. It is: that follows from the types and ranges of
// expressions, from the length of a list or from a test in front of the loop, and never from a check
// that an earlier round has made.

enum {
  JAM = 4,
  JAM_FIRST = 100,
  JAM_INNER = 48,
  JAM_LAST = 48,
  JAM_VALUES = 256,
  JAM_NESTS = 16,
  WIDE = 4,
  SIX = 6,
  SIX_FROM = 10
};

enum { IN_FIRST = 1, IN_INNER = 2, IN_LAST = 4 };

typedef struct {     // what is known about a value, to compare addresses
  uint8_t op, ty, x; // equal operations on equal values are one value; V_ALONE is equal to nothing
  bool round, step;  // it may differ from round to round; from step to step
  bool even;         // every step changes it by the same amount:
  int64_t by;
  uint32_t a, b; // values
  int64_t imm;
} JamValue;

enum { V_ALONE = 0xff, V_OUTSIDE = 0xfe, V_COUNT = 0xfd };

typedef struct { // memory that an instruction reads or writes: base + index * size + offset
  uint32_t base, index;
  int64_t off;
  uint8_t ty, class;
} JamPlace;

typedef struct {
  const IrFunc *f;
  uint32_t loop, end;                                          // LOOP and ENDLOOP of the outer loop
  uint32_t in, out;                                            // and of the inner one
  uint32_t first[JAM_FIRST], nfirst, inner[JAM_INNER], ninner; // the instructions of these parts
  uint32_t last, latch; // the last part is [last, latch), then comes the counting
  uint32_t iv, j;       // the counters of the two loops
  uint32_t by;          // each round adds this to iv
  uint8_t *in_part;     // by vreg: the parts that write it
  uint8_t *state;       // by vreg: SEEN, CHAINED, CARRIED
  uint32_t *id;         // by vreg: the number of its value now
  JamValue value[JAM_VALUES];
  uint32_t nvalue;
  bool full;                 // there are more values than that: give up
  JamPlace place[JAM_INNER]; // of the instructions in inner
  uint32_t hold[JAM_INNER];  // for loads and stores: 1 + the first store to the same place, or 0
  bool stores, checks;       // in the inner loop

  struct { // the loop around it, some rounds of which go together, or end == 0
    uint32_t loop, end, latch, iv, by;
    uint32_t wide;                 // how many: WIDE, or half of it
    uint32_t rounds;               // of the middle loop that go together at most: SIX or JAM
    uint32_t pre[JAM_FIRST], npre; // what a round does in front of the nest
    bool *late; // by instruction of the first part: it needs something from memory, so it is not tried
  } up;
} Jam;

enum { SEEN = 1, CHAINED = 2, CARRIED = 4 }; // written in this round; its first part adds to it; the inner loop does

static inline bool is_branch(const Ins *n) { return n->op == IR_JCC || n->op == IR_JNZ || n->op == IR_JZ; }

static inline bool is_quiet(const Ins *n) { return n->op == IR_LABEL || n->op == IR_NOP || n->op == IR_PREFETCH; }

static inline bool is_load(const Ins *n) { return n->op == IR_LD || n->op == IR_LDX; }

static inline bool is_store(const Ins *n) { return n->op == IR_ST || n->op == IR_STX; }

// ---------------------------------------------------------------- checks
// Can n fail? And if so, is there a jump that says the same?
static bool has_check(const Ins *n) {
  if (n->fl & F_SAFE) return false;
  switch (n->op) {
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_NEG:
  case IR_BOUND:
  case IR_TRAPIF: return true;
  case IR_DIV:
  case IR_REM: return !(n->fl & F_IMM) || n->b + 1 < 2;
  case IR_SHL:
  case IR_SHR: return !(n->fl & F_IMM) || n->b >= (uint32_t)BITS[n->ty];
  case IR_CAST: return !ty_is_float(n->ty) && !(n->fl & F_WRAP);
  default: return false;
  }
}

static bool can_test(const Ins *n) {
  switch (n->op) {
  case IR_DIV:
  case IR_REM:
  case IR_SHL:
  case IR_SHR: return !(n->fl & F_IMM);
  case IR_CAST: return !ty_is_float(n->x) && n->x != T_PTR && n->ty != T_PTR && n->ty != T_BOOL;
  default: return true;
  }
}

// ---------------------------------------------------------------- the shape
// Find the three parts. Only the way through the nest that a normal round takes counts.
static bool read_jam(Jam *J, const uint32_t *label_at) {
  const Ins *c = J->f->code, *test = &c[J->end - 1], *step = test - 1;
  if (J->end - J->loop < 8 || c[J->loop].a == 1 || c[J->loop + 1].op != IR_LABEL) return false;
  if (test->op != IR_JCC || test->c != c[J->loop + 1].a || test->x != CC_LT || test->fl & F_NOT || test->ty >= T_BOOL)
    return false;
  if (step->op != IR_ADD || step->dst != test->a || step->a != step->dst ||
      (step->fl & (F_IMM | F_SAFE)) != (F_IMM | F_SAFE) || step->b - 1 > 63)
    return false;
  J->iv = step->dst, J->by = step->b, J->latch = J->end - 2;
  uint32_t i = J->loop + 2;
  for (;; i++) {
    const Ins *n = &c[i];
    if (i >= J->latch) return false;
    if (n->op == IR_LOOP) break;
    if (is_quiet(n)) continue;
    if (n->op == IR_JMP) {
      if (label_at[n->a] <= i || label_at[n->a] >= J->latch) return false;
      i = label_at[n->a];
      continue;
    }
    if (!only_computes(n) || n->op == IR_TRAP || n->op == IR_RT || (has_check(n) && !can_test(n)) ||
        J->nfirst == JAM_FIRST)
      return false;
    J->first[J->nfirst++] = i;
  }
  J->in = i, J->out = loop_end(J->f, i);
  if (c[i].a == 1 || J->out - i < 4 || J->out >= J->latch || c[i + 1].op != IR_LABEL) return false;
  test = &c[J->out - 1], step = test - 1;
  if (test->op != IR_JCC || test->c != c[i + 1].a || test->ty >= T_BOOL) return false;
  if (step->op != IR_ADD || step->dst != test->a || step->a != step->dst ||
      (step->fl & (F_IMM | F_SAFE)) != (F_IMM | F_SAFE) || !step->b)
    return false;
  J->j = step->dst;
  for (i += 2; i < J->out - 2; i++) {
    const Ins *n = &c[i];
    if (is_quiet(n)) continue;
    if (is_store(n))
      J->stores = true;
    else if (!only_computes(n) || is_branch(n) || n->op == IR_JMP || n->op == IR_TRAP || n->op == IR_RT ||
             n->op == IR_LOOP)
      return false;
    if (has_check(n)) {
      if (!can_test(n)) return false;
      J->checks = true;
    }
    if (J->ninner == JAM_INNER) return false;
    J->inner[J->ninner++] = i;
  }
  if (J->stores && J->checks) return false;
  i = J->out + 1;
  if (c[i].op == IR_JMP) i = label_at[c[i].a];
  if (i <= J->out || i > J->latch || J->latch - i > JAM_LAST) return false;
  J->last = i;
  for (; i < J->latch; i++) { // it may branch, but not leave
    const Ins *n = &c[i];
    uint32_t to = target(n);
    if (n->op == IR_LOOP || n->op == IR_RET || n->op == IR_SWITCH ||
        (to != NONE && (label_at[to] <= i || label_at[to] >= J->latch)))
      return false;
  }
  return true;
}

// ---------------------------------------------------------------- vregs
static uint32_t writes(const IrFunc *f, const Ins *n, uint32_t v[], uint32_t max) { // or max + 1
  uint32_t k = 0, o = OPND[n->op];
  if (o & DD) v[k++] = n->dst;
  if (o & DA) v[k++] = n->a;
  if (o & DB) v[k++] = n->b;
  if (o & DC) v[k++] = n->c;
  if (n->op != IR_CALL && n->op != IR_RT) return k;
  uint32_t na = n->c & 0xffff, nr = n->c >> 16;
  if (nr > max) return max + 1;
  for (; k < nr; k++) v[k] = f->extra[n->b + na + k];
  return k;
}

static bool mark_writes(Jam *J, uint32_t i, uint8_t part) {
  uint32_t v[32], n = writes(J->f, &J->f->code[i], v, 32);
  if (n > 32) return false;
  while (n-- > 0) J->in_part[v[n]] |= part;
  return true;
}

// Go through one part in order. What a round needs of the round before must come from the first part alone.
static bool follow(Jam *J, uint32_t i, uint8_t part) {
  uint32_t v[32], n = reads(J->f, &J->f->code[i], v, 32);
  if (n > 32) return false;
  while (n-- > 0) {
    uint8_t in = J->in_part[v[n]], *s = &J->state[v[n]];
    if (!in || v[n] == J->iv || *s & SEEN) continue;
    if (part != IN_FIRST || in != IN_FIRST) return false;
    *s |= CHAINED;
  }
  n = writes(J->f, &J->f->code[i], v, 32);
  while (n-- > 0) J->state[v[n]] |= SEEN;
  return true;
}

static bool sort_vregs(Jam *J) {
  const IrFunc *f = J->f;
  const Ins *c = f->code;
  for (uint32_t k = 0; k < J->nfirst; k++) mark_writes(J, J->first[k], IN_FIRST);
  for (uint32_t k = 0; k < J->ninner; k++) mark_writes(J, J->inner[k], IN_INNER);
  for (uint32_t i = J->last; i < J->latch; i++)
    if (!mark_writes(J, i, IN_LAST)) return false;
  const Ins *test = &c[J->end - 1];
  if (J->in_part[J->iv] || J->in_part[J->j] != IN_FIRST || (!(test->fl & F_IMM) && J->in_part[test->b])) return false;
  J->in_part[J->j] |= IN_INNER;
  for (uint32_t k = 0; k < J->nfirst; k++)
    if (!follow(J, J->first[k], IN_FIRST)) return false;
  // Values that the inner loop hands from step to step.
  for (uint32_t k = 0; k < J->ninner; k++) {
    uint32_t v[4], n = reads(f, &c[J->inner[k]], v, 4);
    while (n-- > 0)
      if (J->in_part[v[n]] & IN_INNER && !(J->state[v[n]] & 8)) J->state[v[n]] |= CARRIED;
    n = writes(f, &c[J->inner[k]], v, 4);
    while (n-- > 0) J->state[v[n]] |= 8;
  }
  for (uint32_t k = 0; k < J->ninner; k++)
    if (!follow(J, J->inner[k], IN_INNER)) return false;
  // The last part writes to its own copy of what the others write, or to vregs that only it knows.
  return !(J->state[J->j] & CHAINED);
}

// ---------------------------------------------------------------- values and addresses
static uint32_t jam_value(Jam *J, JamValue v) {
  for (uint32_t k = 1; v.op != V_ALONE && k <= J->nvalue; k++) {
    const JamValue *w = &J->value[k];
    if (w->op == v.op && w->ty == v.ty && w->x == v.x && w->a == v.a && w->b == v.b && w->imm == v.imm) return k;
  }
  if (J->nvalue + 1 >= JAM_VALUES) return J->full = true, 0;
  J->value[++J->nvalue] = v;
  return J->nvalue;
}

static uint32_t value_of(Jam *J, uint32_t v) {
  if (!J->id[v])
    J->id[v] = jam_value(J, (JamValue){.op = V_OUTSIDE, .a = v, .round = v == J->iv || J->in_part[v], .even = true});
  return J->id[v];
}

static void follow_value(Jam *J, const Ins *n, const bool *stored) {
  uint32_t o = OPND[n->op];
  bool imm = n->fl & F_IMM;
  if (!(o & DD)) return;
  bool ua = o & UA, ub = o & UB && !imm, uc = o & UC, over = false;
  uint32_t a = ua ? value_of(J, n->a) : 0, b = ub ? value_of(J, n->b) : 0, c = uc ? value_of(J, n->c) : 0;
  JamValue *x = &J->value[a], *y = &J->value[b], *z = &J->value[c],
           v = {.op = n->op, .ty = n->ty, .x = n->x, .a = a, .b = b, .imm = imm ? (int32_t)n->b : 0};
  v.round = (ua && x->round) || (ub && y->round) || (uc && z->round);
  v.step = (ua && x->step) || (ub && y->step) || (uc && z->step);
  v.even = !v.step;
  bool linear = (!ua || x->even) && (!ub || y->even);
  switch (n->op) {
  case IR_MOV: J->id[n->dst] = a; return;
  case IR_ICONST: v.imm = (int64_t)canon((uint64_t)n->c << 32 | n->b, n->ty); break;
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_ADDW:
  case IR_SUBW:
  case IR_MULW: {
    int k = n->op <= IR_MUL ? n->op - IR_ADD : n->op - IR_ADDW;
    v.op = (uint8_t)(IR_ADDW + k); // a check does not change the value
    if (BITS[n->ty] == 64) v.ty = T_I64;
    if (k != 1 && ub && a > b) v.a = b, v.b = a;
    if (!v.step || !linear || (n->op >= IR_ADDW && BITS[n->ty] < 64)) break; // what wraps around does not move evenly
    if (k == 0)
      over = __builtin_add_overflow(x->by, ub ? y->by : 0, &v.by);
    else if (k == 1)
      over = __builtin_sub_overflow(x->by, ub ? y->by : 0, &v.by);
    else if (imm)
      over = __builtin_mul_overflow(x->by, (int64_t)(int32_t)n->b, &v.by);
    else
      over = true;
    v.even = !over;
    break;
  }
  case IR_LEA:
    v.x = 0,
    v.imm = (int64_t)((uint64_t)v.imm * (uint64_t)(int64_t)(int32_t)n->c); // the offset, or the size of an element
    if (!imm) v.imm = (int32_t)n->c;
    v.ty = imm ? T_U64 : T_PTR;
    if (!v.step || !linear) break;
    if (!imm) over = __builtin_mul_overflow(y->by, (int64_t)(int32_t)n->c, &v.by);
    v.even = !over && !__builtin_add_overflow(x->by, v.by, &v.by);
    break;
  case IR_CAST:
    if (ty_is_float(n->ty) || ty_is_float(n->x) || n->fl & F_WRAP || !v.step || !linear) break;
    v.even = true, v.by = x->by; // the same number
    break;
  case IR_LD:
  case IR_LDX:
    v.imm = n->op == IR_LD ? (int32_t)n->c : v.imm;
    if (!n->x || stored[n->x] || stored[0]) v.op = V_ALONE, v.round = v.step = true, v.even = false;
    break;
  case IR_FMA:
  case IR_FMS:
  case IR_SEL:
  case IR_ADDF:
  case IR_SUBF:
  case IR_MULF:
  case IR_DATA:
  case IR_FCONST: v.op = V_ALONE; break; // there are more operands
  default: break;
  }
  if ((ua && !a) || (ub && !b) || (uc && !c)) v.op = V_ALONE;
  J->id[n->dst] = jam_value(J, v);
  if (o & DC) J->id[n->c] = jam_value(J, (JamValue){.op = V_ALONE, .round = v.round, .step = v.step, .even = !v.step});
}

static JamPlace place_of(Jam *J, const Ins *n) {
  JamPlace p = {.base = value_of(J, n->a), .ty = n->ty, .class = n->x};
  if (n->op == IR_LD || n->op == IR_ST)
    p.off = (int32_t)n->c;
  else if (n->fl & F_IMM)
    p.off = (int64_t)(int32_t)n->b * ty_size(n->ty);
  else
    p.index = value_of(J, n->b);
  return p;
}

static bool same_place(const JamPlace *p, const JamPlace *q) {
  return p->base && p->base == q->base && p->index == q->index && p->off == q->off && p->ty == q->ty;
}

// Does the place move with every step by at least its size, and is it the same in every round?
static bool moves(const Jam *J, const JamPlace *p) {
  const JamValue *b = &J->value[p->base], *x = &J->value[p->index];
  int64_t by, size = ty_size(p->ty);
  if (!p->base || b->round || !b->even || (p->index && (x->round || !x->even))) return false;
  if (__builtin_mul_overflow(p->index ? x->by : 0, size, &by) || __builtin_add_overflow(by, b->by, &by)) return false;
  return by >= size || by <= -size;
}

// Does the value depend on the counter of the loop around the nest?
static bool by_row(const Jam *J, uint32_t value) {
  const JamValue *v = &J->value[value];
  if (!value || v->op == V_COUNT || v->op == IR_ICONST) return false;
  if (v->op == V_ALONE) return true;
  if (v->op == V_OUTSIDE) return v->a == J->up.iv;
  return by_row(J, v->a) || by_row(J, v->b);
}

// Do two rounds of the loop around the nest store in different places, and does everything else that they
// need stay the same? start, end: of the inner loop.
static bool rows_apart(const Jam *J, uint32_t start, uint32_t end, const bool *stored) {
  const Ins *c = J->f->code, *test = &c[J->out - 1];
  if (by_row(J, start) || by_row(J, end) || J->value[start].op != IR_ICONST || J->value[start].imm < 0) return false;
  for (uint32_t k = 0; k < J->up.npre; k++) {
    const Ins *n = &c[J->up.pre[k]];
    if (is_load(n) && (!n->x || stored[n->x])) return false;
  }
  for (uint32_t k = 0; k < J->ninner; k++) {
    if (!is_store(&c[J->inner[k]])) continue;
    const JamPlace *p = &J->place[k];
    const JamValue *sum = &J->value[p->index];
    if (by_row(J, p->base) || sum->op != IR_ADDW || sum->ty != T_I64 || !sum->a || !sum->b) return false;
    uint32_t row = J->value[sum->a].op == V_COUNT ? sum->b : sum->a, step = row == sum->a ? sum->b : sum->a;
    const JamValue *times = &J->value[row];
    if (J->value[step].op != V_COUNT || times->op != IR_MULW || times->ty != T_I64) return false;
    // The factor of the counter: a value, or a number. The inner loop may not get further than that.
    uint32_t factor = 0;
    int64_t number = times->imm;
    if (!times->b) {
      if (J->value[times->a].op != V_OUTSIDE || J->value[times->a].a != J->up.iv) return false;
    } else {
      bool first = J->value[times->a].op == V_OUTSIDE && J->value[times->a].a == J->up.iv;
      factor = first ? times->b : times->a;
      const JamValue *i = &J->value[first ? times->a : times->b];
      if (i->op != V_OUTSIDE || i->a != J->up.iv || by_row(J, factor)) return false;
      if (J->value[factor].op == IR_ICONST) number = J->value[factor].imm, factor = 0;
    }
    if (factor) {
      if (factor != end) return false;
    } else if (end ? J->value[end].op != IR_ICONST || J->value[end].imm > number : (int64_t)(int32_t)test->b > number)
      return false;
  }
  return true;
}

// Is every access that a round makes earlier or later than before one that nobody else is interested in?
static bool check_memory(Jam *J) {
  const Ins *c = J->f->code;
  bool stored[256] = {false}, loaded[256] = {false}, late[256] = {false}, any = false, wild = false;
  for (uint32_t k = 0; k < J->nfirst; k++)
    if (is_load(&c[J->first[k]])) loaded[c[J->first[k]].x] = any = true;
  for (uint32_t k = 0; k < J->ninner; k++) {
    const Ins *n = &c[J->inner[k]];
    if (is_store(n)) stored[n->x] = any = true;
    if (is_load(n)) any = true;
  }
  bool written[256];
  memcpy(written, stored, sizeof written);
  for (uint32_t i = J->last; i < J->latch; i++) {
    const Ins *n = &c[i];
    if (is_load(n))
      late[n->x] = true;
    else if (is_store(n))
      late[n->x] = written[n->x] = true;
    else if (n->op == IR_RT && (n->a == RT_out_str || n->a == RT_check_fail))
      late[0] = true; // reads a text
    else if ((n->op == IR_CALL && !(n->x & CALL_QUIET)) ||
             (n->op == IR_RT && (n->a < RT_out_str || n->a > RT_out_bool)))
      wild = true;
    // GROW, NEW and DEL touch only blocks that the other parts do not know, or do not know any more: the
    // address of a list that grows here is written here, so the first two parts may not read it.
  }
  if (wild && any) return false;
  if (stored[0]) return false;
  for (int x = 1; x < 256; x++)
    if (stored[x] && (loaded[x] || loaded[0] || late[x] || late[0])) return false;

  uint32_t k_from = 0, k_to = 0;
  if (J->up.end) {
    for (uint32_t k = 0; k < J->up.npre; k++) follow_value(J, &c[J->up.pre[k]], written);
    k_from = value_of(J, J->iv), k_to = c[J->end - 1].fl & F_IMM ? 0 : value_of(J, c[J->end - 1].b);
    J->id[J->iv] = 0;
  }
  for (uint32_t k = 0; k < J->nfirst; k++) follow_value(J, &c[J->first[k]], written);
  const Ins *test = &c[J->out - 1];
  uint32_t start = value_of(J, J->j), end = test->fl & F_IMM ? 0 : value_of(J, test->b);
  if (!start || J->value[start].round ||
      (!(test->fl & F_IMM) && (!end || J->value[end].round || J->in_part[test->b] & IN_INNER)))
    return false;
  // Few steps that are known: LLVM writes them all out, which is better.
  const JamValue *s = &J->value[start], *e = &J->value[end];
  if (s->op == IR_ICONST && (!end || e->op == IR_ICONST)) {
    __int128 way = (__int128)(end ? e->imm : (int64_t)(int32_t)test->b) - s->imm, by = (int32_t)test[-1].b;
    if (way / by < 8) return false;
  }
  for (uint32_t k = 0; k < J->ninner; k++) { // what they are at the start of any step
    uint32_t v[4], n = writes(J->f, &c[J->inner[k]], v, 4);
    while (n-- > 0)
      if (J->state[v[n]] & CARRIED) J->id[v[n]] = jam_value(J, (JamValue){.op = V_ALONE, .round = true, .step = true});
  }
  J->id[J->j] = jam_value(J, (JamValue){.op = V_COUNT, .step = true, .even = true, .by = (int32_t)test[-1].b});
  for (uint32_t k = 0; k < J->ninner; k++) {
    const Ins *n = &c[J->inner[k]];
    if (is_load(n) || is_store(n)) J->place[k] = place_of(J, n);
    follow_value(J, n, written);
  }
  for (uint32_t k = 0; k < J->ninner; k++) {
    if (!is_store(&c[J->inner[k]])) continue;
    if (!moves(J, &J->place[k])) return false;
    uint32_t to = k;
    for (uint32_t q = 0; q < J->ninner; q++) {
      const Ins *n = &c[J->inner[q]];
      if (!(is_load(n) || is_store(n)) || (n->x && n->x != J->place[k].class)) continue;
      if (!same_place(&J->place[q], &J->place[k])) return false;
      if (is_store(n) && q < to) to = q;
    }
    for (uint32_t q = 0; q < J->ninner; q++) {
      const Ins *n = &c[J->inner[q]];
      if ((is_load(n) || is_store(n)) && (!n->x || n->x == J->place[k].class)) J->hold[q] = to + 1;
    }
  }
  if (J->full) return false;
  if (J->up.end && !(k_from && (k_to || c[J->end - 1].fl & F_IMM) && !by_row(J, k_from) && !by_row(J, k_to) &&
                     rows_apart(J, start, end, stored)))
    J->up.end = 0;
  // The last part may not change what the first two of the next rounds have read already.
  for (uint32_t i = J->last; i < J->latch; i++) {
    const Ins *n = &c[i];
    if (!is_store(n)) continue;
    if (!n->x && any) return false;
    if (loaded[n->x] || loaded[0]) return false;
    for (uint32_t k = 0; k < J->ninner; k++)
      if (is_load(&c[J->inner[k]]) && (!c[J->inner[k]].x || c[J->inner[k]].x == n->x)) return false;
  }
  return true;
}

// Find the loop around the nest, if two of its rounds can go together as far as its shape tells.
static bool read_up(Jam *J, uint32_t loop, const uint32_t *label_at) {
  const IrFunc *f = J->f;
  const uint32_t end = loop_end(f, loop);
  const Ins *c = f->code, *test = &c[end - 1], *step = test - 1;
  if (end - loop < 8 || c[loop].a == 1 || c[loop + 1].op != IR_LABEL) return false;
  if (test->op != IR_JCC || test->c != c[loop + 1].a || test->x != CC_LT || test->fl & F_NOT || test->ty >= T_BOOL)
    return false;
  if (step->op != IR_ADD || step->dst != test->a || step->a != step->dst ||
      (step->fl & (F_IMM | F_SAFE)) != (F_IMM | F_SAFE) || step->b - 1 > 63)
    return false;
  J->up.iv = step->dst, J->up.by = step->b, J->up.loop = loop, J->up.latch = end - 2, J->up.npre = 0;
  for (uint32_t i = loop + 2; i != J->loop; i++) {
    const Ins *n = &c[i];
    if (i > J->loop || n->op == IR_LOOP) return false;
    if (is_quiet(n)) continue;
    if (n->op == IR_JMP) {
      if (label_at[n->a] <= i || label_at[n->a] >= J->loop) return false;
      i = label_at[n->a];
      continue;
    }
    if (!only_computes(n) || n->op == IR_TRAP || n->op == IR_RT || (has_check(n) && !can_test(n)) ||
        J->up.npre == JAM_FIRST)
      return false;
    J->up.pre[J->up.npre++] = i;
  }
  for (uint32_t i = J->end + 1; i < J->up.latch; i++)
    if (!is_quiet(&c[i]) && c[i].op != IR_JMP) return false;
  J->up.end = end;
  return true;
}

// Do the parts of the nest allow it too? Everything that they write belongs to one round of the loop around it.
static bool fits_up(Jam *J) {
  const IrFunc *f = J->f;
  const Ins *c = f->code, *test = &c[J->up.end - 1];
  if (!J->stores) return false;
  for (uint32_t i = J->last; i < J->latch; i++)
    if (!is_quiet(&c[i]) && c[i].op != IR_JMP) return false;
  for (uint32_t v = 1; v < f->nvreg; v++)
    if (v != J->j && J->state[v] & (CHAINED | CARRIED)) return false;
  bool *ours = xzalloc(f->nvreg), ok = true;
  uint32_t r[64];
  for (uint32_t i = J->up.loop; ok && i < J->up.latch; i++) {
    uint32_t n = writes(f, &c[i], r, 64);
    ok = n <= 64;
    while (ok && n-- > 0) ours[r[n]] = true;
  }
  ok = ok && !ours[J->up.iv] && (test->fl & F_IMM || !ours[test->b]);
  for (uint32_t i = 0; ok && i < f->ncode; i++) {
    if (i == J->up.loop) i = J->up.end;
    uint32_t n = writes(f, &c[i], r, 64);
    ok = n <= 64;
    while (ok && n-- > 0) ok = !ours[r[n]];
    if (!ok || (n = reads(f, &c[i], r, 64)) > 64) ok = false;
    while (ok && n-- > 0) ok = !ours[r[n]];
  }
  // What is tried in front of the nest may not need anything from memory: that is not read twice.
  memset(ours, 0, f->nvreg);
  J->up.late = xzalloc(J->nfirst + 1);
  for (uint32_t k = 0; ok && k < J->nfirst; k++) {
    const Ins *n = &c[J->first[k]];
    bool late = is_load(n);
    uint32_t m = reads(f, n, r, 64);
    ok = m <= 64;
    while (ok && m-- > 0) late |= ours[r[m]];
    if (late && !is_load(n) && (has_check(n) || is_branch(n))) ok = false;
    m = ok ? writes(f, n, r, 64) : 0;
    while (m-- > 0) ours[r[m]] = late;
    J->up.late[k] = late;
  }
  free(ours);
  return ok;
}

// Four rounds together, or two if the vectors would not fit into 32 registers; and how many of the middle loop.
static void how_wide(Jam *J) {
  const IrFunc *f = J->f;
  uint32_t kept = 0, shared = 0, each = 0, v[4];
  bool *seen = xzalloc(f->nvreg);
  for (uint32_t k = 0; k < J->ninner; k++) {
    const Ins *n = &f->code[J->inner[k]];
    if (J->hold[k] == k + 1) kept++;
    if (is_load(n) && !J->hold[k]) shared++;
    for (uint32_t i = reads(f, n, v, 4); i-- > 0;)
      if (J->in_part[v[i]] == IN_FIRST && ty_is_float(f->vty[v[i]]) && !seen[v[i]]) seen[v[i]] = true, each++;
  }
  free(seen);
  J->up.wide = WIDE * kept + WIDE * JAM * each + JAM * shared + JAM <= 32 ? WIDE : WIDE / 2;
  // The rows are done one after the other, so what a row keeps needs its registers only for a moment.
  J->up.rounds = kept && each && kept + J->up.wide * SIX * each + SIX * shared < 32 ? SIX : JAM;
}

// It pays if the inner loop loads something that is the same in both rounds.
static bool up_pays(Jam *J) {
  for (uint32_t k = 0; k < J->ninner; k++)
    if (is_load(&J->f->code[J->inner[k]]) && !J->hold[k] && !by_row(J, J->place[k].base) &&
        !by_row(J, J->place[k].index))
      return true;
  return false;
}

// It pays if the inner loop changes memory that every round changes, or adds up strictly in floats.
static bool jam_pays(const Jam *J) {
  const Ins *c = J->f->code;
  for (uint32_t k = 0; k < J->ninner; k++) {
    const Ins *n = &c[J->inner[k]];
    if (is_load(n) && J->hold[k]) return true;
    if (OPND[n->op] & DD && ty_is_float(J->f->vty[n->dst]) && J->state[n->dst] & CARRIED && !(n->fl & F_RELAX) &&
        n->op != IR_MOV)
      return true;
  }
  return false;
}

// ---------------------------------------------------------------- the new loop
typedef struct {
  Copy *c;
  const Jam *J;
  uint32_t *map[SIX * WIDE]; // by vreg: its copy for this round, or 0
  uint32_t line;
} JamOut;

static uint32_t jam_vreg(Copy *c, int ty) {
  if (c->f.nvreg == c->vregcap) c->f.vty = xrealloc(c->f.vty, c->vregcap = c->vregcap * 2 + 64);
  c->f.vty[c->f.nvreg] = (uint8_t)ty;
  return c->f.nvreg++;
}

static void jam_ins(JamOut *o, int op, int ty, uint32_t dst, uint32_t a, uint32_t b, uint32_t c, int x, int fl) {
  copy_ins(o->c, (Ins){.op = (uint8_t)op,
                       .ty = (uint8_t)ty,
                       .x = (uint8_t)x,
                       .fl = (uint8_t)fl,
                       .dst = dst,
                       .a = a,
                       .b = b,
                       .c = c,
                       .line = o->line});
}

static uint32_t jam_const(JamOut *o, int ty, int64_t v) {
  uint32_t d = jam_vreg(o->c, ty);
  jam_ins(o, IR_ICONST, ty, d, 0, (uint32_t)v, (uint32_t)((uint64_t)v >> 32), 0, 0);
  return d;
}

// The same instruction on the vregs of round m. Its labels, if any, stay.
static Ins for_round(JamOut *o, Ins n, uint32_t m) {
  const uint32_t *map = o->map[m];
  uint32_t u = OPND[n.op];
#define OF(v) (map[v] ? map[v] : (v))
  if (u & (UA | DA)) n.a = OF(n.a);
  if (u & (UB | DB) && !(n.fl & F_IMM)) n.b = OF(n.b);
  if (u & (UC | DC)) n.c = OF(n.c);
  if (u & DD) n.dst = OF(n.dst);
  if (n.op == IR_CALL || n.op == IR_RT) {
    uint32_t count = (n.c & 0xffff) + (n.c >> 16), at = n.b;
    n.b = copy_extra(o->c, o->J->f->extra + at, count, 0);
    for (uint32_t k = 0; k < count; k++) o->c->f.extra[n.b + k] = OF(o->c->f.extra[n.b + k]);
  }
#undef OF
  return n;
}

// An instruction of the first two parts. Instead of failing it jumps to the old loop.
static void put_checked(JamOut *o, Ins n, uint32_t m, uint32_t old) {
  bool fails = has_check(&n);
  o->line = n.line;
  n = for_round(o, n, m);
  if (is_branch(&n)) {
    n.c = old, n.fl = (uint8_t)((n.fl & ~F_LIKELY) | F_UNLIKELY);
  } else if (n.op == IR_BOUND) {
    n.op = IR_JCC, n.ty = T_U64, n.x = CC_GE, n.c = old, n.fl |= F_UNLIKELY;
  } else if (n.op == IR_TRAPIF) {
    n = (Ins){.op = IR_JNZ, .ty = T_BOOL, .a = n.a, .c = old, .fl = F_UNLIKELY, .line = n.line};
  } else if (fails) {
    switch (n.op) {
    case IR_ADD:
    case IR_SUB:
    case IR_MUL:
    case IR_NEG: {
      uint32_t bad = jam_const(o, T_BOOL, 0);
      if (n.op == IR_NEG) n.b = n.a, n.a = jam_const(o, n.ty, 0), n.op = IR_SUB;
      n.op = (uint8_t)(n.op - IR_ADD + IR_ADDF), n.c = bad;
      copy_ins(o->c, n);
      jam_ins(o, IR_JNZ, T_BOOL, 0, bad, 0, old, 0, F_UNLIKELY);
      return;
    }
    case IR_DIV:
    case IR_REM:
      jam_ins(o, IR_JCC, n.ty, 0, n.b, 0, old, CC_EQ, F_IMM | F_UNLIKELY);
      if (ty_is_signed(n.ty)) jam_ins(o, IR_JCC, n.ty, 0, n.b, (uint32_t)-1, old, CC_EQ, F_IMM | F_UNLIKELY);
      break;
    case IR_SHL:
    case IR_SHR: jam_ins(o, IR_JCC, T_U64, 0, n.b, (uint32_t)BITS[n.ty], old, CC_GE, F_IMM | F_UNLIKELY); break;
    default: { // a cast between integers
      Range from = type_range(n.x), to = type_range(n.ty);
      if (to.lo > from.lo) jam_ins(o, IR_JCC, n.x, 0, n.a, jam_const(o, n.x, (int64_t)to.lo), old, CC_LT, F_UNLIKELY);
      if (to.hi < from.hi) jam_ins(o, IR_JCC, n.x, 0, n.a, jam_const(o, n.x, (int64_t)to.hi), old, CC_GT, F_UNLIKELY);
    }
    }
    n.fl |= F_SAFE;
  }
  copy_ins(o->c, n);
}

// How many rounds are left? As a number of 64 bits: end - iv.
static uint32_t put_left(JamOut *o, const Ins *test) {
  uint32_t iv = o->J->iv, left = jam_vreg(o->c, T_I64), end, now = iv;
  if (test->fl & F_IMM)
    end = jam_const(o, T_I64, (int32_t)test->b);
  else
    end = test->b;
  if (BITS[test->ty] < 64) {
    now = jam_vreg(o->c, T_I64);
    jam_ins(o, IR_CAST, T_I64, now, iv, 0, 0, test->ty, 0);
    if (!(test->fl & F_IMM)) end = jam_vreg(o->c, T_I64), jam_ins(o, IR_CAST, T_I64, end, test->b, 0, 0, test->ty, 0);
  }
  jam_ins(o, IR_SUBW, T_I64, left, end, now, 0, 0, 0);
  return left;
}

// Who else reads what the parts write? The code behind the loop, and the ways through a round of the old
// loop that the new one does not take: they may want a value of the round before.
static uint8_t *read_elsewhere(const Jam *J) {
  const IrFunc *f = J->f;
  uint8_t *by = xzalloc(f->nvreg);
  uint32_t a = 0, b = 0, v[64];
  for (uint32_t i = 0; i < f->ncode; i++) {
    if (a < J->nfirst && i == J->first[a]) {
      a++;
      continue;
    }
    if (b < J->ninner && i == J->inner[b]) {
      b++;
      continue;
    }
    if (i >= J->last && i < J->latch) continue;
    uint32_t n = reads(f, &f->code[i], v, 64);
    if (n > 64) memset(by, 1, f->nvreg), n = 0;
    while (n-- > 0) by[v[n]] = 1;
  }
  return by;
}

// One step of the inner loop for these rounds. old: where to go if a check fails; NONE: they have been tried.
static void put_steps(JamOut *o, const Jam *J, uint32_t from, uint32_t rounds, uint32_t *hold, bool *full,
                      uint32_t old) {
  for (uint32_t m = from; m < from + rounds; m++)
    for (uint32_t k = 0; k < J->ninner; k++) {
      Ins n = J->f->code[J->inner[k]];
      uint32_t h = J->hold[k];
      if (!h) {
        if (old == NONE)
          o->line = n.line, copy_ins(o->c, for_round(o, n, m));
        else
          put_checked(o, n, m, old);
        continue;
      }
      n = for_round(o, n, m), o->line = n.line;
      if (is_load(&n)) {
        if (full[h - 1])
          jam_ins(o, IR_MOV, n.ty, n.dst, hold[h - 1], 0, 0, 0, 0);
        else
          copy_ins(o->c, n), jam_ins(o, IR_MOV, n.ty, hold[h - 1], n.dst, 0, 0, 0, 0);
      } else {
        jam_ins(o, IR_MOV, n.ty, hold[h - 1], n.op == IR_ST ? n.b : n.c, 0, 0, 0, 0);
        if (m == from + rounds - 1) copy_ins(o->c, n);
      }
      full[h - 1] = true;
    }
}

static void put_jam(Copy *c, const Jam *J, uint32_t out) {
  const IrFunc *f = J->f;
  const Ins *code = f->code, *test = &code[J->end - 1], *t = &code[J->out - 1];
  uint8_t *elsewhere = read_elsewhere(J);
  JamOut o = {.c = c, .J = J, .line = test->line};
  uint32_t top = c->f.nlabels++, inner = c->f.nlabels++, old = c->f.nlabels++, most = (JAM - 1) * J->by;
  for (uint32_t m = 0; m < JAM; m++) {
    o.map[m] = xzalloc(f->nvreg * sizeof *o.map[m]);
    for (uint32_t v = 1; v < f->nvreg; v++)
      if (J->in_part[v] & (IN_FIRST | IN_INNER)) o.map[m][v] = m && v == J->j ? o.map[0][v] : jam_vreg(c, f->vty[v]);
    if (m) o.map[m][J->iv] = jam_vreg(c, f->vty[J->iv]);
  }
  jam_ins(&o, IR_NOP, 0, 0, 1, 0, 0, 0, 0); // a line of text for people and tests
  jam_ins(&o, IR_JCC, test->ty, 0, J->iv, test->b, old, CC_GE, test->fl & F_IMM);
  jam_ins(&o, IR_JCC, T_I64, 0, put_left(&o, test), most, old, CC_LE, F_IMM);
  jam_ins(&o, IR_LOOP, 0, 0, 0, 0, 0, 0, 0);
  jam_ins(&o, IR_LABEL, 0, 0, top, 0, 0, 0, 0);
  for (uint32_t m = 0; m < JAM; m++) {
    if (m) jam_ins(&o, IR_ADD, test->ty, o.map[m][J->iv], J->iv, m * J->by, 0, 0, F_IMM | F_SAFE);
    for (uint32_t v = 1; v < f->nvreg; v++)
      if (J->state[v] & CHAINED) jam_ins(&o, IR_MOV, f->vty[v], o.map[m][v], m ? o.map[m - 1][v] : v, 0, 0, 0, 0);
    for (uint32_t k = 0; k < J->nfirst; k++) put_checked(&o, code[J->first[k]], m, old);
  }
  // The inner loop. What it changes in memory stays in a vreg until the last of the four rounds.
  uint32_t hold[JAM_INNER] = {0};
  bool full[JAM_INNER] = {false};
  for (uint32_t k = 0; k < J->ninner; k++)
    if (J->hold[k] == k + 1) hold[k] = jam_vreg(c, code[J->inner[k]].ty);
  jam_ins(&o, IR_LOOP, 0, 0, 0, 0, 0, 0, 0);
  jam_ins(&o, IR_LABEL, 0, 0, inner, 0, 0, 0, 0);
  put_steps(&o, J, 0, JAM, hold, full, old);
  copy_ins(c, for_round(&o, t[-1], 0));
  Ins again = for_round(&o, *t, 0);
  again.c = inner;
  copy_ins(c, again);
  jam_ins(&o, IR_ENDLOOP, 0, 0, 0, 0, 0, 0, 0);
  for (uint32_t m = 0; m < JAM; m++) {
    uint32_t moved = c->f.nlabels;
    for (uint32_t i = J->last; i < J->latch; i++) c->f.nlabels += code[i].op == IR_LABEL; // new ones, in the same order
    for (uint32_t i = J->last; i < J->latch; i++) {
      Ins n = for_round(&o, code[i], m);
      uint32_t to = n.op == IR_LABEL ? n.a : target(&n);
      if (to != NONE) {
        uint32_t k = 0;
        for (uint32_t q = J->last; !(code[q].op == IR_LABEL && code[q].a == to); q++) k += code[q].op == IR_LABEL;
        if (n.op == IR_LABEL || n.op == IR_JMP)
          n.a = moved + k;
        else
          n.c = moved + k;
      }
      copy_ins(c, n);
    }
  }
  o.line = test->line;
  for (uint32_t v = 1; v < f->nvreg; v++)
    if (o.map[0][v] && (J->state[v] & CHAINED || elsewhere[v]))
      jam_ins(&o, IR_MOV, f->vty[v], v, o.map[JAM - 1][v], 0, 0, 0, 0);
  jam_ins(&o, IR_ADD, test->ty, J->iv, J->iv, JAM * J->by, 0, 0, F_IMM | F_SAFE);
  jam_ins(&o, IR_JCC, T_I64, 0, put_left(&o, test), most, top, CC_GT, F_IMM);
  jam_ins(&o, IR_ENDLOOP, 0, 0, 0, 0, 0, 0, 0);
  jam_ins(&o, IR_JCC, test->ty, 0, J->iv, test->b, out, CC_GE, test->fl & F_IMM);
  jam_ins(&o, IR_LABEL, 0, 0, old, 0, 0, 0, 0);
  for (uint32_t m = 0; m < JAM; m++) free(o.map[m]);
  free(elsewhere);
}

static void end_loop(JamOut *o) { // what comes next is a new block
  jam_ins(o, IR_ENDLOOP, 0, 0, 0, 0, 0, 0, 0);
  jam_ins(o, IR_LABEL, 0, 0, o->c->f.nlabels++, 0, 0, 0, 0);
}

// An instruction in rounds that have been tried: it cannot fail.
static void put_tried(JamOut *o, Ins n, uint32_t m) {
  if (is_branch(&n) || n.op == IR_BOUND || n.op == IR_TRAPIF) return;
  if (has_check(&n)) n.fl |= F_SAFE;
  o->line = n.line;
  copy_ins(o->c, for_round(o, n, m));
}

// One round of the middle loop, or some at once, for some rounds of the outer one: up to the end of the inner loop.
static void put_block(JamOut *o, const Jam *J, uint32_t rounds, uint32_t k) {
  const Ins *code = J->f->code, *t = &code[J->out - 1];
  const uint32_t top = o->c->f.nlabels++;
  for (uint32_t r = 1; r < rounds; r++)
    jam_ins(o, IR_ADD, J->f->vty[J->iv], o->map[r][J->iv], k, r * J->by, 0, 0, F_IMM | F_SAFE);
  jam_ins(o, IR_MOV, J->f->vty[J->iv], o->map[0][J->iv], k, 0, 0, 0, 0);
  for (uint32_t w = 0; w < J->up.wide; w++)
    for (uint32_t r = 0; r < rounds; r++)
      for (uint32_t q = 0; q < J->nfirst; q++) put_tried(o, code[J->first[q]], w * J->up.rounds + r);
  jam_ins(o, IR_LOOP, 0, 0, 0, 0, 0, 0, 0);
  jam_ins(o, IR_LABEL, 0, 0, top, 0, 0, 0, 0);
  for (uint32_t w = 0; w < J->up.wide; w++) {
    uint32_t hold[JAM_INNER] = {0};
    bool full[JAM_INNER] = {false};
    for (uint32_t q = 0; q < J->ninner; q++)
      if (J->hold[q] == q + 1) hold[q] = jam_vreg(o->c, code[J->inner[q]].ty);
    put_steps(o, J, w * J->up.rounds, rounds, hold, full, NONE);
  }
  copy_ins(o->c, for_round(o, t[-1], 0));
  Ins again = for_round(o, *t, 0);
  again.c = top;
  copy_ins(o->c, again);
  end_loop(o);
}

static uint32_t put_left_of(JamOut *o, const Ins *test, uint32_t iv) {
  const Jam J = {.iv = iv}, *old = o->J;
  o->J = &J;
  uint32_t left = put_left(o, test);
  o->J = old;
  return left;
}

static void put_wide(Copy *c, const Jam *J, uint32_t out) {
  const IrFunc *f = J->f;
  const Ins *code = f->code, *test = &code[J->up.end - 1];
  JamOut o = {.c = c, .J = J, .line = test->line};
  const uint32_t top = c->f.nlabels++, old = c->f.nlabels++, most = (J->up.wide - 1) * J->up.by, kty = f->vty[J->iv],
                 side = J->up.rounds;
  bool *pre = xzalloc(f->nvreg);
  uint32_t r[64];
  for (uint32_t k = 0; k < J->up.npre; k++)
    for (uint32_t n = writes(f, &code[J->up.pre[k]], r, 64); n-- > 0;) pre[r[n]] = true;
  for (uint32_t m = 0; m < side * J->up.wide; m++) {
    const uint32_t w = m / side * side;
    o.map[m] = xzalloc(f->nvreg * sizeof *o.map[m]);
    for (uint32_t v = 1; v < f->nvreg; v++) {
      if (v == J->iv)
        o.map[m][v] = m < side ? jam_vreg(c, kty) : o.map[m % side][v];
      else if (v == J->j && m)
        o.map[m][v] = o.map[0][v];
      else if (J->in_part[v] & (IN_FIRST | IN_INNER))
        o.map[m][v] = jam_vreg(c, f->vty[v]);
      else if (v == J->up.iv ? w : pre[v])
        o.map[m][v] = m == w ? jam_vreg(c, f->vty[v]) : o.map[w][v];
    }
  }
  jam_ins(&o, IR_NOP, 0, 0, 3, 0, 0, 0, 0); // a line of text for people and tests
  jam_ins(&o, IR_JCC, test->ty, 0, J->up.iv, test->b, old, CC_GE, test->fl & F_IMM);
  jam_ins(&o, IR_JCC, T_I64, 0, put_left_of(&o, test, J->up.iv), most, old, CC_LE, F_IMM);
  jam_ins(&o, IR_LOOP, 0, 0, 0, 0, 0, 0, 0);
  jam_ins(&o, IR_LABEL, 0, 0, top, 0, 0, 0, 0);
  for (uint32_t w = 0; w < J->up.wide; w++) {
    if (w) jam_ins(&o, IR_ADD, test->ty, o.map[w * side][J->up.iv], J->up.iv, w * J->up.by, 0, 0, F_IMM | F_SAFE);
    for (uint32_t k = 0; k < J->up.npre; k++) put_checked(&o, code[J->up.pre[k]], w * side, old);
  }
  // Try every round of the middle loop. Its counter and its end are the same in both rounds of the outer one.
  Ins again = for_round(&o, code[J->end - 1], 0);
  const uint32_t tried = c->f.nlabels++, done = c->f.nlabels++;
  const uint32_t from = jam_vreg(c, (int)kty), k = jam_vreg(c, (int)kty), count = o.map[0][J->iv];
  jam_ins(&o, IR_MOV, (int)kty, from, count, 0, 0, 0, 0);
  jam_ins(&o, IR_LOOP, 0, 0, 0, 0, 0, 0, 0);
  jam_ins(&o, IR_LABEL, 0, 0, tried, 0, 0, 0, 0);
  for (uint32_t w = 0; w < J->up.wide; w++)
    for (uint32_t q = 0; q < J->nfirst; q++)
      if (!J->up.late[q]) put_checked(&o, code[J->first[q]], w * side, old);
  jam_ins(&o, IR_ADD, (int)kty, count, count, J->by, 0, 0, F_IMM | F_SAFE);
  again.a = count, again.c = tried;
  copy_ins(c, again);
  end_loop(&o);
  // Six rounds of it at once while there are many, then four, then those that are left.
  again.a = k;
  jam_ins(&o, IR_MOV, (int)kty, k, from, 0, 0, 0, 0);
  for (uint32_t rounds = side; rounds; rounds = rounds == SIX ? JAM : rounds == JAM) {
    const uint32_t block = c->f.nlabels++, next = c->f.nlabels++,
                   far = ((rounds == SIX ? SIX_FROM : rounds) - 1) * J->by;
    if (rounds > 1) jam_ins(&o, IR_JCC, T_I64, 0, put_left_of(&o, &again, k), far, next, CC_LE, F_IMM);
    jam_ins(&o, IR_LOOP, 0, 0, 0, 0, 0, 0, 0);
    jam_ins(&o, IR_LABEL, 0, 0, block, 0, 0, 0, 0);
    put_block(&o, J, rounds, k);
    jam_ins(&o, IR_ADD, (int)kty, k, k, rounds * J->by, 0, 0, F_IMM | F_SAFE);
    if (rounds > 1)
      jam_ins(&o, IR_JCC, T_I64, 0, put_left_of(&o, &again, k), far, block, CC_GT, F_IMM);
    else
      again.c = block, copy_ins(c, again);
    end_loop(&o);
    if (rounds == JAM) jam_ins(&o, IR_JCC, again.ty, 0, k, again.b, done, CC_GE, again.fl & F_IMM);
    jam_ins(&o, IR_LABEL, 0, 0, next, 0, 0, 0, 0);
  }
  jam_ins(&o, IR_LABEL, 0, 0, done, 0, 0, 0, 0);
  o.line = test->line;
  jam_ins(&o, IR_ADD, test->ty, J->up.iv, J->up.iv, J->up.wide * J->up.by, 0, 0, F_IMM | F_SAFE);
  jam_ins(&o, IR_JCC, T_I64, 0, put_left_of(&o, test, J->up.iv), most, top, CC_GT, F_IMM);
  end_loop(&o);
  jam_ins(&o, IR_JCC, test->ty, 0, J->up.iv, test->b, out, CC_GE, test->fl & F_IMM);
  jam_ins(&o, IR_LABEL, 0, 0, old, 0, 0, 0, 0);
  for (uint32_t m = 0; m < side * J->up.wide; m++) free(o.map[m]);
  free(pre);
}

static void free_jam(Jam *J) { free(J->in_part), free(J->state), free(J->id), free(J->up.late), free(J); }

static Jam *plan_jam(const IrFunc *f, uint32_t loop, uint32_t end, uint32_t up, const uint32_t *label_at,
                     bool any) { // up: the loop around it, or NONE
  Jam *J = xzalloc(sizeof *J);
  J->f = f, J->loop = loop, J->end = end;
  if (!read_jam(J, label_at)) return free(J), NULL;
  J->in_part = xzalloc(f->nvreg), J->state = xzalloc(f->nvreg), J->id = xzalloc(f->nvreg * sizeof *J->id);
  J->value[0].round = J->value[0].step = true;
  if (sort_vregs(J)) {
    if (up != NONE && !(read_up(J, up, label_at) && fits_up(J))) J->up.end = 0;
    const bool wide = J->up.end;
    if (check_memory(J) && (any || jam_pays(J))) {
      if (J->up.end && !any && !up_pays(J)) J->up.end = 0;
      how_wide(J);
      return J;
    }
    free_jam(J);
    return wide ? plan_jam(f, loop, end, NONE, label_at, any)
                : NULL; // without the loop around it there are fewer values
  }
  free_jam(J);
  return NULL;
}

static Copy *start_copy(const IrFunc *f) { // everything but the code
  Copy *c = xzalloc(sizeof *c);
  c->f = *f;
  c->f.code = NULL, c->f.ncode = 0;
  c->f.extra = xrealloc(NULL, (c->extracap = f->nextra + 64) * sizeof *c->f.extra);
  if (f->nextra) memcpy(c->f.extra, f->extra, f->nextra * sizeof *c->f.extra);
  c->f.vty = xrealloc(NULL, c->vregcap = f->nvreg + 64);
  memcpy(c->f.vty, f->vty, f->nvreg);
  return c;
}

// The function with four rounds at once wherever that works and pays, or NULL. Loops that run in step stay.
static IrFunc *jam_loops(const Em *e, const IrFunc *f) {
  struct {
    uint32_t start, hot;
    bool cold, deep;
  } loop[64];

  uint32_t depth = 0, n = 0, *label_at = NULL;
  Jam *jam[JAM_NESTS];
  for (uint32_t i = 0; i < f->ncode && n < JAM_NESTS; i++) {
    if (f->code[i].op == IR_LOOP) {
      if (depth == 64) break;
      loop[depth].start = i, loop[depth].hot = 0, loop[depth].deep = false, loop[depth++].cold = f->code[i].a == 1;
    } else if (f->code[i].op == IR_ENDLOOP && depth) {
      depth--;
      bool good = loop[depth].hot == 1 && !loop[depth].deep && !loop[depth].cold;
      for (uint32_t q = 0; q < e->nnest; q++) good &= e->nest[q]->loop > i || e->nest[q]->end < loop[depth].start;
      if (depth && !loop[depth].cold) loop[depth - 1].hot++, loop[depth - 1].deep |= loop[depth].hot > 0;
      if (!good) continue;
      if (!label_at) {
        label_at = xzalloc((f->nlabels + 1ull) * sizeof *label_at);
        for (uint32_t k = 0; k < f->ncode; k++)
          if (f->code[k].op == IR_LABEL) label_at[f->code[k].a] = k;
      }
      const uint32_t up = depth && enabled(e->mod, OPT_wide) ? loop[depth - 1].start : NONE;
      Jam *J = plan_jam(f, loop[depth].start, i, up, label_at, e->mod->any_nest);
      if (J) jam[n++] = J;
    }
  }
  free(label_at);
  if (!n) return NULL;
  Copy *c = start_copy(f);
  for (uint32_t i = 0, k = 0, out = 0, end = 0, far = 0; i < f->ncode; i++) {
    if (k < n && jam[k]->up.end && i == jam[k]->up.loop)
      end = jam[k]->up.end, put_wide(c, jam[k], far = c->f.nlabels++);
    if (k < n && i == jam[k]->loop) put_jam(c, jam[k], out = c->f.nlabels++); // they are in order: none lies in another
    copy_ins(c, f->code[i]);
    if (k < n && i == jam[k]->end)
      copy_ins(c, (Ins){.op = IR_LABEL, .a = out, .line = f->code[i].line}), free_jam(jam[k++]);
    if (end && i == end) copy_ins(c, (Ins){.op = IR_LABEL, .a = far, .line = f->code[i].line}), end = 0;
  }
#ifdef HUZ_IR_CHECK
  ir_check(&c->f);
#endif
  return &c->f;
}
