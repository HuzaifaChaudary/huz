// llvm_chains.h - part of llvm.c: chains such as h = h * 31 + x are made in parts.
//
// Every round of such a loop waits for the multiplication of the round before, although a processor could
// do most of the work of several rounds at the same time. In wrapping arithmetic the result is the same if
// each round starts from 0 and the parts are joined afterwards. With four rounds, which give the parts a, b, c, d:
//
//   h * 31^4 + (a * 31 + b) * 31^2 + (c * 31 + d)
//
// That holds for every round in which h goes only through additions, subtractions, multiplications by a
// factor that stays the same, and shifts to the left: then the new h is h * factor + something that does not
// depend on h. Ifs are allowed where both ways have the same factor. The new loop stands in front of the old
// one, which does the rounds that are left. The rounds themselves run in their order, with all their checks:
// nobody can see h before the loop ends, because a check that fails ends the program.
#define CHAIN_MOST 64  // instructions in a round, at most
#define CHAIN_WORK 24  // those that cost something
#define CHAIN_LIGHT 12 // up to so many: eight rounds at a time, not four
#define CHAIN_DEPS 8   // vregs that depend on h at one place
#define CHAIN_LABELS 12
#define CHAINS 4       // in one loop
#define CHAIN_LOOPS 32 // in one function

typedef struct {
  uint64_t k;
  uint32_t v;
} Factor; // k * v, or k if v is 0. k == 0: not the same on all ways

typedef struct {
  uint32_t n;

  struct {
    uint32_t v;
    Factor by;
  } dep[CHAIN_DEPS];
} Deps; // the others do not depend on h

typedef struct {
  const IrFunc *f;
  uint32_t loop, end, latch, iv, by, rounds, n; // latch: where iv is counted

  struct {
    uint32_t h;
    Factor by;
  } chain[CHAINS];
} Chains;

static Factor *dep_of(Deps *d, uint32_t v) {
  for (uint32_t i = 0; i < d->n; i++)
    if (d->dep[i].v == v) return &d->dep[i].by;
  return NULL;
}

static bool set_dep(Deps *d, uint32_t v, const Factor *by) { // NULL: v does not depend on h any more
  Factor *old = dep_of(d, v);
  if (by && old) {
    *old = *by;
    return true;
  }
  if (by) {
    if (d->n == CHAIN_DEPS) return false;
    d->dep[d->n].v = v, d->dep[d->n++].by = *by;
  } else if (old) {
    uint32_t i = 0;
    while (d->dep[i].v != v) i++;
    d->dep[i] = d->dep[--d->n];
  }
  return true;
}

static bool join_deps(Deps *d, Deps *other) { // two ways meet
  for (uint32_t i = 0; i < d->n; i++) {
    const Factor *q = dep_of(other, d->dep[i].v), *p = &d->dep[i].by;
    if (!q || q->k != p->k || q->v != p->v) d->dep[i].by = (Factor){0, 0};
  }
  for (uint32_t i = 0; i < other->n; i++)
    if (!dep_of(d, other->dep[i].v) && !set_dep(d, other->dep[i].v, &(Factor){0, 0})) return false;
  return true;
}

static bool touched(const IrFunc *f, uint32_t from, uint32_t to, uint32_t v, bool written_only) {
  uint32_t r[64];
  for (uint32_t i = from; i < to; i++) {
    uint32_t n = writes(f, &f->code[i], r, 64);
    if (n > 64) return true;
    while (n-- > 0)
      if (r[n] == v) return true;
    if (written_only) continue;
    if ((n = reads(f, &f->code[i], r, 64)) > 64) return true;
    while (n-- > 0)
      if (r[n] == v) return true;
  }
  return false;
}

// The number that v always holds. Vregs may be assigned many times, but then always the same.
static bool always(const IrFunc *f, uint32_t v, uint64_t *is) {
  uint32_t r[64];
  bool found = false;
  for (uint32_t i = 0; i < f->nparams; i++)
    if (f->params[i] == v) return false;
  for (uint32_t i = 0; i < f->ncode; i++) {
    const Ins *n = &f->code[i];
    uint32_t k = writes(f, n, r, 64);
    if (k > 64) return false;
    bool here = false;
    while (k-- > 0) here |= r[k] == v;
    if (!here) continue;
    uint64_t x = n->b | (uint64_t)n->c << 32;
    if (n->op != IR_ICONST || (found && x != *is)) return false;
    *is = x, found = true;
  }
  return found;
}

