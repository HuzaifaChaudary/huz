// llvm_vectors.h - loops over lists that LLVM leaves alone because of their checks. Included by llvm.c.
//
//     for i in 0..n: a[i] = b[i] + k
//
// LLVM makes a loop work on vectors only if nothing but its counter ends it. The index checks of this one are gone
// already (lower.c makes them once, in front of the loop), but the check for overflow is left. So the vectors are made
// here, in a new loop in front of the old one. It takes 128 bytes of each list at a time:
//
//     load b[i .. i + 15]; add k; did any of the sixteen overflow? If not, store a[i .. i + 15]
//
// (128 and not 64 bytes: one test for twice as many numbers. Measured with the knapsack loop: ARM Neoverse N2 82.0 ->
// 78.2 ms, AMD Zen 3 40.2 -> 37.0, Zen 4 25.7 -> 24.1, Zen 5 14.4 -> 13.3, Intel Xeon 8573C 37.1 -> 36.7. 256 bytes are
// slower on ARM.)
//
// Nothing is stored before all checks of these rounds are made. If one fails, the old loop takes over at the first of
// them and does the rest as ever: it stops at the right round with the right message. It also does the rounds that are
// left at the end. What a loop needs:
//   * It is straight code. An address moves by one element in each round, all of them in the same direction, or stays.
//   * All operations exist for vectors of integers, on all processors that huz runs on.
//   * A round needs nothing from the round before, except for sums and the like (below).
//   * If a list is written that may also be read or written at another place, then that place is far enough away, or
//     on the side that the loop leaves. Where that is not known, it is tested in front of the loop.
//
// Sums: s = s + b[i] is checked in every round, and a sum that overflows and comes back is a mistake, too. But if
// s lies between -2^62 and 2^62 and each of the next sixteen numbers between -2^58 and 2^58, no order of adding them
// overflows. That is one test for sixteen rounds. The largest or smallest number, and what is made with + % & | ^, need none.
//
// Signs: if a[i] + k overflows with a k >= 0 that is the same in all rounds, the result is below 0; with a k < 0,
// a[i] was. So the results (or the a[i]) of all lanes are put together with `or`, and one look at the highest bit
// says that none of them overflowed. Only if it is set are the lanes compared one by one. Lists without numbers
// below 0 never get there. On ARM that takes 7 instead of 10 instructions out of the 38 of a round of eight of the
// knapsack loop (Neoverse N2: 96.7 -> 82.0 ms), on x86-64 with AVX2 two instead of four.
enum { VL_MOST = 48, VL_SUMS = 4, VL_PAIRS = 8, VL_LATE = 8, VL_BYTES = 128, VL_LANES = 64 };

typedef enum { VL_NEW, VL_DATA, VL_SAME, VL_STEP } VlKind; // not set yet; any number; the same in every round; it moves

typedef struct {
  uint8_t how;
  bool narrow;     // VL_DATA, VL_SAME: 32 bits hold it
  int64_t by, off; // VL_STEP: every round adds `by`. The value is that of `root` plus off, or of 0 if root is 0
  uint64_t root;
} VlValue;

typedef enum { VL_ADD, VL_AND, VL_OR, VL_XOR, VL_SMAX, VL_SMIN, VL_UMAX, VL_UMIN } VlSum;

static const char *const VL_SUM[] = {"add", "and", "or", "xor", "smax", "smin", "umax", "umin"};

typedef struct {
  const IrFunc *f;
  uint32_t loop, end; // LOOP and ENDLOOP
  uint32_t lanes;     // rounds at a time
  int dir;            // of the addresses: 1 or -1
  uint32_t n;

  struct {
    uint32_t v;
    VlValue is;
    bool counts;    // it is a counter
    Val now;        // VL_DATA: the vector
  } known[VL_MOST]; // what the loop writes

  uint32_t nsum;

  struct {
    uint32_t v, at, x; // v = v + x at instruction `at`, x may be F_IMM
    uint32_t when;     // only in rounds where this is true, unless it is 0; that is decided
    uint32_t choice;   // at this instruction
    uint8_t op;
    bool minus, checked;
    Val now; // x as a vector
  } sum[VL_SUMS];

  bool skip[VL_MOST]; // by instruction: part of a sum

  uint32_t nplace;

  struct {
    VlValue at;
    uint32_t ins;
    uint8_t class, size;
    bool store;
    Val address; // in the first of the rounds
    Val value;   // to store
  } place[VL_MOST];

  uint32_t npair;

  struct {
    uint8_t x, y;   // places; x comes first
  } pair[VL_PAIRS]; // whose distance is not known

  uint32_t widest;
  bool checked;
  Val bad[4]; // by width: vectors whose highest bits say which rounds fail
  bool any[4];
  Val maybe[4]; // by width: vectors whose highest bits say which rounds may fail, see `late`
  bool some[4];
  uint32_t nlate;

  struct {
    uint8_t op; // 0: r = a + b, 1: r = a - b
    bool swap;  // a is the same in all rounds, else b
    Val a, b, r;
  } late[VL_LATE]; // checks that are made only if the signs ask for it
} VecLoop;

static uint64_t vl_mix(uint64_t a, uint64_t b, uint64_t c) {
  const uint64_t x[3] = {a, b, c};
  return hash_bytes(x, sizeof x) | 1;
}

static int vl_find(const VecLoop *V, uint32_t v) {
  for (uint32_t i = 0; i < V->n; i++)
    if (V->known[i].v == v) return (int)i;
  return -1; // the loop does not change it
}

static VlValue vl_number(int64_t x) { return (VlValue){.how = VL_SAME, .off = x, .narrow = x == (int32_t)x}; }

static VlValue vl_value(const VecLoop *V, uint32_t v) {
  int k = vl_find(V, v);
  if (k >= 0) return V->known[k].is;
  return (VlValue){.how = VL_SAME, .root = vl_mix(v, 0, 1), .narrow = BITS[V->f->vty[v]] <= 32};
}

static VlValue vl_plus(VlValue a, VlValue b, int64_t times) { // a + b * times
  return (VlValue){.how = a.how == VL_STEP || b.how == VL_STEP ? VL_STEP : VL_SAME,
                   .by = a.by + b.by * times,
                   .off = a.off + b.off * times,
                   .root = b.root ? vl_mix(a.root, b.root, (uint64_t)times) : a.root};
}

static bool vl_wide(VecLoop *V, int ty) { // vectors of ty are needed
  if (ty >= T_PTR) return false;
  if (ty != T_BOOL && (uint32_t)ty_size(ty) > V->widest) V->widest = (uint32_t)ty_size(ty);
  return true;
}

