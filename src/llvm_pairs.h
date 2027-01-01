// llvm_pairs.h - two rounds of a loop compute side by side before they store. Included by llvm.c.
//
//     for j in i + 1..n                         for j in i + 1..n by 2
//       d := x[i] - x[j]                          d, its root and the quotient of rounds j and j + 1, in vectors of two
//       m := t / (d * sqrt(d))           ->       v[i] -= d * m, v[j] += d * m            as round j did
//       v[i] -= d * m                             v[i] -= d * m, v[j + 1] += d * m        as round j + 1 did
//       v[j] += d * m
//
// A round of such a loop first computes from what it loads. Then it changes a place that every round changes
// (v[i]) and one of its own (v[j]). These may be the same place, so LLVM takes no two rounds together, and each
// root and each division is made for one number. For two numbers in one vector they take as long.
//
// The first part of a round is what stands before its first store, and before the first load that a store of
// the loop can reach. It only loads and computes. So the first parts of two rounds may run before the second
// part of the first of them, if no store of the loop reaches what they load. That is so if the two lie in
// different alias classes, or in different fields of the elements of one list: both addresses are then
// base + index * size + offset with the same base and size, and the offsets lie apart inside an element.
// The second parts run one after the other as before. So every number is made by the same operations in the
// same order, and all results have the same bits.
//
// Whole numbers, addresses, loads and conversions of the first part are made twice, the rest once on vectors.
// Nothing in such a loop can fail: it is straight code without checks. If the number of rounds is odd, the last
// one follows as it was. The old loop stays behind all this, for a counter that has passed its limit before the
// first round.
//
// Measured with the nbody of benchmarks/, whose inner loop is such a loop, before and after: Apple M5 104 -> 91 ms
// with Apple clang 21 and 103 -> 85 with clang 23, three M1 193 -> 171, 148 -> 136 and 222 -> 202 with Apple clang
// 17. There the unit that divides and takes roots is what a step waits for, and it takes two numbers as fast as
// one. Other processors have more of it and lose by the moves between vectors and single numbers: AMD EPYC 7763
// 220 -> 228 ms, 9V74 164 -> 176, 9V45 135 -> 147 and two ARM servers 250 -> 270 with clang 18, AMD Zen 3 and 4 and
// an Intel Xeon 8573C 224 -> 246, 201 -> 224 and 189 -> 203 with clang 20 on Windows. So the rule is for Apple's.
#if defined __APPLE__ && defined __aarch64__
#define PAIR_HERE true
#else
#define PAIR_HERE false
#endif

enum { PAIR_MOST = 96, PAIR_STORES = 16 };

typedef struct {
  uint32_t base; // known: the address is base + index * scale + off, and the access lies inside one element
  int64_t scale, off;
  uint8_t size, class;
  bool known, moves; // moves: the index is not the same in every round
} PairPlace;

// Where the load or store at i goes. `written`: what the body of the loop writes.
static PairPlace pair_place(const IrFunc *f, uint32_t body, uint32_t i, const uint8_t *written, uint32_t iv) {
  const Ins *n = &f->code[i];
  PairPlace p = {.class = n->x, .size = (uint8_t)ty_size(n->ty), .moves = true};
  for (uint32_t k = i; k-- > body;) { // the instruction that made the address
    const Ins *d = &f->code[k];
    if (!(OPND[d->op] & DD) || d->dst != n->a) continue;
    const int64_t scale = (int32_t)d->c, off = (int32_t)n->c;
    if (d->op != IR_LEA || written[d->a] || scale <= 0 || off < 0 || off + p.size > scale) return p;
    p.known = true, p.base = d->a, p.scale = scale, p.off = off;
    p.moves = !(d->fl & F_IMM) && (d->b == iv || written[d->b]);
    return p;
  }
  p.moves = written[n->a]; // made before the loop, or in the round before
  return p;
}

static bool pair_apart(const PairPlace *a, const PairPlace *b) { // they never share a byte
  if (a->class && b->class && a->class != b->class) return true;
  return a->known && b->known && a->base == b->base && a->scale == b->scale &&
         (a->off + a->size <= b->off || b->off + b->size <= a->off);
}

