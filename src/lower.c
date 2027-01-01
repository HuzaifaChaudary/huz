// lower.c - IR emission, variables, ownership, statements and loops.
#include "lower.h"
#include <stdarg.h>

// ---------------------------------------------------------------- emission
static Ins dead_ins;

u32 vr(Lower *L, int ty) {
  vec_push(&L->vty, (u8)ty);
  return L->vty.n - 1;
}

u32 comp_reg(Lower *L, const Comp *c) { // for one component of a value
  u32 r = vr(L, c->ty);
  if (c->len) vec_push(&L->lens, r);
  return r;
}

Ins *emit(Lower *L, int op, int ty, u32 dst, u32 a, u32 b, u32 c) {
  if (UNLIKELY(op == IR_ENDLOOP && L->dead_loops)) {
    L->dead_loops--;
    return &dead_ins;
  }
  if (UNLIKELY(!L->reach)) {
    L->dead_loops += op == IR_LOOP;
    return &dead_ins;
  }
  Ins i = {.op = (u8)op, .ty = (u8)ty, .dst = dst, .a = a, .b = b, .c = c, .line = L->line};
  vec_push(&L->code, i);
  return &L->code.p[L->code.n - 1];
}

u32 new_label(Lower *L) {
  vec_push(&L->labref, 0);
  vec_push(&L->labfrom, UINT32_MAX);
  return L->labref.n - 1;
}

void refer(Lower *L, u32 l) {
  if (!L->reach) return;
  L->labref.p[l] = 1;
  if (L->labfrom.p[l] > L->code.n) L->labfrom.p[l] = L->code.n;
}

void label(Lower *L, u32 l) {
  if (!L->reach && !L->labref.p[l]) return; // nothing gets here
  L->reach = true;
  emit(L, IR_LABEL, 0, 0, l, 0, 0);
}

void jmp(Lower *L, u32 l) {
  refer(L, l);
  emit(L, IR_JMP, 0, 0, l, 0, 0);
  L->reach = false;
}

void jcc(Lower *L, int cc, int ty, u32 a, u32 b, u32 l, int fl) {
  refer(L, l);
  Ins *i = emit(L, IR_JCC, ty, 0, a, b, l);
  i->x = (u8)cc;
  i->fl = (u8)fl;
}

void jcci(Lower *L, int cc, int ty, u32 a, i32 imm, u32 l, int fl) { jcc(L, cc, ty, a, (u32)imm, l, fl | F_IMM); }

void jnz(Lower *L, u32 a, u32 l, int fl) {
  refer(L, l);
  emit(L, IR_JNZ, L->vty.p[a], 0, a, 0, l)->fl = (u8)fl;
}

void jz(Lower *L, u32 a, u32 l, int fl) {
  refer(L, l);
  emit(L, IR_JZ, L->vty.p[a], 0, a, 0, l)->fl = (u8)fl;
}

u32 data_ptr(Lower *L, u32 at, u32 len, u32 align) { // the address of data that data_add put at `at`
  u32 p = vr(L, T_PTR);
  emit(L, IR_DATA, T_PTR, p, 0, at, len)->x = (u8)align;
  return p;
}

u32 iconst(Lower *L, int ty, i64 v) {
  u32 d = vr(L, ty);
  emit(L, IR_ICONST, ty, d, 0, (u32)(u64)v, (u32)((u64)v >> 32));
  return d;
}

u32 fconst(Lower *L, int ty, double v) {
  u64 u;
  memcpy(&u, &v, 8);
  u32 d = vr(L, ty);
  emit(L, IR_FCONST, ty, d, 0, (u32)u, (u32)(u >> 32));
  return d;
}

u32 op2(Lower *L, int op, int ty, u32 a, u32 b, int fl) {
  u32 d = vr(L, op == IR_CMP ? T_BOOL : ty);
  emit(L, op, ty, d, a, b, 0)->fl = (u8)fl;
  return d;
}

u32 op2i(Lower *L, int op, int ty, u32 a, i32 imm, int fl) { return op2(L, op, ty, a, (u32)imm, fl | F_IMM); }

void mov(Lower *L, int ty, u32 dst, u32 src) {
  if (dst != src) emit(L, IR_MOV, ty, dst, src, 0, 0);
}

u32 *regs(Lower *L, u32 n) { return arena_alloc(&L->a, n * sizeof(u32) + 4); }

void call_ir(Lower *L, int op, u32 callee, const u32 *args, u32 na, const u32 *rets, u32 nr) {
  u32 at = L->extra.n;
  if (op == IR_RT && callee >= RT_MORE) atomic_store_explicit(&g_more, true, memory_order_relaxed);
  for (u32 i = 0; i < na; i++) vec_push(&L->extra, args[i]);
  for (u32 i = 0; i < nr; i++) vec_push(&L->extra, rets[i]);
  emit(L, op, 0, 0, callee, at, na | nr << 16);
}

u32 rt1(Lower *L, int fn, int ty, u32 n, ...) {
  u32 v[8];
  va_list ap;
  va_start(ap, n);
  for (u32 i = 0; i < n; i++) v[i] = va_arg(ap, u32);
  va_end(ap);
  u32 d = vr(L, ty);
  call_ir(L, IR_RT, (u32)fn, v, n, &d, 1);
  return d;
}

void rt0(Lower *L, int fn, u32 n, ...) {
  u32 v[8];
  va_list ap;
  va_start(ap, n);
  for (u32 i = 0; i < n; i++) v[i] = va_arg(ap, u32);
  va_end(ap);
  call_ir(L, IR_RT, (u32)fn, v, n, NULL, 0);
}

void rt_grow(Lower *L, int fn, u32 p, u32 cap, u32 n, ...) {
  u32 v[8];
  va_list ap;
  va_start(ap, n);
  for (u32 i = 0; i < n; i++) v[i] = va_arg(ap, u32);
  va_end(ap);
  u32 r[2] = {p, cap};
  call_ir(L, IR_RT, (u32)fn, v, n, r, 2);
}

// ---------------------------------------------------------------- values
void type_range(Type *t, i64 *lo, i64 *hi) {
  static const i64 R[T_COUNT][2] = {
      [T_I64] = {INT64_MIN, INT64_MAX}, [T_U64] = {0, INT64_MAX},         [T_I32] = {INT32_MIN, INT32_MAX},
      [T_U32] = {0, UINT32_MAX},        [T_I16] = {INT16_MIN, INT16_MAX}, [T_U16] = {0, UINT16_MAX},
      [T_I8] = {INT8_MIN, INT8_MAX},    [T_U8] = {0, UINT8_MAX},          [T_BOOL] = {0, 1}};
  int k = t && (t->kind == TY_INT || t->kind == TY_BOOL) ? t->ir : T_I64;
  *lo = R[k][0];
  *hi = R[k][1];
}

Val vreg_val(Type *t, u32 *r) {
  Val v = {.ty = t, .cat = C_REG, .r = r, .root = -1};
  type_range(t, &v.lo, &v.hi);
  return v;
}

Val scalar_val(Lower *L, Type *t, u32 r) {
  u32 *p = regs(L, 1);
  p[0] = r;
  return vreg_val(t, p);
}

Val int_val(Type *t, i64 v) { return (Val){.ty = t, .cat = C_INT, .i = v, .lo = v, .hi = v, .root = -1}; }

static u32 load_comp(Lower *L, Val *v, u32 i) {
  Comp *c = &v->ty->comps[i];
  u32 d = comp_reg(L, c);
  if (v->idx) {
    emit(L, IR_LDX, c->ty, d, v->addr, v->idx, 0)->x = v->ac;
    return d;
  }
  if (v->slots && c->ty == T_F32) {
    u32 w = vr(L, T_F64);
    emit(L, IR_LD, T_F64, w, v->addr, 0, comp_off(v, i))->x = v->ac;
    emit(L, IR_CAST, T_F32, d, w, 0, 0)->x = T_F64;
    return d;
  }
  emit(L, IR_LD, c->ty, d, v->addr, 0, comp_off(v, i))->x = v->ac;
  return d;
}

u32 *to_regs(Lower *L, Val *v) {
  if (v->cat == C_REG) return v->r;
  u32 n = v->ty ? v->ty->ncomp : 0;
  u32 *r = regs(L, n);
  switch (v->cat) {
  case C_INT: r[0] = iconst(L, v->ty->ir, v->i); break;
  case C_FLT: r[0] = fconst(L, v->ty->ir, v->f); break;
  case C_STR:
    r[0] = data_ptr(L, (u32)v->i, v->n, 1);
    r[1] = iconst(L, T_I64, v->n);
    r[2] = iconst(L, T_I64, 0);
    break;
  case C_MEM:
    for (u32 i = 0; i < n; i++) r[i] = load_comp(L, v, i);
    break;
  case C_MAYBE: {
    Type *e = v->ty->elem;
    Val in = *v;
    in.ty = e;
    in.cat = C_MEM;
    for (u32 i = 0; i < n; i++) {
      r[i] = comp_reg(L, &v->ty->comps[i]);
      if (ty_is_float(v->ty->comps[i].ty))
        emit(L, IR_FCONST, v->ty->comps[i].ty, r[i], 0, 0, 0);
      else
        emit(L, IR_ICONST, v->ty->comps[i].ty, r[i], 0, 0, 0);
    }
    u32 none = new_label(L);
    jz(L, v->addr, none, 0);
    for (u32 i = 0; i < e->ncomp; i++) {
      u32 d = load_comp(L, &in, i);
      if (L->reach)
        L->code.p[L->code.n - 1].dst = r[i];
      else
        (void)d;
    }
    if (n > e->ncomp) emit(L, IR_ICONST, T_BOOL, r[n - 1], 0, 1, 0);
    label(L, none);
    break;
  }
  default: break;
  }
  return r;
}

u32 to_reg(Lower *L, Val *v) { return to_regs(L, v)[0]; }

Val load_comp_range(Lower *L, Val *v, u32 c0, u32 n, Type *t) {
  Val o = *v;
  o.ty = t;
  type_range(t, &o.lo, &o.hi);
  (void)n;
  if (v->cat == C_MEM) {
    if (v->slots)
      o.slots = v->slots + c0;
    else if (v->ty->ncomp)
      o.off = v->off + (c0 < v->ty->ncomp ? (i32)v->ty->comps[c0].off : 0) - (t->ncomp ? (i32)t->comps[0].off : 0);
  } else {
    if (v->cat != C_REG) {
      o = vreg_val(t, to_regs(L, v) + c0);
      o.root = v->root;
      o.tmp = v->tmp;
    } else
      o.r = v->r + c0;
  }
  o.own = false;
  o.c0 = v->c0 + (v->cat == C_REG ? c0 : 0);
  o.cn = v->cat == C_REG ? t->ncomp : v->cn;
  return o;
}

static void move_parts(Lower *L, Type *t, u32 *to, u32 *from) { // as if all at once: t = (t.1, t.0) turns t around
  u32 *w = from;
  for (u32 i = 1; i < t->ncomp; i++) {
    for (u32 j = 0; j < i; j++) {
      if (from[i] != to[j]) continue; // else to[j] is written before from[i] is read
      if (w == from) {
        w = regs(L, t->ncomp);
        memcpy(w, from, t->ncomp * sizeof *w);
      }
      mov(L, t->comps[i].ty, w[i] = comp_reg(L, &t->comps[i]), from[i]);
      break;
    }
  }
  for (u32 i = 0; i < t->ncomp; i++) mov(L, t->comps[i].ty, to[i], w[i]);
}

void store(Lower *L, Val *p, u32 *r) {
  Type *t = p->ty;
  if (p->cat == C_REG) {
    if (t->ncomp == 1 && L->code.n && L->reach) { // compute straight into the variable
      Ins *last = &L->code.p[L->code.n - 1];
      if (last->dst == r[0] && r[0] != p->r[0] && last->op != IR_GROW && last->op != IR_ICONST && !L->noretarget &&
          last->op != IR_LABEL && last->op != IR_CALL && last->op != IR_RT) {
        last->dst = p->r[0];
        return;
      }
    }
    move_parts(L, t, p->r, r);
    return;
  }
  if (p->idx) {
    emit(L, IR_STX, t->comps[0].ty, 0, p->addr, p->idx, r[0])->x = p->ac;
    return;
  }
  for (u32 i = 0; i < t->ncomp; i++) {
    int ty = t->comps[i].ty;
    u32 v = r[i];
    if (p->slots && ty == T_F32) {
      u32 w = vr(L, T_F64);
      emit(L, IR_CAST, T_F64, w, v, 0, 0)->x = T_F32;
      v = w;
      ty = T_F64;
    } else if (p->slots && ty_size(ty) < 8) {
      u32 w = vr(L, T_I64);
      Ins *c = emit(L, IR_CAST, T_I64, w, v, 0, 0);
      c->x = (u8)ty;
      c->fl = F_WRAP | F_SAFE;
      v = w;
      ty = T_I64;
    }
    emit(L, IR_ST, ty, 0, p->addr, v, comp_off(p, i))->x = p->ac;
  }
}

Val snapshot(Lower *L, Val v) {
  if ((v.cat == C_MEM || v.cat == C_MAYBE) && v.ty->pod) {
    Val o = vreg_val(v.ty, to_regs(L, &v));
    o.lo = v.lo;
    o.hi = v.hi;
    return o;
  }
  if (v.cat == C_REG && v.var && v.ty->pod) {
    u32 *r = regs(L, v.ty->ncomp);
    for (u32 i = 0; i < v.ty->ncomp; i++) {
      r[i] = comp_reg(L, &v.ty->comps[i]);
      mov(L, v.ty->comps[i].ty, r[i], v.r[i]);
    }
    v.r = r;
    v.var = false;
    v.root = -1;
  }
  return v;
}

Val settle(Lower *L, Val v, Node *n) {
  if (v.ty) return v;
  if (v.cat == C_INT) {
    v.ty = g_prim[v.big ? P_U64 : P_INT];
    if (v.big) v.lo = 0, v.hi = INT64_MAX;
  } else if (v.cat == C_FLT)
    v.ty = g_prim[P_F64];
  else if (v.cat == C_NONE)
    err(L, n, "the type of this none is not clear here; write a type, for example x: int? = none");
  else if (v.cat == C_EMPTY)
    err(L, n, "the type of this empty %s is not clear here; write a type, for example xs: [int] = []",
        v.i ? "map" : "list");
  return v;
}

static Val literal_as(Lower *L, Val v, Type *t, Node *n) { // v is C_INT or C_FLT with an open type
  if (v.cat == C_INT) {
    if (t->kind == TY_FLOAT) {
      double f = t->ir == T_F32 ? (v.big ? (float)(u64)v.i : (float)v.i) : v.big ? (double)(u64)v.i : (double)v.i;
      return (Val){.ty = t, .cat = C_FLT, .f = f, .root = -1};
    }
    if (t->kind != TY_INT) return v;
    i64 lo, hi;
    type_range(t, &lo, &hi);
    if (v.big ? t->ir != T_U64 : (v.i < lo || v.i > hi)) {
      if (v.big) err(L, n, "%llu does not fit %s", (unsigned long long)v.i, ty_name(t));
      err(L, n, "%lld does not fit %s", (long long)v.i, ty_name(t));
    }
    v.ty = t;
    if (v.big) v.lo = 0, v.hi = INT64_MAX;
    return v;
  }
  if (t->kind == TY_FLOAT) {
    v.ty = t;
    if (t->ir == T_F32) v.f = (float)v.f;
  }
  return v;
}

static Val nothing_of(Lower *L, Type *t) { // stands for a value in code that is never reached
  u32 *r = regs(L, t->ncomp);
  for (u32 i = 0; i < t->ncomp; i++) r[i] = comp_reg(L, &t->comps[i]);
  Val v = vreg_val(t, r);
  v.own = true;
  return v;
}

static NORETURN void mismatch(Lower *L, Val *v, Type *want, Node *n) {
  if (!v->ty) settle(L, *v, n);
  Type *have = v->ty ? v->ty : ty_void;
  if (have->kind == TY_VOID) err(L, n, "this gives no value, but %s is needed", ty_name(want));
  if (have->kind == TY_OPT && have->elem == want)
    err(L, n, "this may be none; unwrap it with 'or', 'if x := ...' or must(...) to get %s", ty_name(want));
  if ((have->kind == TY_INT || have->kind == TY_FLOAT) && (want->kind == TY_INT || want->kind == TY_FLOAT))
    err(L, n, "%s is needed here, but this is %s; convert it with %s(...)", ty_name(want), ty_name(have),
        ty_name(want));
  err(L, n, "%s is needed here, but this is %s", ty_name(want), ty_name(have));
}

Val coerce(Lower *L, Val v, Type *want, Node *n) {
  if (LIKELY(v.ty == want)) return v;
  ty_need(want);
  if (!L->reach && v.ty == ty_void) return nothing_of(L, want);
  if (!v.ty) {
    if (v.cat == C_INT || v.cat == C_FLT) {
      Type *num = want->kind == TY_OPT ? want->elem : want;
      v = literal_as(L, v, num, n);
      if (v.ty == want) return v;
      if (!v.ty) v = settle(L, v, n);
    } else if (v.cat == C_NONE) {
      if (want->kind == TY_OPT) return none_of(L, want);
      err(L, n, "none only fits optional types, but %s is needed here", ty_name(want));
    } else if (v.cat == C_EMPTY) {
      Type *w = want->kind == TY_OPT ? want->elem : want;
      if (w->kind != (v.i ? TY_MAP : TY_LIST))
        err(L, n, "%s is needed here, but this is an empty %s", ty_name(want), v.i ? "map" : "list");
      v = default_value(L, w, n);
      if (w == want) return v;
    }
  }
  if (want->kind == TY_OPT && v.ty == want->elem) { // T fits T?
    ty_need(want);
    if (want->elem->niche) {
      v.ty = want;
      if (v.cat == C_STR) {
        u32 t = v.tmp;
        v = vreg_val(want, to_regs(L, &v));
        v.tmp = t;
        v.own = true;
      }
      return v;
    }
    u32 k = want->elem->ncomp, *r = regs(L, k + 1), *s = to_regs(L, &v);
    memcpy(r, s, k * sizeof *r);
    r[k] = iconst(L, T_BOOL, 1);
    Val o = vreg_val(want, r);
    o.own = v.own;
    o.tmp = v.tmp;
    o.root = v.root;
    o.c0 = v.c0;
    o.cn = v.cn;
    o.var = v.var;
    if (o.tmp && o.own) {
      L->tmps.p[o.tmp - 1].ty = want;
      L->tmps.p[o.tmp - 1].r = r;
    }
    return o;
  }
  mismatch(L, &v, want, n);
}

