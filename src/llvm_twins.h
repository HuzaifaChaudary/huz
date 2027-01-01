// llvm_twins.h - two neighbouring fields that change in the same way are computed together. Included by llvm.c.
//
//     b.vx = b.vx - dx * m        load both fields, compute on a vector of two, store both
//     b.vy = b.vy - dy * m
//
// Every field still sees the same operations on the same numbers, so all results have the same bits.
//
// LLVM finds such pairs itself, but not always, and not the same ones in every loop. That costs twice. A loop
// with many numbers runs out of registers, and a number that waits in memory until it is used again makes the
// longest chain of a round longer: two fields in one register halve the need. And a load of two fields has
// to wait for long if they were stored one at a time just before, so the choice has to be the same wherever
// the fields are used. Here it is: the two statements stand one behind the other, the first field is the one
// in front, and no pair is made if the function also stores one of the two fields alone.
//
// A statement is what stands in front of a store and behind the one before: up to TWIN_MOST loads of fields of
// one element and strict computations on them. Two statements go together if they do the same, the second
// one to the fields behind those of the first, and neither computes with a number that the other one writes:
// the front end loads and computes straight into the register of a named variable, so such numbers exist.
//
// Measured with a simulation of five bodies, which keeps thirty numbers (benchmarks/programs/nbody), in ms. Apple
// M5: 97 -> 87 with Apple clang 21 and 91 -> 85 with clang 23, three M1 with Apple clang 17: 174 -> 145, 155 -> 136
// and 199 -> 202. Others lose: an Intel Xeon 6975P-C 141 -> 151 with clang 18, AMD Zen 4, 3 and 5 on Windows
// 175 -> 182, 224 -> 226 and 141 -> 158 with clang 20; an AMD EPYC 7763 stays at 220, and of the ARM servers one
// kind goes 250 -> 257 and another 204 -> 169. So the rule is for Apple's processors.
#if defined __APPLE__ && defined __aarch64__
#define TWIN_HERE true
#else
#define TWIN_HERE false
#endif

enum { TWIN_MOST = 7 };

typedef struct {
  uint32_t at[TWIN_MOST + 1], n, end; // loads and computations, then a store; what stands behind it
} TwinStmt;

typedef struct { // where a load or a store goes: a + b * scale + off, or just a + off
  uint32_t a, b;
  int64_t scale, off;
  bool imm, lea;
} TwinPlace;

// Addresses and constants between the loads and computations: they are made first.
static inline bool twin_noise(const Ins *n) { return n->op == IR_NOP || n->op == IR_LEA || n->op == IR_FCONST; }

static inline bool twin_writes(const Ins *n, uint32_t v) {
  const uint32_t o = OPND[n->op];
  return (o & DD && n->dst == v) || (o & DA && n->a == v) || (o & DB && n->b == v) || (o & DC && n->c == v);
}

static inline bool twin_reads(const Ins *n, uint32_t v) {
  const uint32_t o = OPND[n->op];
  return (o & UA && n->a == v) || (o & UB && !(n->fl & F_IMM) && n->b == v) || (o & UC && n->c == v);
}

static inline bool twin_token(const Ins *n) {
  return ty_is_float(n->ty) &&
         (n->op == IR_LD || (n->op >= IR_FADD && n->op <= IR_FSQRT && !(n->fl & (F_RELAX | F_IMM))));
}

// The statement that starts at i: its loads and computations, and its store.
static bool twin_read(const IrFunc *f, uint32_t i, uint32_t stop, TwinStmt *s) {
  const Ins *c = f->code;
  s->n = 0;
  for (; i < stop; i++) {
    const Ins *n = &c[i];
    if (twin_noise(n)) continue;
    const bool last = n->op == IR_ST && ty_is_float(n->ty);
    if ((!last && !twin_token(n)) || s->n > TWIN_MOST || (s->n && n->ty != c[s->at[0]].ty)) return false;
    s->at[s->n++] = i;
    if (last) return s->end = i + 1, s->n >= 2;
  }
  return false;
}

