// choose.h - small ifs become choices. Included by ranges.c, which knows what may be computed early.
//
// Where nobody can guess which way an `if` goes, a wrong guess costs the processor more than computing both
// ways and choosing one of the results. LLVM sees that itself, except where one of the ways
//   * may stop the program, as 3 * n + 1 can overflow. Here both are computed without stopping, and the
//     program stops if that way was taken AND its check has failed.
//   * reads a list. LLVM cannot know that the index is right even if this way is not taken. ranges.c does.
//   * writes a number to where one has just been read. Then it is always written, the old one or the new.
// For the same reasons the right side of `and` and `or` is computed early, and one jump is left for all of it.
//
// Reads are only made early if they are sure to be near: at the same address in every round of the loop, or a
// small step further. Another one could be far away, and then waiting for it costs more than any wrong guess.

typedef struct {
  Ins i;
  u32 k;
} Line; // k: the instruction it was, for the tables of the analysis; NEW: none

typedef struct {
  u32 reg, now;
} Name; // in the code that is being moved, `now` holds the value of `reg`

enum { NEW = UINT32_MAX, RAW_MAX = 40, COST_MAX = 4, NAMES = 8, CHOICES = 2, CHAIN = 6 };

typedef struct {
  R *x;
  VEC(Line) out, part;
  VEC(u8) vty;
  VEC(u32) refs; // by label: how many jumps lead to it
  VEC(u32) head; // by block: the place where the innermost loop around it starts, 0 = none
  Name name[NAMES];
  u32 nname, cost;
  bool llvm, reason;
  Line store; // the store at the end of a way, .k == NEW: none

  struct {
    u32 reg, from, limit, line;
    i128 times, plus;
    u8 ty;
  } last; // reg = times * from + plus fits if `from` is not above the limit
} C;

static bool jumps(const Ins *q) { return q->op == IR_JCC || q->op == IR_JNZ || q->op == IR_JZ; }

static int cost_of(const Ins *q) { // 0: free, 9: must stay where it is
  switch (q->op) {
  case IR_NOP:
  case IR_LABEL:
  case IR_MOV:
  case IR_ICONST:
  case IR_FCONST:
  case IR_TRAPIF: return 0;
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_NEG:
  case IR_ADDW:
  case IR_SUBW:
  case IR_MULW:
  case IR_AND:
  case IR_OR:
  case IR_XOR:
  case IR_NOT:
  case IR_SHL:
  case IR_SHR:
  case IR_CMP:
  case IR_SEL:
  case IR_CLZ:
  case IR_BITS:
  case IR_LEA:
  case IR_FNEG:
  case IR_FABS:
  case IR_LD:
  case IR_LDX:
  case IR_ST:
  case IR_STX: return 1;
  case IR_CAST: return ty_is_float(q->ty) != ty_is_float(q->x) ? 2 : 1;
  case IR_FADD:
  case IR_FSUB:
  case IR_FMUL:
  case IR_FMA:
  case IR_FMS:
  case IR_CTZ:
  case IR_MULHI: return 2;
  case IR_DIV:
  case IR_REM: { // by a number
    i32 d = (i32)q->b;
    if (!(q->fl & F_IMM) || d <= 0) return 9;
    int c = d & (d - 1) ? 3 : ty_is_signed(q->ty) ? 2 : 1;
    return q->op == IR_REM && c > 1 ? c + 1 : c;
  }
  default: return 9;
  }
}

static bool variable(const C *c, u32 reg) {
  return reg < c->x->f->nvreg && c->x->var.p[reg];
} // not one that was made here

static u32 more(C *c, int ty) {
  vec_push(&c->vty, (u8)ty);
  return c->vty.n - 1;
}

static Ins *add(C *c, Ins q, u32 k) {
  vec_push(&c->part, ((Line){q, k}));
  return &c->part.p[c->part.n - 1].i;
}

static u32 number(C *c, int ty, i128 n, u32 line) {
  u32 r = more(c, ty);
  add(c, (Ins){.op = IR_ICONST, .ty = (u8)ty, .dst = r, .b = (u32)(u64)n, .c = (u32)((u64)n >> 32), .line = line}, NEW);
  return r;
}

static u32 now(const C *c, u32 reg) {
  for (u32 i = 0; i < c->nname; i++)
    if (c->name[i].reg == reg) return c->name[i].now;
  return reg;
}