static bool vl_access(VecLoop *V, uint32_t i, VlValue at, bool store) {
  const Ins *n = &V->f->code[i];
  const int64_t size = ty_size(n->ty);
  if (at.how == VL_STEP) {
    const int dir = at.by == size ? 1 : at.by == -size ? -1 : 0;
    if (!dir || (V->dir && V->dir != dir) || !vl_wide(V, n->ty)) return false;
    V->dir = dir;
  } else if (at.how != VL_SAME || store) {
    return false;
  }
  V->place[V->nplace].at = at, V->place[V->nplace].ins = i, V->place[V->nplace].class = n->x;
  V->place[V->nplace].size = (uint8_t)size, V->place[V->nplace++].store = store;
  return true;
}

// Follow instruction i: *result says what is known about its result. false: the loop has to stay as it is.
static bool vl_follow(VecLoop *V, uint32_t i, VlValue *result) {
  const Ins *n = &V->f->code[i];
  const uint32_t o = OPND[n->op];
  const bool imm = n->fl & F_IMM, safe = n->fl & F_SAFE;
  const int ty = n->ty;
  const VlValue none = vl_number(0), A = o & UA ? vl_value(V, n->a) : none,
                B = !(o & UB) ? none
                    : imm     ? vl_number((int32_t)n->b)
                              : vl_value(V, n->b),
                C = o & UC ? vl_value(V, n->c) : none;
  const bool same = A.how == VL_SAME && B.how == VL_SAME && C.how == VL_SAME,
             data = A.how == VL_DATA || B.how == VL_DATA;
  VlValue to = {.how = same ? VL_SAME : VL_DATA, .root = vl_mix(i, 0, 2), .narrow = BITS[ty] <= 32}; // of the result
  bool check = false, vector = !same;
  *result = (VlValue){.how = VL_NEW};
  if (V->skip[i - V->loop]) return true;
  switch (n->op) {
  case IR_LABEL: // the caller has seen that nobody jumps there
  case IR_NOP: return true;
  case IR_ICONST: to = vl_number((int64_t)((uint64_t)n->c << 32 | n->b)); break;
  case IR_FCONST:
  case IR_DATA: break;
  case IR_MOV:
    to = A;
    if (A.how == VL_DATA && !vl_wide(V, ty)) return false;
    break;
  case IR_ADD:
  case IR_SUB:
  case IR_ADDW:
  case IR_SUBW:
    check = !safe && n->op <= IR_SUB;
    if (!check && !data && !same && (safe || BITS[ty] == 64))
      to = vl_plus(A, B, n->op == IR_ADD || n->op == IR_ADDW ? 1 : -1), vector = false;
    break;
  case IR_MUL: check = !safe; // fallthrough
  case IR_MULW:
  case IR_MULF: // of 64 bits only what 32 bits times 32 bits give
    if ((!same || n->op == IR_MULF || check) && BITS[ty] == 64 && (check || n->op == IR_MULF || !A.narrow || !B.narrow))
      return false;
    if (n->op == IR_MULF) to.how = VL_DATA, vector = true;
    break;
  case IR_NEG: check = !safe; break;
  case IR_ADDF:
  case IR_SUBF: to.how = VL_DATA, vector = true; break; // the vreg c is a result, too
  case IR_TRAPIF: V->checked = true; return true;
  case IR_SHL:
  case IR_SHR:
    if (B.how != VL_SAME || (imm ? n->b >= BITS[ty] : !safe)) return false;
    break;
  case IR_CAST:
    if (!same && (ty_is_float(n->x) || ty >= T_BOOL || n->x == T_PTR)) return false;
    check = !(n->fl & (F_SAFE | F_WRAP)) && !ty_is_float(ty);
    if (check && (ty_is_float(n->x) || ty >= T_BOOL || n->x >= T_PTR)) return false;
    if (!check && A.how == VL_STEP && (safe || BITS[n->x] == BITS[ty])) to = A, vector = false;
    to.narrow = BITS[n->x] <= 32;
    if (vector && !vl_wide(V, n->x)) return false;
    break;
  case IR_CMP:
    if (!same && (!vl_wide(V, n->ty) || (imm && !imm_fits(n, ty)))) return false;
    vector = false;
    break;
  case IR_AND:
  case IR_OR:
  case IR_XOR:
  case IR_NOT:
  case IR_SEL: break;
  case IR_LEA:
    if (data) return false;
    to = vl_plus(A, B, (int32_t)n->c), vector = false;
    break;
  case IR_LD:
  case IR_LDX:
  case IR_ST:
  case IR_STX: {
    const bool store = n->op == IR_ST || n->op == IR_STX, x = n->op == IR_LDX || n->op == IR_STX;
    if (A.how == VL_DATA || (x && B.how == VL_DATA)) return false;
    const VlValue at = x ? vl_plus(A, B, ty_size(ty)) : vl_plus(A, vl_number((int32_t)n->c), 1);
    if (!vl_access(V, i, at, store)) return false;
    if (store) return true;
    to = (VlValue){.how = at.how == VL_STEP ? VL_DATA : VL_SAME, .root = vl_mix(i, 0, 2), .narrow = BITS[ty] <= 32};
    vector = at.how == VL_STEP;
    break;
  }
  default:
    if (!same || !only_computes(n) || (may_fail(n) && !safe) || n->op == IR_PREFETCH) return false;
  }
  if (check) to.how = VL_DATA, vector = true, V->checked = true;
  if (vector && !vl_wide(V, ty)) return false;
  if (vector && imm && !imm_fits(n, ty)) return false;
  *result = to;
  return true;
}

static void vl_set(VecLoop *V, uint32_t i, VlValue to) {
  const Ins *n = &V->f->code[i];
  if (to.how == VL_NEW) return; // it has no result
  if (OPND[n->op] & DD) V->known[vl_find(V, n->dst)].is = to;
  if (OPND[n->op] & DC) V->known[vl_find(V, n->c)].is = (VlValue){.how = VL_DATA, .narrow = true};
}

// How many instructions of the loop read v, or write it? *n: the last of them.
static uint32_t vl_uses(const VecLoop *V, uint32_t v, bool written, const Ins **n) {
  uint32_t count = 0;
  for (uint32_t i = V->loop + 2; i < V->end; i++) {
    uint32_t r[4], k = written ? writes(V->f, &V->f->code[i], r, 4) : reads(V->f, &V->f->code[i], r, 4);
    bool here = false;
    while (k-- > 0) here |= r[k] == v;
    if (here) *n = &V->f->code[i], count++;
  }
  return count;
}

static void vl_skip(VecLoop *V, const Ins *n) { V->skip[n - V->f->code - V->loop] = true; }

// Are v and w the same number, perhaps because one place in memory was read twice?
static bool vl_equal(const VecLoop *V, uint32_t v, uint32_t w) {
  const Ins *a, *b;
  if (v == w) return true;
  if (vl_uses(V, v, true, &a) != 1 || vl_uses(V, w, true, &b) != 1) return false;
  if ((a->op != IR_LD && a->op != IR_LDX) || a->op != b->op || a->ty != b->ty || a->a != b->a || a->b != b->b ||
      a->c != b->c || a->fl != b->fl)
    return false;
  for (const Ins *n = a < b ? a : b, *to = a < b ? b : a; n < to; n++) {
    uint32_t w4[4], k = writes(V->f, n, w4, 4);
    if (n->op == IR_ST || n->op == IR_STX) return false;
    while (k-- > 0)
      if (w4[k] == a->a || (a->op == IR_LDX && !(a->fl & F_IMM) && w4[k] == a->b)) return false;
  }
  return true;
}