// Can the loop run two rounds at a time? Then the second part of a round is what stands from *commit to *stop.
static bool plan_pair(const IrFunc *f, uint32_t loop, uint32_t end, uint32_t *commit, uint32_t *stop) {
  const Ins *c = f->code, *test = &c[end - 1], *step = test - 1;
  if (c[loop].a || end - loop < 8 || end - loop > PAIR_MOST || c[loop + 1].op != IR_LABEL) return false;
  const uint32_t head = c[loop + 1].a, body = loop + 2;
  // In front of the counting stands the label that `continue` would jump to. Nothing does here.
  const uint32_t latch = end - 2 - (c[end - 3].op == IR_LABEL), next = latch < end - 2 ? c[latch].a : NONE;
  if (test->op != IR_JCC || test->c != head || test->x != CC_LT || test->fl & F_NOT || ty_is_float(test->ty) ||
      test->ty == T_PTR)
    return false;
  if (step->op != IR_ADD || step->dst != test->a || step->a != step->dst || !(step->fl & F_IMM) || step->b != 1 ||
      !(step->fl & F_SAFE))
    return false;
  const uint32_t iv = step->dst;
  if (f->vty[iv] != test->ty) return false;
  for (uint32_t i = 0; i < f->ncode; i++) // no other way in
    if ((i != end - 1 && target(&c[i]) == head) || (next != NONE && target(&c[i]) == next)) return false;

  uint8_t *written = xzalloc(f->nvreg), *early = xzalloc(f->nvreg); // early: 1 = the same in both rounds, 2 = not
  PairPlace store[PAIR_STORES];
  uint32_t nstore = 0, first = latch;
  bool ok = true, hard = false, stuck = false;
  for (uint32_t i = body; i < latch && ok; i++) { // straight code that cannot fail
    const Ins *n = &c[i];
    switch (n->op) {
    case IR_NOP: ok = n->x != 0; continue;
    case IR_ICONST:
    case IR_FCONST:
    case IR_MOV:
    case IR_LEA:
    case IR_LD:
    case IR_ST: break;
    case IR_ADD:
    case IR_SUB:
    case IR_MUL: ok = n->fl & F_SAFE; break;
    case IR_FADD:
    case IR_FSUB:
    case IR_FMUL:
    case IR_FDIV:
    case IR_FMA:
    case IR_FMS:
    case IR_FNEG:
    case IR_FABS:
    case IR_FSQRT: ok = !(n->fl & F_RELAX); break;
    case IR_CAST: ok = ty_is_float(n->ty) && (n->x <= T_U8 || ty_is_float(n->x)); break; // these cannot fail
    default: ok = false;
    }
    if (OPND[n->op] & DD) ok &= n->dst != iv, written[n->dst] = 1;
  }
  ok &= test->fl & F_IMM || (test->b != iv && !written[test->b]);
  for (uint32_t i = body; i < latch && ok; i++) {
    if (c[i].op != IR_ST) continue;
    if (nstore == PAIR_STORES) ok = false;
    if (ok) store[nstore] = pair_place(f, body, i, written, iv), ok = store[nstore++].known;
  }
  for (uint32_t i = body; i < latch && ok && first == latch; i++) { // the first part ends here
    if (c[i].op == IR_ST) first = i;
    if (c[i].op != IR_LD) continue;
    const PairPlace p = pair_place(f, body, i, written, iv);
    for (uint32_t k = 0; k < nstore; k++)
      if (!pair_apart(&p, &store[k])) first = i;
  }
  ok &= nstore && first < latch;
  for (uint32_t i = body; i < first && ok; i++) { // it needs nothing that a round before has made
    const Ins *n = &c[i];
    if (n->op == IR_NOP) continue;
    const uint32_t o = OPND[n->op];
    uint32_t v[3], k = 0;
    if (o & UA) v[k++] = n->a;
    if (o & UB && !(n->fl & F_IMM)) v[k++] = n->b;
    if (o & UC) v[k++] = n->c;
    bool vary = false;
    while (k-- > 0) {
      if (v[k] == iv)
        vary = true;
      else if (written[v[k]])
        ok &= early[v[k]] != 0, vary |= early[v[k]] == 2;
    }
    early[n->dst] = vary ? 2 : 1;
    hard |= vary && (n->op == IR_FSQRT || n->op == IR_FDIV);
  }
  // LLVM is stuck only if a place that every round stores to may be one that another access moves over.
  for (uint32_t i = body; i < latch && ok && hard; i++) {
    if (c[i].op != IR_LD && c[i].op != IR_ST) continue;
    const PairPlace p = pair_place(f, body, i, written, iv);
    for (uint32_t k = 0; k < nstore && p.moves; k++) stuck |= !store[k].moves && !pair_apart(&p, &store[k]);
  }
  free(written), free(early);
  *commit = first, *stop = latch;
  return ok && hard && stuck;
}