// ---------------------------------------------------------------- alias classes
static u8 ac_find(Lower *L, u8 a) {
  while (L->acp[a] != a) a = L->acp[a];
  return a;
}

void alias_merge(Lower *L, u8 a, u8 b) {
  a = ac_find(L, a);
  b = ac_find(L, b);
  if (a == b) return;
  if (b == 0)
    L->acp[a] = 0;
  else
    L->acp[b] = a;
}

static u8 class_of_reg(Lower *L, u32 reg, bool deep) { // the pointer register names the buffer
  u32 key = reg * 2 + deep;
  for (u32 i = 0; i < L->nacs; i++)
    if (L->acs[i].key == key) return (u8)L->acs[i].id;
  if (L->nacs >= 254) return 0;
  u8 id = (u8)(L->nacs + 1);
  L->acs[L->nacs].key = key;
  L->acs[L->nacs++].id = id;
  L->acp[id] = id;
  return id;
}

// The class of the memory that pointer component c of v leads to. deep: one or more steps further.
static u8 class_of(Lower *L, Val *v, u32 c, bool deep) {
  if (v->cat == C_MEM || v->cat == C_MAYBE || v->dc) return v->dc;
  if (v->cat != C_REG) return 0;
  if (v->root >= 0) { // slices have their own pointer, so ask the variable they came from
    Val *w = &L->vars.p[v->root].at;
    if (w->cat != C_REG) return w->dc;
    if (v->c0 + c < w->ty->ncomp && w->ty->comps[v->c0 + c].ty == T_PTR) return class_of_reg(L, w->r[v->c0 + c], deep);
    return 0;
  }
  return class_of_reg(L, v->r[c], deep);
}

u8 alias_class(Lower *L, Val *v, bool deep) { return class_of(L, v, 0, deep); }

static u32 moved_from(u32 *up, u32 r) {
  while (up[r] != r) r = up[r] = up[up[r]];
  return r;
}

// A buffer that one register takes from another is the same buffer under both names, so their classes are one.
// The code that moves a list says so itself (alias_escape). This is the net under it: it reads the finished
// function, and whatever a plain move, a choice between two or a step into a buffer connects ends in one class.
static void join_moved(Lower *L) {
  u32 n = L->vty.n;
  u32 *up = malloc((n + 1) * sizeof *up);
  u8 *first = calloc(n + 1, 2);
  for (u32 r = 0; r <= n; r++) up[r] = r;
  for (u32 k = 0; k < L->code.n; k++) {
    const Ins *q = &L->code.p[k];
    u32 from[2], nfrom = 0;
    if (q->op == IR_MOV && q->ty == T_PTR) from[nfrom++] = q->a;
    if (q->op == IR_LEA) from[nfrom++] = q->a;
    if (q->op == IR_SEL && q->ty == T_PTR) from[nfrom++] = q->b, from[nfrom++] = q->c;
    for (u32 j = 0; j < nfrom; j++)
      if (q->dst <= n && from[j] <= n) up[moved_from(up, q->dst)] = moved_from(up, from[j]);
  }
  for (u32 k = 0; k < L->nacs; k++) {
    u32 r = L->acs[k].key >> 1;
    if (r > n) continue;
    u8 *seen = &first[moved_from(up, r) * 2 + (L->acs[k].key & 1)];
    if (*seen) alias_merge(L, *seen, (u8)L->acs[k].id);
    *seen = (u8)L->acs[k].id;
  }
  free(up), free(first);
}

void alias_escape(Lower *L, Val *a, Val *b) {
  if (!a || !b || !a->ty || !b->ty || a->ty->pod || b->ty->pod || a->cat == C_STR) return;
  if (a->cat == C_REG && b->cat == C_REG && a->ty == b->ty) { // the same shape: buffer by buffer
    for (u32 c = 0; c < a->ty->ncomp; c++)
      if (a->ty->comps[c].ty == T_PTR)
        for (int deep = 0; deep < 2; deep++) alias_merge(L, class_of(L, a, c, deep), class_of(L, b, c, deep));
    return;
  }
  // a now sits somewhere below b
  u8 in = 0;
  bool have = false;
  for (int k = 0; k < 2; k++) {
    Val *v = k ? a : b;
    for (u32 c = 0; c < v->ty->ncomp; c++) {
      if (v->ty->comps[c].ty != T_PTR && v->cat == C_REG) continue;
      for (int deep = k ? 0 : 1; deep < 2; deep++) {
        u8 x = class_of(L, v, c, deep);
        if (have)
          alias_merge(L, in, x);
        else {
          in = x;
          have = true;
        }
      }
      if (v->cat != C_REG) break;
    }
  }
}

// ---------------------------------------------------------------- temporaries, holds, variables
void add_tmp(Lower *L, Val *v) {
  v->own = true;
  if (v->ty->pod) return;
  vec_push(&L->tmps, ((Tmp){v->ty, to_regs(L, v), true}));
  v->tmp = L->tmps.n;
}

void flush_tmps(Lower *L, u32 from) {
  while (L->tmps.n > from) {
    Tmp t = L->tmps.p[--L->tmps.n];
    if (t.live) drop(L, t.ty, t.r);
  }
}

// Temporaries that something keeps borrowing from become hidden variables of the current scope.
void keep_tmps(Lower *L, u32 from) {
  for (u32 i = from; i < L->tmps.n; i++) {
    Tmp *t = &L->tmps.p[i];
    if (!t->live) continue;
    t->live = false;
    vec_push(&L->vars, ((Var){.at = vreg_val(t->ty, t->r), .mode = VM_OWN}));
  }
  L->tmps.n = from;
}

void drop_live_tmps(Lower *L, u32 from, u32 except) {
  for (u32 i = L->tmps.n; i-- > from;) {
    Tmp t = L->tmps.p[i];
    if (t.live && i + 1 != except) drop(L, t.ty, t.r);
  }
}

void hold(Lower *L, Val *v, Sym *by) {
  if (v->root >= 0) vec_push(&L->holds, ((Hold){v->root, v->c0, v->cn, by}));
}

void check_free(Lower *L, Val *v, Node *n) {
  if (v->root < 0) return;
  for (u32 i = v->hfrom; i < L->holds.n; i++) {
    Hold *h = &L->holds.p[i];
    if (h->root != v->root || h->c0 >= v->c0 + v->cn || v->c0 >= h->c0 + h->cn) continue;
    while (n->k == N_FIELD) n = n->a;
    Sym *who = L->vars.p[v->root].name;
    if (!who) err(L, n, "this value cannot change while it is in use");
    if (h->by == S.under) err(L, n, "%.*s cannot change here: pick still looks at it", SV(who));
    if (h->by) err(L, n, "%.*s cannot change here: %.*s still borrows from it", SV(who), SV(h->by));
    err(L, n, "%.*s cannot change here: the same expression also uses it", SV(who));
  }
}

Var *find_var(Lower *L, Sym *s) {
  u32 i = L->local_of[s->id];
  return i ? &L->vars.p[i - 1] : NULL;
}

u32 declare(Lower *L, Sym *name, Val at, int mode, Node *n) {
  if (name && name->prim) err(L, n, "%.*s is a type; pick another name", SV(name));
  Var v = {.name = name == S.under ? NULL : name, .at = at, .mode = (u8)mode};
  if (mode == VM_ALIAS) v.at.hfrom = L->holds.n; // changes through this name are fine, others are not
  if (v.name) {
    v.once = L->asg[name->id] != L->epoch;
    v.shadow = L->local_of[name->id];
    L->local_of[name->id] = L->vars.n + 1;
  }
  vec_push(&L->vars, v);
  return L->vars.n - 1;
}

void scope_close(Lower *L, u32 nvars, u32 nholds) {
  while (L->vars.n > nvars) {
    Var *v = &L->vars.p[L->vars.n - 1];
    if (L->reach && v->mode == VM_OWN && !v->moved && !v->at.ty->pod)
      drop(L, v->at.ty, v->at.r);
    else if (L->reach && v->home)
      write_home(L, v);
    v = &L->vars.p[L->vars.n - 1];
    if (v->name) L->local_of[v->name->id] = v->shadow;
    L->vars.n--;
  }
  L->holds.n = nholds;
}

static void drop_down_to(Lower *L, u32 nvars) { // leaving early: release, but keep the bookkeeping
  for (u32 i = L->vars.n; i-- > nvars;) {
    Var *v = &L->vars.p[i];
    if (v->mode == VM_OWN && !v->moved && !v->at.ty->pod)
      drop(L, v->at.ty, v->at.r);
    else if (v->home)
      write_home(L, v);
  }
}

static bool same_regs(Lower *L, Val *v) {
  Var *w = v->root >= 0 ? &L->vars.p[v->root] : NULL;
  if (!w || v->cat != C_REG || w->at.cat != C_REG) return false;
  u32 a = v->ty->ncomp, b = w->at.ty->ncomp;
  return !memcmp(v->r, w->at.r, (a < b ? a : b) * sizeof *v->r);
}

// Is v all of a variable (maybe turned into a T?), not a field or a slice of it?
bool whole_var(Lower *L, Val *v) {
  if (!same_regs(L, v)) return false;
  Type *t = L->vars.p[v->root].at.ty;
  return v->ty == t || (v->ty->kind == TY_OPT && v->ty->elem == t);
}

u32 *consume(Lower *L, Val *v, Node *n) {
  if (v->ty->kind == TY_VOID) err(L, n, "this gives no value");
  if (v->ty->pod) return to_regs(L, v);
  if (v->cat == C_STR) return to_regs(L, v); // literals live forever: capacity 0 is never freed
  if (v->own) {
    if (v->tmp) L->tmps.p[v->tmp - 1].live = false;
    return to_regs(L, v);
  }
  if (v->root >= 0 && v->cat == C_REG) {
    Var *w = &L->vars.p[v->root];
    bool opened =
        w->at.ty->kind == TY_OPT && w->at.ty->elem == v->ty && same_regs(L, v); // what is in a whole T? variable
    if ((opened || whole_var(L, v)) && (w->mode == VM_OWN || w->mode == VM_MUT)) {
      check_free(L, v, n);
      w->moved = true;
      L->nmoves++;
      w->line = n->line & 0x3fffff;
      return v->r;
    }
    if (w->name && (w->mode == VM_BORROW || w->mode == VM_ALIAS))
      err(L, n, "%.*s only borrows this %s; write copy %.*s to make your own", SV(w->name), ty_name(v->ty),
          SV(w->name));
  }
  err(L, n, "this would share a %s between two owners; write copy(...) to duplicate it", ty_name(v->ty));
}

// ---------------------------------------------------------------- branches that meet again
u8 *moved_now(Lower *L) {
  u8 *s = arena_alloc(&L->a, L->vars.n + 1);
  for (u32 i = 0; i < L->vars.n; i++) s[i] = L->vars.p[i].moved;
  return s;
}

void set_moved(Lower *L, const u8 *st) {
  for (u32 i = 0; i < L->vars.n; i++) L->vars.p[i].moved = st[i];
}

void branch_exit(Lower *L, Exits *x) {
  if (!L->reach) return;
  Exit e = {new_label(L), moved_now(L)};
  vec_push(&x->e, e);
  jmp(L, e.lab);
}

// All branches end here. A variable that one branch moved away is released in the others, so that
// after the join it is gone on every path.
void join(Lower *L, Exits *x) {
  u32 n = L->vars.n, k = x->e.n;
  if (!k) {
    free(x->e.p);
    return;
  }
  u8 *all = arena_alloc(&L->a, n + 1);
  memset(all, 0, n + 1);
  for (u32 i = 0; i < k; i++)
    for (u32 j = 0; j < n; j++) all[j] |= x->e.p[i].st[j];
  u32 done = new_label(L);
  for (u32 i = 0; i < k; i++) {
    if (!memcmp(all, x->e.p[i].st, n)) continue;
    label(L, x->e.p[i].lab);
    set_moved(L, x->e.p[i].st);
    for (u32 j = n; j-- > 0;) {
      Var v = L->vars.p[j];
      if (all[j] && !v.moved && v.mode == VM_OWN && !v.at.ty->pod) drop(L, v.at.ty, v.at.r);
      if (all[j] && !v.moved && v.mode == VM_MUT)
        fail_at(L->d, L->m, L->line, 1, "%.*s is moved away on one path but not on another", SV(v.name));
    }
    jmp(L, done);
  }
  Ins *last = L->code.n ? &L->code.p[L->code.n - 1] : NULL;
  if (last && last->op == IR_JMP)
    for (u32 i = 0; i < k; i++)
      if (last->a == x->e.p[i].lab && !memcmp(all, x->e.p[i].st, n)) {
        L->code.n--;
        L->reach = true;
        break;
      } // fall through
  for (u32 i = 0; i < k; i++)
    if (!memcmp(all, x->e.p[i].st, n)) label(L, x->e.p[i].lab);
  label(L, done);
  set_moved(L, all);
  free(x->e.p);
}

// ---------------------------------------------------------------- simple statements
void block(Lower *L, Node *n) {
  u32 nv = L->vars.n, nh = L->holds.n;
  stmts(L, n);
  scope_close(L, nv, nh);
}

Val own_var_regs(Lower *L, Val *v, u32 *r) { // registers a new variable can call its own
  Type *t = v->ty;
  bool theirs = v->cat == C_REG && v->var;
  u32 *q = regs(L, t->ncomp);
  for (u32 i = 0; i < t->ncomp; i++) {
    bool taken = theirs;
    for (u32 k = 0; k < i; k++) taken |= r[k] == r[i]; // a fresh copy has one register for length and capacity
    q[i] = r[i];
    if (taken) {
      q[i] = comp_reg(L, &t->comps[i]);
      mov(L, t->comps[i].ty, q[i], r[i]);
    }
  }
  Val at = vreg_val(t, q);
  at.var = true;
  return at;
}

// Bind a name to a value: numbers and other plain data are copied, owned temporaries are taken over,
// and anything that lives elsewhere is borrowed.
static void bind(Lower *L, Sym *name, Val v, Node *n, u32 tmps, bool force_own) {
  Type *t = v.ty;
  if (t->kind == TY_VOID) err(L, n, "this gives no value to store");
  bool once = name && L->asg[name->id] != L->epoch;
  if (t->pod) {
    if ((v.cat == C_INT || v.cat == C_FLT) && once) {
      declare(L, name, v, VM_OWN, n);
      return;
    }
    i64 lo = v.lo, hi = v.hi;
    if (v.cat == C_REG && v.var && once && v.root >= 0 && L->vars.p[v.root].once) { // two names, one constant value
      Val at = vreg_val(t, v.r);
      at.var = true;
      at.lo = lo;
      at.hi = hi;
      declare(L, name, at, VM_OWN, n);
      return;
    }
    Val at = own_var_regs(L, &v, to_regs(L, &v));
    u32 i = declare(L, name, at, VM_OWN, n);
    if (once) {
      L->vars.p[i].at.lo = lo;
      L->vars.p[i].at.hi = hi;
    }
    return;
  }
  if (v.own || v.cat == C_STR || force_own || (whole_var(L, &v) && L->vars.p[v.root].mode == VM_OWN)) {
    Val src = v;
    u32 *r = consume(L, &v, n);
    Val at = own_var_regs(L, &v, r);
    alias_escape(L, &src, &at);
    declare(L, name, at, VM_OWN, n);
    return;
  }
  bool moves = name && L->asg[name->id] == L->epoch;
  u32 *own = moves ? own_var_regs(L, &v, to_regs(L, &v)).r : NULL;
  if (v.tmp) { // borrowing from a temporary: let it live as long as the name
    if (moves)
      for (u32 i = tmps, at = L->vars.n; i < v.tmp; i++)
        if (L->tmps.p[i].live) v.root = (i32)at++;
    keep_tmps(L, tmps);
  }
  if (moves) {
    i32 root = v.root;
    v = vreg_val(t, own);
    v.root = root;
    v.cn = root >= 0 ? L->vars.p[root].at.ty->ncomp : 0;
    v.dc = AC_ANY;
  }
  hold(L, &v, name);
  v.var = true;
  u32 i = declare(L, name, v, VM_BORROW, n);
  L->vars.p[i].moves = moves;
}

static void let_stmt(Lower *L, Node *n) {
  u32 tmps = L->tmps.n;
  Type *t = n->b ? ty_resolve(&L->tc, n->b) : NULL;
  if (t) ty_need(t);
  Val v = t ? ex_to(L, n->a, t) : settle(L, ex(L, n->a, NULL), n->a);
  if (n->op == 1) { // name := optional else leave
    if (v.ty->kind != TY_OPT) err(L, n->a, "'else' needs an optional value, but this is %s", ty_name(v.ty));
    u32 some = new_label(L), none = new_label(L);
    if (v.cat == C_MEM && v.ty->pod) v = snapshot(L, v);
    jnz(L, is_some(L, &v), some, F_LIKELY);
    label(L, none);
    u8 *st = moved_now(L);
    u32 nt = L->tmps.n;
    Tmp *saved = arena_alloc(&L->a, (nt + 1) * sizeof(Tmp));
    memcpy(saved, L->tmps.p, nt * sizeof(Tmp));
    if (v.own && v.tmp) L->tmps.p[v.tmp - 1].live = false; // it is none
    u32 nv = L->vars.n, nh = L->holds.n;
    stmts(L, n->c);
    scope_close(L, nv, nh);
    if (L->reach) err(L, n->c, "the part after 'else' must leave: ret, break, continue, panic or exit");
    memcpy(L->tmps.p, saved, nt * sizeof(Tmp));
    L->tmps.n = nt;
    set_moved(L, st);
    label(L, some);
    Val p = payload(L, &v);
    p.own = v.own;
    p.tmp = v.tmp;
    if (p.own && p.tmp) {
      L->tmps.p[p.tmp - 1].ty = p.ty;
      L->tmps.p[p.tmp - 1].r = to_regs(L, &p);
    }
    bind(L, n->sym, p, n, tmps, false);
  } else {
    bind(L, n->sym, v, n, tmps, t != NULL && !t->pod && v.cat != C_MEM && v.root < 0);
  }
  flush_tmps(L, tmps);
}