// v = v + x or the like, where n is the operation. Then x goes into the sum.
static bool vl_adds(VecLoop *V, uint32_t v, const Ins *n) {
  const int ty = n->ty;
  const bool imm = n->fl & F_IMM, less = n->op == IR_SUB || n->op == IR_SUBW || n->op == IR_SUBF;
  switch (n->op) {
  case IR_ADD:
  case IR_SUB: V->sum[V->nsum].checked = !(n->fl & F_SAFE); // fallthrough
  case IR_ADDW:
  case IR_SUBW: V->sum[V->nsum].op = VL_ADD; break;
  case IR_ADDF:
  case IR_SUBF: V->sum[V->nsum].op = VL_ADD, V->sum[V->nsum].checked = true; break;
  case IR_AND: V->sum[V->nsum].op = VL_AND; break;
  case IR_OR: V->sum[V->nsum].op = VL_OR; break;
  case IR_XOR: V->sum[V->nsum].op = VL_XOR; break;
  default: return false;
  }
  if ((n->a != v && (less || imm || n->b != v)) || (!imm && n->a == n->b) || (imm && !imm_fits(n, ty))) return false;
  if (V->sum[V->nsum].checked && (BITS[ty] < 32 || (less && !ty_is_signed(ty)))) return false; // see vl_failed()
  V->checked |= V->sum[V->nsum].checked;
  V->sum[V->nsum].minus = less;
  V->sum[V->nsum].at = (uint32_t)(n - V->f->code);
  V->sum[V->nsum].x = n->a == v ? n->b : n->a;
  return true;
}

// v = c ? x : v with c = x > v, or v = c ? v + x : v. n is the choice.
static bool vl_chooses(VecLoop *V, uint32_t v, const Ins *n) {
  const Ins *c, *use;
  if (vl_uses(V, v, false, &use) != 2 || (n->b == v) == (n->c == v) || n->a == v || vl_uses(V, n->a, true, &c) != 1)
    return false;
  const uint32_t t = n->b == v ? n->c : n->b;
  if (c->op == IR_CMP && (c->a == v || (c->b == v && !(c->fl & F_IMM)))) {
    const uint32_t x = c->a == v ? c->b : c->a;
    if (c->fl & F_IMM || c->a == c->b || c->x < CC_LT || CLS[c->ty] != CLS[n->ty] || !vl_equal(V, t, x) ||
        vl_uses(V, c->dst, false, &use) != 1)
      return false;
    const bool more = c->x == CC_GT || c->x == CC_GE, max = (more == (c->a == x)) == (n->b != v);
    V->sum[V->nsum].op = ty_is_signed(c->ty) ? (max ? VL_SMAX : VL_SMIN) : max ? VL_UMAX : VL_UMIN;
    V->sum[V->nsum].at = (uint32_t)(n - V->f->code), V->sum[V->nsum].x = t;
    vl_skip(V, c);
    return true;
  }
  const Ins *add;
  if (n->c != v || vl_uses(V, t, true, &add) != 1 || vl_uses(V, t, false, &use) != 1 || add->ty != n->ty ||
      add->op == IR_AND || add->op == IR_OR || add->op == IR_XOR || (add->op <= IR_SUB && !(add->fl & F_SAFE)) ||
      !vl_adds(V, v, add))
    return false;
  V->sum[V->nsum].when = n->a;
  if (add->op == IR_ADDF || add->op == IR_SUBF) { // c = 0; t, c = v + x; if c and the choice is made: overflow
    const Ins *first = NULL, *both;
    for (uint32_t i = V->loop + 2; &V->f->code[i] < add; i++) {
      uint32_t w[4], k = writes(V->f, &V->f->code[i], w, 4);
      while (k-- > 0)
        if (w[k] == add->c) first = &V->f->code[i];
    }
    if (!first || first->op != IR_ICONST || first->b || first->c || vl_uses(V, add->c, true, &use) != 2 ||
        vl_uses(V, add->c, false, &both) != 2 || both->op != IR_AND || both->fl & F_IMM || both->dst == add->c ||
        (both->a == add->c ? both->b : both->a) != n->a || vl_uses(V, both->dst, true, &use) != 1 ||
        vl_uses(V, both->dst, false, &use) != 1 || use->op != IR_TRAPIF)
      return false;
    vl_skip(V, both), vl_skip(V, use);
  }
  vl_skip(V, add);
  return true;
}

// v is set before the loop, and the next round needs it. Is it a counter, or a sum that nobody looks at in the loop?
static bool vl_carried(VecLoop *V, uint32_t v, VlValue *is) {
  const Ins *n = NULL, *use;
  if (vl_uses(V, v, true, &n) != 1) return false;
  const bool imm = n->fl & F_IMM, safe = n->fl & F_SAFE, plus = n->op == IR_ADDW || (n->op == IR_ADD && safe),
             minus = n->op == IR_SUBW || (n->op == IR_SUB && safe);
  if ((plus || minus) && n->a == v && imm) {
    *is = (VlValue){.how = VL_STEP, .by = plus ? (int32_t)n->b : -(int64_t)(int32_t)n->b, .root = vl_mix(v, 0, 1)};
    return BITS[V->f->vty[v]] == 64 || safe;
  }
  *is = (VlValue){.how = VL_DATA};
  if (V->nsum == VL_SUMS) return false;
  if (n->op == IR_MOV) { // t = v + x, v = t
    const uint32_t t = n->a;
    vl_skip(V, n);
    if (vl_uses(V, t, true, &n) != 1 || vl_uses(V, t, false, &use) != 1) return false;
  }
  const int ty = n->ty;
  V->sum[V->nsum].v = v;
  if (ty >= T_PTR || CLS[V->f->vty[v]] != CLS[ty]) return false;
  if (n->op == IR_SEL ? !vl_chooses(V, v, n) : vl_uses(V, v, false, &use) != 1 || use != n || !vl_adds(V, v, n))
    return false;
  V->sum[V->nsum++].choice = (uint32_t)(n - V->f->code);
  vl_skip(V, n);
  return vl_wide(V, ty);
}

