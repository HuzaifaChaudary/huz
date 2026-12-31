// ahead.c - ask for map entries before a loop needs them.
//
// A look-up in a map larger than the cache waits for memory, and the processor cannot start the next
// ones early because it does not see far enough ahead. A loop does know what comes: when the key of
// map[key] follows from the loop variable or from the list the loop walks over, each round computes the
// key of a later round as well and starts to load that entry.
//
// This changes nothing but speed. The early key may even be wrong, so it is computed with wrapping
// arithmetic, never traps, and gives up quietly whenever something is not simple. Lists are only read
// inside their bounds. The first and only effect is IR_PREFETCH, which never faults.
#include "lower.h"

#define ROUNDS 32 // how far to look ahead
// Bytes. Smaller maps stay in the 16 MB cache, where asking early costs more than it saves. Measured: a loss of
// 3 to 11% at 18 MB, from -6 to +15% at 26 MB, up to 1.5 times as fast at 36 MB.
#define BIG (20 << 20)

typedef struct { // a value of a later round: a register, or a number whose type may still be open
  Type *ty;
  u32 r;
  bool lit;
  i64 i;
} Early;

typedef struct {
  Type *ty;
  u32 addr;
  i32 off;
} Spot; // something in memory

typedef struct {
  Lower *L;
  Ahead *a;
  u32 i, skip; // the number of the later round; where to go when there is nothing to do

  struct {
    Sym *name;
    Early v;
  } k[32];

  u32 nk, base; // names known so far; the function being followed sees those from base on
  int depth, budget;
} Look;

static bool early(Look *o, Node *n, Type *want, Early *v);

static u32 in_reg(Lower *L, Early *v, Type *t) {
  if (!v->ty) v->ty = t;
  if (v->lit) {
    v->r = iconst(L, v->ty->ir, v->i);
    v->lit = false;
  }
  return v->r;
}

static bool know(Look *o, Sym *s, Early v) {
  for (u32 i = o->nk; i-- > o->base;)
    if (o->k[i].name == s) {
      o->k[i].v = v;
      return true;
    }
  if (o->nk == 32) return false;
  o->k[o->nk].name = s;
  o->k[o->nk++].v = v;
  return true;
}

static bool constant(Look *o, Node *n, Early *v) {
  Lower *L = o->L;
  Decl *d = find_decl(n->sym, L->m);
  if (!d || d->kind != D_CONST || d->bad || const_ready(L, d, n)->ccat != C_INT || d->cty->kind != TY_INT) return false;
  *v = (Early){.ty = d->cty, .lit = true, .i = d->i};
  return true;
}

static bool spot(Look *o, Node *n, Spot *s);

static bool load(Look *o, Spot *s, Early *v) {
  if (s->ty->kind != TY_INT) return false;
  *v = (Early){.ty = s->ty, .r = vr(o->L, s->ty->ir)};
  emit(o->L, IR_LD, s->ty->ir, v->r, s->addr, 0, (u32)s->off);
  return true;
}

static bool name(Look *o, Node *n, Early *v) {
  Lower *L = o->L;
  for (u32 i = o->nk; i-- > o->base;)
    if (o->k[i].name == n->sym) {
      *v = o->k[i].v;
      return true;
    }
  if (o->depth) return constant(o, n, v);
  if (n->sym == o->a->iv) {
    *v = (Early){.ty = o->a->ty, .r = o->i};
    return true;
  }
  if (n->sym == o->a->item) {
    Spot s;
    return spot(o, n, &s) && load(o, &s, v) && know(o, n->sym, *v);
  }
  if (L->asg[n->sym->id] == L->epoch) return false; // changes somewhere in this function
  for (Node *s = o->a->body; s; s = s->next) {      // computed earlier in the same round
    if (s->k != N_LET || s->sym != n->sym) continue;
    if (s->b || s->op || s->fl & NF_BANG || !early(o, s->a, NULL, v)) return false;
    if (!v->ty) in_reg(L, v, g_prim[P_INT]);
    return know(o, n->sym, *v);
  }
  Var *w = find_var(L, n->sym);
  if (!w) return constant(o, n, v);
  if (w->moved || w->at.ty->kind != TY_INT || L->mark[n->sym->id] == L->markno) return false;
  if (w->at.cat == C_INT) {
    *v = (Early){.ty = w->at.ty, .lit = true, .i = w->at.i};
    return true;
  }
  if (w->at.cat != C_REG) return false;
  *v = (Early){.ty = w->at.ty, .r = w->at.r[0]};
  return true;
}