static void assign(Lower *L, Node *lhs, Val v, Node *vn) { // v is owned by nobody else and has the right type
  if (lhs->k == N_ID) {
    Var *w = find_var(L, lhs->sym);
    if (w && v.root == w - L->vars.p && whole_var(L, &v)) return; // x = x
    if (w && w->moves) { // a borrowing name goes on to another part of the same value
      if (v.cat != C_STR && vn->k != N_NONE && (v.own || v.root != w->at.root)) {
        Sym *from = w->at.root >= 0 ? L->vars.p[w->at.root].name : NULL;
        if (from == lhs->sym || !from)
          err(L, vn, "%.*s only borrows, so it can only be set to another part of what it borrowed from", SV(lhs->sym));
        err(L, vn, "%.*s only borrows, so it can only be set to another part of %.*s", SV(lhs->sym), SV(from));
      }
      u32 *r = to_regs(L, &v);
      move_parts(L, v.ty, w->at.r, r);
      return;
    }
    if (w && w->moved && w->mode != VM_BORROW) { // a moved variable gets a new value
      Type *t = w->at.ty;
      Val src = v;
      u32 *r = consume(L, &v, vn);
      w = find_var(L, lhs->sym);
      Val at = w->at;
      if (t->pod || v.cat != C_REG) L->noretarget = v.cat == C_REG && v.var;
      store(L, &at, r);
      L->noretarget = false;
      alias_escape(L, &src, &at);
      find_var(L, lhs->sym)->moved = false;
      return;
    }
  }
  Val p;
  if (lhs->k == N_IDX) {            // map[k] = v inserts
    Type *in = lhs_type(L, lhs->a); // looked up first: the target may call functions, and those run once
    while (in && in->kind == TY_BOX) in = in->elem;
    if (in && in->kind == TY_MAP) {
      Val m = place(L, lhs->a, true);
      while (m.ty->kind == TY_BOX) m = unbox(L, &m);
      Val src = v;
      u32 *r = consume(L, &v, vn);
      Val key = ex_to(L, key_node(lhs->b), m.ty->key);
      u32 is_new;
      p = map_slot(L, &m, &key, &is_new, lhs->b);
      if (!p.ty->pod) {
        u32 fresh = new_label(L);
        jnz(L, is_new, fresh, 0);
        drop_place(L, &p);
        label(L, fresh);
      }
      store(L, &p, r);
      alias_escape(L, &src, &m);
      return;
    }
  }
  p = place(L, lhs, true);
  if (p.cat != C_REG && p.cat != C_MEM) err(L, lhs, "this cannot be assigned to");
  Val src = v;
  bool isvar = v.cat == C_REG && v.var;
  u32 *r = consume(L, &v, vn);
  if (!p.ty->pod) drop_place(L, &p);
  L->noretarget = isvar;
  store(L, &p, r);
  L->noretarget = false;
  alias_escape(L, &src, &p);
}

Type *lhs_type(Lower *L, Node *lhs) {
  if (lhs->k == N_ID) {
    Var *w = find_var(L, lhs->sym);
    if (!w) {
      Decl *d = find_decl(lhs->sym, L->m);
      if (d && d->kind == D_CONST) return const_ready(L, d, lhs)->cty;
      err(L, lhs, "%.*s is not defined; create it with %.*s := ...", SV(lhs->sym), SV(lhs->sym));
    }
    return w->at.ty;
  }
  if (lhs->k == N_FIELD || lhs->k == N_IDX) {
    Type *b = lhs_type(L, lhs->a);
    if (!b) return NULL;
    while (b->kind == TY_BOX && !(lhs->k == N_FIELD && lhs->sym == S.it)) b = b->elem;
    if (lhs->k == N_IDX) return b->kind == TY_LIST || b->kind == TY_MAP ? b->elem : g_prim[P_U8];
    if (b->kind == TY_BOX) return b->elem;
    ty_need(b);
    if (b->kind == TY_TUPLE && lhs->op) return lhs->i < b->nfields ? b->fields[lhs->i].ty : ty_void;
    if (b->kind == TY_REC && !lhs->op)
      for (u32 i = 0; i < b->nfields; i++)
        if (b->fields[i].name == lhs->sym) return b->fields[i].ty;
  }
  return NULL;
}

static void set_stmt(Lower *L, Node *n) {
  u32 tmps = L->tmps.n;
  if (n->op) { // place op= value
    Type *t = lhs_type(L, n->a);
    if (t && t->kind == TY_STR && n->op == TK_ADD) { // text += value
      Val d = place(L, n->a, true);
      if (d.cat == C_MEM) {
        Val m = d;
        d = vreg_val(d.ty, to_regs(L, &d));
        d.root = m.root;
        d.c0 = m.c0;
        d.cn = m.cn;
        u32 nh = L->holds.n;
        hold(L, &d, NULL);
        str_append(L, &d, n->b);
        L->holds.n = nh;
        store(L, &m, d.r);
      } else {
        u32 nh = L->holds.n;
        hold(L, &d, NULL);
        str_append(L, &d, n->b);
        L->holds.n = nh;
      }
      flush_tmps(L, tmps);
      return;
    }
    // The right side is a value of its own: t += a * b rounds twice, unlike t = t + a * b. That is
    // faster for sums, because each addition only waits for the one before it.
    Val v =
        ex(L, n->b, t && (t->kind == TY_INT || t->kind == TY_FLOAT) && n->op != TK_SHL && n->op != TK_SHR ? t : NULL);
    if (v.cat == C_MEM || (v.cat == C_REG && v.var && (n->a->fl & NF_MUTS))) v = snapshot(L, v);
    Val p = place(L, n->a, true);
    if (p.cat != C_REG && p.cat != C_MEM) err(L, n->a, "this cannot be assigned to");
    Val cur = p;
    if (cur.cat == C_MEM) {
      cur = vreg_val(p.ty, to_regs(L, &p));
    }
    Val r = arith(L, n, n->op, cur, v);
    r = coerce(L, r, p.ty, n);
    u32 *q = to_regs(L, &r);
    store(L, &p, q);
    flush_tmps(L, tmps);
    return;
  }
  Type *t = lhs_type(L, n->a);
  if (!t) {
    Val p = place(L, n->a, false);
    t = p.ty;
  }
  Val v = ex_to(L, n->b, t);
  if ((n->a->fl & NF_MUTS) || n->a->k != N_ID)
    if (v.ty->pod && v.cat != C_INT && v.cat != C_FLT) v = snapshot(L, v);
  assign(L, n->a, v, n->b);
  flush_tmps(L, tmps);
}

static void tuple_let(Lower *L, Node *n) { // a, b := ...
  u32 tmps = L->tmps.n;
  Val v[32];
  u32 k = 0;
  if (n->n > 32) err(L, n, "too many names");
  Type *want = n->c ? ty_resolve(&L->tc, n->c) : NULL;
  if (want) ty_need(want);
  if (n->a->k == N_TUPLE) {
    if (n->a->n != n->n) err(L, n, "%u names, but %u values", n->n, n->a->n);
    for (Node *x = n->a->a; x; x = x->next, k++) {
      v[k] = want ? ex_to(L, x, want) : settle(L, ex(L, x, NULL), x);
      if (v[k].ty->pod)
        v[k] = snapshot(L, v[k]);
      else if (!v[k].own && v[k].cat != C_STR) {
        Val src = v[k];
        u32 *r = consume(L, &v[k], x);
        v[k] = own_var_regs(L, &v[k], r);
        alias_escape(L, &src, &v[k]); // the new registers lead to the same list
        add_tmp(L, &v[k]);
      }
    }
  } else {
    Type *parts[32], *all = NULL;
    for (u32 i = 0; i < n->n; i++) parts[i] = want;
    if (want) ty_need(all = ty_tuple(parts, n->n));
    Val t = all ? ex_to(L, n->a, all) : settle(L, ex(L, n->a, NULL), n->a);
    if (t.ty->kind != TY_TUPLE || t.ty->nfields != n->n)
      err(L, n->a, "%u names need %u values, but this is %s", n->n, n->n, ty_name(t.ty));
    if (!t.ty->pod && !t.own && !whole_var(L, &t))
      err(L, n->a, "copy the tuple first: it stays where it is, and %s has one owner", ty_name(t.ty));
    Val src = t;
    u32 *r = consume(L, &t, n->a);
    Val whole = own_var_regs(L, &t, r);
    alias_escape(L, &src, &whole); // the new registers lead to the same lists
    for (; k < n->n; k++) {
      v[k] = load_comp_range(L, &whole, t.ty->fields[k].comp, 0, t.ty->fields[k].ty);
      v[k].var = false;
      v[k].root = -1;
      if (!v[k].ty->pod) add_tmp(L, &v[k]);
    }
  }
  k = 0;
  for (Node *x = n->b; x; x = x->next, k++) bind(L, x->sym, v[k], x, tmps, true);
  flush_tmps(L, tmps);
}

// A parallel assignment evaluates the indices of its targets before it changes anything.
static Node *fix_indices(Lower *L, Node *x) {
  if (x->k != N_FIELD && x->k != N_IDX) return x;
  Node *q = arena_alloc(&L->a, sizeof *q);
  *q = *x;
  q->a = fix_indices(L, x->a);
  if (x->k == N_FIELD || x->b->k == N_INT) return q;
  Val *v = arena_alloc(&L->a, sizeof *v);
  *v = ex(L, x->b, NULL);
  if (v->ty && v->ty->pod)
    *v = snapshot(L, *v);
  else
    hold(L, v, NULL);
  q->b = arena_alloc(&L->a, sizeof *q);
  *q->b = (Node){.k = N_FMT, .op = 77, .line = x->line, .col = x->col, .d = (Node *)v};
  return q;
}

static bool calls_something(Node *n) {
  switch (n->k) {
  case N_ID:
  case N_INT: return false;
  case N_FIELD: return calls_something(n->a);
  case N_IDX:
  case N_BIN: return calls_something(n->a) || calls_something(n->b);
  }
  return true; // perhaps
}

static void tuple_set(Lower *L, Node *n) { // a, b = b, a
  u32 tmps = L->tmps.n;
  Node *l = n->a->a, *targets[32];
  Val v[32];
  u32 k = 0;
  for (Node *x = l; x && k < 32; x = x->next) targets[k++] = x;
  if (n->b->k != N_TUPLE) {
    Val t = settle(L, ex(L, n->b, NULL), n->b);
    if (t.ty->kind != TY_TUPLE || t.ty->nfields != k)
      err(L, n->b, "%u targets need %u values, but this is %s", k, k, ty_name(t.ty));
    if (!t.ty->pod && !t.own && !whole_var(L, &t))
      err(L, n->b, "copy the tuple first: it stays where it is, and %s has one owner", ty_name(t.ty));
    Val src = t;
    u32 *r = consume(L, &t, n->b);
    Val whole = own_var_regs(L, &t, r);
    alias_escape(L, &src, &whole); // the new registers lead to the same lists
    for (u32 i = 0; i < k; i++) {
      v[i] = load_comp_range(L, &whole, t.ty->fields[i].comp, 0, t.ty->fields[i].ty);
      v[i].var = false;
      v[i].root = -1;
      if (!v[i].ty->pod) add_tmp(L, &v[i]);
    }
  } else {
    if (n->b->n != k) err(L, n, "%u targets, but %u values", k, n->b->n);
    u32 i = 0;
    for (Node *x = n->b->a; x; x = x->next, i++) {
      Type *t = lhs_type(L, targets[i]);
      v[i] = t ? ex_to(L, x, t) : settle(L, ex(L, x, NULL), x);
      if (v[i].ty->pod) {
        v[i] = snapshot(L, v[i]);
        continue;
      }
      if (v[i].own || v[i].cat == C_STR) continue;
      if (x->k != N_ID)
        err(L, x, "a %s moves only from a whole variable; use swap(a!, b!) for elements", ty_name(v[i].ty));
      Val src = v[i];
      u32 *r = consume(L, &v[i], x);
      v[i] = own_var_regs(L, &v[i], r);
      alias_escape(L, &src, &v[i]); // the new registers lead to the same list: what `a` was is `b` from here on
      add_tmp(L, &v[i]);
    }
  }
  u32 nh = L->holds.n;
  bool call = false; // it may change what the first target's index is made of
  for (u32 i = 1; i < k; i++) call |= calls_something(targets[i]);
  for (u32 i = !call; i < k; i++) targets[i] = fix_indices(L, targets[i]);
  for (u32 i = 0; i < k; i++) {
    L->noretarget = true;
    assign(L, targets[i], v[i], n);
    L->noretarget = false;
  }
  L->holds.n = nh;
  flush_tmps(L, tmps);
}

// ---------------------------------------------------------------- returning
static void emit_return(Lower *L, Val *v, Node *n) {
  u32 *out = NULL, k = 0;
  if (v) {
    bool lit = v->cat != C_REG || !v->var;
    u32 *r = consume(L, v, n);
    out = r;
    k = v->ty->ncomp;
    if (!lit && L->vars.n) { // releasing other variables cannot touch these registers, so no copy is needed
      out = r;
    }
  }
  flush_tmps(L, 0);
  drop_down_to(L, 0);
  u32 at = L->extra.n;
  for (u32 i = 0; i < k; i++) vec_push(&L->extra, out[i]);
  for (u32 p = 0; p < L->nmutp; p++) {
    Var *w = &L->vars.p[L->mutp[p]];
    if (w->moved)
      fail_at(L->d, L->m, n ? n->line : L->line, n ? n->col : 1,
              "%.*s was moved away, but the caller still needs it: give it a value first", SV(w->name));
    for (u32 i = 0; i < w->at.ty->ncomp; i++, k++) vec_push(&L->extra, w->at.r[i]);
  }
  emit(L, IR_RET, 0, 0, 0, at, k);
  L->reach = false;
}

static void ret_stmt(Lower *L, Node *n) {
  if (!n->a) {
    if (L->ret->kind != TY_VOID) err(L, n, "ret needs a value: this function gives back %s", ty_name(L->ret));
    emit_return(L, NULL, n);
    return;
  }
  if (L->ret->kind == TY_VOID) {
    if (n->op == 1) { // fun f() = call()
      Val v = ex(L, n->a, NULL);
      if (v.ty && v.ty->kind == TY_VOID) {
        emit_return(L, NULL, n);
        return;
      }
    }
    err(L, n->a, "this function gives back nothing; write its result type after the parameters");
  }
  if (n->a->k == N_IFX && !L->ret->pod) { // each side may give away a variable of its own
    Node side = *n;
    u32 yes = new_label(L), no = new_label(L);
    cond(L, n->a->a, yes, no, yes);
    u32 tmps = L->tmps.n;
    u8 *st = moved_now(L);
    for (int i = 0; i < 2; i++) {
      label(L, i ? no : yes);
      set_moved(L, st);
      side.a = i ? n->a->c : n->a->b;
      ret_stmt(L, &side);
      L->tmps.n = tmps;
    }
    return;
  }
  Val v = ex_to(L, n->a, L->ret);
  emit_return(L, &v, n->a);
}

// ---------------------------------------------------------------- if and pick
// if v := optional: returns after the test, with control in the "some" branch and v bound.
// Gives what is moved away where the test ends: on the way to lnone this is all that has happened.
static u8 *bind_optional(Lower *L, Node *b, u32 lnone) {
  u32 tmps = L->tmps.n;
  bool bang = b->fl & NF_BANG;
  Val v = bang ? optional_place(L, b->a) : settle(L, ex(L, b->a, NULL), b->a);
  if (v.ty->kind != TY_OPT)
    err(L, b->a, "%.*s := ... tests an optional value, but this is %s", SV(b->sym), ty_name(v.ty));
  if (!bang && v.ty->pod && v.cat != C_MAYBE) v = snapshot(L, v);
  u8 *st = moved_now(L);
  bool others = false; // temporaries that must go on the way to the none side too
  for (u32 i = tmps; i < L->tmps.n; i++) others |= L->tmps.p[i].live && !(v.own && i + 1 == v.tmp);
  if (others) {
    u32 some = new_label(L);
    jnz(L, is_some(L, &v), some, 0);
    drop_live_tmps(L, tmps, v.own ? v.tmp : 0);
    jmp(L, lnone);
    label(L, some);
  } else {
    jz(L, is_some(L, &v), lnone, 0);
  }
  Val p = payload(L, &v);
  p.own = v.own;
  p.tmp = v.tmp;
  if (p.own && p.tmp) {
    L->tmps.p[p.tmp - 1].ty = p.ty;
    L->tmps.p[p.tmp - 1].r = to_regs(L, &p);
  }
  if (bang) {
    if (v.root < 0) err(L, b->a, "%.*s! needs a variable to change", SV(b->sym));
    hold(L, &p, b->sym);
    p.var = true;
    declare(L, b->sym, p, VM_ALIAS, b);
    if (L->tmps.n > tmps) keep_tmps(L, tmps);
    return st;
  }
  bind(L, b->sym, p, b, tmps, false);
  if (L->tmps.n > tmps) keep_tmps(L, tmps);
  return st;
}

static void if_stmt(Lower *L, Node *n) {
  Exits x = {0};
  for (;;) {
    u32 other = new_label(L);
    u8 *before;
    if (n->a->k == N_BIND) {
      u32 nv = L->vars.n, nh = L->holds.n;
      before = bind_optional(L, n->a, other);
      stmts(L, n->b);
      scope_close(L, nv, nh);
    } else {
      u32 yes = new_label(L), tmps = L->tmps.n;
      cond(L, n->a, yes, other, yes);
      flush_tmps(L, tmps);
      before = moved_now(L);
      label(L, yes);
      block(L, n->b);
    }
    branch_exit(L, &x);
    set_moved(L, before);
    label(L, other);
    if (!n->c && n->op != 1) break;
    if (n->op == 1) {
      block(L, n->c);
      break;
    }
    n = n->c; // elif
    L->line = n->line;
  }
  branch_exit(L, &x);
  join(L, &x);
}

static Variant *find_variant(Type *t, Sym *s) {
  for (u32 i = 0; i < t->nvariants; i++)
    if (t->variants[i].name == s) return &t->variants[i];
  return NULL;
}