// Where the load or store at i goes. The address is made in the same block, from values that stay.
static bool twin_place(const IrFunc *f, uint32_t from, uint32_t i, TwinPlace *p) {
  const Ins *c = f->code, *n = &c[i];
  *p = (TwinPlace){.a = n->a, .off = (int32_t)n->c};
  for (uint32_t k = i; k-- > from;) {
    if (!twin_writes(&c[k], n->a)) continue;
    if (c[k].op != IR_LEA) return false;
    p->a = c[k].a, p->b = c[k].b, p->scale = (int32_t)c[k].c, p->imm = c[k].fl & F_IMM, p->lea = true;
    for (uint32_t j = k + 1; j < i; j++)
      if (twin_writes(&c[j], p->a) || (!p->imm && twin_writes(&c[j], p->b))) return false;
    return true;
  }
  return true;
}

static bool twin_element(const TwinPlace *p, const TwinPlace *q) { // the same element, whatever the field
  return p->a == q->a && p->lea == q->lea && (!p->lea || (p->b == q->b && p->scale == q->scale && p->imm == q->imm));
}

static uint32_t twin_inner(const Ins *c, const TwinStmt *s, uint32_t k, uint32_t v) { // who of the statement wrote v
  for (uint32_t j = k; j-- > 0;)
    if (c[s->at[j]].dst == v) return j;
  return NONE;
}

// Do two statements of one shape start at i, on fields and on the ones behind them? Then off[] gets the fields
// that are loaded or stored two at a time, and the result is how many.
static uint32_t twin_at(const IrFunc *f, uint32_t from, uint32_t i, uint32_t stop, TwinStmt *s, TwinStmt *t,
                        TwinPlace *where, int64_t off[TWIN_MOST + 1]) {
  const Ins *c = f->code;
  if (!twin_token(&c[i]) || !twin_read(f, i, stop, s) || !twin_read(f, s->end, stop, t) || s->n != t->n) return 0;
  const uint32_t L = s->n;
  const int ty = c[i].ty;
  const int64_t size = ty_size(ty);
  TwinPlace p, q;
  if (c[t->at[0]].ty != ty || !twin_place(f, from, s->at[L - 1], &p) || !twin_place(f, from, t->at[L - 1], &q))
    return 0;
  if (!twin_element(&p, &q) || q.off != p.off + size || c[s->at[L - 1]].x != c[t->at[L - 1]].x) return 0;
  uint32_t noff = 0;
  off[noff++] = p.off;
  for (uint32_t k = 0; k < L; k++) {
    const Ins *m = &c[s->at[k]], *n = &c[t->at[k]];
    if (m->op != n->op || (m->op != IR_ST && m->fl != n->fl)) return 0;
    if (m->op == IR_LD) { // the fields that are stored, or others of the same element which the stores do not touch
      TwinPlace g, h;
      if (m->x != n->x || !twin_place(f, from, s->at[k], &g) || !twin_place(f, from, t->at[k], &h)) return 0;
      if (!twin_element(&p, &g) || !twin_element(&p, &h) || h.off != g.off + size) return 0;
      if (g.off != p.off && g.off + 2 * size > p.off && g.off < p.off + 2 * size) return 0;
      if (g.off == p.off && m->x != c[s->at[L - 1]].x) return 0;
      if (g.off != p.off) off[noff++] = g.off;
      continue;
    }
    const uint32_t o = m->op == IR_ST ? UB : OPND[m->op];
    const uint32_t x[3] = {m->a, m->b, m->c}, y[3] = {n->a, n->b, n->c};
    for (uint32_t z = 0; z < 3; z++) {
      if (!(o & (z == 0 ? UA : z == 1 ? UB : UC))) continue;
      const uint32_t j = twin_inner(c, s, k, x[z]);
      if (j != twin_inner(c, t, k, y[z])) return 0;
      if (j != NONE) continue;
      if (twin_inner(c, s, L - 1, y[z]) != NONE) return 0; // the second reads what the first wrote
      if (twin_inner(c, t, L - 1, x[z]) != NONE) return 0; // the second writes what the first reads
    }
    // Both write their names at once. A name of both gets the number of the second, as it has to,
    // if the second writes it at the same step or later.
    for (uint32_t j = k + 1; m->op != IR_ST && j + 1 < L; j++)
      if (c[s->at[j]].dst == n->dst) return 0;
  }
  // The addresses and constants in between are made first. So nothing there may write what one of them needs,
  // write it again, or read its name before.
  for (uint32_t k = i + 1; k < t->end; k++) {
    if (!twin_noise(&c[k]) || c[k].op == IR_NOP) continue;
    for (uint32_t j = i; j < t->end; j++) {
      if (j == k) continue;
      if (twin_writes(&c[j], c[k].dst) || (j < k && twin_reads(&c[j], c[k].dst))) return 0;
      if (c[k].op == IR_LEA && (twin_writes(&c[j], c[k].a) || (!(c[k].fl & F_IMM) && twin_writes(&c[j], c[k].b))))
        return 0;
    }
  }
  *where = p;
  return noff;
}