// ---------------------------------------------------------------- what the analysis says about code at another place
// The interval of v if it were computed at this place, where less is known than where it stands.
static Rng early(const R *x, u32 v, u32 place, int deep) {
  if (!v) return ZERO;
  const Value *p = &x->val.p[v];
  if (dom(x, p->place, place)) return at(x, v, place, 2);
  if (p->how == OPAQUE) return p->r; // follows from the type alone
  const Rng t = of_type(p->ty);
  if (p->how != MADE || !deep) return t;
  const u32 k = p->at;
  const Ins *q = &x->f->code[k];
  if (q->op == IR_ICONST) return p->r;
  switch (q->op) {
  case IR_MOV:
  case IR_CAST:
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_ADDW:
  case IR_SUBW:
  case IR_MULW:
  case IR_DIV:
  case IR_REM:
  case IR_AND:
  case IR_SHR: break;
  default: return t;
  }
  Rng a = early(x, x->oa.p[k], place, deep - 1), b = ZERO;
  if (q->op == IR_MOV) return as(a, p->uns);
  if (q->op == IR_CAST) {
    a = as(a, q->x == T_U64);
    return !none(a) && inside(a, t) ? a : t;
  }
  b = q->fl & F_IMM ? (Rng){(i32)q->b, (i32)q->b} : early(x, x->ob.p[k], place, deep - 1);
  if (q->ty == T_U64) a = as(a, true), b = as(b, true);
  if (none(a) || none(b)) return t;
  Rng r = t;
  if (q->op == IR_AND)
    r = a.lo >= 0 && b.lo >= 0 ? (Rng){0, a.hi < b.hi ? a.hi : b.hi}
        : a.lo >= 0            ? (Rng){0, a.hi}
        : b.lo >= 0            ? (Rng){0, b.hi}
                               : t;
  else if (q->op == IR_DIV)
    r = b.lo > 0 && a.lo >= 0 ? divided(a, b) : t;
  else if (q->op == IR_REM)
    r = b.lo > 0 && a.lo >= 0 ? remainder_of(a, b) : t;
  else if (q->op == IR_SHR)
    r = b.lo >= 0 && b.hi < 64 && a.lo >= 0 ? (Rng){a.lo >> b.hi, a.hi >> b.lo} : t;
  else
    r = exactly(q->op, a, b);
  return inside(r, t) ? r : t;
}

// Instruction k is an index check that was left out. Would it pass at this place, too?
static bool index_right(R *x, u32 k, u32 place) {
  const Ins *q = &x->f->code[k];
  u32 i = x->oa.p[k], n = x->ob.p[k];
  Rng r = as(early(x, i, place, 6), false);
  if (none(r) || r.lo < 0) return false;
  if (q->fl & F_IMM) return r.hi < (i32)q->b;
  if (!n || !dom(x, x->val.p[n].place, place)) return false;
  if (r.hi < as(at(x, n, place, 2), false).lo) return true;
  const Value *p = &x->val.p[i];
  return dom(x, x->val.p[p->base].place, place) && prove(x, p->base, n, -(i128)1 - p->off, place);
}

static bool same_value(const R *x, u32 u, u32 v, int deep) {
  if (u == v) return true;
  if (!u || !v) return false;
  const Value *p = &x->val.p[u], *r = &x->val.p[v];
  if (p->base == r->base && p->off == r->off) return true;
  if (!deep || !p->at || !r->at || p->how == PHI || r->how == PHI) return false;
  const Ins *a = &x->f->code[p->at], *b = &x->f->code[r->at];
  if (a->op != b->op || a->ty != b->ty || a->x != b->x || (a->fl ^ b->fl) & F_IMM) return false;
  switch (a->op) {
  case IR_MOV:
  case IR_CAST:
  case IR_NEG:
  case IR_NOT: return same_value(x, x->oa.p[p->at], x->oa.p[r->at], deep - 1);
  case IR_LEA:
    if (a->c != b->c) return false; // fall through
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_DIV:
  case IR_REM:
  case IR_ADDW:
  case IR_SUBW:
  case IR_MULW:
  case IR_AND:
  case IR_OR:
  case IR_XOR:
  case IR_SHL:
  case IR_SHR:
    return same_value(x, x->oa.p[p->at], x->oa.p[r->at], deep - 1) &&
           (a->fl & F_IMM ? a->b == b->b : same_value(x, x->ob.p[p->at], x->ob.p[r->at], deep - 1));
  default: return false;
  }
}