// Which places may be the same memory in different rounds?
static bool vl_apart(VecLoop *V) {
  const int64_t all = (int64_t)V->lanes;
  for (uint32_t y = 1; y < V->nplace; y++) {
    for (uint32_t x = 0; x < y; x++) {
      const VlValue *a = &V->place[x].at, *b = &V->place[y].at;
      const bool stores = V->place[x].store, loads = !V->place[y].store;
      if ((!stores && loads) || (V->place[x].class != V->place[y].class && V->place[x].class && V->place[y].class))
        continue;
      if (a->how != VL_STEP || b->how != VL_STEP || a->by != b->by) return false;
      if (a->root == b->root) {
        const int64_t size = V->place[x].size, d = (b->off - a->off) * V->dir;
        if (stores && loads ? d > -all * size && d < size : d > 0 && d < all * size) return false;
        continue;
      }
      if (V->npair == VL_PAIRS) return false;
      V->pair[V->npair].x = (uint8_t)x, V->pair[V->npair++].y = (uint8_t)y;
    }
  }
  return true;
}

static bool plan_vectors(const IrFunc *f, VecLoop *V, uint32_t loop, uint32_t end) {
  const Ins *c = f->code, *test = &c[end - 1];
  if (end - loop > VL_MOST || end - loop < 5 || c[loop].a == 1 || c[loop + 1].op != IR_LABEL || test->op != IR_JCC ||
      test->c != c[loop + 1].a || test->ty >= T_BOOL || test->fl & F_NOT)
    return false;
  bool check = false;
  for (uint32_t i = loop + 2; i + 1 < end; i++) {
    if (target(&c[i]) != NONE || !(only_computes(&c[i]) || c[i].op == IR_ST || c[i].op == IR_STX)) return false;
    if (c[i].op == IR_BOUND || c[i].op == IR_TRAP || c[i].op == IR_RT) return false;
    check |= may_fail(&c[i]) && !(c[i].fl & (F_SAFE | F_WRAP));
  }
  if (!check) return false; // LLVM can do it
  *V = (VecLoop){.f = f, .loop = loop, .end = end};
  for (uint32_t i = loop + 2; i + 1 < end; i++) { // what is written, and does a round need it before that?
    uint32_t w[4], n = writes(f, &c[i], w, 4);
    if (n > 4) return false;
    while (n-- > 0) {
      if (vl_find(V, w[n]) >= 0) continue;
      VlValue is = {.how = VL_NEW};
      bool before = false;
      for (uint32_t k = loop + 2; k <= i; k++) {
        uint32_t r[4], q = reads(f, &c[k], r, 4);
        if (q > 4) return false;
        while (q-- > 0) before |= r[q] == w[n];
      }
      if (before && !vl_carried(V, w[n], &is)) return false;
      if (V->n == VL_MOST) return false;
      V->known[V->n].v = w[n], V->known[V->n].counts = is.how == VL_STEP, V->known[V->n++].is = is;
    }
  }
  for (uint32_t i = loop + 2; i + 1 < end; i++) {
    VlValue to;
    if (!vl_follow(V, i, &to)) return false;
    vl_set(V, i, to);
  }
  if (!V->checked || !V->dir) return false;
  const VlValue a = vl_value(V, test->a);
  if (a.how != VL_STEP || (a.by != 1 && a.by != -1) || (!(test->fl & F_IMM) && vl_find(V, test->b) >= 0)) return false;
  if (test->x != CC_NE && test->x != (a.by > 0 ? CC_LT : CC_GT)) return false;
  bool counter = false; // a is a counter, or that plus a constant
  for (uint32_t k = 0; k < V->n; k++) counter |= V->known[k].counts && vl_mix(V->known[k].v, 0, 1) == a.root;
  if (!counter) return false;
  // Half as many rounds at once, if the loop reads what it wrote a few rounds ago: a[i] = a[i - 8] + 1
  for (uint32_t bytes = VL_BYTES; bytes >= VL_BYTES / 2; bytes /= 2) {
    V->lanes = bytes / V->widest > VL_LANES ? VL_LANES : bytes / V->widest;
    V->npair = 0;
    if (vl_apart(V)) return true;
  }
  return false;
}

static void find_vectors(Em *e) {
  const IrFunc *f = e->f;
  uint32_t loop = NONE;
  uint8_t *mark = NULL;
  e->nvloop = 0;
  for (uint32_t i = 0; i < f->ncode && e->nvloop < MAX_VLOOPS; i++) {
    if (f->code[i].op == IR_LOOP) loop = i;
    if (f->code[i].op != IR_ENDLOOP || loop == NONE) continue;
    const uint32_t from = loop;
    VecLoop V;
    loop = NONE; // only innermost loops
    if (!plan_vectors(f, &V, from, i)) continue;
    // Is something needed after the loop that only the old loop can set? Then that does the last round.
    if (!mark) mark = xzalloc(f->nvreg);
    for (uint32_t k = 0; k < V.n; k++) mark[V.known[k].v] = !V.known[k].counts;
    for (uint32_t k = 0; k < V.nsum; k++) mark[V.sum[k].v] = 0;
    bool last = false, slots = true; // counters and sums have stack slots, because they are set at two places
    for (uint32_t k = 0; k < V.n; k++) slots &= mark[V.known[k].v] || e->slot[V.known[k].v];
    for (uint32_t k = 0; k < f->ncode && !last; k++) {
      if (k == from) k = i;
      const Ins *n = &f->code[k];
      const uint32_t o = OPND[n->op];
      last = (o & UA && mark[n->a]) || (o & UB && !(n->fl & F_IMM) && mark[n->b]) || (o & UC && mark[n->c]);
      if (n->op != IR_CALL && n->op != IR_RT && n->op != IR_RET) continue;
      const uint32_t count = n->op == IR_RET ? n->c : n->c & 0xffff;
      for (uint32_t q = 0; q < count; q++) last |= mark[f->extra[n->b + q]];
    }
    for (uint32_t k = 0; k < V.n; k++) mark[V.known[k].v] = 0;
    if (slots) e->vloop[e->nvloop].loop = from, e->vloop[e->nvloop].end = i, e->vloop[e->nvloop++].last = last;
  }
  free(mark);
}

// ---------------------------------------------------------------- printing
static void vl_type(Em *e, const VecLoop *V, int ty) { P("<", V->lanes, " x ", TY(ty), ">"); }

static void vl_put(Em *e, const VecLoop *V, Val a) { // a register, or a number for all lanes
  if (a.k == V_SSA) return P(a);
  for (uint32_t i = 0; i < V->lanes; i++) P(i ? ", " : "<", TV(a));
  P(">");
}

static Val vl_two(Em *e, const VecLoop *V, const char *op, Val a, Val b) {
  room(&e->t, 4096);
  const uint32_t r = ssa(e);
  P(op, " "), vl_type(e, V, a.ty), P(" "), vl_put(e, V, a), P(", "), vl_put(e, V, b), P("\n");
  return v_ssa(r, a.ty);
}

static Val vl_icmp(Em *e, const VecLoop *V, const char *cc, Val a, Val b) {
  char op[16];
  snprintf(op, sizeof op, "icmp %s", cc);
  a = vl_two(e, V, op, a, b);
  return a.ty = T_BOOL, a;
}