// ---------------------------------------------------------------- which ones
// Pairs of statements of the function, without those whose fields the function also stores one at a time.
static void find_twins(Em *e) {
  const IrFunc *f = e->f;
  const Ins *c = f->code;

  struct {
    uint32_t at, end, noff;
    int64_t off[TWIN_MOST + 1], size;
    TwinPlace p;
    bool out;
  } found[MAX_TWINS];

  uint32_t n = 0;
  for (uint32_t b = 0; b < e->nb && n < MAX_TWINS; b++) {
    const Blk *k = &e->blk[b];
    for (uint32_t i = k->start; i < k->end && n < MAX_TWINS; i++) {
      TwinStmt s, t;
      if (!twin_token(&c[i])) continue;
      const uint32_t noff = twin_at(f, k->start, i, k->end, &s, &t, &found[n].p, found[n].off);
      if (!noff) continue;
      found[n].at = i, found[n].end = t.end, found[n].noff = noff, found[n].size = ty_size(c[i].ty),
      found[n].out = false;
      n++;
      i = t.end - 1;
    }
  }
  for (bool again = n > 0; again;) {
    again = false;
    for (uint32_t b = 0; b < e->nb; b++)
      for (uint32_t j = e->blk[b].start; j < e->blk[b].end; j++) {
        if (c[j].op != IR_ST) continue;
        bool own = false;
        for (uint32_t q = 0; q < n; q++) own |= !found[q].out && j >= found[q].at && j < found[q].end;
        TwinPlace w;
        if (own || !twin_place(f, e->blk[b].start, j, &w)) continue;
        const int64_t size = ty_size(c[j].ty);
        for (uint32_t q = 0; q < n; q++) {
          if (found[q].out || w.lea != found[q].p.lea || w.a != found[q].p.a) continue;
          if (w.lea && (w.scale != found[q].p.scale || w.imm != found[q].p.imm)) continue;
          for (uint32_t x = 0; x < found[q].noff; x++)
            if (w.off < found[q].off[x] + 2 * found[q].size && w.off + size > found[q].off[x])
              found[q].out = again = true;
        }
      }
  }
  for (uint32_t q = 0; q < n; q++)
    if (!found[q].out) e->twin[e->ntwin++] = found[q].at;
}

// ---------------------------------------------------------------- printing
static Val twin_arg(Em *e, const Val *V, const TwinStmt *s, uint32_t k, uint32_t u, uint32_t w, int ty) {
  const uint32_t j = twin_inner(e->f->code, s, k, u);
  if (j != NONE) return V[j];
  const Val a = use_as(e, u, ty);
  if (u == w) return splat(e, a);
  const Val b = use_as(e, w, ty);
  room(&e->t, 512);
  const uint32_t r = ssa(e);
  P("insertelement ", VT(ty), " poison, ", TV(a), ", i64 0\n");
  const uint32_t q = ssa(e);
  P("insertelement ", VT(ty), " %", r, ", ", TV(b), ", i64 1\n");
  return v_ssa(q, ty);
}

// What the two statements wrote keeps its names, for whoever reads them later.
static void twin_def(Em *e, uint32_t u, uint32_t w, Val both) {
  room(&e->t, 512);
  const uint32_t r = ssa(e);
  P("extractelement ", VT(both.ty), " "), put_vector(e, both), P(", i64 0\n");
  const uint32_t q = ssa(e);
  P("extractelement ", VT(both.ty), " "), put_vector(e, both), P(", i64 1\n");
  def(e, u, v_ssa(r, both.ty));
  def(e, w, v_ssa(q, both.ty));
}