// How much does v grow from one round of the loop that starts at `head` to the next? false: that is not always the same.
static bool stride(const R *x, u32 v, u32 head, i128 *by, int deep) {
  *by = 0;
  if (!v || !head) return true;
  const Value *p = &x->val.p[v];
  if (p->base != v) return stride(x, p->base, head, by, deep);
  if (p->place != head && dom(x, p->place, head)) return true; // set before the loop
  if (p->how == PHI) {
    const Phi *h = &x->phi.p[p->at];
    if (p->place != head || h->n < 2) return false;
    for (u32 i = 1; i < h->n; i++) {
      const Value *a = &x->val.p[x->args.p[h->args + i]];
      if (a->base != v || (i > 1 && a->off != *by)) return false;
      *by = a->off;
    }
    return true;
  }
  if (p->how != MADE || !deep) return false;
  const Ins *q = &x->f->code[p->at];
  if (q->op == IR_ICONST) return true;
  i128 a = 0, b = 0;
  if (q->op == IR_SEL || q->op == IR_CMP || !stride(x, x->oa.p[p->at], head, &a, deep - 1)) return false;
  if (!(q->fl & F_IMM) && x->ob.p[p->at] && !stride(x, x->ob.p[p->at], head, &b, deep - 1)) return false;
  switch (q->op) {
  case IR_MOV:
  case IR_CAST: *by = a; return true;
  case IR_ADD:
  case IR_ADDW: *by = a + b; return true;
  case IR_SUB:
  case IR_SUBW: *by = a - b; return true;
  case IR_MUL:
  case IR_MULW: {
    if (b) return false;
    Rng r = q->fl & F_IMM ? (Rng){(i32)q->b, (i32)q->b} : x->val.p[x->ob.p[p->at]].r;
    if (a && r.lo != r.hi) return false;
    *by = a ? a * r.lo : 0;
    return true;
  }
  default: return !a && !b;
  }
}

static bool steady(const C *c, u32 v, u32 bi, i64 size) { // an index that moves by less than a cache line
  i128 by;
  if (!stride(c->x, v, c->head.p[bi], &by, 6)) return false;
  by *= size;
  return by >= -64 && by <= 64;
}

static u32 block_at(const R *x, u32 k) { // which block is instruction k in?
  u32 lo = 0, hi = x->block.n;
  while (hi - lo > 1) {
    u32 m = (lo + hi) / 2;
    if (x->block.p[m].from <= k)
      lo = m;
    else
      hi = m;
  }
  return lo;
}

static bool set_before(const R *x, u32 k, u32 reg) { // does this variable hold a value when jump k is reached?
  const Block *b = &x->block.p[block_at(x, k)];
  return b->state && x->pool.p[b->state - 1 + x->var.p[reg]] != 0;
}

// ---------------------------------------------------------------- moving code up
// May the element that line i reads be read at jump j already? The way that i belongs to starts at `from`.
static bool element_right(C *c, u32 from, u32 i, u32 j, u32 place) {
  R *x = c->x;
  const Line *o = c->out.p;
  const Ins *q = &o[i].i;
  const u32 bi = block_at(x, o[j].k);
  u32 index = q->b, at_ = i, value = x->ob.p[o[i].k];
  i64 size = ty_size(q->ty);
  bool before = false;  // the address is computed in front of the jump
  if (q->op == IR_LD) { // a field of an element
    for (at_ = i; at_-- > 0 && i - at_ < RAW_MAX;) {
      const Ins *l = &o[at_].i;
      if (at_ < j && (l->op == IR_CALL || l->op == IR_RT || l->op == IR_GROW || l->op == IR_DEL || l->op == IR_ST ||
                      l->op == IR_STX || l->op == IR_JMP || (l->op == IR_LABEL && c->refs.p[l->a])))
        return false;
      if (l->dst == q->a && l->op == IR_LEA) break;
      if (l->dst == q->a && l->op != IR_GROW) return false;
    }
    if (at_ >= i || o[at_].i.dst != q->a || o[at_].i.op != IR_LEA) return false; // at_ >= i: the function starts here
    index = o[at_].i.b, size = (i32)o[at_].i.c, value = x->ob.p[o[at_].k], before = at_ < j;
    if (o[at_].i.fl & F_IMM) return false;
  } else if (q->fl & F_IMM)
    return false;
  if (before) { // it was right there, and nothing has changed since
    for (u32 m = at_; m-- > 0 && at_ - m < 4;)
      if ((o[m].i.op == IR_NOP || o[m].i.op == IR_BOUND) && (o[m].i.op == IR_BOUND || o[m].i.x) && o[m].i.a == index)
        return true;
    return false;
  }
  for (u32 m = at_; m-- > from;) {
    const Ins *l = &o[m].i;
    if (l->op != IR_NOP || !l->x || l->a != index) continue;
    return (l->x == 1 || index_right(x, o[m].k, place)) && steady(c, value, bi, size);
  }
  return false;
}

enum { CANNOT, FINE, STOPS };