static bool operation(Look *o, Node *n, int op, Node *l, Node *r, Type *want, Early *v) {
  static const u8 IR[TK_COUNT] = {
      [TK_ADD] = IR_ADDW,  [TK_SUB] = IR_SUBW, [TK_MUL] = IR_MULW, [TK_ADDW] = IR_ADDW, [TK_SUBW] = IR_SUBW,
      [TK_MULW] = IR_MULW, [TK_DIV] = IR_DIV,  [TK_REM] = IR_REM,  [TK_AND] = IR_AND,   [TK_OR] = IR_OR,
      [TK_XOR] = IR_XOR,   [TK_SHL] = IR_SHL,  [TK_SHR] = IR_SHR};
  (void)n;
  Lower *L = o->L;
  bool shift = op == TK_SHL || op == TK_SHR, div = op == TK_DIV || op == TK_REM;
  Early a, b;
  if (!IR[op] || !early(o, l, want, &a) || !early(o, r, shift ? NULL : a.ty ? a.ty : want, &b)) return false;
  Type *t = a.ty ? a.ty : shift ? NULL : b.ty;
  if (!t) return false;
  if (!shift && b.ty && b.ty != t) return false;
  if ((shift || div) && !b.lit) return false; // only by known amounts, so that nothing can trap
  if (div && b.i < 1) return false;
  if (shift && (b.i < 0 || b.i >= ty_size(t->ir) * 8)) return false;
  int fl = shift || div ? F_SAFE : 0;
  u32 x = in_reg(L, &a, t);
  *v = (Early){.ty = t};
  if (div && !(b.i & (b.i - 1)) && b.i == (i32)b.i && !ty_is_signed(t->ir)) { // by a power of two
    v->r = op == TK_REM ? op2i(L, IR_AND, t->ir, x, (i32)b.i - 1, 0)
                        : op2i(L, IR_SHR, t->ir, x, __builtin_ctzll((u64)b.i), F_SAFE);
    return true;
  }
  v->r = b.lit && b.i == (i32)b.i ? op2i(L, IR[op], t->ir, x, (i32)b.i, fl)
                                  : op2(L, IR[op], t->ir, x, in_reg(L, &b, t), fl);
  return true;
}

// Follow a function that only computes: assignments and one result.
static bool follow(Look *o, Decl *d, Node *n, Early *v) {
  Lower *L = o->L;
  if (d->bad || d->m != L->m || d->ntparams || d->nparams > 6 || n->n != d->nparams || !d->ret ||
      d->ret->kind != TY_INT)
    return false;
  if (o->depth >= 3 || d->end - d->body > 1000) return false;
  Early arg[6];
  u32 k = 0;
  for (Node *x = n->b; x; x = x->next, k++) {
    Param *p = &d->params[k];
    if (x->k == N_NAMED || p->mode != M_READ || p->ty->kind != TY_INT || !early(o, x, p->ty, &arg[k])) return false;
    in_reg(L, &arg[k], p->ty);
  }
  Node *body = read_body(L, d);
  u32 nk = o->nk, base = o->base;
  o->base = nk;
  o->depth++;
  bool ok = false, going = body != NULL;
  for (u32 i = 0; i < k && going; i++) going = know(o, d->params[i].name, arg[i]);
  for (Node *s = body; s && going; s = s->next) {
    Early e;
    switch (s->k) {
    case N_LET:
      going = !s->b && !s->op && !(s->fl & NF_BANG) && early(o, s->a, NULL, &e);
      if (going) {
        in_reg(L, &e, g_prim[P_INT]);
        going = know(o, s->sym, e);
      }
      break;
    case N_SET: {
      Early was;
      going = s->a->k == N_ID && name(o, s->a, &was) &&
              (s->op ? operation(o, s, s->op, s->a, s->b, was.ty, &e) : early(o, s->b, was.ty, &e));
      if (going) {
        in_reg(L, &e, was.ty);
        going = know(o, s->a->sym, e);
      }
      break;
    }
    case N_RET:
      going = false;
      ok = s->a && early(o, s->a, d->ret, v);
      if (ok) in_reg(L, v, d->ret);
      break;
    default: going = false;
    }
  }
  o->nk = nk;
  o->base = base;
  o->depth--;
  return ok;
}