static void bind_payload(Lower *L, Val *u, Variant *w, Node *pat) {
  if (pat->n != w->nfields)
    err(L, pat, "%.*s holds %u value%s, but %u name%s given", SV(w->name), w->nfields, w->nfields == 1 ? "" : "s",
        pat->n, pat->n == 1 ? " is" : "s are");
  u32 i = 0, nv = L->vars.n;
  for (Node *b = pat->a; b; b = b->next, i++) {
    if (b->sym == S.under) continue;
    Val f = variant_field(L, u, w, i);
    if (b->fl & NF_BANG) {
      if (u->cat == C_REG ? !u->var : u->root < 0) err(L, b, "%.*s! needs a variable to change", SV(b->sym));
      hold(L, &f, b->sym);
      u32 *home = NULL;
      if (f.cat == C_REG && !f.var) { // the slots have other register types
        home = regs(L, f.ty->ncomp);
        for (u32 c = 0; c < f.ty->ncomp; c++) home[c] = u->r[w->slot[w->fields[i].comp + c]];
      }
      f.var = true;
      u32 k = declare(L, b->sym, f, VM_ALIAS, b);
      L->vars.p[k].home = home;
      L->homes |= home != NULL;
    } else {
      if (f.ty->pod) f = snapshot(L, f);
      f.own = false;
      f.tmp = 0;
      bind(L, b->sym, f, b, L->tmps.n, false);
    }
  }
  for (; nv < L->vars.n; nv++) L->vars.p[nv].at.hfrom = L->holds.n; // the parts of a payload do not overlap
}

// Shared by the statement and the expression form. For the expression form, dst receives the value.
void pick(Lower *L, Node *n, Type *want, Val *dst) {
  u32 nv0 = L->vars.n, nh0 = L->holds.n, tmps = L->tmps.n;
  bool bang = false;
  for (Node *a = n->b; a; a = a->next)
    for (Node *p = a->a; p; p = p->next) {
      if (p->fl & NF_BANG) bang = true;
      for (Node *b = p->op == 3 ? p->a : NULL; b; b = b->next)
        if (b->fl & NF_BANG) bang = true;
    }
  Val v = bang ? optional_place(L, n->a) : settle(L, ex(L, n->a, NULL), n->a);
  while (v.ty->kind == TY_BOX) { // look inside boxes
    u32 p = to_reg(L, &v);
    u8 dc = alias_class(L, &v, false);
    Val in = {.ty = v.ty->elem,
              .cat = C_MEM,
              .addr = p,
              .root = v.root,
              .c0 = v.c0,
              .cn = v.cn,
              .tmp = v.tmp,
              .ac = dc,
              .dc = dc,
              .hfrom = v.hfrom};
    if (v.cat != C_MEM) in.dc = alias_class(L, &v, true);
    type_range(in.ty, &in.lo, &in.hi);
    ty_need(in.ty);
    v = in;
  }
  ty_need(v.ty);
  if (L->tmps.n > tmps) keep_tmps(L, tmps);
  v.own = false;
  if (v.ty->pod && !bang)
    v = snapshot(L, v);
  else
    hold(L, &v, S.under);
  int kind = v.ty->kind;
  if (kind != TY_KIND && kind != TY_INT && kind != TY_BOOL && kind != TY_STR && kind != TY_OPT && kind != TY_FLOAT)
    err(L, n->a, "pick works on kinds, numbers, bools, strings and optionals, not on %s", ty_name(v.ty));
  Exits x = {0};
  u8 *before = moved_now(L);
  u8 *seen = arena_alloc(&L->a, v.ty->nvariants + 2);
  memset(seen, 0, v.ty->nvariants + 2);
  bool rest = false;
  u32 *arm_lab = regs(L, n->n + 1), k = 0;
  u32 *table = NULL, tag = 0, ldef = new_label(L);
  if (kind == TY_KIND) {
    ty_need(v.ty);
    table = regs(L, v.ty->nvariants);
    for (u32 i = 0; i < v.ty->nvariants; i++) table[i] = UINT32_MAX;
    tag = union_tag(L, &v);
    bool guards = false;
    for (Node *a = n->b; a; a = a->next) guards |= a->c != NULL;
    if (!guards) { // one jump through a table (or a compare chain) for the whole pick
      for (Node *a = n->b; a; a = a->next, k++) {
        arm_lab[k] = new_label(L);
        for (Node *p = a->a; p; p = p->next) {
          if (p->op == 0) {
            if (rest) err(L, p, "this case can never be reached");
            rest = true;
            for (u32 i = 0; i < v.ty->nvariants; i++)
              if (table[i] == UINT32_MAX) table[i] = arm_lab[k];
            continue;
          }
          Variant *w = p->op == 2 || p->op == 3 ? find_variant(v.ty, p->sym) : NULL;
          if (!w) err(L, p, "%s has no case like this", ty_name(v.ty));
          if (rest || seen[w->tag]) err(L, p, "this case is already covered");
          seen[w->tag] = 1;
          table[w->tag] = arm_lab[k];
        }
      }
      for (u32 i = 0; i < v.ty->nvariants; i++)
        if (table[i] == UINT32_MAX)
          err(L, n, "pick does not cover %.*s; add it, or a _ case", SV(v.ty->variants[i].name));
      u32 distinct = v.ty->nvariants;
      if (distinct == 1)
        jmp(L, table[0]);
      else if (distinct <= 3) {
        for (u32 i = 0; i + 1 < distinct; i++) jcci(L, CC_EQ, L->vty.p[tag], tag, (i32)i, table[i], 0);
        jmp(L, table[distinct - 1]);
      } else {
        u32 at = L->extra.n;
        for (u32 i = 0; i < distinct; i++) {
          vec_push(&L->extra, table[i]);
          refer(L, table[i]);
        }
        emit(L, IR_SWITCH, L->vty.p[tag], 0, tag, at, distinct);
        L->reach = false;
      }
    } else {
      table = NULL;
    }
  }
  k = 0;
  for (Node *a = n->b; a; a = a->next, k++) {
    L->line = a->line;
    u32 nv = L->vars.n, nh = L->holds.n, next = new_label(L);
    set_moved(L, before);
    if (table) {
      label(L, arm_lab[k]);
    } else {
      u32 yes = new_label(L);
      if (rest) err(L, a, "this case can never be reached");
      for (Node *p = a->a; p; p = p->next) {
        u32 t0 = L->tmps.n;
        Decl *d = p->op == 2 && kind != TY_KIND && kind != TY_OPT ? named(L, p->b) : NULL;
        bool constant = d && d->kind == D_CONST;
        switch (constant ? 4 : p->op) {
        case 0:
          jmp(L, yes);
          if (!a->c) rest = true;
          break;
        case 1:
          if (kind != TY_OPT) err(L, p, "%s is never none", ty_name(v.ty));
          jz(L, is_some(L, &v), yes, 0);
          seen[0] |= !a->c;
          break;
        case 2:
        case 3:
          if (kind == TY_OPT && p->op == 2) {
            jnz(L, is_some(L, &v), yes, 0);
            seen[1] |= !a->c;
            break;
          }
          if (kind != TY_KIND) err(L, p, "%.*s is not a value to compare with; use _ for everything else", SV(p->sym));
          {
            Variant *w = find_variant(v.ty, p->sym);
            if (!w) err(L, p, "%s has no case %.*s", ty_name(v.ty), SV(p->sym));
            jcci(L, CC_EQ, L->vty.p[tag], tag, (i32)w->tag, yes, 0);
            seen[w->tag] |= !a->c;
          }
          break;
        case 4: {
          Val c = ex_to(L, constant ? p->b : p->a, v.ty);
          Val cp = v;
          if (kind == TY_BOOL && c.cat == C_INT) seen[c.i] |= !a->c;
          if (cp.cat == C_INT && c.cat == C_INT) {
            if (cp.i == c.i) jmp(L, yes);
          } // known now
          else if (kind == TY_STR || kind == TY_OPT)
            jnz(L, equal(L, v.ty, to_regs(L, &cp), to_regs(L, &c)), yes, 0);
          else
            jcc(L, CC_EQ, v.ty->ir, to_reg(L, &cp), to_reg(L, &c), yes, 0);
          break;
        }
        case 5: {
          if (kind != TY_INT && kind != TY_FLOAT) err(L, p, "ranges only match numbers");
          Val lo = ex_to(L, p->a, v.ty), hi = ex_to(L, p->b, v.ty), cp = v;
          u32 no = new_label(L), r = to_reg(L, &cp);
          jcc(L, CC_LT, v.ty->ir, r, to_reg(L, &lo), no, 0);
          jcc(L, p->fl & NF_INCL ? CC_LE : CC_LT, v.ty->ir, r, to_reg(L, &hi), yes, 0);
          label(L, no);
          break;
        }
        }
        flush_tmps(L, t0);
      }
      jmp(L, next);
      label(L, yes);
    }
    // Bind the payload.
    Node *p = a->a;
    if (p->next) {
      for (Node *q = p; q; q = q->next)
        if (q->op == 3 && q->n) err(L, q, "a case with several patterns cannot take values out");
    } else if (p->op == 3) {
      bind_payload(L, &v, find_variant(v.ty, p->sym), p);
    } else if (p->op == 2 && kind == TY_OPT) {
      Val in = payload(L, &v);
      if (p->fl & NF_BANG) {
        hold(L, &in, p->sym);
        in.var = true;
        declare(L, p->sym, in, VM_ALIAS, p);
      } else {
        if (in.ty->pod) in = snapshot(L, in);
        in.own = false;
        in.tmp = 0;
        bind(L, p->sym, in, p, L->tmps.n, false);
      }
    }
    if (a->c) {
      u32 yes = new_label(L);
      cond(L, a->c, yes, next, yes);
      label(L, yes);
    }
    if (dst) {
      u32 t0 = L->tmps.n;
      Val r = want ? ex_to(L, a->b, want) : settle(L, ex(L, a->b, dst->ty), a->b);
      if (!dst->ty) {
        want = r.ty;
        *dst = vreg_val(want, regs(L, want->ncomp));
        for (u32 i = 0; i < want->ncomp; i++) dst->r[i] = comp_reg(L, &want->comps[i]);
      }
      if (r.ty != dst->ty) err(L, a->b, "every case must give %s, but this is %s", ty_name(dst->ty), ty_name(r.ty));
      bool isvar = r.cat == C_REG && r.var;
      bool other = !r.ty->pod && !r.own && r.cat != C_STR && r.root >= 0; // it belongs to something else
      u32 *q = other && !(whole_var(L, &r) && L->vars.p[r.root].mode == VM_OWN) ? copy_regs(L, r.ty, to_regs(L, &r))
                                                                                : consume(L, &r, a->b);
      L->noretarget = isvar;
      store(L, dst, q);
      L->noretarget = false;
      flush_tmps(L, t0);
    } else {
      stmts(L, a->b);
    }
    scope_close(L, nv, nh);
    branch_exit(L, &x);
    label(L, next);
  }
  if (!table && L->reach) {
    bool full = rest;
    if (kind == TY_KIND) {
      full = true;
      for (u32 i = 0; i < v.ty->nvariants; i++)
        if (!seen[i] && !rest) err(L, n, "pick does not cover %.*s; add it, or a _ case", SV(v.ty->variants[i].name));
    }
    if ((kind == TY_BOOL || kind == TY_OPT) && seen[0] && seen[1]) full = true;
    if (!full) {
      if (dst || kind == TY_BOOL || kind == TY_OPT) err(L, n, "pick does not cover every value; add a _ case");
      set_moved(L, before);
      branch_exit(L, &x); // a statement may match nothing
    } else {
      emit(L, IR_TRAP, 0, 0, 0, 0, TRAP_UNREACHABLE);
      L->reach = false;
    }
  }
  label(L, ldef);
  // `before` covers the hidden variables of this pick too, so join first and close the scope after.
  join(L, &x);
  scope_close(L, nv0, nh0);
}

// ---------------------------------------------------------------- loops
static void loop_back(Lower *L, Loop *lp, Node *n) { // the state must be what the next iteration expects
  for (u32 i = 0; i < lp->nvars; i++) {
    Var *v = &L->vars.p[i];
    if (v->moved && !lp->st[i])
      fail_at(L->d, L->m, v->line, 1, "%.*s is moved away inside a loop, so the next round could not use it",
              v->name ? (int)v->name->len : 10, v->name ? v->name->s : "this value");
    if (!v->moved && lp->st[i] && v->mode == VM_OWN && !v->at.ty->pod) {
      drop(L, v->at.ty, v->at.r);
      L->vars.p[i].moved = true;
    }
  }
  (void)n;
}

static void leave_loop(Lower *L, Node *n, bool brk) {
  Loop *lp = L->loop;
  if (!lp) err(L, n, "%s only works inside a loop", brk ? "break" : "continue");
  drop_live_tmps(L, 0, 0);
  drop_down_to(L, lp->nvars);
  if (brk) {
    u32 nv = L->vars.n;
    L->vars.n = lp->nvars;
    branch_exit(L, lp->out);
    L->vars.n = nv;
  } else {
    u8 *st = moved_now(L);
    loop_back(L, lp, n);
    jmp(L, lp->lcont);
    set_moved(L, st);
  }
}

static void loop_begin(Lower *L, Loop *lp, Exits *x, u32 lcont, bool cold) {
  *lp = (Loop){.up = L->loop, .nvars = L->vars.n, .lcont = lcont, .st = moved_now(L), .out = x};
  L->loop = lp;
  emit(L, IR_LOOP, 0, 0, cold, 0, 0);
}

static void loop_end(Lower *L, Loop *lp) {
  bool r = L->reach;
  L->reach = true; // keep LOOP and ENDLOOP paired even when the end is not reachable
  emit(L, IR_ENDLOOP, 0, 0, 0, 0, 0);
  L->reach = r;
  L->loop = lp->up;
}

static bool while_counted(Lower *L, Node *n);

static void while_stmt(Lower *L, Node *n) {
  if (!L->reach || while_counted(L, n)) return;
  Exits x = {0};
  Loop lp;
  u8 *st; // what is moved away when the loop ends
  u32 body = new_label(L), cont = new_label(L), out = new_label(L);
  if (n->a->k == N_BIND) {
    loop_begin(L, &lp, &x, cont, false);
    label(L, cont);
    L->labref.p[cont] = 1;
    u32 nv = L->vars.n, nh = L->holds.n;
    st = bind_optional(L, n->a, out);
    stmts(L, n->b);
    scope_close(L, nv, nh);
    if (L->reach) {
      loop_back(L, &lp, n);
      jmp(L, cont);
    }
    loop_end(L, &lp);
  } else if (n->a->k == N_BOOL && n->a->i) { // while true
    loop_begin(L, &lp, &x, cont, false);
    label(L, cont);
    L->labref.p[cont] = 1;
    block(L, n->b);
    if (L->reach) {
      loop_back(L, &lp, n);
      jmp(L, cont);
    }
    loop_end(L, &lp);
    join(L, &x);
    return;
  } else {
    loop_begin(L, &lp, &x, cont, false);
    jmp(L, cont);
    L->labref.p[body] = 1;
    label(L, body);
    block(L, n->b);
    if (L->reach) loop_back(L, &lp, n);
    label(L, cont);
    set_moved(L, lp.st);
    L->line = n->line;
    u32 tmps = L->tmps.n;
    cond(L, n->a, body, out, out);
    flush_tmps(L, tmps);
    loop_back(L, &lp, n);
    st = moved_now(L);
    loop_end(L, &lp);
  }
  set_moved(L, st);
  label(L, out);
  branch_exit(L, &x);
  join(L, &x);
}

// ---------------------------------------------------------------- loop analysis: check once, not per round
typedef struct {
  Sym *iv;
  Type *ivty;
  i64 ivlo, ivhi; // what is known about its range
  Sym *item;      // the variable of a loop over a list or text
  Type *itemty;
  bool nested, calls, next;
  u32 nodes;
  VEC(Node *) idx;  // xs[e] candidates
  VEC(Node *) acc;  // total += e candidates
  VEC(Node *) sum;  // a + b, a - b and a * b
  VEC(Sym *) spoil; // names that change in other ways too
} Scan;

static void taint(Lower *L, Scan *s, Node *x, bool whole) { // a loop changes the variable at the root of x
  bool through = false;
  while (x->k == N_FIELD || x->k == N_IDX || x->k == N_SLICE || x->k == N_MUT || x->k == N_CALL) {
    through |= x->k == N_IDX;
    x = x->a;
  }
  if (x->k == N_ID) vec_push(&s->spoil, x->sym);
  if (x->k == N_ID && (whole || !through)) L->mark[x->sym->id] = L->markno;
}

static void renamed(Lower *L, Scan *s, Sym *y) { // a new variable, or a plain assignment
  L->mark[y->id] = L->markno;
  vec_push(&s->spoil, y);
}

static void scan(Lower *L, Scan *s, Node *n) {
  for (; n; n = n->next) {
    s->nodes++;
    switch (n->k) {
    case N_CONTINUE: s->next = true; continue;
    case N_INT:
    case N_FLT:
    case N_STR:
    case N_BOOL:
    case N_NONE:
    case N_ID:
    case N_BREAK: continue;
    case N_IDX:
      vec_push(&s->idx, n);
      scan(L, s, n->a);
      scan(L, s, n->b);
      continue;
    case N_BIN:
      if (n->op == TK_ADD || n->op == TK_SUB || n->op == TK_MUL) vec_push(&s->sum, n);
      scan(L, s, n->a);
      scan(L, s, n->b);
      continue;
    case N_LET:
      renamed(L, s, n->sym);
      scan(L, s, n->a);
      scan(L, s, n->c);
      continue;
    case N_LETT:
      for (Node *x = n->b; x; x = x->next) renamed(L, s, x->sym);
      scan(L, s, n->a);
      continue;
    case N_SET:
      if (n->a->k == N_ID && (n->op == TK_ADD || n->op == TK_SUB)) vec_push(&s->acc, n);
      if (n->a->k == N_ID && (n->op == TK_ADD || n->op == TK_SUB))
        L->mark[n->a->sym->id] = L->markno;
      else if (n->a->k == N_ID)
        renamed(L, s, n->a->sym);
      else {
        taint(L, s, n->a, false);
        scan(L, s, n->a);
      }
      scan(L, s, n->b);
      continue;
    case N_SETT:
      for (Node *x = n->a->a; x; x = x->next) taint(L, s, x, false);
      scan(L, s, n->a);
      scan(L, s, n->b);
      continue;
    case N_MUT:
      taint(L, s, n->a, true);
      scan(L, s, n->a);
      continue;
    case N_CALL:
      s->calls = true;
      if (n->a->k == N_FIELD) {
        if (n->fl & NF_MUTS) taint(L, s, n->a->a, true);
        scan(L, s, n->a->a);
      }
      scan(L, s, n->b);
      continue;
    case N_BIND:
      renamed(L, s, n->sym);
      if (n->fl & NF_BANG) taint(L, s, n->a, true);
      scan(L, s, n->a);
      continue;
    case N_FOR:
      s->nested = true;
      renamed(L, s, n->sym);
      if (n->d) renamed(L, s, n->d->sym);
      if (n->fl & NF_BANG || (n->d && n->d->fl & NF_BANG)) taint(L, s, n->a, true);
      scan(L, s, n->a);
      scan(L, s, n->b);
      scan(L, s, n->c);
      continue;
    case N_WHILE:
      s->nested = true;
      scan(L, s, n->a);
      scan(L, s, n->b);
      continue;
    case N_PICK:
    case N_PICKX:
      scan(L, s, n->a);
      for (Node *a = n->b; a; a = a->next) {
        for (Node *p = a->a; p; p = p->next) {
          if (p->op == 2) renamed(L, s, p->sym);
          if (p->fl & NF_BANG) taint(L, s, n->a, true);
          if (p->op == 3)
            for (Node *b = p->a; b; b = b->next) {
              renamed(L, s, b->sym);
              if (b->fl & NF_BANG) taint(L, s, n->a, true);
            }
          if (p->op >= 4) {
            scan(L, s, p->a);
            scan(L, s, p->b);
          }
        }
        scan(L, s, a->b);
        scan(L, s, a->c);
      }
      continue;
    default:
      scan(L, s, n->a);
      scan(L, s, n->b);
      scan(L, s, n->c);
    }
  }
}