// Can line i run at jump j already? *q is changed so that it neither stops the program nor promises too much there.
static int move_up(C *c, u32 from, u32 i, u32 j, u32 place, Ins *q) {
  const R *x = c->x;
  const u32 k = c->out.p[i].k;
  const Rng t = of_type(q->ty);
  switch (q->op) {
  case IR_NOP:
  case IR_MOV:
  case IR_ICONST:
  case IR_FCONST:
  case IR_ADDW:
  case IR_SUBW:
  case IR_MULW:
  case IR_MULHI:
  case IR_CLZ:
  case IR_CTZ:
  case IR_AND:
  case IR_OR:
  case IR_XOR:
  case IR_NOT:
  case IR_CMP:
  case IR_SEL:
  case IR_LEA:
  case IR_BITS:
  case IR_FNEG:
  case IR_FABS:
  case IR_FADD:
  case IR_FSUB:
  case IR_FMUL:
  case IR_FMA:
  case IR_FMS: return FINE;
  case IR_TRAPIF: return STOPS;
  case IR_LD:
  case IR_LDX:
    if (k == NEW || !element_right(c, from, i, j, place)) return CANNOT;
    c->reason = true;
    return FINE;
  case IR_DIV:
  case IR_REM: return q->fl & F_IMM && (i32)q->b > 0 ? FINE : CANNOT;
  case IR_SHL:
  case IR_SHR: {
    if (q->fl & F_IMM) return q->fl & F_SAFE ? FINE : CANNOT;
    if (k == NEW) return CANNOT;
    Rng n = early(x, x->ob.p[k], place, 4);
    if (none(n) || n.lo < 0 || n.hi >= 8 * ty_size(q->ty)) return CANNOT;
    q->fl |= F_SAFE;
    return FINE;
  }
  case IR_CAST:
    if (ty_is_float(q->ty)) return FINE;
    if (ty_is_float(q->x)) return q->fl & F_WRAP ? FINE : CANNOT;
    if (q->fl & F_WRAP) return FINE;
    if (k != NEW) {
      Rng a = as(early(x, x->oa.p[k], place, 4), q->x == T_U64);
      if (!none(a) && inside(a, t)) {
        q->fl |= F_SAFE;
        return FINE;
      }
    }
    if (!(q->fl & F_SAFE)) return CANNOT;
    q->fl = (u8)((q->fl & ~F_SAFE) | F_WRAP);
    return FINE;
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_NEG: {
    if (k != NEW) {
      Rng a = as(early(x, x->oa.p[k], place, 4), q->ty == T_U64);
      Rng b = q->op == IR_NEG ? a
              : q->fl & F_IMM ? as((Rng){(i32)q->b, (i32)q->b}, q->ty == T_U64)
                              : as(early(x, x->ob.p[k], place, 4), q->ty == T_U64);
      if (!none(a) && !none(b) && inside(exactly(q->op, a, b), t)) {
        q->fl |= F_SAFE;
        return FINE;
      }
    }
    if (!(q->fl & F_SAFE) || q->op == IR_NEG) return STOPS;
    q->op = q->op == IR_ADD ? IR_ADDW : q->op == IR_SUB ? IR_SUBW : IR_MULW;
    q->fl &= (u8)~F_SAFE;
    return FINE;
  }
  default: return CANNOT;
  }
}

static void read_names(const C *c, Ins *q) { // the operands: where their values are now
  switch (q->op) {
  case IR_ICONST:
  case IR_FCONST:
  case IR_LABEL: return;
  case IR_NOP:
    if (q->x) {
      q->a = now(c, q->a);
      if (!(q->fl & F_IMM)) q->b = now(c, q->b);
    }
    return;
  case IR_SEL:
  case IR_FMA:
  case IR_FMS:
  case IR_STX: q->c = now(c, q->c); break;
  default: break;
  }
  q->a = now(c, q->a);
  switch (q->op) {
  case IR_MOV:
  case IR_CAST:
  case IR_NEG:
  case IR_NOT:
  case IR_CLZ:
  case IR_CTZ:
  case IR_BITS:
  case IR_FNEG:
  case IR_FABS:
  case IR_LD:
  case IR_TRAPIF: return;
  default:
    if (!(q->fl & F_IMM)) q->b = now(c, q->b);
  }
}

// ---------------------------------------------------------------- if
// A register that holds whether the jump is taken, or with !want whether it is not. *other: the opposite, if there is one
static u32 taken(C *c, const Ins *jump, bool want, u32 *other) {
  static const u8 OPPOSITE[] = {
      [CC_EQ] = CC_NE, [CC_NE] = CC_EQ, [CC_LT] = CC_GE, [CC_GE] = CC_LT, [CC_LE] = CC_GT, [CC_GT] = CC_LE};
  const u32 line = jump->line;
  int ty = jump->op == IR_JCC ? jump->ty : c->vty.p[jump->a], cc = jump->op == IR_JCC ? jump->x : CC_NE;
  bool same = want == (jump->op == IR_JCC ? !(jump->fl & F_NOT)
                                          : jump->op == IR_JNZ); // is the comparison itself what is wanted?
  u32 r = more(c, T_BOOL);
  if (jump->op != IR_JCC && ty == T_BOOL)
    add(c, (Ins){.op = same ? IR_MOV : IR_NOT, .ty = T_BOOL, .dst = r, .a = jump->a, .line = line}, NEW);
  else {
    const bool turn = !same && ty_is_float(ty); // with a NaN `not <` is not `>=`
    add(c,
        (Ins){.op = IR_CMP,
              .ty = (u8)ty,
              .x = same || turn ? (u8)cc : OPPOSITE[cc],
              .fl = jump->op == IR_JCC ? jump->fl & F_IMM : F_IMM,
              .dst = r,
              .a = jump->a,
              .b = jump->op == IR_JCC ? jump->b : 0,
              .line = line},
        NEW);
    if (turn) {
      *other = r;
      r = more(c, T_BOOL);
      add(c, (Ins){.op = IR_NOT, .ty = T_BOOL, .dst = r, .a = *other, .line = line}, NEW);
    }
  }
  return r;
}