// The factor of what n computes, whose operands depend on h. false: this cannot be done in parts.
static bool new_factor(const Chains *K, const Ins *n, Deps *d, int ty, Factor *to) {
  const IrFunc *f = K->f;
  const bool imm = n->fl & F_IMM;
  const Factor *a = dep_of(d, n->a), *b = imm ? NULL : dep_of(d, n->b);
  if (n->ty != ty && (BITS[n->ty] != 64 || BITS[ty] != 64 || n->ty > T_U64)) return false;
  switch (n->op) {
  case IR_MOV: *to = *a; return true;
  case IR_CAST: *to = *a; return n->fl & F_WRAP && BITS[n->x] == 64 && n->x <= T_U64 && BITS[ty] == 64;
  case IR_SEL: {
    const Factor *c = dep_of(d, n->c);
    if (a) return false;
    *to = b && c && b->k == c->k && b->v == c->v ? *b : (Factor){0, 0};
    return true;
  }
  case IR_ADDW:
  case IR_SUBW: {
    const Factor none = {0, 0};
    if ((a && !a->k) || (b && !b->k)) return false;
    if (a && b && a->v != b->v) return false;
    a = a ? a : &none, b = b ? b : &none;
    *to = (Factor){n->op == IR_ADDW ? a->k + b->k : a->k - b->k, a->v | b->v};
    return true;
  }
  case IR_SHL:
    if (!imm || b || !a->k || n->b >= BITS[ty]) return false;
    *to = (Factor){a->k << n->b, a->v};
    return true;
  case IR_MULW: {
    if (a && b) return false;
    const Factor *x = a ? a : b;
    uint32_t v = a ? n->b : n->a;
    uint64_t k = (uint64_t)(int64_t)(int32_t)n->b;
    if (!x->k) return false;
    if (imm || always(f, v, &k)) {
      *to = (Factor){x->k * k, x->v};
      return true;
    }
    if (x->k != 1 || x->v || touched(f, K->loop, K->end, v, true)) return false;
    *to = (Factor){1, v};
    return true;
  }
  default: return false;
  }
}

// Does h only go through a chain in every round, on all ways? Then by is its factor.
static bool is_chain(const Chains *K, uint32_t h, const uint32_t *label_at, Factor *by) {
  const IrFunc *f = K->f;
  const int ty = f->vty[h];

  struct {
    uint32_t label;
    Deps d;
  } seen[CHAIN_LABELS];

  uint32_t nseen = 0, r[64];
  Deps d = {.n = 1, .dep = {{h, {1, 0}}}};
  bool here = true; // is this place reached?
  for (uint32_t i = K->loop + 2; i < K->latch; i++) {
    const Ins *n = &f->code[i];
    if (n->op == IR_LABEL) {
      for (uint32_t q = 0; q < nseen; q++) {
        if (seen[q].label != n->a) continue;
        if (here && !join_deps(&d, &seen[q].d)) return false;
        if (!here) d = seen[q].d, here = true;
      }
      continue;
    }
    if (!here || n->op == IR_NOP) continue;
    const uint32_t to = target(n);
    uint32_t k = reads(f, n, r, 64), w;
    if (k > 64) return false;
    bool uses = false;
    while (k-- > 0) uses |= dep_of(&d, r[k]) != NULL;
    if (to != NONE) {
      if (uses || label_at[to] <= i || label_at[to] >= K->latch || nseen == CHAIN_LABELS) return false;
      seen[nseen].label = to, seen[nseen++].d = d;
      here = n->op != IR_JMP;
      continue;
    }
    if (n->op == IR_TRAP) {
      here = false;
      continue;
    }
    Factor x;
    if (uses && !new_factor(K, n, &d, ty, &x)) return false;
    if ((w = writes(f, n, r, 64)) > 64) return false;
    while (w-- > 0)
      if (!set_dep(&d, r[w], uses ? &x : NULL)) return false;
  }
  if (!here || !dep_of(&d, h)) return false;
  for (uint32_t i = 0; i < d.n; i++) { // nobody else may see what depends on h
    uint32_t v = d.dep[i].v;
    if (v != h && (v == K->iv || touched(f, 0, K->loop, v, false) || touched(f, K->end, f->ncode, v, false)))
      return false;
  }
  *by = *dep_of(&d, h);
  if (BITS[ty] == 32) by->k = (uint32_t)by->k;
  return by->k && (by->k != 1 || by->v); // a sum needs no help
}