// Is e built only from the loop variable (at most linearly), constants and values the loop never
// changes? Then e and all its parts reach their extremes in the first and the last round.
static bool affine(Lower *L, Scan *s, Node *e, bool *dep, Type **ty) {
  switch (e->k) {
  case N_INT: return !(e->fl & NF_BIG);
  case N_ID: {
    if (e->sym == s->iv) {
      *dep = true;
      if (*ty && *ty != s->ivty) return false;
      *ty = s->ivty;
      return true;
    }
    if (L->mark[e->sym->id] == L->markno) return false;
    Var *v = find_var(L, e->sym);
    if (!v) {
      Decl *d = find_decl(e->sym, L->m);
      return d && d->kind == D_CONST && !d->bad && const_ready(L, d, e)->ccat == C_INT && d->cty->kind == TY_INT &&
             (!*ty || *ty == d->cty || true);
    }
    if (v->moved || v->at.ty->kind != TY_INT) return false;
    if (*ty && *ty != v->at.ty) return false;
    *ty = v->at.ty;
    return true;
  }
  case N_FIELD: {
    Node *r = e;
    while (r->k == N_FIELD) r = r->a;
    if (r->k != N_ID || L->mark[r->sym->id] == L->markno) return false;
    Var *v = find_var(L, r->sym);
    if (!v || v->moved || v->at.cat != C_REG) return false;
    Type *t = lhs_type(L, e->a);
    if (!t) return false;
    Type *f = NULL;
    if (e->sym == S.len && !e->op && (t->kind == TY_LIST || t->kind == TY_STR || t->kind == TY_MAP))
      f = g_prim[P_INT];
    else if (t->kind == TY_REC || t->kind == TY_TUPLE)
      f = lhs_type(L, e);
    if (!f || f->kind != TY_INT || (*ty && *ty != f)) return false;
    *ty = f;
    return true;
  }
  case N_BIN: {
    if (e->op != TK_ADD && e->op != TK_SUB && e->op != TK_MUL) return false;
    bool da = false, db = false;
    if (!affine(L, s, e->a, &da, ty) || !affine(L, s, e->b, &db, ty)) return false;
    if (e->op == TK_MUL && da && db) return false;
    *dep |= da | db;
    return true;
  }
  }
  return false;
}

// Do all parts of e fit into their type in every round, by what is known about the numbers in it?
static bool fits(Lower *L, Scan *s, Node *e, Type *t, i128 *lo, i128 *hi) {
  i64 tlo, thi;
  type_range(t, &tlo, &thi);
  i128 top = t->ir == T_U64 ? (i128)UINT64_MAX : thi;
  *lo = tlo, *hi = top;
  if (e->k == N_INT) {
    *lo = *hi = e->i;
    return true;
  }
  if (e->k == N_ID) {
    Var *v = e->sym == s->iv ? NULL : find_var(L, e->sym);
    if (e->sym != s->iv && !v) return true;
    *lo = v ? v->at.lo : s->ivlo, *hi = v ? v->at.hi : s->ivhi;
    if (t->ir == T_U64 && *hi == INT64_MAX) *hi = top; // not known
    return true;
  }
  if (e->k != N_BIN) return true;
  i128 al, ah, bl, bh;
  if (!fits(L, s, e->a, t, &al, &ah) || !fits(L, s, e->b, t, &bl, &bh)) return false;
  if (e->op == TK_ADD)
    *lo = al + bl, *hi = ah + bh;
  else if (e->op == TK_SUB)
    *lo = al - bh, *hi = ah - bl;
  else {
    // both sides lie in 65 bits, and only one of them holds more than a constant most of the time
    i128 c[4];
    if (mul_wide(al, bl, &c[0]) || mul_wide(al, bh, &c[1]) || mul_wide(ah, bl, &c[2]) || mul_wide(ah, bh, &c[3]))
      return false;
    *lo = *hi = c[0];
    for (int i = 1; i < 4; i++) {
      if (c[i] < *lo) *lo = c[i];
      if (c[i] > *hi) *hi = c[i];
    }
  }
  return *lo >= tlo && *hi <= top;
}

// Compute e with the loop variable at `iv`, collecting overflow in `flag` instead of trapping.
static u32 flag_eval(Lower *L, Scan *s, Node *e, u32 iv, u32 flag, Type *t) {
  switch (e->k) {
  case N_ID:
    if (e->sym == s->iv) return iv;
    break;
  case N_BIN: {
    int op = e->op == TK_ADD ? IR_ADDF : e->op == TK_SUB ? IR_SUBF : IR_MULF;
    Node *x = e->a, *y = e->b;
    if (x->k == N_INT && op != IR_SUBF) {
      x = e->b;
      y = e->a;
    }
    u32 a = flag_eval(L, s, x, iv, flag, t), d;
    if (y->k == N_INT && y->i == (i32)y->i) {
      d = vr(L, t->ir);
      emit(L, op, t->ir, d, a, (u32)(i32)y->i, flag)->fl = F_IMM;
    } else {
      u32 b = flag_eval(L, s, y, iv, flag, t);
      d = vr(L, t->ir);
      emit(L, op, t->ir, d, a, b, flag);
    }
    return d;
  }
  }
  Val v = ex_to(L, e, t);
  return to_reg(L, &v);
}

static void mark_safe(Node *e, bool on) {
  if (on)
    e->fl |= NF_SAFE;
  else
    e->fl &= (u16)~NF_SAFE;
  if (e->k == N_BIN) {
    mark_safe(e->a, on);
    mark_safe(e->b, on);
  }
}

static bool stable_list(Lower *L, Node *x) { // a list or string whose buffer the loop never replaces
  while (x->k == N_FIELD) x = x->a;
  if (x->k != N_ID || L->mark[x->sym->id] == L->markno) return false;
  Var *v = find_var(L, x->sym);
  return v && !v->moved && v->at.cat == C_REG;
}

// The largest |value| that the added amount can have; false if it is unknown or above 2^40.
#define MOST (1ll << 40)

static bool amount(Lower *L, Scan *s, Node *e, i64 *max, bool *neg) {
  if (e->k == N_INT && !(e->fl & NF_BIG) && e->i >= -MOST && e->i <= MOST) {
    *max = e->i < 0 ? -e->i : e->i;
    *neg = e->i < 0;
    return true;
  }
  if (e->k == N_ID && e->sym == s->iv && s->ivlo > -MOST && s->ivhi < MOST) { // the loop variable itself
    *neg = s->ivlo < 0;
    *max = -s->ivlo > s->ivhi ? -s->ivlo : s->ivhi;
    return true;
  }
  if (e->k == N_CALL && e->a->k == N_ID &&
      (e->a->sym->bi == BI_POPCOUNT || e->a->sym->bi == BI_CLZ || e->a->sym->bi == BI_CTZ) &&
      !find_decl(e->a->sym, L->m)) { // not a function of the program with that name
    *neg = false;
    *max = 64;
    return true;
  }
  if (e->k == N_CALL && e->a->k == N_ID && e->a->sym->prim && e->n == 1 && e->b->k != N_NAMED) { // int(narrow)
    Node *x = e->b, *root = x;
    Type *t = NULL;
    while (root->k == N_IDX || root->k == N_FIELD) root = root->a;
    bool item = root->k == N_ID && root->sym == s->item;
    if (root->k == N_ID && !item && L->mark[root->sym->id] == L->markno)
      return false; // perhaps another variable of that name
    if (item)
      t = x == root ? s->itemty : NULL;
    else if (x->k == N_IDX)
      t = lhs_type(L, x);
    else if (x->k == N_ID) {
      Var *v = find_var(L, x->sym);
      if (v && v->at.ty) t = v->at.ty;
    } else if (x->k == N_BIN && x->op >= TK_EQ && x->op <= TK_GE)
      t = g_prim[P_BOOL];
    if (!t || (t->kind != TY_INT && t->kind != TY_BOOL) || ty_size(t->ir) >= 8) return false;
    i64 lo, hi;
    type_range(t, &lo, &hi);
    *neg = lo < 0;
    *max = -lo > hi ? -lo : hi;
    return true;
  }
  if (e->k == N_BIN && (e->op == TK_AND || e->op == TK_REM) && e->b->k == N_INT && e->b->i > 0 && e->b->i <= MOST) {
    *max = e->b->i;
    *neg = e->op == TK_REM;
    return true;
  }
  if (e->k == N_IFX) {
    i64 a, b;
    bool na = false, nb = false;
    if (!amount(L, s, e->b, &a, &na) || !amount(L, s, e->c, &b, &nb)) return false;
    *max = a > b ? a : b;
    *neg = na | nb;
    return true;
  }
  return false;
}

bool same_expr(Node *a, Node *b) {
  if (a->k != b->k || a->op != b->op) return false;
  switch (a->k) {
  case N_ID: return a->sym == b->sym;
  case N_INT: return a->i == b->i;
  case N_FIELD: return a->sym == b->sym && same_expr(a->a, b->a);
  case N_BIN: return same_expr(a->a, b->a) && same_expr(a->b, b->b);
  }
  return false;
}

typedef struct {
  u32 i, lo, last, hi, step, rounds, jump, wide;
  bool one, rev, bottom_lt;
  Type *t;
} Range;

static void range_round(Lower *L, Range *g, Node *n, Ahead *early, i64 vlo, i64 vhi, Exits *x, bool cold,
                        void (*body)(Lower *, Node *, void *), void *arg) {
  Loop lp;
  u32 top = new_label(L), cont = new_label(L);
  int t = g->t->ir;
  if (early->body && ON(early)) early_start(L, early, g->rounds, g->lo, g->last, t);
  mov(L, t, g->i, g->rev ? g->last : g->lo);
  u32 left = g->rounds ? vr(L, T_I64) : 0;
  if (left) mov(L, T_I64, left, g->rounds);
  loop_begin(L, &lp, x, cont, cold);
  if (L->reach) L->labref.p[top] = 1;
  label(L, top);
  u32 nv = L->vars.n, nh = L->holds.n;
  if (n->sym) {
    Val at = scalar_val(L, g->t, g->i);
    at.var = true;
    at.lo = vlo;
    at.hi = vhi;
    u32 k = declare(L, n->sym, at, VM_ITER, n);
    L->vars.p[k].once = true;
  }
  if (early->n) look_ahead(L, early, g->i, g->rev ? g->lo : g->last, g->rev);
  if (early->nfar) look_far(L, early, g->i, g->jump, g->wide, g->rev);
  if (early->nstep) early_look(L, early);
  body(L, n, arg);
  scope_close(L, nv, nh);
  if (L->reach) loop_back(L, &lp, n);
  label(L, cont);
  L->line = n->line;
  if (g->bottom_lt) {
    emit(L, IR_ADD, t, g->i, g->i, 1, 0)->fl = F_SAFE | F_IMM;
    jcc(L, CC_LT, t, g->i, g->hi, top, F_LIKELY);
  } else if (left) { // counting rounds lets the optimiser see how often the loop runs
    emit(L, g->rev ? IR_SUBW : IR_ADDW, t, g->i, g->i, g->step, 0);
    emit(L, IR_SUB, T_I64, left, left, 1, 0)->fl = F_SAFE | F_IMM;
    jcci(L, CC_NE, T_I64, left, 0, top, F_LIKELY);
  } else {
    u32 old = vr(L, t);
    mov(L, t, old, g->i);
    emit(L, g->rev ? IR_SUBW : IR_ADDW, t, g->i, g->i, 1, 0)->fl = F_IMM;
    jcc(L, CC_NE, t, old, g->rev ? g->lo : g->last, top, F_LIKELY);
  }
  loop_end(L, &lp);
  set_moved(L, lp.st);
  branch_exit(L, x);
}

static void plain_body(Lower *L, Node *n, void *arg) {
  (void)arg;
  stmts(L, n->b);
}

typedef struct {
  Val list;
  Node *item;
  Sym *index;
  bool bang;
  u32 i;
} Each;

static void each_body(Lower *L, Node *n, void *arg);

// for i in a..b: xs[i] = ys[i], a few bytes in total. Eight bytes at a time through whole-number registers:
// wide vector loads would have to wait if smaller parts of ys were written a moment ago.
#define SMALL_COPY 64

static bool plain_copy(Lower *L, Node *n) {
  Node *q = n->b;
  if (!q || q->next || q->k != N_SET || q->op || q->a->k != N_IDX || q->b->k != N_IDX) return false;
  Node *x = q->a, *y = q->b;
  if (x->b->k != N_ID || x->b->sym != n->sym || y->b->k != N_ID || y->b->sym != n->sym) return false;
  Type *t = lhs_type(L, x->a), *u = lhs_type(L, y->a);
  return t && t == u && t->kind == TY_LIST && t->elem->pod;
}

static void copy_words(Lower *L, Node *n, u32 lo, u32 bytes) {
  Val x = ex(L, n->b->a->a, NULL), y = ex(L, n->b->b->a, NULL);
  u32 size = x.ty->elem->size, p = vr(L, T_PTR), q = vr(L, T_PTR);
  emit(L, IR_LEA, T_PTR, p, to_regs(L, &x)[0], lo, size);
  emit(L, IR_LEA, T_PTR, q, to_regs(L, &y)[0], lo, size);
  for (u32 at = 0, w; at < bytes; at += w) {
    w = bytes - at >= 8 ? 8 : bytes - at >= 4 ? 4 : bytes - at >= 2 ? 2 : 1;
    int t = w == 8 ? T_U64 : w == 4 ? T_U32 : w == 2 ? T_U16 : T_U8;
    u32 v = vr(L, t), k = vr(L, t);
    emit(L, IR_LD, t, v, q, 0, at);
    emit(L, IR_BITS, t, k, v, 0, 0)->x = (u8)t; // tells the back end not to join the pieces
    emit(L, IR_ST, t, 0, p, k, at);
  }
}

// Here a loop starts that runs `rounds` times, at least once. known: the same number if it is one already, or 0.
void fill_room(Lower *L, Fill *f, u32 rounds, i64 known) {
  if (!f || !L->reach) return;
  u32 a[2] = {rounds, vr(L, T_I64)};
  f->at = L->code.n;
  f->rounds = known;
  emit(L, IR_ICONST, T_I64, a[1], 0, 1, 0); // the size of an element: comprehension() puts it in
  call_ir(L, IR_RT, RT_items, a, 2, f->r, 1);
  mov(L, T_I64, f->r[2], rounds);
  f->ready = true;
}