static Val vl_conv(Em *e, const VecLoop *V, const char *op, Val a, int ty) {
  room(&e->t, 4096);
  const uint32_t r = ssa(e);
  P(op, " "), vl_type(e, V, a.ty), P(" "), vl_put(e, V, a), P(" to "), vl_type(e, V, ty), P("\n");
  return v_ssa(r, ty);
}

static Val vl_splat(Em *e, const VecLoop *V, Val a) {
  if (a.k == V_INT) return a;
  room(&e->t, 1024);
  const uint32_t r = ssa(e);
  P("insertelement "), vl_type(e, V, a.ty), P(" poison, ", TV(a), ", i64 0\n");
  const uint32_t all = ssa(e);
  P("shufflevector "), vl_type(e, V, a.ty), P(" %", r, ", "), vl_type(e, V, a.ty),
      P(" poison, <", V->lanes, " x i32> zeroinitializer\n");
  return v_ssa(all, a.ty);
}

static Val vl_fit(Em *e, const VecLoop *V, Val a, int ty) { // the same numbers as another type of integer
  if (a.k == V_INT) return v_int((int64_t)canon(a.v, ty), ty);
  if (CLS[a.ty] == CLS[ty]) return a.ty = (uint8_t)ty, a;
  return vl_conv(e, V, BITS[ty] < BITS[a.ty] ? "trunc" : ty_is_signed(a.ty) ? "sext" : "zext", a, ty);
}

// The vreg v in all rounds, in the order of their addresses.
static Val vl_use(Em *e, const VecLoop *V, uint32_t v, int ty) {
  const int k = vl_find(V, v);
  if (k >= 0 && V->known[k].is.how == VL_DATA) return vl_fit(e, V, V->known[k].now, ty);
  Val a = use(e, v);
  if (CLS[a.ty] > 4) a = as(e, a, ty);
  if (a.k == V_INT) a = v_int((int64_t)canon(a.v, a.ty), a.ty);
  a = vl_splat(e, V, a);
  if (k >= 0 && V->known[k].is.how == VL_STEP) {
    const int64_t by = V->known[k].is.by;
    room(&e->t, 4096);
    const uint32_t r = ssa(e);
    P("add "), vl_type(e, V, a.ty), P(" "), vl_put(e, V, a);
    for (uint32_t i = 0; i < V->lanes; i++)
      P(i ? ", " : ", <", TV(v_int(by * (int64_t)(V->dir > 0 ? i : V->lanes - 1 - i), a.ty)));
    P(">\n");
    a = v_ssa(r, a.ty);
  }
  return vl_fit(e, V, a, ty);
}

static Val vl_second(Em *e, const VecLoop *V, const Ins *n, int ty) {
  return n->fl & F_IMM ? v_int((int64_t)canon((uint64_t)(int64_t)(int32_t)n->b, ty), ty) : vl_use(e, V, n->b, ty);
}

// A word that is not 0 stands for a check that has failed. On x86-64 only its highest bit counts, because there is an
// instruction that collects these bits from all lanes.
#ifdef __x86_64__
#define VL_FAILS "slt"
#else
#define VL_FAILS "ne"
#endif

static void vl_bad(Em *e, VecLoop *V, Val word) {
  const int k = width_ix(word.ty);
  V->bad[k] = V->any[k] ? vl_two(e, V, "or", V->bad[k], word) : word;
  V->any[k] = true;
}

static void vl_wrong(Em *e, VecLoop *V, Val bit, int ty) { vl_bad(e, V, vl_conv(e, V, "sext", bit, ty)); }

static int vl_shape(const VecLoop *V, int ty) { return (__builtin_ctz(V->lanes) - 3) * 4 + width_ix(ty); }

static Val vl_reduce(Em *e, const VecLoop *V, VlSum op, Val a) { // one number from all lanes
  room(&e->t, 4096);
  e->used.reduce[op] |= 1u << vl_shape(V, a.ty);
  const uint32_t r = ssa(e);
  P("call ", TY(a.ty), " @llvm.vector.reduce.", VL_SUM[op], ".v", V->lanes, TY(a.ty), "("), vl_type(e, V, a.ty), P(" ");
  vl_put(e, V, a), P(")\n");
  return v_ssa(r, a.ty);
}

// Did r = a <op> b overflow, where one of the two is the same in all rounds (swap: a)? Bits.
static Val vl_over(Em *e, const VecLoop *V, int op, bool swap, Val a, Val b, Val r) {
  if (b.k == V_INT) // adding x >= 0 makes a number larger and x < 0 smaller, or it has overflowed
    return vl_icmp(e, V, ((int64_t)b.v < 0) != (op == 1) ? "sgt" : "slt", r, a);
  // LLVM may know the sign of x: then it is one comparison
  return vl_two(e, V, "xor", vl_icmp(e, V, op ? "sgt" : "slt", r, swap ? b : a),
                vl_icmp(e, V, "slt", swap ? a : b, v_int(0, r.ty)));
}

// The same, but only the signs are looked at now (see the top), and the lanes later if they have to be. x: what is
// the same in all rounds, as one number.
static bool vl_later(Em *e, VecLoop *V, int op, bool swap, Val a, Val b, Val r, Val x) {
  if (V->nlate == VL_LATE) return false;
  const int ty = r.ty, k = width_ix(ty);
  const Val other = swap ? b : a; // if the number grows, the result tells, else what it was before
  Val word;
  if (x.k == V_INT) {
    word = ((int64_t)x.v < 0) == (op == 1) ? r : other;
    if (word.k == V_INT) return false; // a number that all lanes share: nothing to put together
  } else {
    const Val grows = icmp(e, op ? "slt" : "sge", x, v_int(0, ty));
    room(&e->t, 1024);
    const uint32_t q = ssa(e);
    P("select ", TV(grows), ", "), vl_type(e, V, ty), P(" ", r, ", "), vl_type(e, V, ty), P(" "), vl_put(e, V, other);
    P("\n");
    word = v_ssa(q, ty);
  }
  V->maybe[k] = V->some[k] ? vl_two(e, V, "or", V->maybe[k], word) : word;
  V->some[k] = true;
  V->late[V->nlate].op = (uint8_t)op, V->late[V->nlate].swap = swap;
  V->late[V->nlate].a = a, V->late[V->nlate].b = b, V->late[V->nlate++].r = r;
  return true;
}