static bool plan_chains(Chains *K, const uint32_t *label_at) {
  const IrFunc *f = K->f;
  const Ins *c = f->code, *test = &c[K->end - 1], *step = test - 1;
  if (K->end - K->loop < 6 || K->end - K->loop > CHAIN_MOST || c[K->loop].a == 1 || c[K->loop + 1].op != IR_LABEL)
    return false;
  if (test->op != IR_JCC || test->c != c[K->loop + 1].a || test->x != CC_LT || test->fl & F_NOT || test->ty >= T_BOOL)
    return false;
  if (step->op != IR_ADD || step->dst != test->a || step->a != step->dst ||
      (step->fl & (F_IMM | F_SAFE)) != (F_IMM | F_SAFE) || step->b - 1 > 63)
    return false;
  K->iv = step->dst, K->by = step->b, K->latch = K->end - 2;
  uint32_t work = 0;
  bool times = false;
  for (uint32_t i = K->loop + 2; i < K->latch; i++) {
    const Ins *n = &c[i];
    switch (n->op) {
    case IR_LOOP:
    case IR_ENDLOOP:
    case IR_CALL:
    case IR_RT:
    case IR_RET:
    case IR_SWITCH:
    case IR_GROW:
    case IR_NEW:
    case IR_DEL: return false;
    case IR_LABEL:
    case IR_NOP:
    case IR_ICONST:
    case IR_MOV: break;
    case IR_CAST: work += !(n->fl & F_SAFE); break;
    case IR_MULW:
    case IR_SHL: times = true; // fallthrough
    default: work++;
    }
  }
  if (!times || work > CHAIN_WORK) return false;
  if (touched(f, K->loop, K->latch, K->iv, true) || (!(test->fl & F_IMM) && touched(f, K->loop, K->end, test->b, true)))
    return false;
  K->rounds = work <= CHAIN_LIGHT ? 8 : 4;
  for (uint32_t i = K->loop + 2; i < K->latch && K->n < CHAINS; i++) {
    if (!(OPND[c[i].op] & DD)) continue;
    const uint32_t h = c[i].dst;
    const int ty = f->vty[h];
    Factor by;
    bool known = h == K->iv || (!(test->fl & F_IMM) && h == test->b) || ty > T_U32;
    for (uint32_t q = 0; q < K->n; q++) known |= K->chain[q].h == h;
    if (known) continue;
    bool before = touched(f, 0, K->loop, h, true); // else it belongs to one round
    for (uint32_t q = 0; q < f->nparams; q++) before |= f->params[q] == h;
    if (before && is_chain(K, h, label_at, &by)) K->chain[K->n].h = h, K->chain[K->n++].by = by;
  }
  return K->n > 0;
}

static uint32_t chain_op(JamOut *o, int op, int ty, uint32_t a, uint32_t b) {
  uint32_t d = jam_vreg(o->c, ty);
  jam_ins(o, op, ty, d, a, b, 0, 0, 0);
  return d;
}