static void twin_access(Em *e, Val p, uint32_t cls) { // the end of a load or a store of two fields
  P(", ptr ", p, ", align 1, !tbaa " MD_HEAP);
  put_alias(e, cls);
  P("\n");
}

static void put_twin(Em *e, const TwinStmt *s, const TwinStmt *t) {
  const Ins *c = e->f->code;
  const uint32_t L = s->n;
  const int ty = c[s->at[0]].ty;
  const bool single = ty == T_F32;
  Val V[TWIN_MOST + 1];
  room(&e->t, 1024);
  P("  ; two fields side by side\n");
  for (uint32_t k = s->at[0] + 1; k < t->end; k++)
    if (twin_noise(&c[k])) emit_ins(e, &c[k]);
  for (uint32_t k = 0; k + 1 < L; k++) {
    const Ins *n = &c[s->at[k]], *m = &c[t->at[k]];
    room(&e->t, 4096);
    if (n->op == IR_LD) {
      const Val p = address(e, use_as(e, n->a, T_PTR), (int32_t)n->c);
      const uint32_t r = ssa(e);
      P("load ", VT(ty));
      twin_access(e, p, n->x);
      V[k] = v_ssa(r, ty);
      twin_def(e, n->dst, m->dst, V[k]);
      continue;
    }
    const uint32_t o = OPND[n->op];
    const Val a = twin_arg(e, V, s, k, n->a, m->a, ty);
    Val b = a, z = a;
    if (o & UB) b = twin_arg(e, V, s, k, n->b, m->b, ty);
    if (o & UC) z = twin_arg(e, V, s, k, n->c, m->c, ty);
    room(&e->t, 4096);
    switch (n->op) {
    case IR_FADD: V[k] = vec2(e, "fadd", a, b); break;
    case IR_FSUB: V[k] = vec2(e, "fsub", a, b); break;
    case IR_FMUL: V[k] = vec2(e, "fmul", a, b); break;
    case IR_FDIV: V[k] = vec2(e, "fdiv", a, b); break;
    case IR_FABS:
    case IR_FSQRT:
      e->used.two_fun1[n->op == IR_FSQRT][single] = true;
      V[k] = vec_call(e, FUN1[n->op == IR_FSQRT], FW[single], " ", a, NULL, NULL);
      break;
    default: { // IR_FNEG, and the fused ones: a * b + c, or c - a * b
      Val x = a;
      if (n->op != IR_FMA) {
        const uint32_t h = ssa(e);
        P("fneg ", VT(ty), " "), put_vector(e, a), P("\n");
        x = v_ssa(h, ty);
      }
      if (n->op == IR_FNEG) {
        V[k] = x;
        break;
      }
      e->used.two_fuse[single] = true;
      V[k] = vec_call(e, FUSE[0], FW[single], " ", x, &b, &z);
    }
    }
    twin_def(e, n->dst, m->dst, V[k]);
  }
  const Ins *n = &c[s->at[L - 1]], *m = &c[t->at[L - 1]];
  const Val a = twin_arg(e, V, s, L - 1, n->b, m->b, ty);
  room(&e->t, 1024);
  const Val p = address(e, use_as(e, n->a, T_PTR), (int32_t)n->c);
  P("  store ", VT(ty), " "), put_vector(e, a);
  twin_access(e, p, n->x);
}

// Called for the instruction at i of straight code that ends at stop. Where to go on, or 0.
static uint32_t try_twin(Em *e, uint32_t from, uint32_t i, uint32_t stop) {
  uint32_t q = 0;
  while (q < e->ntwin && e->twin[q] != i) q++;
  TwinStmt s, t;
  TwinPlace p;
  int64_t off[TWIN_MOST + 1];
  if (q == e->ntwin || !twin_at(e->f, from, i, stop, &s, &t, &p, off)) return 0;
  const uint8_t lanes = e->lanes;
  e->lanes = 2;
  put_twin(e, &s, &t);
  e->lanes = lanes;
  return t.end;
}