// a <op> b with vectors. over: did it overflow? Bits if *word is false, else a word as vl_bad() wants it.
// late: the check may wait; then *late says that it does, and nothing is in *over.
static Val vl_arith(Em *e, VecLoop *V, const Ins *n, int op, Val *over, bool *word, bool *late) {
  static const char *const PLAIN[3] = {"add", "sub", "mul"};
  const int ty = n->ty;
  const bool sg = ty_is_signed(ty);
  const Val a = vl_use(e, V, n->a, ty), b = vl_second(e, V, n, ty);
  *word = false;
  if (!over) return vl_two(e, V, PLAIN[op], a, b);
  if (op == 2) { // twice the bits hold every product
    const int to = (ty_is_signed(ty) ? T_I64 : T_U64) + (width_ix(ty) - 1) * 2;
    const Val all = vl_two(e, V, "mul", vl_fit(e, V, a, to), vl_fit(e, V, b, to)), r = vl_conv(e, V, "trunc", all, ty);
    *over = vl_icmp(e, V, "ne", all, vl_fit(e, V, r, to));
    return r;
  }
  const Val r = vl_two(e, V, PLAIN[op], a, b);
  if (!sg) {
    *over = op ? vl_icmp(e, V, "ult", a, b) : vl_icmp(e, V, "ult", r, a);
  } else if (b.k == V_INT || vl_value(V, n->b).how == VL_SAME || (!op && vl_value(V, n->a).how == VL_SAME)) {
    const bool swap = b.k != V_INT && vl_value(V, n->b).how != VL_SAME;
    if (late && vl_later(e, V, op, swap, a, b, r, b.k == V_INT ? b : use_as(e, swap ? n->a : n->b, ty)))
      return *late = true, r;
    *over = vl_over(e, V, op, swap, a, b, r);
  } else {
#ifdef __x86_64__ // the sign of the sum differs from both; that of the difference from a, and a and b differ
    *over = vl_two(e, V, "and", vl_two(e, V, "xor", a, r), vl_two(e, V, "xor", op ? a : b, op ? b : r));
#else // there is an addition that stops at the largest number
    e->used.stop[op] |= 1u << vl_shape(V, ty);
    room(&e->t, 1024);
    const uint32_t q = ssa(e);
    P("call "), vl_type(e, V, ty), P(" @llvm.", op ? "ssub" : "sadd", ".sat.v", V->lanes, TY(ty), "("),
        vl_type(e, V, ty);
    P(" "), vl_put(e, V, a), P(", "), vl_type(e, V, ty), P(" "), vl_put(e, V, b), P(")\n");
    *over = vl_two(e, V, "xor", r, v_ssa(q, ty));
#endif
    *word = true;
  }
  return r;
}

static Val vl_select(Em *e, const VecLoop *V, Val c, Val a, Val b) {
  room(&e->t, 4096);
  const uint32_t r = ssa(e);
  P("select "), vl_type(e, V, T_BOOL), P(" "), vl_put(e, V, c), P(", "), vl_type(e, V, a.ty), P(" "), vl_put(e, V, a);
  P(", "), vl_type(e, V, a.ty), P(" "), vl_put(e, V, b), P("\n");
  return v_ssa(r, a.ty);
}

static Val vl_cast(Em *e, VecLoop *V, const Ins *n) {
  const int from = n->x, to = n->ty, fb = BITS[from], tb = BITS[to];
  const bool fs = ty_is_signed(from), ts = ty_is_signed(to);
  const Val a = vl_use(e, V, n->a, from), r = tb == fb ? vl_fit(e, V, a, to)
                                                       : vl_conv(e, V,
                                                                 tb < fb ? "trunc"
                                                                 : fs    ? "sext"
                                                                         : "zext",
                                                                 a, to);
  if (n->fl & (F_SAFE | F_WRAP)) return r;
  if (fs && ts && tb < fb)
    vl_wrong(e, V, vl_icmp(e, V, "ne", a, vl_fit(e, V, r, from)), from);
  else if (fs && !ts && tb >= fb)
    vl_wrong(e, V, vl_icmp(e, V, "slt", a, v_int(0, from)), from);
  else if ((fs != ts || !fs) && (ts ? tb <= fb : tb < fb))
    vl_wrong(e, V, vl_icmp(e, V, "ugt", a, v_int((int64_t)(ts ? (1ull << (tb - 1)) - 1 : (1ull << tb) - 1), from)),
             from);
  return r;
}

static void vl_ins(Em *e, VecLoop *V, uint32_t i) {
  const Ins *n = &e->f->code[i];
  const int ty = n->ty;
  Val r, over;
  bool word, late = false;
  switch (n->op) {
  case IR_MOV: r = vl_use(e, V, n->a, ty); break;
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
    if (n->fl & F_SAFE) {
      r = vl_arith(e, V, n, n->op - IR_ADD, NULL, &word, NULL);
      break;
    }
    r = vl_arith(e, V, n, n->op - IR_ADD, &over, &word, &late);
    if (late) break;
    if (word)
      vl_bad(e, V, over);
    else
      vl_wrong(e, V, over, ty);
    break;
  case IR_ADDW:
  case IR_SUBW:
  case IR_MULW: r = vl_arith(e, V, n, n->op - IR_ADDW, NULL, &word, NULL); break;
  case IR_ADDF:
  case IR_SUBF:
  case IR_MULF: {
    const Val c = vl_use(e, V, n->c, T_BOOL);
    r = vl_arith(e, V, n, n->op - IR_ADDF, &over, &word, NULL);
    if (word) over = vl_icmp(e, V, VL_FAILS, over, v_int(0, ty));
    V->known[vl_find(V, n->c)].now = vl_two(e, V, "or", c, over);
    break;
  }
  case IR_NEG: {
    const Val a = vl_use(e, V, n->a, ty);
    if (!(n->fl & F_SAFE))
      vl_wrong(e, V,
               vl_icmp(e, V, ty_is_signed(ty) ? "eq" : "ne", a,
                       v_int(ty_is_signed(ty) ? (int64_t)canon(1ull << (BITS[ty] - 1), ty) : 0, ty)),
               ty);
    r = vl_two(e, V, "sub", v_int(0, ty), a);
    break;
  }
  case IR_AND:
  case IR_OR:
  case IR_XOR:
    r = vl_two(e, V,
               n->op == IR_AND  ? "and"
               : n->op == IR_OR ? "or"
                                : "xor",
               vl_use(e, V, n->a, ty), vl_second(e, V, n, ty));
    break;
  case IR_NOT: r = vl_two(e, V, "xor", vl_use(e, V, n->a, ty), v_int((int64_t)canon(~0ull, ty), ty)); break;
  case IR_SHL:
  case IR_SHR:
    r = vl_two(e, V,
               n->op == IR_SHL    ? "shl"
               : ty_is_signed(ty) ? "ashr"
                                  : "lshr",
               vl_use(e, V, n->a, ty), vl_second(e, V, n, ty));
    break;
  case IR_CAST: r = vl_cast(e, V, n); break;
  case IR_CMP: r = vl_icmp(e, V, ICC[ty_is_signed(ty)][n->x], vl_use(e, V, n->a, ty), vl_second(e, V, n, ty)); break;
  case IR_SEL: r = vl_select(e, V, vl_use(e, V, n->a, T_BOOL), vl_use(e, V, n->b, ty), vl_use(e, V, n->c, ty)); break;
  default: return; // TRAPIF and places in memory: the caller
  }
  V->known[vl_find(V, n->dst)].now = r;
}