// q may stop the program. Compute it without that, and stop if `cond` holds and it went wrong.
static bool guarded(C *c, Ins q, u32 k, u32 place, u32 cond) {
  const R *x = c->x;
  const u32 line = q.line;
  u32 kind = TRAP_OVERFLOW, bad;
  if (q.op == IR_TRAPIF) {
    kind = q.c;
    bad = q.a;
  } else {
    if (k == NEW) return false;
    const bool uns = q.ty == T_U64;
    const int wide = uns ? T_U64 : T_I64;
    const Rng t = of_type(q.ty);
    Rng a = as(early(x, x->oa.p[k], place, 4), uns), b = q.op == IR_NEG ? a
                                                         : q.fl & F_IMM ? as((Rng){(i32)q.b, (i32)q.b}, uns)
                                                                        : as(early(x, x->ob.p[k], place, 4), uns);
    if (none(a) || none(b)) return false;
    const int op = q.op;
    q.op = op == IR_ADD ? IR_ADDW : op == IR_SUB ? IR_SUBW : IR_MULW;
    if (op == IR_NEG) return false;
    i128 n = op == IR_SUB ? -b.lo : b.lo; // plus or times this
    if (b.lo == b.hi && op != IR_MUL && !(uns && op == IR_SUB) && n) {
      i128 times = 1, plus = n;
      if (c->last.reg == q.a && c->last.line == line && c->last.ty == q.ty &&
          n > 0) { // goes on with a sum that was checked just now
        times = c->last.times, plus = c->last.plus + n;
        i128 most = (t.hi - plus) / times;
        if (plus > t.hi) return false;
        Ins *l = &c->part.p[c->last.limit].i;
        l->b = (u32)(u64)most, l->c = (u32)((u64)most >> 32);
        c->last.reg = q.dst, c->last.plus = plus;
        add(c, q, k);
        return true;
      }
      i128 limit = n > 0 ? t.hi - n : t.lo - n;
      u32 l = number(c, wide, limit, line), at_ = c->part.n - 1;
      bad = more(c, T_BOOL);
      add(c,
          (Ins){.op = IR_CMP, .ty = (u8)wide, .x = n > 0 ? CC_GT : CC_LT, .dst = bad, .a = q.a, .b = l, .line = line},
          NEW);
      if (n > 0 && a.lo >= 0)
        c->last.reg = q.dst, c->last.from = q.a, c->last.limit = at_, c->last.line = line, c->last.times = 1,
        c->last.plus = n, c->last.ty = q.ty;
    } else if (b.lo == b.hi && op == IR_MUL && b.lo > 1 && a.lo >= 0) {
      u32 l = number(c, wide, t.hi / b.lo, line), at_ = c->part.n - 1;
      bad = more(c, T_BOOL);
      add(c, (Ins){.op = IR_CMP, .ty = (u8)wide, .x = CC_GT, .dst = bad, .a = q.a, .b = l, .line = line}, NEW);
      c->last.reg = q.dst, c->last.from = q.a, c->last.limit = at_, c->last.line = line, c->last.times = b.lo,
      c->last.plus = 0, c->last.ty = q.ty;
    } else {
      q.op = op == IR_ADD ? IR_ADDF : op == IR_SUB ? IR_SUBF : IR_MULF;
      bad = q.c = more(c, T_BOOL);
      add(c, (Ins){.op = IR_ICONST, .ty = T_BOOL, .dst = bad, .line = line}, NEW);
    }
    add(c, q, k);
  }
  u32 both = more(c, T_BOOL);
  add(c, (Ins){.op = IR_AND, .ty = T_BOOL, .dst = both, .a = bad, .b = cond, .line = line}, NEW);
  add(c, (Ins){.op = IR_TRAPIF, .fl = F_UNLIKELY, .a = both, .c = kind, .line = line}, NEW);
  c->reason = true;
  return true;
}