// Innermost loops of the current function whose rounds go two at a time, unless another rule has them.
static void find_pairs(Em *e) {
  const IrFunc *f = e->f;
  uint32_t loop = NONE;
  e->npair = 0;
  for (uint32_t i = 0; i < f->ncode && e->npair < MAX_PAIRS; i++) {
    if (f->code[i].op == IR_LOOP) loop = i;
    if (f->code[i].op != IR_ENDLOOP || loop == NONE) continue;
    const uint32_t from = loop;
    uint32_t commit, stop;
    bool taken = false;
    loop = NONE;
    for (uint32_t q = 0; q < e->nvloop; q++) taken |= e->vloop[q].loop == from;
    for (uint32_t q = 0; q < e->nscan; q++) taken |= e->scan[q] == from;
    if (taken || !plan_pair(f, from, i, &commit, &stop)) continue;
    e->pair[e->npair].loop = from, e->pair[e->npair].end = i, e->pair[e->npair].commit = commit;
    e->pair[e->npair].stop = stop, e->pair[e->npair].outer = NONE;
    for (uint32_t k = from, inner = 0; k-- > 0;) { // the loop around it
      const Ins *n = &f->code[k];
      if (n->op == IR_ENDLOOP) inner++;
      if (n->op != IR_LOOP || inner-- > 0) continue;
      if (!n->a && f->code[k + 1].op == IR_LABEL) e->pair[e->npair].outer = f->code[k + 1].a;
      break;
    }
    e->npair++;
    // The new loop jumps over the old one, so what that writes has to live in memory.
    for (uint32_t k = from; k < i; k++)
      if (OPND[f->code[k].op] & DD) e->slot[f->code[k].dst] = 1;
  }
}

// ---------------------------------------------------------------- printing
typedef struct {
  uint8_t how; // 0: the first part does not write it, 1: the same in both rounds, 2: not the same
  bool has[2], whole;
  Val one[2], both; // how 1: one[0]. how 2: the values of the two rounds, and/or both in a vector
} PairVal;

static Val pair_one(Em *e, PairVal *p, uint32_t lane) {
  if (p->how == 1) return p->one[0];
  if (!p->has[lane]) {
    room(&e->t, 256);
    const uint32_t r = ssa(e);
    P("extractelement ", VT(p->both.ty), " "), put_vector(e, p->both), P(", i64 ", lane, "\n");
    p->one[lane] = v_ssa(r, p->both.ty), p->has[lane] = true;
  }
  return p->one[lane];
}

static Val pair_both(Em *e, PairVal *p, uint32_t v, int ty) {
  if (p->how < 2) return splat(e, p->how ? as(e, p->one[0], ty) : use_as(e, v, ty));
  if (!p->whole) {
    room(&e->t, 512);
    const Val a = as(e, p->one[0], ty), b = as(e, p->one[1], ty);
    const uint32_t r = ssa(e);
    P("insertelement ", VT(ty), " poison, ", TV(a), ", i64 0\n");
    const uint32_t q = ssa(e);
    P("insertelement ", VT(ty), " %", r, ", ", TV(b), ", i64 1\n");
    p->both = v_ssa(q, ty), p->whole = true;
  }
  return p->both;
}

static void emit_code(Em *e, uint32_t from, uint32_t to);