static Val vl_address(Em *e, const Ins *n) { // in the first round
  return n->op == IR_LD || n->op == IR_ST ? address(e, use_as(e, n->a, T_PTR), (int32_t)n->c)
                                          : element(e, n, ty_size(n->ty));
}

static Val vl_lowest(Em *e, const VecLoop *V, uint32_t p) { // the address where the vector starts
  return V->dir > 0 ? V->place[p].address
                    : address(e, V->place[p].address, -(int64_t)((V->lanes - 1) * V->place[p].size));
}

// What one round does, without its jumps, its stores and the results of its sums. dry: only counters and addresses.
static void vl_round(Em *e, VecLoop *V, bool dry) {
  for (uint32_t k = 0; k < V->n; k++) // as in the beginning
    if (V->known[k].counts)
      V->known[k].is = (VlValue){.how = VL_STEP, .by = V->known[k].is.by, .root = vl_mix(V->known[k].v, 0, 1)};
  V->nplace = 0;
  for (uint32_t i = V->loop + 2; i + 1 < V->end; i++) {
    const Ins *n = &V->f->code[i];
    const uint32_t p = V->nplace;
    VlValue to;
    room(&e->t, 2048);
    for (uint32_t k = 0; k < V->nsum && !dry; k++) {
      Val *now = &V->sum[k].now;
      if (V->sum[k].at == i)
        *now = n->op != IR_SEL && n->fl & F_IMM ? v_int((int32_t)n->b, n->ty) : vl_use(e, V, V->sum[k].x, n->ty);
      if (V->sum[k].choice == i && V->sum[k].when)
        *now = vl_select(e, V, vl_use(e, V, V->sum[k].when, T_BOOL), *now, v_int(0, n->ty));
    }
    if (V->skip[i - V->loop]) continue;
    vl_follow(V, i, &to); // as in the plan
    if (V->nplace > p) V->place[p].address = vl_address(e, n);
    if (V->nplace > p && V->place[p].store) {
      if (!dry) V->place[p].value = vl_use(e, V, n->op == IR_ST ? n->b : n->c, n->ty);
    } else if (n->op == IR_TRAPIF) {
      if (!dry) vl_wrong(e, V, vl_use(e, V, n->a, T_BOOL), (3 - __builtin_ctz(V->widest)) * 2);
    } else if (to.how != VL_DATA) {
      if (to.how != VL_NEW) emit_ins(e, n);
    } else if (!dry && V->nplace > p) {
      const Val at = vl_lowest(e, V, p);
      const int ty = n->ty == T_BOOL ? T_U8 : n->ty;
      room(&e->t, 1024);
      const uint32_t r = ssa(e);
      P("load "), vl_type(e, V, ty), P(", ptr ", at, ", align 1, !tbaa " MD_HEAP), put_alias(e, n->x), P("\n");
      V->known[vl_find(V, n->dst)].now = ty == n->ty ? v_ssa(r, ty) : vl_conv(e, V, "trunc", v_ssa(r, ty), T_BOOL);
    } else if (!dry) {
      vl_ins(e, V, i);
    }
    vl_set(V, i, to);
  }
}

// Is the highest bit set in one of the lanes?
static Val vl_signs(Em *e, const VecLoop *V, Val word) {
#ifdef __x86_64__ // has an instruction that collects the highest bits of a register
  const int ty = word.ty;
  uint32_t lanes = V->lanes;
  while (lanes * (uint32_t)ty_size(ty) > 64) { // more than a register holds: the two halves together first
    room(&e->t, 4096);
    uint32_t half[2];
    for (uint32_t h = 0; h < 2; h++) {
      half[h] = ssa(e);
      P("shufflevector <", lanes, " x ", TY(ty), "> ", word, ", <", lanes, " x ", TY(ty), "> poison, <", lanes / 2,
        " x i32> <");
      for (uint32_t i = 0; i < lanes / 2; i++) P(i ? ", i32 " : "i32 ", h * lanes / 2 + i);
      P(">\n");
    }
    lanes /= 2;
    const uint32_t both = ssa(e);
    P("or <", lanes, " x ", TY(ty), "> %", half[0], ", %", half[1], "\n");
    word = v_ssa(both, ty);
  }
  room(&e->t, 1024);
  const uint32_t m = ssa(e);
  P("icmp slt <", lanes, " x ", TY(ty), "> ", word, ", zeroinitializer\n");
  const uint32_t r = ssa(e);
  P("bitcast <", lanes, " x i1> %", m, " to i", lanes, "\n");
  const uint32_t s = ssa(e);
  P("icmp ne i", lanes, " %", r, ", 0\n");
  return v_ssa(s, T_BOOL);
#else
  return icmp(e, "slt", vl_reduce(e, V, VL_OR, word), v_int(0, word.ty));
#endif
}

static Val vl_failed(Em *e, const VecLoop *V) { // does a check fail in one of the rounds?
  Val all = v_int(0, T_BOOL);
  for (int k = 0; k < 4; k++) {
    if (!V->any[k]) continue;
#ifdef __x86_64__
    const Val bit = vl_signs(e, V, V->bad[k]);
#else
    const Val bit = icmp(e, VL_FAILS, vl_reduce(e, V, VL_OR, V->bad[k]), v_int(0, k * 2));
#endif
    all = all.k == V_INT ? bit : bin(e, "or", all, bit);
  }
  for (uint32_t k = 0; k < V->nsum; k++) {
    if (!V->sum[k].checked) continue;
    const Val x = V->sum[k].now, s = use_as(e, V->sum[k].v, x.ty);
    const int ty = x.ty, most = BITS[ty] - 1 - ty_is_signed(ty); // the sum is below 2^most, each number below 2^each
    const int each = most - __builtin_ctz(V->lanes);
    const bool sg = ty_is_signed(ty);
    const Val sum = icmp(e, "slt", sg ? bin(e, "add", s, v_int((int64_t)(1ull << most), ty)) : s, v_int(0, ty));
    const Val one = vl_reduce(e, V, VL_OR, sg ? vl_two(e, V, "add", x, v_int((int64_t)(1ull << each), ty)) : x);
    const Val bit = bin(e, "or", icmp(e, "ugt", one, v_int((int64_t)(1ull << (each + sg)) - 1, ty)), sum);
    all = all.k == V_INT ? bit : bin(e, "or", all, bit);
  }
  return all;
}

static void put_vector_slots(Em *e) { // at the start of the function
  for (uint32_t q = 0; q < e->nvloop; q++) {
    room(&e->t, 64);
    P("  %W", q, ".left = alloca i64\n");
  }
}