// One way of an if, out[from .. to], is moved up to jump j.
static bool way(C *c, u32 from, u32 to, u32 j, u32 place, u32 cond) {
  c->nname = 0;
  c->last.reg = 0;
  for (u32 i = from; i < to; i++) {
    Ins q = c->out.p[i].i;
    const u32 k = c->out.p[i].k;
    if (q.op == IR_LABEL) continue;
    if (c->store.k != NEW) {
      if (q.op == IR_NOP) continue;
      return false;
    } // nothing comes behind a store
    if ((c->cost += (u32)cost_of(&q)) > COST_MAX) return false;
    if (q.op == IR_ST || q.op == IR_STX) {
      read_names(c, &q);
      c->store = (Line){q, k};
      continue;
    }
    int how = move_up(c, from, i, j, place, &q);
    if (how == CANNOT) return false;
    read_names(c, &q);
    if (q.op != IR_NOP && q.op != IR_TRAPIF && variable(c, q.dst)) { // a variable: only this way changes it
      u32 r = q.dst, t = more(c, c->vty.p[r]), n = 0;
      while (n < c->nname && c->name[n].reg != r) n++;
      if (n == NAMES) return false;
      c->name[n] = (Name){r, t};
      if (n == c->nname) c->nname++;
      q.dst = t;
    }
    if (how == FINE)
      add(c, q, k);
    else if (!guarded(c, q, k, place, cond))
      return false;
  }
  return true;
}

// The register with the number that was read from where s writes, if that is known at jump j. 0: none
static u32 just_read(const C *c, u32 j, const Line *s) {
  const R *x = c->x;
  const Line *o = c->out.p;
  const int op = s->i.op == IR_STX ? IR_LDX : IR_LD;
  for (u32 i = j; i-- > 0 && j - i < RAW_MAX;) {
    const Ins *q = &o[i].i;
    if (q->op == op && q->ty == s->i.ty && o[i].k != NEW && same_value(x, x->oa.p[o[i].k], x->oa.p[s->k], 4) &&
        !((q->fl ^ s->i.fl) & F_IMM) &&
        (op == IR_LD     ? q->c == s->i.c
         : q->fl & F_IMM ? q->b == s->i.b
                         : same_value(x, x->ob.p[o[i].k], x->ob.p[s->k], 4))) {
      for (u32 m = i + 1; m < j; m++)
        if (o[m].i.dst == q->dst && o[m].i.op != IR_GROW) return 0;
      return q->dst;
    }
    switch (q->op) {
    case IR_ST:
    case IR_STX:
      if (q->x && s->i.x && q->x != s->i.x) continue;
      return 0;
    case IR_LABEL:
      if (c->refs.p[q->a]) return 0;
      continue;
    case IR_CALL:
    case IR_RT:
    case IR_GROW:
    case IR_DEL:
    case IR_NEW:
    case IR_LOOP:
    case IR_ENDLOOP:
    case IR_JMP:
    case IR_SWITCH:
    case IR_RET:
    case IR_TRAP: return 0;
    default: break;
    }
  }
  return 0;
}

static bool store_steady(const C *c, u32 j,
                         const Line *s) { // does it go on to another number in the next round, close to this one?
  const R *x = c->x;
  u32 v = 0;
  i64 size = ty_size(s->i.ty);
  if (s->i.op == IR_STX) {
    if (s->i.fl & F_IMM) return false;
    v = x->ob.p[s->k];
  } else {
    const Value *p = &x->val.p[x->oa.p[s->k]];
    if (!p->at || p->how == PHI || x->f->code[p->at].op != IR_LEA || x->f->code[p->at].fl & F_IMM) return false;
    v = x->ob.p[p->at], size = (i32)x->f->code[p->at].c;
  }
  i128 by;
  u32 head = c->head.p[block_at(x, c->out.p[j].k)];
  return head && stride(x, v, head, &by, 6) && by && by * size >= -64 && by * size <= 64;
}

static u32 arm_start(const C *c, u32 end) { // back over code that may be moved
  u32 i = end;
  for (; i > 0 && end - i < RAW_MAX; i--) {
    const Ins *q = &c->out.p[i - 1].i;
    if (q->op == IR_LABEL ? c->refs.p[q->a] != 0 : cost_of(q) == 9) break;
  }
  return i;
}