// An element of a list that the loop does not change, or a field of one.
static bool spot(Look *o, Node *n, Spot *s) {
  Lower *L = o->L;
  if (o->depth) return false;
  if (n->k == N_ID && n->sym == o->a->item) {
    Val *l = o->a->list;
    ty_need(l->ty->elem);
    *s = (Spot){.ty = l->ty->elem, .addr = vr(L, T_PTR)};
    emit(L, IR_LEA, T_PTR, s->addr, l->r[0], o->i, s->ty->size); // the later round exists, so the element does
    return true;
  }
  if (n->k == N_IDX && n->a->k == N_ID) {
    Var *w = find_var(L, n->a->sym);
    if (!w || w->moved || w->at.cat != C_REG || w->at.ty->kind != TY_LIST || L->mark[n->a->sym->id] == L->markno)
      return false;
    Early i;
    if (!early(o, n->b, g_prim[P_INT], &i)) return false;
    Type *t = w->at.ty->elem;
    ty_need(t);
    u32 r = in_reg(L, &i, g_prim[P_INT]);
    if (i.ty->kind != TY_INT || ty_size(i.ty->ir) != 8) return false;
    jcc(L, CC_GE, T_U64, r, w->at.r[1], o->skip, F_UNLIKELY);
    *s = (Spot){.ty = t, .addr = vr(L, T_PTR)};
    emit(L, IR_LEA, T_PTR, s->addr, w->at.r[0], r, t->size);
    return true;
  }
  if (n->k == N_FIELD && !n->op) {
    if (!spot(o, n->a, s) || (s->ty->kind != TY_REC && s->ty->kind != TY_TUPLE)) return false;
    for (u32 i = 0; i < s->ty->nfields; i++) {
      Field *f = &s->ty->fields[i];
      if (f->name != n->sym) continue;
      ty_need(f->ty);
      s->ty = f->ty;
      s->off += (i32)f->off;
      return true;
    }
  }
  return false;
}

static bool early(Look *o, Node *n, Type *want, Early *v) {
  Lower *L = o->L;
  if (--o->budget < 0) return false;
  switch (n->k) {
  case N_INT:
    *v = (Early){.ty = want, .lit = true, .i = n->i}; // above INT64_MAX: the same bits
    return true;
  case N_ID: return name(o, n, v);
  case N_BIN: return operation(o, n, n->op, n->a, n->b, want, v);
  case N_NEG:
  case N_INV: {
    Early a;
    if (!early(o, n->a, want, &a) || !a.ty) return false;
    u32 x = in_reg(L, &a, a.ty);
    *v = (Early){.ty = a.ty,
                 .r = n->k == N_NEG ? op2(L, IR_SUBW, a.ty->ir, iconst(L, a.ty->ir, 0), x, 0) : vr(L, a.ty->ir)};
    if (n->k == N_INV) emit(L, IR_NOT, a.ty->ir, v->r, x, 0, 0);
    return true;
  }
  case N_IDX:
  case N_FIELD: {
    Spot s;
    return spot(o, n, &s) && load(o, &s, v);
  }
  case N_WCAST:
  case N_CALL: {
    bool w = n->k == N_WCAST;
    Sym *f = w ? n->sym : n->a->k == N_ID ? n->a->sym : NULL;
    if (!f) return false;
    if (f->prim) { // u64(x): bits that do not fit are lost here, where the real round would stop
      Type *t = g_prim[f->prim - 1];
      Node *x = w ? n->a : n->b;
      if (t->kind != TY_INT || !x || x->next || x->k == N_NAMED) return false;
      Early a;
      if (!early(o, x, NULL, &a)) return false;
      if (a.lit) {
        *v = (Early){.ty = t, .lit = true, .i = a.i};
        return true;
      }
      if (a.ty == t) {
        *v = a;
        return true;
      }
      *v = (Early){.ty = t, .r = vr(L, t->ir)};
      Ins *c = emit(L, IR_CAST, t->ir, v->r, a.r, 0, 0);
      c->x = a.ty->ir;
      c->fl = F_WRAP;
      return true;
    }
    if (w || find_var(L, f)) return false;
    Decl *d = find_decl(f, L->m);
    return d && d->kind == D_FUN && follow(o, d, n, v);
  }
  }
  return false;
}