static void put_chains(Copy *c, const Chains *K, uint32_t out) {
  const IrFunc *f = K->f;
  const Ins *code = f->code, *step = &code[K->latch], *test = step + 1;
  const Jam J = {.f = f, .iv = K->iv};
  JamOut o = {.c = c, .J = &J, .line = test->line};
  const uint32_t top = c->f.nlabels++, old = c->f.nlabels++, most = (K->rounds - 1) * K->by;
  uint32_t sum[CHAINS], part[CHAINS][8], power[CHAINS][4]; // power k: the factor of 1 << k rounds
  jam_ins(&o, IR_NOP, 0, 0, 2, 0, 0, 0, 0);                // a line of text for people and tests
  jam_ins(&o, IR_JCC, test->ty, 0, K->iv, test->b, old, CC_GE, test->fl & F_IMM);
  jam_ins(&o, IR_JCC, T_I64, 0, put_left(&o, test), most, old, CC_LE, F_IMM);
  for (uint32_t q = 0; q < K->n; q++) {
    const int ty = f->vty[K->chain[q].h];
    const Factor by = K->chain[q].by;
    uint64_t k = by.k;
    sum[q] = jam_vreg(c, ty);
    jam_ins(&o, IR_MOV, ty, sum[q], K->chain[q].h, 0, 0, 0, 0);
    for (uint32_t p = 0; 1u << p <= K->rounds; p++, k *= k) {
      if (by.v && p) {
        power[q][p] = chain_op(&o, IR_MULW, ty, power[q][p - 1], power[q][p - 1]);
        continue;
      }
      power[q][p] = jam_const(&o, ty, (int64_t)canon(k, ty));
      if (by.v) power[q][p] = chain_op(&o, IR_MULW, ty, power[q][p], by.v);
    }
  }
  jam_ins(&o, IR_LOOP, 0, 0, 0, 0, 0, 0, 0);
  jam_ins(&o, IR_LABEL, 0, 0, top, 0, 0, 0, 0);
  for (uint32_t m = 0; m < K->rounds; m++) {
    for (uint32_t q = 0; q < K->n; q++) jam_ins(&o, IR_ICONST, f->vty[K->chain[q].h], K->chain[q].h, 0, 0, 0, 0, 0);
    uint32_t moved = c->f.nlabels;
    for (uint32_t i = K->loop + 2; i < K->latch; i++)
      c->f.nlabels += code[i].op == IR_LABEL; // new ones, in the same order
    for (uint32_t i = K->loop + 2; i < K->latch; i++) {
      Ins n = code[i];
      uint32_t to = n.op == IR_LABEL ? n.a : target(&n);
      if (n.op == IR_NOP) continue;
      if (to != NONE) {
        uint32_t k = 0;
        for (uint32_t s = K->loop + 2; !(code[s].op == IR_LABEL && code[s].a == to); s++) k += code[s].op == IR_LABEL;
        if (n.op == IR_LABEL || n.op == IR_JMP)
          n.a = moved + k;
        else
          n.c = moved + k;
      }
      copy_ins(c, n);
    }
    for (uint32_t q = 0; q < K->n; q++) {
      const int ty = f->vty[K->chain[q].h];
      jam_ins(&o, IR_MOV, ty, part[q][m] = jam_vreg(c, ty), K->chain[q].h, 0, 0, 0, 0);
    }
    copy_ins(c, *step);
  }
  for (uint32_t q = 0; q < K->n; q++) {
    const int ty = f->vty[K->chain[q].h];
    uint32_t p = 0;
    for (uint32_t n = K->rounds; n > 1; n /= 2, p++) // neighbours in pairs
      for (uint32_t m = 0; m < n; m += 2)
        part[q][m / 2] = chain_op(&o, IR_ADDW, ty, chain_op(&o, IR_MULW, ty, part[q][m], power[q][p]), part[q][m + 1]);
    jam_ins(&o, IR_ADDW, ty, sum[q], chain_op(&o, IR_MULW, ty, sum[q], power[q][p]), part[q][0], 0, 0, 0);
  }
  jam_ins(&o, IR_JCC, T_I64, 0, put_left(&o, test), most, top, CC_GT, F_IMM);
  jam_ins(&o, IR_ENDLOOP, 0, 0, 0, 0, 0, 0, 0);
  for (uint32_t q = 0; q < K->n; q++) jam_ins(&o, IR_MOV, f->vty[K->chain[q].h], K->chain[q].h, sum[q], 0, 0, 0, 0);
  jam_ins(&o, IR_JCC, test->ty, 0, K->iv, test->b, out, CC_GE, test->fl & F_IMM);
  jam_ins(&o, IR_LABEL, 0, 0, old, 0, 0, 0, 0);
}

// The function with its chains in parts, or NULL. Loops that run in step stay.
static IrFunc *cut_chains(const Em *e, const IrFunc *f) {
  uint32_t n = 0, *label_at = NULL, loop = NONE;
  Chains plan[CHAIN_LOOPS];
  for (uint32_t i = 0; i < f->ncode && n < CHAIN_LOOPS; i++) {
    if (f->code[i].op == IR_LOOP) loop = i;
    if (f->code[i].op != IR_ENDLOOP || loop == NONE) continue;
    bool good = true;
    for (uint32_t q = 0; q < e->nnest; q++) good &= e->nest[q]->loop > i || e->nest[q]->end < loop;
    if (good && !label_at) {
      label_at = xzalloc((f->nlabels + 1ull) * sizeof *label_at);
      for (uint32_t k = 0; k < f->ncode; k++)
        if (f->code[k].op == IR_LABEL) label_at[f->code[k].a] = k;
    }
    plan[n] = (Chains){.f = f, .loop = loop, .end = i};
    if (good && plan_chains(&plan[n], label_at)) n++;
    loop = NONE; // only innermost loops
  }
  free(label_at);
  if (!n) return NULL;
  Copy *c = start_copy(f);
  for (uint32_t i = 0, k = 0, out = 0; i < f->ncode; i++) {
    if (k < n && i == plan[k].loop) put_chains(c, &plan[k], out = c->f.nlabels++);
    copy_ins(c, f->code[i]);
    if (k < n && i == plan[k].end) copy_ins(c, (Ins){.op = IR_LABEL, .a = out, .line = f->code[i].line}), k++;
  }
#ifdef HUZ_IR_CHECK
  ir_check(&c->f);
#endif
  return &c->f;
}