// Label `end` comes next. If an if ends here that can become a choice, it does.
static bool one_if(C *c, u32 end) {
  const R *x = c->x;
  Line *o = c->out.p;
  u32 b1 = c->out.n, b0, a0, a1, j, middle = NEW, left = 0; // left: jumps to `end` that go away
  if (b1 && o[b1 - 1].i.op == IR_JMP && o[b1 - 1].i.a == end) {
    b1--;
    left++;
  }
  b0 = arm_start(c, b1);
  if (!b0) return false;
  if (jumps(&o[b0 - 1].i) && o[b0 - 1].i.c == end) {
    j = b0 - 1;
    a0 = b0;
    a1 = b1;
    b0 = b1;
    left++;
  } else {
    if (o[b0 - 1].i.op != IR_LABEL || b0 < 3 || o[b0 - 2].i.op != IR_JMP || o[b0 - 2].i.a != end) return false;
    middle = o[b0 - 1].i.a;
    a1 = b0 - 2;
    a0 = arm_start(c, a1);
    if (!a0 || !jumps(&o[a0 - 1].i) || o[a0 - 1].i.c != middle) return false;
    if (c->refs.p[middle] != 1)
      for (u32 i = b0; i < b1; i++)
        if (o[i].i.op != IR_LABEL && o[i].i.op != IR_NOP) return false;
    j = a0 - 1;
    left++;
  }
  const Ins jump = o[j].i;
  const u32 place = x->at.p[o[j].k], line = jump.line;
  if (!place || jump.fl & (F_LIKELY | F_UNLIKELY)) return false;
  u32 cost = 0, regs = c->vty.n;
  for (u32 i = a0; i < a1; i++) cost += (u32)cost_of(&o[i].i);
  for (u32 i = b0; i < b1; i++) cost += (u32)cost_of(&o[i].i);
  if (cost > COST_MAX) return false;

  c->part.n = 0;
  c->cost = 0;
  c->reason = false;
  c->store.k = NEW;
  u32 no = 0, yes = taken(c, &jump, false, &no); // for the first way: that the jump is not taken
  Name first[NAMES];
  u32 nfirst;
  bool ok = way(c, a0, a1, j, place, yes);
  const bool store_first = c->store.k != NEW;
  nfirst = c->nname;
  memcpy(first, c->name, sizeof first);
  c->nname = 0;
  if (ok && b1 > b0) {
    if (!no) {
      no = more(c, T_BOOL);
      add(c, (Ins){.op = IR_NOT, .ty = T_BOOL, .dst = no, .a = yes, .line = line}, NEW);
    }
    ok = !store_first && way(c, b0, b1, j, place, no);
  }
  // choose
  u32 choices = 0;
  for (u32 i = 0; ok && i < nfirst + c->nname; i++) {
    u32 reg = i < nfirst ? first[i].reg : c->name[i - nfirst].reg, t = 0, e = 0;
    for (u32 k = 0; k < nfirst; k++)
      if (first[k].reg == reg) t = first[k].now;
    for (u32 k = 0; k < c->nname; k++)
      if (c->name[k].reg == reg) e = c->name[k].now;
    if (i >= nfirst && t) continue;                          // done
    if ((!t || !e) && !set_before(x, o[j].k, reg)) continue; // only used in this way
    add(c,
        (Ins){
            .op = IR_SEL, .ty = c->vty.p[reg], .dst = reg, .a = yes, .b = t ? t : reg, .c = e ? e : reg, .line = line},
        NEW);
    ok = ++choices <= CHOICES;
  }
  if (ok && c->store.k != NEW) {
    u32 old = store_steady(c, j, &c->store) ? just_read(c, j, &c->store) : 0;
    if (!old)
      ok = false;
    else {
      Line s = c->store;
      u32 *value = s.i.op == IR_STX ? &s.i.c : &s.i.b, r = more(c, s.i.ty);
      add(c,
          (Ins){.op = IR_SEL,
                .ty = s.i.ty,
                .dst = r,
                .a = yes,
                .b = store_first ? *value : old,
                .c = store_first ? old : *value,
                .line = line},
          NEW);
      *value = r;
      add(c, s.i, s.k);
      c->reason = true;
    }
  }
  if (!ok || !c->reason) {
    c->vty.n = regs;
    return false;
  }
  c->refs.p[end] -= left;
  c->out.n = j;
  for (u32 i = 0; i < c->part.n; i++) vec_push(&c->out, c->part.p[i]);
  if (middle != NEW && --c->refs.p[middle])
    vec_push(&c->out, ((Line){{.op = IR_LABEL, .a = middle, .line = line}, NEW}));
  return true;
}