static void for_range(Lower *L, Node *n, void (*body)(Lower *, Node *, void *), void *arg, Node *scan_extra,
                      Fill *fill) {
  Node *r = n->a;
  u32 tmps = L->tmps.n;
  Val a = ex(L, r->a, NULL), b;
  if (a.cat == C_REG && a.var) a = snapshot(L, a);
  b = ex(L, r->b, a.ty);
  if (!a.ty && b.ty) a = coerce(L, a, b.ty, r->a);
  if (!b.ty && a.ty) b = coerce(L, b, a.ty, r->b);
  a = settle(L, a, r->a);
  b = settle(L, b, r->b);
  if (a.ty != b.ty)
    err(L, r->b, "a range needs two numbers of one type, but got %s and %s", ty_name(a.ty), ty_name(b.ty));
  if (a.ty->kind != TY_INT) err(L, r->a, "a range runs over whole numbers, not %s", ty_name(a.ty));
  Range g = {.t = a.ty, .one = true, .rev = n->fl & NF_REV};
  int t = g.t->ir;
  Val st = {0};
  if (r->c) {
    st = ex_to(L, r->c, g.t);
    if (st.cat == C_INT) {
      if (st.i == 0 || (st.i < 0 && t != T_U64)) err(L, r->c, "the step must be positive; use rev to walk downwards");
      g.one = st.i == 1;
    } else
      g.one = false;
  }
  flush_tmps(L, tmps);
  bool incl = r->fl & NF_INCL;
  // Fresh registers, so that the body may change the variables the bounds came from.
  b = snapshot(L, b);
  g.lo = to_reg(L, &a);
  g.hi = to_reg(L, &b);
  g.i = vr(L, t);
  i64 tlo, thi;
  type_range(g.t, &tlo, &thi);
  bool open_top = b.hi >= thi; // the end may be the largest value of the type
  if (incl && !open_top && b.cat == C_INT) {
    b.i++;
    b.lo++;
    b.hi++;
    incl = false;
    g.hi = iconst(L, t, b.i);
  } else if (incl && !open_top) {
    g.hi = op2i(L, IR_ADD, t, g.hi, 1, F_SAFE);
    b.hi++;
    b.lo++;
    incl = false;
  }
  i64 vlo = a.lo, vhi = incl ? b.hi : (t == T_U64 && b.hi == INT64_MAX) ? INT64_MAX : b.hi - 1;
  if (vhi < vlo) vhi = vlo;
  Exits x = {0};
  u32 enter = new_label(L), none = new_label(L);
  bool less = t == T_U64 ? (u64)a.i < (u64)b.i : a.i < b.i;
  bool runs = a.cat == C_INT && b.cat == C_INT && (less || (incl && a.i == b.i)); // at least once
  if (!runs) jcc(L, incl ? CC_GT : CC_GE, t, g.lo, g.hi, none, F_UNLIKELY);
  label(L, enter);
  g.bottom_lt = g.one && !incl && !g.rev;
  g.last = incl ? g.hi : op2i(L, IR_SUB, t, g.hi, 1, F_SAFE);
  if (!g.one) {
    g.step = to_reg(L, &st);
    if (st.lo <= 0) {
      u32 ok = new_label(L);
      jcci(L, CC_GT, t, g.step, 0, ok, F_LIKELY);
      static const char msg[] = "the step of this loop is not positive";
      u32 p = data_ptr(L, data_add(msg, sizeof msg - 1, 1), sizeof msg - 1, 1);
      rt0(L, RT_check_fail, 3, p, iconst(L, T_I64, sizeof msg - 1), iconst(L, T_I64, L->line));
      emit(L, IR_TRAP, 0, 0, 0, 0, TRAP_UNREACHABLE);
      L->reach = false;
      label(L, ok);
    }
    // last = lo + (last - lo) / step * step, exact in wrapping unsigned arithmetic
    int ut = t == T_I64 ? T_U64 : t == T_I32 ? T_U32 : t == T_I16 ? T_U16 : t == T_I8 ? T_U8 : t;
    u32 ulo = vr(L, ut), ul = vr(L, ut), us = vr(L, ut);
    Ins *q;
    q = emit(L, IR_CAST, ut, ulo, g.lo, 0, 0);
    q->x = (u8)t;
    q->fl = F_WRAP;
    q = emit(L, IR_CAST, ut, ul, g.last, 0, 0);
    q->x = (u8)t;
    q->fl = F_WRAP;
    q = emit(L, IR_CAST, ut, us, g.step, 0, 0);
    q->x = (u8)t;
    q->fl = F_WRAP;
    u32 d = op2(L, IR_SUBW, ut, ul, ulo, 0);
    d = op2(L, IR_DIV, ut, d, us, F_SAFE);
    g.rounds = vr(L, T_I64);
    q = emit(L, IR_CAST, T_I64, g.rounds, d, 0, 0);
    q->x = (u8)ut;
    q->fl = F_WRAP;
    g.rounds = op2i(L, IR_ADD, T_I64, g.rounds, 1, F_SAFE);
    d = op2(L, IR_MULW, ut, d, us, 0);
    d = op2(L, IR_ADDW, ut, d, ulo, 0);
    g.last = vr(L, t);
    q = emit(L, IR_CAST, t, g.last, d, 0, 0);
    q->x = (u8)ut;
    q->fl = F_WRAP;
  }

  bool fixed = a.cat == C_INT && b.cat == C_INT && g.one;
  if (fill && fixed) {
    i64 k = b.i - a.i + incl;
    fill_room(L, fill, iconst(L, T_I64, k), k);
  } else if (fill) {
    u32 k = g.rounds;
    if (!k && a.cat == C_INT && !a.i && !incl && t == T_I64) k = g.hi;
    if (!k) {
      u32 w[2] = {g.lo, g.last};
      for (int i = 0; i < 2 && t != T_I64; i++) {
        w[i] = vr(L, T_I64);
        Ins *q = emit(L, IR_CAST, T_I64, w[i], i ? g.last : g.lo, 0, 0);
        q->x = (u8)t;
        q->fl = F_WRAP;
      }
      k = op2i(L, IR_ADDW, T_I64, op2(L, IR_SUBW, T_I64, w[1], w[0], 0), 1, 0);
    }
    fill_room(L, fill, k, 0);
  }

  // Innermost loop: try to prove all index and overflow checks before the first round.
  Scan s = {.iv = n->sym, .ivty = g.t, .ivlo = vlo, .ivhi = vhi};
  u32 nidx = 0, nacc = 0, nsum = 0;
  Ahead early = {.body = scan_extra ? scan_extra : n->b, .iv = n->sym, .ty = g.t}, none_early = {0};
  if (body == each_body && ((Each *)arg)->list.ty->kind == TY_LIST) {
    early.item = ((Each *)arg)->item->sym;
    early.list = &((Each *)arg)->list;
  }
  Type **ity = NULL;
  u32 *skip = NULL;
  if (L->reach && n->sym && L->asg[n->sym->id] != L->epoch) {
    L->markno++;
    scan(L, &s, n->b);
    scan(L, &s, scan_extra);
    if (L->mark[n->sym->id] == L->markno) s.iv = NULL; // the body has a variable of the same name
    if (body == each_body) { // the elements are known by their type, unless another variable takes the name
      Each *e = arg;
      if (L->mark[e->item->sym->id] != L->markno) {
        s.item = e->item->sym;
        s.itemty = e->list.ty->kind == TY_STR ? g_prim[P_U8] : e->list.ty->elem;
      }
      L->mark[e->item->sym->id] = L->markno;
    }
    if (!s.nested && s.nodes < 600) {
      ity = arena_alloc(&L->a, (s.idx.n + 1) * sizeof(Type *));
      skip = regs(L, s.idx.n + 1);
      for (u32 i = 0; i < s.idx.n && g.one && early.n < 8; i++) {
        Var *v = s.idx.p[i]->a->k == N_ID ? find_var(L, s.idx.p[i]->a->sym) : NULL;
        if (v && v->at.ty->kind == TY_MAP && ON(ahead)) early.at[early.n++] = s.idx.p[i];
      }
      bool once = ON(once) && !(a.cat == C_INT && b.cat == C_INT && b.i - a.i <= 4); // so few rounds are not worth it
      for (u32 i = 0; i < s.idx.n && once; i++) {
        Node *e = s.idx.p[i];
        bool dep = false;
        Type *ty = NULL;
        if (!stable_list(L, e->a)) continue;
        Type *lt = lhs_type(L, e->a);
        if (!lt || (lt->kind != TY_LIST && lt->kind != TY_STR)) continue;
        if (!affine(L, &s, e->b, &dep, &ty)) continue;
        if (!ty) ty = g_prim[P_INT];
        s.idx.p[nidx] = e;
        ity[nidx] = ty;
        // for i in 0..xs.len: xs[i] needs no test at all
        skip[nidx] = e->b->k == N_ID && e->b->sym == n->sym && !(r->fl & NF_INCL) && a.lo >= 0 && r->b->k == N_FIELD &&
                     r->b->sym == S.len && !r->b->op && same_expr(r->b->a, e->a);
        nidx++;
      }
      for (u32 i = 0; i < s.acc.n && once; i++) {
        Node *q = s.acc.p[i];
        i64 max;
        bool neg = false;
        Var *v = find_var(L, q->a->sym);
        if (!v || v->at.cat != C_REG || v->at.ty->kind != TY_INT || ty_size(v->at.ty->ir) != 8 || v->mode == VM_ITER)
          continue;
        // every other change of this variable in the loop must be an accumulation too
        bool only = true;
        for (u32 j = 0; j < s.spoil.n; j++)
          if (s.spoil.p[j] == q->a->sym) only = false;
        for (u32 j = 0; j < s.acc.n; j++)
          if (s.acc.p[j]->a->sym == q->a->sym && !amount(L, &s, s.acc.p[j]->b, &max, &neg)) only = false;
        if (!only || !amount(L, &s, q->b, &max, &neg)) continue;
        if (v->at.ty->ir == T_U64 && (neg || q->op == TK_SUB)) continue;
        s.acc.p[nacc++] = q;
      }
      // Other sums and products of the loop variable that may be too large: i * 7 in xs[(i * 7) & 4095].
      for (u32 i = 0; i < nidx; i++) mark_safe(s.idx.p[i]->b, true); // these are tested already
      // A second copy of the loop only for this is worth it if the test is a good part of a round.
      u32 have = nacc;
      for (u32 i = 0; i < nidx; i++) have += !skip[i];
      for (u32 i = 0; i < s.sum.n && once && nsum < 8 && ON(sums) && (have || s.nodes <= 20); i++) {
        Node *e = s.sum.p[i];
        bool dep = false;
        Type *ty = NULL;
        i128 lo, hi;
        if (e->fl & NF_SAFE || !affine(L, &s, e, &dep, &ty) || !dep || fits(L, &s, e, ty, &lo, &hi)) continue;
        mark_safe(e, true);
        s.sum.p[nsum++] = e;
      }
    }
  }
  u32 tests = nsum;
  for (u32 i = 0; i < nidx; i++) tests += !skip[i];
  tests += nacc;
  bool two = tests > 0;
  u32 slow = new_label(L);
  if (two) {
    u32 flag = iconst(L, T_BOOL, 0);
    u32 first = g.lo, last = g.last;
    for (u32 i = 0; i < nidx; i++) {
      if (skip[i]) continue;
      Node *e = s.idx.p[i];
      bool seen = false;
      for (u32 j = 0; j < i && !seen; j++)
        seen = !skip[j] && same_expr(s.idx.p[j]->b, e->b) && same_expr(s.idx.p[j]->a, e->a);
      if (seen) continue;
      bool dep = false;
      Type *ty = NULL;
      affine(L, &s, e->b, &dep, &ty);
      Val lv = ex(L, e->a, NULL);
      u32 len = to_regs(L, &lv)[1];
      for (int end = 0; end < (dep ? 2 : 1); end++) {
        u32 v = flag_eval(L, &s, e->b, end ? last : first, flag, ity[i]);
        u32 c = vr(L, T_BOOL);
        emit(L, IR_CMP, T_U64, c, v, len, 0)->x = CC_GE;
        emit(L, IR_OR, T_BOOL, flag, flag, c, 0);
      }
    }
    for (u32 i = 0; i < nsum; i++) {
      bool seen = false;
      for (u32 j = 0; j < i && !seen; j++) seen = same_expr(s.sum.p[j], s.sum.p[i]);
      if (seen) continue;
      flag_eval(L, &s, s.sum.p[i], first, flag, g.t);
      flag_eval(L, &s, s.sum.p[i], last, flag, g.t);
    }
    if (nacc) { // |start| + rounds * largest amount must fit
      u32 lo64 = g.lo, la64 = g.last;
      if (ty_size(t) < 8) {
        lo64 = vr(L, T_I64);
        la64 = vr(L, T_I64);
        Ins *q = emit(L, IR_CAST, T_I64, lo64, g.lo, 0, 0);
        q->x = (u8)t;
        q->fl = F_SAFE;
        q = emit(L, IR_CAST, T_I64, la64, g.last, 0, 0);
        q->x = (u8)t;
        q->fl = F_SAFE;
      }
      u32 rounds = vr(L, T_I64);
      emit(L, IR_SUBF, T_I64, rounds, la64, lo64, flag);
      u32 rounds1 = vr(L, T_I64);
      emit(L, IR_ADDF, T_I64, rounds1, rounds, 1, flag)->fl = F_IMM;
      for (u32 i = 0; i < nacc; i++) {
        Node *q = s.acc.p[i];
        i64 sum = 0;
        bool dup = false;
        for (u32 j = 0; j < i; j++) dup |= s.acc.p[j]->a->sym == q->a->sym;
        if (dup) continue;
        for (u32 j = 0; j < nacc; j++)
          if (s.acc.p[j]->a->sym == q->a->sym) {
            i64 m = 0;
            bool ng;
            amount(L, &s, s.acc.p[j]->b, &m, &ng);
            sum += m;
          }
        Var *v = find_var(L, q->a->sym);
        u32 m = iconst(L, T_I64, sum), tot = vr(L, T_I64), up = vr(L, T_I64), dn = vr(L, T_I64);
        emit(L, IR_MULF, T_I64, tot, rounds1, m, flag);
        if (v->at.ty->ir == T_U64) {
          u32 c = vr(L, T_BOOL); // keep it simple: the start must be below 2^62, and so must the growth
          emit(L, IR_CMP, T_U64, c, v->at.r[0], iconst(L, T_U64, 1ll << 62), 0)->x = CC_GE;
          emit(L, IR_OR, T_BOOL, flag, flag, c, 0);
          c = vr(L, T_BOOL);
          emit(L, IR_CMP, T_U64, c, tot, iconst(L, T_U64, 1ll << 62), 0)->x = CC_GE;
          emit(L, IR_OR, T_BOOL, flag, flag, c, 0);
        } else {
          emit(L, IR_ADDF, T_I64, up, v->at.r[0], tot, flag);
          emit(L, IR_SUBF, T_I64, dn, v->at.r[0], tot, flag);
        }
      }
    }
    jnz(L, flag, slow, F_UNLIKELY);
  }
  if (g.rounds && ty_size(t) == 8 && ON(ahead)) { // see look_far
    for (u32 i = 0; i < nidx && early.nfar < 4; i++) {
      Node *e = s.idx.p[i];
      bool dep = false, seen = false;
      Type *ty = NULL;
      if (e->a->k != N_ID || !affine(L, &s, e->b, &dep, &ty) || !dep || find_var(L, e->a->sym)->at.ty->kind != TY_LIST)
        continue;
      for (u32 j = 0; j < early.nfar; j++) seen |= same_expr(early.far[j]->a, e->a); // one place in each list
      if (!seen) early.far[early.nfar++] = e;
    }
    if (early.nfar) {
      Type *el = find_var(L, early.far[0]->a->sym)->at.ty->elem;
      ty_need(el);
      u32 by = op2i(L, IR_MULW, t, g.step, (i32)el->size, 0), all = op2(L, IR_MULW, T_I64, by, g.rounds, 0),
          c = vr(L, T_BOOL), d = vr(L, T_BOOL);
      Ins *q = emit(L, IR_CMP, T_U64, c, by, 128, 0);
      q->x = CC_GE;
      q->fl = F_IMM;
      q = emit(L, IR_CMP, T_U64, d, all, 8 << 20, 0);
      q->x = CC_GE;
      q->fl = F_IMM;
      g.wide = op2(L, IR_AND, T_BOOL, c, d, 0);
      g.jump = op2i(L, IR_MULW, t, g.step, FAR_ROUNDS, 0);
    }
  }
  bool was = L->fast;
  for (u32 i = 0; i < nidx; i++) {
    s.idx.p[i]->fl |= NF_SAFE;
    mark_safe(s.idx.p[i]->b, true);
  }
  for (u32 i = 0; i < nacc; i++) s.acc.p[i]->fl |= NF_SAFE;
  L->fast = nidx + nacc + nsum > 0 || (was && s.nested);
  u8 *before = moved_now(L);
  i64 count = a.cat == C_INT && b.cat == C_INT && g.one && !incl ? b.i - a.i : 0;
  if (count > 0 && count <= SMALL_COPY && ON(words) && body == plain_body && nidx == 2 && plain_copy(L, n) &&
      count * lhs_type(L, n->b->a)->size <= SMALL_COPY) {
    copy_words(L, n, g.lo, (u32)count * lhs_type(L, n->b->a)->size);
    branch_exit(L, &x);
  } else
    range_round(L, &g, n, &early, vlo, vhi, &x, false, body, arg);
  for (u32 i = 0; i < nidx; i++) {
    s.idx.p[i]->fl &= (u16)~NF_SAFE;
    mark_safe(s.idx.p[i]->b, false);
  }
  for (u32 i = 0; i < nacc; i++) s.acc.p[i]->fl &= (u16)~NF_SAFE;
  for (u32 i = 0; i < nsum; i++) mark_safe(s.sum.p[i], false);
  if (two) {
    set_moved(L, before);
    label(L, slow);
    L->fast = false;
    range_round(L, &g, n, &none_early, vlo, vhi, &x, true, body, arg);
  }
  L->fast = was;
  free(s.idx.p);
  free(s.acc.p);
  free(s.sum.p);
  free(s.spoil.p);
  label(L, none);
  branch_exit(L, &x);
  join(L, &x);
}

// while i < n: ...; i += 1    or two ends that meet: while i < j: ...; i += 1; j -= 1
// If only the last statements change i and j, and by constants, then all values they take lie between
// the first ones. So xs[i], xs[j] and the steps can be checked once, before the first round.
typedef struct {
  Node *rest[8]; // what else must hold for another round
  u32 nrest, a, b, rounds, out;
  int t;
  bool eq; // <= instead of <
} Count;

static bool steps(Node *n, Sym *s, int op) {
  return n && s && n->k == N_SET && n->op == op && n->a->k == N_ID && n->a->sym == s && n->b->k == N_INT &&
         !(n->b->fl & NF_BIG) && n->b->i > 0 && n->b->i < 1 << 20;
}

static bool counts(Lower *L, Sym *s) { // a whole number in a register of its own
  Var *v = find_var(L, s);
  return v && !v->moved && v->mode != VM_ITER && v->at.cat == C_REG && v->at.var && v->at.ty->kind == TY_INT;
}

static void while_round(Lower *L, Count *w, Node *n, Exits *x, bool cold) {
  Loop lp;
  u32 top = new_label(L), cont = new_label(L), left = w->rounds ? vr(L, T_I64) : 0;
  if (left) mov(L, T_I64, left, w->rounds);
  loop_begin(L, &lp, x, cont, cold);
  if (L->reach) L->labref.p[top] = 1;
  label(L, top);
  for (u32 i = w->nrest; i-- > 0;) {
    u32 tmps = L->tmps.n, more = new_label(L);
    cond(L, w->rest[i], more, w->out, more);
    flush_tmps(L, tmps);
    label(L, more);
  }
  block(L, n->b);
  if (L->reach) loop_back(L, &lp, n);
  label(L, cont);
  L->line = n->line;
  if (left) {
    emit(L, IR_SUB, T_I64, left, left, 1, 0)->fl = F_SAFE | F_IMM;
    jcci(L, CC_NE, T_I64, left, 0, top, F_LIKELY);
  } else
    jcc(L, w->eq ? CC_LE : CC_LT, w->t, w->a, w->b, top, F_LIKELY);
  loop_end(L, &lp);
  set_moved(L, lp.st);
  branch_exit(L, x);
}