// The loop on vectors, in front of the old one.
static void put_vectors(Em *e, uint32_t q) {
  VecLoop V;
  Val top[VL_MOST];
  if (!plan_vectors(e->f, &V, e->vloop[q].loop, e->vloop[q].end)) return; // cannot be
  const Ins *test = &e->f->code[V.end - 1];
  const uint32_t least = V.lanes + e->vloop[q].last, head = test->c;
  room(&e->t, 4096);
  P("  ; ", V.lanes, " rounds of a loop at once\n");
  for (uint32_t k = 0; k < V.n; k++)
    if (V.known[k].counts) top[k] = use(e, V.known[k].v);
  vl_round(e, &V, true);
  // How many rounds are to come? After the first of them the test sees `at`.
  const bool up = vl_value(&V, test->a).by > 0, sg = test->ty != T_U64;
  const Val at = to64(e, use_as(e, test->a, test->ty)),
            end = test->fl & F_IMM ? to64(e, imm(test, test->ty)) : to64(e, use_as(e, test->b, test->ty));
  for (uint32_t k = 0; k < V.n; k++)
    if (V.known[k].counts) def(e, V.known[k].v, top[k]);
  const Val left = bin(e, "add", up ? bin(e, "sub", end, at) : bin(e, "sub", at, end), v_int(1, T_I64));
  Val go = icmp(e, "uge", left, v_int(least, T_I64));
  if (test->x != CC_NE)
    go = bin(e, "and", go, up ? icmp(e, sg ? "sle" : "ule", at, end) : icmp(e, sg ? "sge" : "uge", at, end));
  for (uint32_t k = 0; k < V.npair; k++) {
    room(&e->t, 1024);
    const uint32_t x = V.pair[k].x, y = V.pair[k].y;
    const int64_t size = V.place[x].size, all = size * V.lanes;
    const bool back = V.place[x].store && !V.place[y].store; // see vl_apart
    const Val a = to64(e, V.place[x].address), b = to64(e, V.place[y].address),
              d = V.dir > 0 ? bin(e, "sub", b, a) : bin(e, "sub", a, b);
    go = bin(e, "and", go,
             icmp(e, "uge", bin(e, "add", d, v_int(back ? all - 1 : -1, T_I64)),
                  v_int(back ? all + size - 1 : all - 1, T_I64)));
  }
  P("  store ", TV(left), ", ptr %W", q, ".left\n  br i1 ", go, ", label %W", q, ".go, label %L", head, "\nW", q,
    ".go:\n");
  e->epoch++;

  for (uint32_t k = 0; k < V.n; k++)
    if (V.known[k].counts) top[k] = use(e, V.known[k].v);
  const uint32_t before = ssa(e);
  P("load i64, ptr %W", q, ".left\n");
  vl_round(e, &V, false);
  room(&e->t, 4096);
  for (uint32_t k = 0; k < V.n; k++) // the old loop would start here
    if (V.known[k].counts) def(e, V.known[k].v, top[k]);
  const Val bad = vl_failed(e, &V);
  room(&e->t, 1024);
  if (V.nlate) { // the signs first; the lanes one by one only if they say so
    Val look = bad;
    for (int k = 0; k < 4; k++) {
      if (!V.some[k]) continue;
      const Val bit = vl_signs(e, &V, V.maybe[k]);
      look = look.k == V_INT ? bit : bin(e, "or", look, bit);
    }
    room(&e->t, 1024);
    P("  br i1 ", look, ", label %W", q, ".look, label %W", q, ".do, !prof " MD_NEVER "\nW", q, ".look:\n");
    for (uint32_t k = 0; k < V.nlate; k++)
      vl_wrong(e, &V, vl_over(e, &V, V.late[k].op, V.late[k].swap, V.late[k].a, V.late[k].b, V.late[k].r),
               V.late[k].r.ty);
    const Val sure = vl_failed(e, &V);
    room(&e->t, 1024);
    P("  br i1 ", sure, ", label %L", head, ", label %W", q, ".do, !prof " MD_NEVER "\nW", q, ".do:\n");
  } else {
    const uint32_t fine = e->next++;
    P("  br i1 ", bad, ", label %L", head, ", label %", fine, ", !prof " MD_NEVER "\n", fine, ":\n");
  }
  for (uint32_t p = 0; p < V.nplace; p++) {
    if (!V.place[p].store) continue;
    const Val to = vl_lowest(e, &V, p);
    Val a = V.place[p].value;
    if (a.ty == T_BOOL) a = vl_fit(e, &V, a, T_U8);
    room(&e->t, 4096);
    P("  store "), vl_type(e, &V, a.ty), P(" "), vl_put(e, &V, a), P(", ptr ", to, ", align 1, !tbaa " MD_HEAP);
    put_alias(e, V.place[p].class), P("\n");
  }
  for (uint32_t k = 0; k < V.nsum; k++) {
    static const char *const PLAIN[] = {"add", "and", "or", "xor"}, *const BETTER[] = {"sgt", "slt", "ugt", "ult"};
    const VlSum op = V.sum[k].op;
    const Val x = vl_reduce(e, &V, op, V.sum[k].now), s = use_as(e, V.sum[k].v, x.ty);
    if (op < VL_SMAX) {
      def(e, V.sum[k].v, bin(e, V.sum[k].minus ? "sub" : PLAIN[op], s, x));
      continue;
    }
    const Val c = icmp(e, BETTER[op - VL_SMAX], x, s);
    const uint32_t r = ssa(e);
    P("select ", TV(c), ", ", TV(x), ", ", TV(s), "\n");
    def(e, V.sum[k].v, v_ssa(r, x.ty));
  }
  for (uint32_t k = 0; k < V.n; k++) {
    room(&e->t, 1024);
    if (V.known[k].counts) def(e, V.known[k].v, bin(e, "add", top[k], v_int(V.known[k].is.by * V.lanes, top[k].ty)));
  }
  const Val now = bin(e, "sub", v_ssa(before, T_I64), v_int(V.lanes, T_I64));
  P("  store ", TV(now), ", ptr %W", q, ".left\n");
  const Val more = icmp(e, "uge", now, v_int(least, T_I64));
  const uint32_t few = e->next++;
  const uint32_t rules = loop_rules(e, ", !8"); // it is long enough: LLVM shall not make copies of it
  P("  br i1 ", more, ", label %W", q, ".go, label %", few, ", !llvm.loop !", rules, "\n", few, ":\n");
  if (e->vloop[q].last) {
    P("  br label %L", head, "\n");
  } else {
    const Val done = icmp(e, "eq", now, v_int(0, T_I64));
    P("  br i1 ", done, ", label %W", q, ".out, label %L", head, "\n");
  }
  e->epoch++;
  e->open = false;
}

static void end_vectors(Em *e, uint32_t q) { // behind the old loop
  if (e->vloop[q].last) return;
  room(&e->t, 256);
  if (e->open) P("  br label %W", q, ".out\n");
  P("W", q, ".out:\n");
  e->epoch++;
  e->open = true;
}