// ---------------------------------------------------------------- and, or
// The last line is a jump, and labels code[k ..] follow. If more jumps to the same two places stand before it,
// with a little code between them that may run in front of the first one, all of them become a single jump.
// LLVM would not do it: it moves what is only needed after a jump back behind it.
static bool one_condition(C *c, u32 k) {
  const R *x = c->x;
  Line *o = c->out.p;
  u32 jump[CHAIN], n = 0, i = c->out.n, cost = 0;
  const u32 target = o[i - 1].i.c;
  while (n < CHAIN) {
    const Ins *q = &o[i - 1].i;
    bool here = q->c == target;
    for (u32 l = k; !here && l < x->f->ncode && x->f->code[l].op == IR_LABEL; l++) here = x->f->code[l].a == q->c;
    if (!here || q->fl & (F_LIKELY | F_UNLIKELY) || !x->at.p[o[i - 1].k]) break;
    jump[n++] = i - 1; // the last one first
    u32 a = arm_start(c, i - 1);
    for (u32 m = a; m < i - 1; m++) cost += (u32)cost_of(&o[m].i);
    if (!a || !jumps(&o[a - 1].i) || cost > COST_MAX) break;
    i = a;
  }
  if (n < 2) return false;
  c->part.n = 0;
  c->nname = 0;
  const u32 from = jump[n - 1];
  u32 to = n - 1; // code goes in front of this jump
  bool moved = false;
  for (u32 m = n - 1; m-- > 0;) { // the code between jump m + 1 and jump m
    u32 start = c->part.n;
    bool ok = true;
    c->reason = false;
    for (u32 l = jump[m + 1] + 1; ok && l < jump[m]; l++) {
      Ins q = o[l].i;
      if (q.op == IR_LABEL) continue;
      ok = move_up(c, jump[m + 1] + 1, l, jump[to], x->at.p[o[jump[to]].k], &q) == FINE &&
           (q.op == IR_NOP || !variable(c, q.dst));
      if (ok) add(c, q, o[l].k);
    }
    if (ok) {
      moved |= c->reason;
      continue;
    }
    // these stay. The jumps so far, then this code, and the next ones start anew
    c->part.n = start;
    for (u32 l = to + 1; l-- > m + 1;) add(c, o[jump[l]].i, o[jump[l]].k);
    for (u32 l = jump[m + 1] + 1; l < jump[m]; l++) add(c, o[l].i, o[l].k);
    to = m;
    moved = false;
  }
  if (!moved) return false;
  u32 other = 0, all = taken(c, &o[jump[0]].i, true, &other);
  for (u32 l = 1; l <= to;
       l++) { // from the last one to the first: does it lead to the target, whatever comes behind it?
    const Ins *q = &o[jump[l]].i;
    const bool there = q->c == target;
    u32 r = taken(c, q, there, &other), both = more(c, T_BOOL);
    add(c, (Ins){.op = there ? IR_OR : IR_AND, .ty = T_BOOL, .dst = both, .a = r, .b = all, .line = q->line}, NEW);
    all = both;
    c->refs.p[q->c]--;
  }
  // It stands where the first one stood, so no more is known there.
  add(c, (Ins){.op = IR_JNZ, .ty = T_BOOL, .a = all, .c = target, .line = o[jump[to]].i.line}, o[jump[to]].k);
  c->out.n = from;
  for (u32 l = 0; l < c->part.n; l++) vec_push(&c->out, c->part.p[l]);
  return true;
}

static void choose(R *x, IrFunc *f, bool llvm) {
  static _Thread_local C c_;
  C *c = &c_;
  c->x = x;
  c->llvm = llvm;
  c->out.n = c->vty.n = 0;
  ZEROED(c->refs, f->nlabels + 1);
  for (u32 k = 0; k < f->ncode; k++) {
    const Ins *q = &f->code[k];
    if (q->op == IR_JMP)
      c->refs.p[q->a]++;
    else if (jumps(q))
      c->refs.p[q->c]++;
    else if (q->op == IR_SWITCH)
      for (u32 i = 0; i < q->c; i++) c->refs.p[f->extra[q->b + i]]++;
  }
  ROOM(c->vty, f->nvreg);
  memcpy(c->vty.p, f->vty, f->nvreg);
  ZEROED(c->head, x->block.n);
  x->stack.n = 0;
  for (u32 i = 0; i < x->rpo.n; i++) { // the loops around each block
    const u32 bi = x->rpo.p[i];
    while (x->stack.n && x->block.p[x->stack.p[x->stack.n - 1]].last < i) x->stack.n--;
    if (x->block.p[bi].nback) vec_push(&x->stack, bi);
    c->head.p[bi] = x->stack.n ? x->block.p[x->stack.p[x->stack.n - 1]].place : 0;
  }
  bool changed = false;
  u32 depth = 0, cold = 0; // cold: 1 + depth of the rarely run copy of a loop that we are in
  for (u32 k = 0; k < f->ncode; k++) {
    const Ins q = f->code[k];
    if (q.op == IR_LOOP) {
      if (q.a == 1 && !cold) cold = depth + 1;
      depth++;
    }
    if (q.op == IR_ENDLOOP && --depth + 1 == cold) cold = 0;
    if (!cold && c->out.n) {
      if (llvm && jumps(&c->out.p[c->out.n - 1].i)) changed |= one_condition(c, k);
      if (q.op == IR_LABEL && c->refs.p[q.a])
        while (one_if(c, q.a)) changed = true;
    }
    vec_push(&c->out, ((Line){q, k}));
  }
  if (!changed) return;
  // back to plain code
  ROOM(x->code, c->out.n);
  for (u32 i = 0; i < c->out.n; i++) x->code.p[i] = c->out.p[i].i;
  f->code = x->code.p;
  f->ncode = c->out.n;
  f->vty = c->vty.p;
  f->nvreg = c->vty.n;
}