static bool while_counted(Lower *L, Node *n) {
  Count w = {0};
  Node *c = n->a;
  while (c->k == N_ANDAND && w.nrest < 8) {
    w.rest[w.nrest++] = c->b;
    c = c->a;
  }
  if (c->k != N_BIN || c->op < TK_LT || c->op > TK_GE || !n->b || !ON(once)) return false;
  bool swap = c->op == TK_GT || c->op == TK_GE;
  Node *a = swap ? c->b : c->a, *b = swap ? c->a : c->b; // a < b or a <= b
  w.eq = c->op == TK_LE || c->op == TK_GE;
  Sym *sa = a->k == N_ID && counts(L, a->sym) ? a->sym : NULL, *sb = b->k == N_ID && counts(L, b->sym) ? b->sym : NULL;
  Node **cut = &n->b, **last = &n->b, *up = NULL, *down = NULL;
  while ((*last)->next) {
    cut = last;
    last = &(*last)->next;
  }
  if (steps(*last, sa, TK_ADD))
    up = *last;
  else if (steps(*last, sb, TK_SUB))
    down = *last;
  else
    return false;
  if (cut != last && !up && steps(*cut, sa, TK_ADD))
    up = *cut;
  else if (cut != last && !down && steps(*cut, sb, TK_SUB))
    down = *cut;
  else
    cut = last;

  Scan s = {0};
  L->markno++;
  Node *tail = *cut;
  *cut = NULL;
  scan(L, &s, n->b);
  *cut = tail;
  for (u32 i = 0; i < w.nrest; i++) scan(L, &s, w.rest[i]);
  Type *ty = (up ? find_var(L, sa) : find_var(L, sb))->at.ty, *same = ty;
  bool dep = false, ok = !s.nested && !s.next && s.nodes < 600;
  ok = ok && !(up && L->mark[sa->id] == L->markno) && !(down && L->mark[sb->id] == L->markno);
  s.ivty = ty;
  if (ok && !up) ok = affine(L, &s, a, &dep, &same); // the side without a step must stay as it is
  if (ok && !down) ok = affine(L, &s, b, &dep, &same);
  if (up) L->mark[sa->id] = L->markno;
  if (down) L->mark[sb->id] = L->markno;
  u32 nidx = 0;
  Type **ity = arena_alloc(&L->a, (s.idx.n + 1) * sizeof(Type *));
  u8 *way = arena_alloc(&L->a, s.idx.n + 1); // 0: goes up from a, 1: goes down from b
  for (u32 i = 0; ok && i < s.idx.n; i++) {
    Node *e = s.idx.p[i];
    if (!stable_list(L, e->a)) continue;
    Type *lt = lhs_type(L, e->a);
    if (!lt || (lt->kind != TY_LIST && lt->kind != TY_STR)) continue;
    for (u32 k = 0; k < 2; k++) {
      if (!(k ? down : up)) continue;
      s.iv = k ? sb : sa;
      dep = false;
      Type *et = NULL;
      if (!affine(L, &s, e->b, &dep, &et)) continue;
      s.idx.p[nidx] = e;
      ity[nidx] = et ? et : g_prim[P_INT];
      way[nidx++] = (u8)k;
      break;
    }
  }
  if (!nidx) {
    free(s.idx.p);
    free(s.acc.p);
    free(s.sum.p);
    free(s.spoil.p);
    return false;
  }

  Exits x = {0};
  int t = w.t = ty->ir;
  L->line = n->line;
  u32 slow = new_label(L);
  w.out = new_label(L);
  if (up)
    w.a = find_var(L, sa)->at.r[0];
  else {
    Val v = ex_to(L, a, ty);
    v = snapshot(L, v);
    w.a = to_reg(L, &v);
  }
  if (down)
    w.b = find_var(L, sb)->at.r[0];
  else {
    Val v = ex_to(L, b, ty);
    v = snapshot(L, v);
    w.b = to_reg(L, &v);
  }
  jcc(L, w.eq ? CC_GT : CC_GE, t, w.a, w.b, w.out, 0);
  u32 flag = iconst(L, T_BOOL, 0);
  u32 most = up ? w.eq ? w.b : op2i(L, IR_SUB, t, w.b, 1, F_SAFE) : 0;    // the largest value of a
  u32 least = down ? w.eq ? w.a : op2i(L, IR_ADD, t, w.a, 1, F_SAFE) : 0; // the smallest of b
  for (u32 i = 0; i < nidx; i++) {
    Node *e = s.idx.p[i];
    bool seen = false, plain = e->b->k == N_ID && e->b->sym == (way[i] ? sb : sa), met = false;
    for (u32 j = 0; j < nidx && !seen; j++) {
      Node *f = s.idx.p[j];
      if (!same_expr(f->a, e->a)) continue;
      seen = j < i && same_expr(f->b, e->b);
      met |= plain && way[j] != way[i] && f->b->k == N_ID && f->b->sym == (way[j] ? sb : sa); // xs[i] and xs[j]
    }
    if (seen) continue;
    s.iv = way[i] ? sb : sa;
    dep = false;
    Type *et = NULL;
    affine(L, &s, e->b, &dep, &et);
    Val lv = ex(L, e->a, NULL);
    u32 len = to_regs(L, &lv)[1];
    for (int end = 0; end < (dep && !met ? 2 : 1); end++) { // if they meet, the other one's start is the far end
      u32 v = flag_eval(L, &s, e->b, way[i] ? end ? least : w.b : end ? most : w.a, flag, ity[i]), q = vr(L, T_BOOL);
      emit(L, IR_CMP, T_U64, q, v, len, 0)->x = CC_GE;
      emit(L, IR_OR, T_BOOL, flag, flag, q, 0);
    }
  }
  if (up && (w.eq || up->b->i > 1)) emit(L, IR_ADDF, t, vr(L, t), most, (u32)up->b->i, flag)->fl = F_IMM;
  if (down && (w.eq || down->b->i > 1)) emit(L, IR_SUBF, t, vr(L, t), least, (u32)down->b->i, flag)->fl = F_IMM;
  if (up && down && ty_size(t) == 8) { // the number of rounds: (b - a) / steps, rounded up
    u32 by = (u32)(up->b->i + down->b->i), d = vr(L, t), u = vr(L, T_U64);
    emit(L, IR_SUBF, t, d, w.b, w.a, flag);
    Ins *q = emit(L, IR_CAST, T_U64, u, d, 0, 0);
    q->x = (u8)t;
    q->fl = F_WRAP;
    u = op2i(L, IR_ADDW, T_U64, u, (i32)by - (w.eq ? 0 : 1), 0);
    u = by == 2 ? op2i(L, IR_SHR, T_U64, u, 1, F_SAFE) : op2i(L, IR_DIV, T_U64, u, (i32)by, F_SAFE);
    w.rounds = vr(L, T_I64);
    q = emit(L, IR_CAST, T_I64, w.rounds, u, 0, 0);
    q->x = T_U64;
    q->fl = F_WRAP;
  }
  jnz(L, flag, slow, F_UNLIKELY);
  bool was = L->fast;
  for (u32 i = 0; i < nidx; i++) {
    s.idx.p[i]->fl |= NF_SAFE;
    mark_safe(s.idx.p[i]->b, true);
  }
  if (up) up->fl |= NF_SAFE;
  if (down) down->fl |= NF_SAFE;
  L->fast = true;
  u8 *before = moved_now(L);
  while_round(L, &w, n, &x, false);
  for (u32 i = 0; i < nidx; i++) {
    s.idx.p[i]->fl &= (u16)~NF_SAFE;
    mark_safe(s.idx.p[i]->b, false);
  }
  if (up) up->fl &= (u16)~NF_SAFE;
  if (down) down->fl &= (u16)~NF_SAFE;
  L->fast = false;
  set_moved(L, before);
  label(L, slow);
  w.rounds = 0;
  while_round(L, &w, n, &x, true);
  L->fast = was;
  free(s.idx.p);
  free(s.acc.p);
  free(s.sum.p);
  free(s.spoil.p);
  set_moved(L, before);
  label(L, w.out);
  branch_exit(L, &x);
  join(L, &x);
  return true;
}

// for x in list / string / map
static void each_body(Lower *L, Node *n, void *arg) {
  Each *e = arg;
  Type *t = e->list.ty;
  u32 *r = to_regs(L, &e->list);
  u32 i = L->vars.p[L->vars.n - 1].at.r[0];
  if (t->kind == TY_STR) {
    u32 d = vr(L, T_U8);
    emit(L, IR_LDX, T_U8, d, r[0], i, 0)->x = alias_class(L, &e->list, false);
    bind(L, e->item->sym, scalar_val(L, g_prim[P_U8], d), e->item, L->tmps.n, false);
  } else {
    Type *et = t->elem;
    ty_need(et);
    Val v = {.ty = et,
             .cat = C_MEM,
             .root = e->list.root,
             .c0 = e->list.c0,
             .cn = e->list.cn,
             .hfrom = e->list.hfrom,
             .ac = alias_class(L, &e->list, false),
             .dc = alias_class(L, &e->list, true)};
    type_range(et, &v.lo, &v.hi);
    if (et->ncomp == 1 && !e->bang && et->pod) {
      u32 d = comp_reg(L, &et->comps[0]);
      emit(L, IR_LDX, et->comps[0].ty, d, r[0], i, 0)->x = v.ac;
      Val s = scalar_val(L, et, d);
      declare(L, e->item->sym, s, VM_BORROW, e->item);
      L->vars.p[L->vars.n - 1].at.var = true;
    } else {
      v.addr = vr(L, T_PTR);
      emit(L, IR_LEA, T_PTR, v.addr, r[0], i, et->size);
      v.var = true;
      declare(L, e->item->sym, v, e->bang ? VM_ALIAS : VM_BORROW, e->item);
    }
  }
  stmts(L, n->d ? n->d : NULL);
}

static void for_map(Lower *L, Node *n, Val m, Fill *fill) {
  Type *mt = m.ty, *en = map_entry(mt);
  u32 *r = to_regs(L, &m), cont = new_label(L), none = new_label(L);
  Exits x = {0};
  Loop lp;
  Walk w;
  if (n->fl & NF_BANG) err(L, n, "map keys cannot change");
  jcci(L, CC_EQ, T_I64, r[1], 0, none, 0);
  fill_room(L, fill, r[1], 0);
  walk_init(L, &w, mt, r);
  loop_begin(L, &lp, &x, cont, false);
  L->labref.p[cont] = 1;
  label(L, cont);
  walk_step(L, &w);
  u32 nv = L->vars.n, nh = L->holds.n;
  Val whole = {.ty = en, .cat = C_MEM, .addr = w.entry, .root = m.root, .c0 = m.c0, .cn = m.cn, .hfrom = m.hfrom};
  Val key = whole;
  if (mt->key->kind == TY_STR) {
    key.ty = mt->key;
    key.cat = C_REG;
    key.r = walk_key(L, mt, w.entry);
  } else
    key = load_comp_range(L, &whole, en->fields[en->nfields - 2].comp, 0, mt->key);
  Val val = load_comp_range(L, &whole, en->fields[en->nfields - 1].comp, 0, mt->elem);
  if (mt->key->pod) key = snapshot(L, key);
  key.var = val.var = true;
  declare(L, n->sym, key, VM_BORROW, n);
  if (n->d) {
    bool b = n->d->fl & NF_BANG;
    if (!b && val.ty->pod) {
      val = snapshot(L, val);
      val.var = true;
    }
    declare(L, n->d->sym, val, b ? VM_ALIAS : VM_BORROW, n->d);
  }
  stmts(L, n->b);
  scope_close(L, nv, nh);
  if (L->reach) loop_back(L, &lp, n);
  jmp(L, cont);
  loop_end(L, &lp);
  label(L, w.done);
  set_moved(L, lp.st);
  branch_exit(L, &x);
  label(L, none);
  branch_exit(L, &x);
  join(L, &x);
}

// for part in text.split(",") and for line in text.lines(): the parts are borrowed from the text, and
// their ends are found 64 bytes at a time. Other separators go through the list that split makes.
static Node *parts_of(Lower *L, Node *n, int *byte) { // the text, or NULL if this is not such a loop
  Node *f = n->k == N_CALL ? n->a : NULL, *sep = n->b;
  if (!ON(parts) || !f || f->k != N_FIELD || f->op || (f->sym != S.split && f->sym != S.lines)) return NULL;
  Decl *d = find_decl(f->sym, L->m);
  if (!d || d->m != g_prelude) return NULL;
  if (f->sym == S.lines) {
    *byte = '\n';
    return sep ? NULL : f->a;
  }
  if (!sep || sep->next || sep->k != N_STR || sep->n != 1) return NULL;
  *byte = (u8)sep->s[0];
  return f->a;
}

static void for_parts(Lower *L, Node *n, Val s, int byte, bool lines) {
  u32 *r = to_regs(L, &s), p = r[0], len = r[1], from = vr(L, T_I64), base = vr(L, T_I64), bits = vr(L, T_U64),
      end = vr(L, T_I64);
  u32 next = new_label(L), scan = new_label(L), found = new_label(L), tail = new_label(L), body = new_label(L),
      out = new_label(L);
  u32 num = n->d ? vr(L, T_I64) : 0, sep = iconst(L, T_I64, byte), size = vr(L, T_I64);
  Exits x = {0};
  Loop lp;
  u32 m = rt1(L, RT_byte_mask, T_U64, 3, p, len, sep);
  mov(L, T_U64, bits, m);
  mov(L, T_I64, from, iconst(L, T_I64, 0));
  mov(L, T_I64, base, iconst(L, T_I64, 0));
  if (num) mov(L, T_I64, num, iconst(L, T_I64, 0));
  loop_begin(L, &lp, &x, next, false);
  L->labref.p[next] = 1;
  label(L, next);
  jcci(L, CC_NE, T_U64, bits, 0, found, F_LIKELY);
  L->labref.p[scan] = 1;
  label(L, scan);
  emit(L, IR_ADD, T_I64, base, base, 64, 0)->fl = F_SAFE | F_IMM;
  jcc(L, CC_GE, T_I64, base, len, tail, F_UNLIKELY);
  u32 q = vr(L, T_PTR);
  emit(L, IR_LEA, T_PTR, q, p, base, 1);
  m = rt1(L, RT_byte_mask, T_U64, 3, q, op2(L, IR_SUB, T_I64, len, base, F_SAFE), sep);
  mov(L, T_U64, bits, m);
  jcci(L, CC_EQ, T_U64, bits, 0, scan, 0);
  label(L, found);
  u32 z = vr(L, T_I64);
  emit(L, IR_CTZ, T_U64, z, bits, 0, 0);
  emit(L, IR_ADD, T_I64, end, base, z, 0)->fl = F_SAFE;
  emit(L, IR_AND, T_U64, bits, bits, op2i(L, IR_SUBW, T_U64, bits, 1, 0), 0);
  emit(L, IR_SUB, T_I64, size, end, from, 0)->fl = F_SAFE;
  if (lines) { // files from Windows have \r\n at the end of a line
    u32 last = vr(L, T_U8);
    jcci(L, CC_LE, T_I64, size, 0, body, 0);
    emit(L, IR_LDX, T_U8, last, p, op2i(L, IR_SUB, T_I64, end, 1, F_SAFE), 0);
    jcci(L, CC_NE, T_U8, last, '\r', body, F_LIKELY);
    mov(L, T_I64, size, op2i(L, IR_SUB, T_I64, size, 1, F_SAFE));
  }
  jmp(L, body);
  label(L, tail); // the part behind the last separator; behind that, from is len + 1
  jcc(L, lines ? CC_GE : CC_GT, T_I64, from, len, out, 0);
  mov(L, T_I64, end, len);
  emit(L, IR_SUB, T_I64, size, end, from, 0)->fl = F_SAFE;
  label(L, body);
  u32 at = vr(L, T_PTR);
  emit(L, IR_LEA, T_PTR, at, p, from, 1);
  emit(L, IR_ADD, T_I64, from, end, 1, 0)->fl = F_SAFE | F_IMM;
  u32 nv = L->vars.n, nh = L->holds.n, *part = regs(L, 3);
  part[0] = at;
  part[1] = size;
  part[2] = iconst(L, T_I64, 0);
  Val v = vreg_val(s.ty, part);
  v.root = s.root;
  v.c0 = s.c0;
  v.cn = s.cn;
  v.hfrom = s.hfrom;
  v.dc = s.dc;
  v.var = true;
  if (num) {
    u32 i = vr(L, T_I64);
    mov(L, T_I64, i, num);
    emit(L, IR_ADD, T_I64, num, num, 1, 0)->fl = F_SAFE | F_IMM;
    Val c = scalar_val(L, g_prim[P_INT], i);
    c.var = true;
    c.lo = 0;
    c.hi = 1ll << 47;
    const u32 at = declare(L, n->sym, c, VM_ITER, n); // may move the list of variables
    L->vars.p[at].once = true;
  }
  Node *item = n->d ? n->d : n;
  declare(L, item->sym, v, VM_BORROW, item);
  stmts(L, n->b);
  scope_close(L, nv, nh);
  if (L->reach) loop_back(L, &lp, n);
  jmp(L, next);
  loop_end(L, &lp);
  label(L, out);
  set_moved(L, lp.st);
  branch_exit(L, &x);
  join(L, &x);
}

void for_stmt(Lower *L, Node *n, Fill *fill) {
  if (!L->reach) return;
  if (n->a->k == N_RANGE) {
    if (n->d) err(L, n->d, "a range gives one number per round");
    if (n->fl & NF_BANG) err(L, n, "the numbers of a range cannot change");
    for_range(L, n, plain_body, NULL, NULL, fill);
    return;
  }
  u32 tmps = L->tmps.n, nv = L->vars.n, nh = L->holds.n;
  bool bang = n->fl & NF_BANG || (n->d && n->d->fl & NF_BANG);
  int byte = 0;
  Node *text = bang || n->fl & NF_REV ? NULL : parts_of(L, n->a, &byte), *over = text ? text : n->a;
  Val v = bang ? place(L, over, true) : settle(L, ex(L, over, NULL), over);
  while (v.ty->kind == TY_BOX) v = unbox(L, &v);
  if (text && v.ty->kind != TY_STR) err(L, text, "%.*s works on str, not on %s", SV(n->a->a->sym), ty_name(v.ty));
  if (v.ty->kind != TY_LIST && v.ty->kind != TY_STR && v.ty->kind != TY_MAP)
    err(L, n->a, "for walks over ranges, lists, strings and maps, not over %s", ty_name(v.ty));
  if (L->tmps.n > tmps) {
    u32 vi = L->vars.n;
    keep_tmps(L, tmps);
    if (v.own && L->vars.n > vi) {
      v.root = (i32)L->vars.n - 1;
      v.c0 = 0;
      v.cn = v.ty->ncomp;
    }
  }
  v.own = false;
  if (v.cat != C_REG) {
    Val q = vreg_val(v.ty, to_regs(L, &v));
    q.root = v.root;
    q.c0 = v.c0;
    q.cn = v.cn;
    q.hfrom = v.hfrom;
    if (v.cat == C_MEM) q.dc = v.dc;
    v = q;
  }
  hold(L, &v, n->sym);
  if (text) {
    for_parts(L, n, v, byte, n->a->a->sym == S.lines);
  } else if (v.ty->kind == TY_MAP) {
    for_map(L, n, v, fill);
  } else {
    // Rewrite as an index loop over 0..len; element loads need no checks.
    Node idx = *n, rng = {.k = N_RANGE, .line = n->line, .col = n->col}, zero = {.k = N_INT, .line = n->line};
    Node len = {.k = N_FMT, .line = n->line, .col = n->col};
    static _Thread_local Val len_val;
    Each e = {.list = v, .bang = bang};
    Node item = {.k = N_ID, .line = n->line, .col = n->col, .sym = n->sym};
    if (n->d) {
      e.item = n->d;
      e.index = n->sym;
      idx.sym = n->sym;
    } else {
      e.item = &item;
      idx.sym = S.under;
    }
    if (bang && !n->d) item.fl = NF_BANG;
    len_val = scalar_val(L, g_prim[P_INT], v.r[1]);
    len_val.var = true;
    len_val.lo = 0;
    len_val.hi = 1ll << 47;
    len.op = 77; // "already a value", see ex()
    len.d = (Node *)&len_val;
    rng.a = &zero;
    rng.b = &len;
    idx.a = &rng;
    idx.d = n->b;
    idx.b = NULL;
    idx.fl = n->fl & NF_REV;
    for_range(L, &idx, each_body, &e, n->b, fill);
  }
  scope_close(L, nv, nh);
}