// The loop that runs two rounds at a time, and one more round, in front of the old loop.
static void put_pair(Em *e, uint32_t q) {
  const IrFunc *f = e->f;
  const uint32_t loop = e->pair[q].loop, end = e->pair[q].end, commit = e->pair[q].commit, stop = e->pair[q].stop;
  const Ins *test = &f->code[end - 1];
  const uint32_t iv = test->a, head = test->c;
  const int ty = test->ty;
  const uint8_t lanes = e->lanes;
  PairVal *pv = xzalloc(f->nvreg * sizeof *pv);
  room(&e->t, 4096);
  P("  ; two rounds of a loop side by side\n");
  // LLVM has to see how many rounds there are, so that it can lay short loops out flat: the new loop counts like
  // the old one, in steps of two, up to the start of the last round.
  const bool sg = ty_is_signed(ty);
  const char *const lt = sg ? "slt" : "ult";
  const Val limit = test->fl & F_IMM ? imm(test, ty) : use_as(e, test->b, ty), at = use_as(e, iv, ty);
  const Val in = icmp(e, lt, at, limit);
  P("  br i1 ", in, ", label %D", q, ".in, label %L", head, "\nD", q, ".in:\n");
  const Val last = bin(e, sg ? "sub nsw" : "sub nuw", limit, v_int(1, ty));
  Val enough = icmp(e, lt, at, last);
  P("  br i1 ", enough, ", label %D", q, ".go, label %D", q, ".one\nD", q, ".go:\n");
  e->epoch++;
  e->lanes = 2;
  const Val first = use(e, iv);
  for (uint32_t i = loop + 2; i < commit; i++) { // the first part of both rounds
    const Ins *n = &f->code[i];
    if (n->op == IR_NOP) continue;
    const uint32_t o = OPND[n->op];
    const bool single = n->ty == T_F32;
    uint32_t v[3], k = 0;
    if (o & UA) v[k++] = n->a;
    if (o & UB && !(n->fl & F_IMM)) v[k++] = n->b;
    if (o & UC) v[k++] = n->c;
    bool vary = false;
    for (uint32_t x = 0; x < k; x++) vary |= v[x] == iv || pv[v[x]].how == 2;
    PairVal r = {.how = vary ? 2 : 1};
    room(&e->t, 4096);
    if (!vary) { // once, as ever
      emit_ins(e, n);
      r.one[0] = use(e, n->dst);
    } else if (n->op == IR_MOV && pv[n->a].how == 2) {
      r = pv[n->a];
    } else if (!ty_is_float(n->ty) || n->op == IR_LD || n->op == IR_CAST) { // twice
      for (uint32_t lane = 0; lane < 2; lane++) {
        def(e, iv, lane ? bin(e, "add", first, v_int(1, first.ty)) : first);
        for (uint32_t x = 0; x < k; x++)
          if (pv[v[x]].how == 2) def(e, v[x], pair_one(e, &pv[v[x]], lane));
        emit_ins(e, n);
        r.one[lane] = use(e, n->dst), r.has[lane] = true;
      }
    } else { // once, on vectors of two
      const Val a = pair_both(e, &pv[n->a], n->a, n->ty);
      Val b = a, z = a;
      if (o & UB) b = pair_both(e, &pv[n->b], n->b, n->ty);
      if (o & UC) z = pair_both(e, &pv[n->c], n->c, n->ty);
      room(&e->t, 4096);
      switch (n->op) {
      case IR_FADD: r.both = vec2(e, "fadd", a, b); break;
      case IR_FSUB: r.both = vec2(e, "fsub", a, b); break;
      case IR_FMUL: r.both = vec2(e, "fmul", a, b); break;
      case IR_FDIV: r.both = vec2(e, "fdiv", a, b); break;
      case IR_FABS:
      case IR_FSQRT:
        e->used.two_fun1[n->op == IR_FSQRT][single] = true;
        r.both = vec_call(e, FUN1[n->op == IR_FSQRT], FW[single], " ", a, NULL, NULL);
        break;
      default: { // IR_FNEG, and the fused ones: a * b + c, or c - a * b
        Val x = a;
        if (n->op != IR_FMA) {
          const uint32_t s = ssa(e);
          P("fneg ", VT(n->ty), " "), put_vector(e, a), P("\n");
          x = v_ssa(s, n->ty);
        }
        if (n->op == IR_FNEG) {
          r.both = x;
          break;
        }
        e->used.two_fuse[single] = true;
        r.both = vec_call(e, FUSE[0], FW[single], " ", x, &b, &z);
      }
      }
      r.whole = true;
    }
    pv[n->dst] = r;
  }
  for (uint32_t lane = 0; lane < 2; lane++) { // the second parts, one after the other
    room(&e->t, 1024);
    def(e, iv, lane ? bin(e, "add", first, v_int(1, first.ty)) : first);
    for (uint32_t v = 1; v < f->nvreg; v++) {
      room(&e->t, 512);
      if (pv[v].how) def(e, v, pair_one(e, &pv[v], lane));
    }
    emit_code(e, commit, stop);
  }
  room(&e->t, 4096);
  const Val next = bin(e, sg ? "add nsw" : "add nuw", first, v_int(2, first.ty));
  def(e, iv, next);
  enough = icmp(e, lt, next, last);
  const uint32_t few = e->next++;
  P("  br i1 ", enough, ", label %D", q, ".go, label %", few, "\n", few, ":\n");
  const Val done = icmp(e, "eq", next, limit);
  P("  br i1 ", done, ", label %D", q, ".out, label %D", q, ".one\nD", q, ".one:\n");
  e->epoch++;
  emit_code(e, loop + 2, stop); // the last round, as ever
  room(&e->t, 1024);
  def(e, iv, bin(e, sg ? "add nsw" : "add nuw", use(e, iv), v_int(1, first.ty)));
  P("  br label %D", q, ".out\n");
  e->lanes = lanes;
  e->epoch++;
  e->open = false;
  free(pv);
}

static void end_pair(Em *e, uint32_t q) { // behind the old loop
  room(&e->t, 256);
  if (e->open) P("  br label %D", q, ".out\n");
  P("D", q, ".out:\n");
  e->epoch++;
  e->open = true;
}