// Loops with a step, such as for j in a..b by s: xs[j] = 1. If each round lands on another cache line of
// a list that is larger than the cache (`wide`, decided once before the loop), the elements of the
// round after `jump` are fetched now. The address may lie outside the list: a hint cannot fail.
void look_far(Lower *L, Ahead *a, u32 i, u32 jump, u32 wide, bool rev) {
  Look o = {.L = L, .a = a, .skip = new_label(L), .budget = 60};
  u32 code = L->code.n, some = 0;
  jz(L, wide, o.skip, 0);
  o.i = op2(L, rev ? IR_SUBW : IR_ADDW, a->ty->ir, i, jump, 0);
  for (u32 k = 0; k < a->nfar; k++) {
    Node *n = a->far[k];
    Var *w = find_var(L, n->a->sym);
    Early x;
    if (!early(&o, n->b, g_prim[P_INT], &x)) continue;
    u32 at = in_reg(L, &x, g_prim[P_INT]), p = vr(L, T_PTR);
    emit(L, IR_LEA, T_PTR, p, w->at.r[0], at, w->at.ty->elem->size);
    emit(L, IR_PREFETCH, 0, 0, p, 0, 0);
    some++;
  }
  if (some)
    label(L, o.skip);
  else {
    L->code.n = code;
    L->reach = true;
  }
}

// At the start of a round: i counts rounds one by one, up to last (or down to it).
void look_ahead(Lower *L, Ahead *a, u32 i, u32 last, bool rev) {
  int t = a->ty->ir, ut = ty_is_signed(t) ? t + 1 : t;
  for (u32 m = 0; m < a->n; m++) {
    Node *map = a->at[m]->a;
    bool seen = false;
    for (u32 j = 0; j < m; j++) seen |= same_expr(a->at[j]->a, map);
    Var *w = seen ? NULL : find_var(L, map->sym);
    if (!w || w->moved || w->at.cat != C_REG || w->at.ty->kind != TY_MAP) continue;
    Type *kt = w->at.ty->key;
    if (kt->kind != TY_INT) continue;
    u32 code = L->code.n, extra = L->extra.n;
    Look o = {.L = L, .a = a, .skip = new_label(L), .budget = 120};
    Type *en = map_entry(w->at.ty);
    ty_need(en);
    jcci(L, CC_LT, T_I64, w->at.r[2], BIG / ((i32)en->size + 1), o.skip, 0); // a place has an entry and a tag
    u32 x = vr(L, ut), y = vr(L, ut);
    Ins *c = emit(L, IR_CAST, ut, x, i, 0, 0);
    c->x = (u8)t;
    c->fl = F_WRAP;
    c = emit(L, IR_CAST, ut, y, last, 0, 0);
    c->x = (u8)t;
    c->fl = F_WRAP;
    u32 left = rev ? op2(L, IR_SUBW, ut, x, y, 0) : op2(L, IR_SUBW, ut, y, x, 0);
    jcci(L, CC_LT, ut, left, ROUNDS, o.skip, F_UNLIKELY);
    o.i = op2i(L, rev ? IR_SUBW : IR_ADDW, t, i, ROUNDS, 0);
    u32 some = 0;
    for (u32 j = m; j < a->n; j++) {
      if (!same_expr(a->at[j]->a, map)) continue;
      u32 before = L->code.n;
      Early key;
      if (early(&o, a->at[j]->b, kt, &key) && (!key.ty || key.ty == kt)) {
        map_fetch(L, &w->at, in_reg(L, &key, kt));
        some++;
      } else if (!some) {
        L->code.n = before;
        o.nk = 0;
      } // later failures leave a few unused instructions behind
    }
    if (some)
      label(L, o.skip);
    else {
      L->code.n = code;
      L->extra.n = extra;
      L->reach = true;
    }
  }
}