// ---------------------------------------------------------------- statement lists
static void check_stmt(Lower *L, Node *n) {
  u32 tmps = L->tmps.n, ok = new_label(L), bad = new_label(L);
  cond(L, n->a, ok, bad, bad);
  label(L, bad);
  if (L->reach) {
    u32 p, k;
    if (n->b) {
      Val m = ex_to(L, n->b, g_prim[P_STR]);
      u32 *r = to_regs(L, &m);
      p = r[0];
      k = r[1];
    } else {
      const char *s = L->m->src, *b = s; // quote the source line
      u32 ln = n->line & 0x3fffff;
      for (u32 i = 1; i < ln && b; i++) {
        b = strchr(b, '\n');
        if (b) b++;
      }
      const char *e = b ? strchr(b, '\n') : NULL;
      while (b && *b == ' ') b++;
      u32 len = b ? (u32)((e ? e : b + strlen(b)) - b) : 0;
      char msg[300];
      int w = snprintf(msg, sizeof msg, "check failed: %.*s", (int)(len < 260 ? len : 260), b ? b : "");
      p = data_ptr(L, data_add(msg, (u32)w, 1), (u32)w, 1);
      k = iconst(L, T_I64, w);
    }
    rt0(L, RT_check_fail, 3, p, k, iconst(L, T_I64, n->line));
    emit(L, IR_TRAP, 0, 0, 0, 0, TRAP_UNREACHABLE);
    L->reach = false;
  }
  L->tmps.n = tmps;
  label(L, ok);
}

void stmts(Lower *L, Node *n) {
  for (; n; n = n->next) {
    if (!L->reach) return; // nothing after ret, break or continue runs
    L->line = n->line;
    switch (n->k) {
    case N_LET: let_stmt(L, n); break;
    case N_LETT: tuple_let(L, n); break;
    case N_SET: set_stmt(L, n); break;
    case N_SETT: tuple_set(L, n); break;
    case N_EXPR: {
      u32 tmps = L->tmps.n;
      ex(L, n->a, NULL);
      flush_tmps(L, tmps);
      break;
    }
    case N_IF: if_stmt(L, n); break;
    case N_WHILE: while_stmt(L, n); break;
    case N_FOR: for_stmt(L, n, NULL); break;
    case N_RET: ret_stmt(L, n); break;
    case N_BREAK: leave_loop(L, n, true); break;
    case N_CONTINUE: leave_loop(L, n, false); break;
    case N_SAY: {
      u32 tmps = L->tmps.n;
      say(L, n);
      flush_tmps(L, tmps);
      break;
    }
    case N_CHECK: check_stmt(L, n); break;
    case N_PICK: pick(L, n, NULL, NULL); break;
    default: err(L, n, "this is not a statement");
    }
  }
}

// ---------------------------------------------------------------- whole functions
Lower *lower_new(Diags *d) {
  Lower *L = calloc(1, sizeof *L);
  L->d = d;
  d->arena = &L->syms;
  return L;
}

// A buffer that never grew still has the size it was made with. If that is a number, it can be given back
// without a call and without asking whether there is one.
static void known_sizes(Lower *L) {
  // for a list: capacity times the size of an element
  u8 *defs = arena_alloc(&L->a, L->vty.n);
  u32 *size = arena_alloc(&L->a, L->vty.n * sizeof *size), to = 0;
  memset(defs, 0, L->vty.n);
  memset(size, 0, L->vty.n * sizeof *size);
#define DEF(v) (defs[v] += defs[v] < 2)
#define KNOWN(v) (defs[v] == 1 ? size[v] : 0)
  for (u32 k = 0; k < L->f.nparams; k++) DEF(L->f.params[k]); // the caller has set these
  for (u32 k = 0; k < L->code.n; k++) {
    Ins *q = &L->code.p[k];
    if (q->op == IR_GROW) {
      DEF(q->a);
      DEF(q->b);
      continue;
    }
    if (q->op == IR_CALL || q->op == IR_RT) {
      u32 na = q->c & 0xffff, nr = q->c >> 16;
      for (u32 i = 0; i < nr; i++) DEF(L->extra.p[q->b + na + i]);
      continue;
    }
    if (q->op == IR_ADDF || q->op == IR_SUBF || q->op == IR_MULF) DEF(q->c);
    DEF(q->dst);
    if (q->op == IR_ICONST && q->ty == T_I64 && !q->c && q->b <= HUZ_SMALL_MAX) size[q->dst] = q->b;
  }
  for (u32 k = 0; k < L->code.n; k++) {
    Ins q = L->code.p[k];
    if (q.op == IR_MULW && q.ty == T_I64 && q.fl & F_IMM && KNOWN(q.a) && (i32)q.b > 0 &&
        (u64)size[q.a] * q.b <= HUZ_SMALL_MAX)
      size[q.dst] = size[q.a] * q.b;
    if (q.op == IR_MOV && q.ty == T_I64 && KNOWN(q.a)) size[q.dst] = size[q.a];
    if (q.op == IR_JCC && q.x == CC_EQ && q.fl & F_IMM && !q.b && !(q.fl & F_NOT) && KNOWN(q.a)) continue;
    if (q.op == IR_RT && q.a == RT_free && KNOWN(L->extra.p[q.b + 1]))
      q = (Ins){.op = IR_DEL, .a = L->extra.p[q.b], .c = size[L->extra.p[q.b + 1]], .line = q.line};
    L->code.p[to++] = q;
  }
  L->code.n = to;
#undef DEF
#undef KNOWN
}

static void begin(Lower *L, Module *m) {
  u32 cap = 0;
  if (!L->local_of) { // room for every name the program can still introduce
    cap = 1u << 22;
    size_t bytes = (size_t)cap * 4;
    L->local_of = os_pages(bytes);
    L->asg = os_pages(bytes);
    L->mark = os_pages(bytes);
    L->nsyms = cap;
  }
  arena_reset(&L->a);
  L->m = m;
  L->code.n = L->extra.n = L->lens.n = L->labref.n = L->labfrom.n = L->nlooked = L->vars.n = L->holds.n = L->tmps.n = 0;
  L->vty.n = 0;
  vec_push(&L->vty, 0);
  L->epoch++;
  L->homes = L->dry = L->sized = false;
  L->dead_loops = 0;
  L->reach = true;
  L->fast = L->noretarget = false;
  L->loop = NULL;
  L->nmutp = 0;
  L->nacs = 0;
  L->acp[0] = 0;
}

void lower_const(Lower *L, Decl *d) { // a constant of the program, before any function is compiled
  begin(L, d->m);
  Node at = {.line = d->line, .col = (u16)d->col};
  const_ready(L, d, &at);
}

static Node *parse_range(Lower *L, u32 pos, u32 end, u32 line, bool *is_expr, bool body) {
  lex(&L->toks, L->d, &L->syms, L->m, pos, end, line, false);
  Parser p = {.t = L->toks.p, .m = L->m, .a = &L->a, .syms = &L->syms, .d = L->d, .asg = L->asg, .epoch = L->epoch};
  return body ? parse_fun_body(&p, is_expr) : parse_body(&p);
}

Node *read_body(Lower *L, Decl *d) {
  if (d->ext) return NULL;
  jmp_buf out;
  Diags quiet = {.arena = &L->a, .out = &out}; // an error is reported where the function itself is compiled
  if (setjmp(out)) {
    free(quiet.list.p);
    return NULL;
  }
  bool e;
  lex(&L->toks, &quiet, &L->syms, L->m, d->body, d->end, d->body_line, false);
  Parser p = {.t = L->toks.p, .m = L->m, .a = &L->a, .syms = &L->syms, .d = &quiet};
  return parse_fun_body(&p, &e);
}

static void lower_user(Lower *L, FnInst *fi) {
  Decl *d = fi->d;
  bool is_expr = false;
  static _Thread_local TBind binds[16];
  for (u32 i = 0; i < d->ntparams; i++) binds[i] = (TBind){d->tparams[i], fi->targs[i]};
  L->tc = (TyCtx){d->m, L->d, binds, d->ntparams};
  Node *body = parse_range(L, d->body, d->end, d->body_line, &is_expr, true);
  L->ret = d->ntparams ? fi->ret : d->ret;
  u32 np = 0;
  for (u32 i = 0; i < d->nparams; i++) {
    Type *t = fi->ptys ? fi->ptys[i] : d->params[i].ty;
    ty_need(t);
    np += t->ncomp;
  }
  L->f.params = arena_alloc(L->ir, (np + 1) * sizeof(u32));
  L->mutp = regs(L, d->nparams + 1);
  np = 0;
  L->line = d->body_line | d->m->index << 22;
  for (u32 i = 0; i < d->nparams; i++) {
    Param *p = &d->params[i];
    Type *t = fi->ptys ? fi->ptys[i] : p->ty;
    u32 *r = regs(L, t->ncomp), k = t->ncomp;
    for (u32 c = 0; c < k; c++) r[c] = comp_reg(L, &t->comps[c]);
    u32 pass = p->mode == M_READ && (t->kind == TY_STR || t->kind == TY_LIST)
                   ? 2
                   : k; // borrowed text and lists need no capacity
    for (u32 c = 0; c < pass; c++) L->f.params[np++] = r[c];
    if (pass < k) emit(L, IR_ICONST, T_I64, r[2], 0, 0, 0);
    Val at = vreg_val(t, r);
    at.var = true;
    Node pn = {.line = p->line | d->m->index << 22, .col = (u16)p->col};
    if (L->local_of[p->name->id]) err(L, &pn, "two parameters are named %.*s", SV(p->name));
    u32 vi = declare(L, p->name, at,
                     p->mode == M_READ  ? (t->pod ? VM_BORROW : VM_BORROW)
                     : p->mode == M_MUT ? VM_MUT
                                        : VM_OWN,
                     &pn);
    L->vars.p[vi].at.root = (i32)vi;
    if (p->mode == M_READ) L->vars.p[vi].once = true;
    if (p->mode == M_READ && !t->pod && L->asg[p->name->id] == L->epoch) {
      L->vars.p[vi].moves = true;
      L->vars.p[vi].at.dc = AC_ANY;
    }
    if (p->mode == M_MUT) L->mutp[L->nmutp++] = vi;
  }
  L->f.nparams = np;
  stmts(L, body);
  if (L->reach) {
    if (L->ret->kind != TY_VOID)
      fail_at(L->d, L->m, d->line, d->col, "%.*s can reach its end without giving back %s", SV(d->name),
              ty_name(L->ret));
    emit_return(L, NULL, NULL);
  }
  ty_need(L->ret);
  u32 nr = L->ret->ncomp;
  for (u32 i = 0; i < L->nmutp; i++) nr += L->vars.p[L->mutp[i]].at.ty->ncomp;
  L->f.rets = arena_alloc(L->ir, nr + 1);
  nr = 0;
  for (u32 i = 0; i < L->ret->ncomp; i++) L->f.rets[nr++] = L->ret->comps[i].ty;
  for (u32 i = 0; i < L->nmutp; i++) {
    Type *t = L->vars.p[L->mutp[i]].at.ty;
    for (u32 c = 0; c < t->ncomp; c++) L->f.rets[nr++] = t->comps[c].ty;
  }
  L->f.nrets = nr;
  if (d->inl) L->f.flags |= FN_INLINE;
  // Few arguments need the functions whose names end in far_; those in math_*.huz are small.
  if (d->m->lib && !d->m->std) {
    bool rare = d->name->len > 4 && !memcmp(d->name->s + d->name->len - 4, "far_", 4);
    L->f.flags |= rare ? FN_NOINLINE | FN_COLD : d->m != g_prelude ? FN_INLINE : 0;
  }
}

static void lower_main(Lower *L) { // top-level statements, or a call of fun main
  Decl *user = NULL;
  bool stm = false;
  Node *first = NULL, **tail = &first;
  static _Thread_local Toks none;
  (void)none;
  L->ret = ty_void;
  for (u32 i = 0; i < g_ndecls; i++) {
    Decl *d = g_decls[i];
    if (d->m != g_mods[0]) continue;
    if (d->kind == D_FUN && d->name == S.main) user = d;
    if (d->kind != D_STMT) continue;
    stm = true;
    bool e;
    *tail = parse_range(L, d->pos, d->end, d->line, &e, false);
    while (*tail) tail = &(*tail)->next;
  }
  if (stm && user)
    fail_at(L->d, user->m, user->line, user->col,
            "this file has both a fun main and statements at the left edge; keep one");
  if (user) {
    if (user->nparams || user->ntparams)
      fail_at(L->d, user->m, user->line, user->col, "main takes no parameters; use args()");
    if (user->ret->kind != TY_VOID && user->ret != g_prim[P_INT])
      fail_at(L->d, user->m, user->line, user->col, "main gives back nothing, or an int exit code");
    if (user->ret->kind == TY_VOID) {
      call_ir(L, IR_CALL, user->fn, NULL, 0, NULL, 0);
    } else {
      u32 r = vr(L, T_I64);
      call_ir(L, IR_CALL, user->fn, NULL, 0, &r, 1);
      rt0(L, RT_exit, 1, r);
      emit(L, IR_TRAP, 0, 0, 0, 0, TRAP_UNREACHABLE);
      L->reach = false;
      return;
    }
  } else if (stm) {
    stmts(L, first);
  } else if (!g_check_only) {
    fail_at(L->d, g_mods[0], 1, 1, "nothing to run: add statements, or a fun main()");
  }
  if (L->reach) emit_return(L, NULL, NULL);
}

IrFunc *lower_fn(Lower *L, u32 i, bool keep) {
  FnInst *fi = fn_at(i);
  Module *m = fi->d ? fi->d->m : g_mods[0];
  jmp_buf jb;
  L->ir = keep ? &L->irkeep : &L->a;
  begin(L, m);
  if (setjmp(jb)) { // the first error ends the work on this function
    for (u32 k = L->vars.n; k-- > 0;)
      if (L->vars.p[k].name) L->local_of[L->vars.p[k].name->id] = L->vars.p[k].shadow;
    return NULL;
  }
  L->d->out = &jb;
  memset(&L->f, 0, sizeof L->f);
  L->tc = (TyCtx){m, L->d, NULL, 0};
  L->fi = fi;
  L->line = 0;
  switch (fi->kind) {
  case FK_USER:
    if (fi->d->bad) return NULL;
    if (fi->d->kind == D_TEST) {
      bool e;
      L->ret = ty_void;
      Node *b = parse_range(L, fi->d->body, fi->d->end, fi->d->body_line, &e, true);
      stmts(L, b);
      if (L->reach) emit_return(L, NULL, NULL);
    } else {
      lower_user(L, fi);
    }
    break;
  case FK_MAIN: lower_main(L); break;
  default: lower_glue(L, fi);
  }
  for (u32 k = L->vars.n; k-- > 0;)
    if (L->vars.p[k].name) L->local_of[L->vars.p[k].name->id] = L->vars.p[k].shadow;
  if (L->sized) known_sizes(L);
  if (L->nacs) { // rewrite alias classes to their merged number
    join_moved(L);
    u8 map[256];
    for (u32 k = 0; k <= L->nacs; k++) map[k] = ac_find(L, (u8)k);
    for (u32 k = 0; k < L->code.n; k++) {
      Ins *q = &L->code.p[k];
      if (q->op == IR_LD || q->op == IR_ST || q->op == IR_LDX || q->op == IR_STX)
        q->x = q->x <= L->nacs ? map[q->x] : 0;
    }
  }
  IrFunc *f = arena_alloc(L->ir, sizeof *f);
  *f = L->f;
  f->index = i;
  f->name = fi->name;
#define OWN(v, from, k)                                                                   \
  do {                                                                                    \
    if ((v).cap < (k)) (v).p = realloc((v).p, ((v).cap = (k) + (k) / 2) * sizeof *(v).p); \
    memcpy((v).p, from, (size_t)(k) * sizeof *(v).p);                                     \
    from = (v).p, (v).n = (k);                                                            \
  } while (0)
#define KEEP(p, n)                                 \
  if (keep) {                                      \
    void *old = p;                                 \
    p = arena_alloc(L->ir, (n) * sizeof *(p) + 8); \
    memcpy(p, old, (n) * sizeof *(p));             \
  }
  f->code = L->code.p;
  f->ncode = L->code.n;
  f->extra = L->extra.p;
  f->nextra = L->extra.n;
  f->vty = L->vty.p;
  f->nvreg = L->vty.n;
  f->lens = L->lens.p;
  f->nlens = L->lens.n;
  f->nlabels = L->labref.n;
  if (ON(ranges) && !g_check_only && !g_optimise) find_safe(f, false); // or else find_safe_all comes later
  if (!keep &&
      f->code !=
          L->code.p) { // while f is compiled, this thread may lower a callee, and find_safe needs its memory again
    OWN(L->code, f->code, f->ncode);
    OWN(L->vty, f->vty, f->nvreg);
  }
  KEEP(f->code, f->ncode);
  KEEP(f->extra, f->nextra);
  KEEP(f->vty, f->nvreg);
  KEEP(f->lens, f->nlens);
#ifdef HUZ_IR_CHECK
  ir_check(f);
#endif
  return f;
}
