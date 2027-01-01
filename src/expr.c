// expr.c - expressions, calls, text building and constants.
#include "lower.h"
#include <math.h>

static bool is_num(Type *t) { return t && (t->kind == TY_INT || t->kind == TY_FLOAT); }

static Type *num_hint(Type *want) { // the type that bare numbers take where `want` is needed
  if (want && want->kind == TY_OPT) want = want->elem;
  return is_num(want) ? want : NULL;
}

static bool is_lit(Val *v) { return v->cat == C_INT || v->cat == C_FLT; }

static i64 clamp128(i128 v) { return v > INT64_MAX ? INT64_MAX : v < INT64_MIN ? INT64_MIN : (i64)v; }

static Val with_range(Val v, i128 lo, i128 hi) { // never wider than the type allows
  i64 a, b;
  type_range(v.ty, &a, &b);
  v.lo = lo > a ? clamp128(lo) : a;
  v.hi = hi < b ? clamp128(hi) : b;
  if (v.ty->ir == T_U64 && hi >= INT64_MAX) v.hi = INT64_MAX;
  return v;
}

static Val bool_const(bool b) { return int_val(g_prim[P_BOOL], b); }

static Val bool_reg(Lower *L, u32 r) { return scalar_val(L, g_prim[P_BOOL], r); }

// ---------------------------------------------------------------- optionals, unions, boxes
Val none_of(Lower *L, Type *opt) {
  ty_need(opt);
  u32 *r = regs(L, opt->ncomp);
  for (u32 i = 0; i < opt->ncomp; i++)
    r[i] = ty_is_float(opt->comps[i].ty) ? fconst(L, opt->comps[i].ty, 0) : iconst(L, opt->comps[i].ty, 0);
  Val v = vreg_val(opt, r);
  v.own = true;
  return v;
}

static Val comp_val(Lower *L, Val *v, u32 c, Type *as) { // one scalar component of a value
  Val o = *v;
  if (v->cat == C_REG) {
    o.r = v->r + c;
    o.ty = as;
    return o;
  }
  if (v->cat == C_MEM && !v->slots) {
    if (v->idx) return o.ty = as, o;
    o.off = v->off + (i32)v->ty->comps[c].off;
    o.ty = as;
    return o;
  }
  o = vreg_val(as, to_regs(L, v) + c);
  return o;
}

u32 is_some(Lower *L, Val *v) {
  u32 d;
  if (v->cat == C_MAYBE) {
    d = vr(L, T_BOOL);
    Ins *i = emit(L, IR_CMP, T_PTR, d, v->addr, 0, 0);
    i->x = CC_NE;
    i->fl = F_IMM;
    return d;
  }
  if (v->ty->elem->niche) {
    u32 p;
    if (v->cat == C_REG)
      p = v->r[0];
    else if (v->cat == C_MEM && !v->slots) {
      p = vr(L, T_PTR);
      if (v->idx)
        emit(L, IR_LDX, T_PTR, p, v->addr, v->idx, 0)->x = v->ac;
      else
        emit(L, IR_LD, T_PTR, p, v->addr, 0, (u32)v->off)->x = v->ac;
    } else
      p = to_regs(L, v)[0];
    d = vr(L, T_BOOL);
    Ins *i = emit(L, IR_CMP, T_PTR, d, p, 0, 0);
    i->x = CC_NE;
    i->fl = F_IMM;
    return d;
  }
  u32 k = v->ty->ncomp - 1;
  if (v->cat == C_MEM && !v->slots) {
    d = vr(L, T_BOOL);
    emit(L, IR_LD, T_BOOL, d, v->addr, 0, (u32)(v->off + (i32)v->ty->comps[k].off))->x = v->ac;
    return d;
  }
  return to_regs(L, v)[k];
}

Val payload(Lower *L, Val *v) {
  Type *e = v->ty->elem;
  if (v->cat == C_MAYBE) {
    Val o = *v;
    o.cat = C_MEM;
    o.ty = e;
    type_range(e, &o.lo, &o.hi);
    return o;
  }
  return load_comp_range(L, v, 0, e->ncomp, e);
}

Val unbox(Lower *L, Val *b) {
  u8 near = alias_class(L, b, false), far = b->cat == C_MEM ? near : alias_class(L, b, true);
  Val in = {.ty = b->ty->elem,
            .cat = C_MEM,
            .addr = to_reg(L, b),
            .root = b->root,
            .c0 = b->c0,
            .cn = b->cn,
            .tmp = b->tmp,
            .ac = near,
            .dc = far,
            .hfrom = b->hfrom};
  ty_need(in.ty);
  type_range(in.ty, &in.lo, &in.hi);
  return in;
}

static u32 recast(Lower *L, u32 r, int from, int to) { // same bits, another register type
  if (from == to) return r;
  u32 d = vr(L, to);
  if (from == T_PTR || to == T_PTR) {
    if (from != T_PTR && from != T_I64 && from != T_U64) {
      r = recast(L, r, from, T_I64);
      from = T_I64;
    }
    if (to != T_PTR && to != T_I64 && to != T_U64) {
      r = recast(L, r, from, T_I64);
      from = T_I64;
      emit(L, IR_CAST, to, d, r, 0, 0)->x = T_I64;
      if (L->reach) L->code.p[L->code.n - 1].fl = F_WRAP;
      return d;
    }
    emit(L, IR_BITS, to, d, r, 0, 0)->x = (u8)from;
    return d;
  }
  Ins *i = emit(L, IR_CAST, to, d, r, 0, 0);
  i->x = (u8)from;
  if (!ty_is_float(to)) i->fl = F_WRAP;
  return d;
}

u32 union_tag(Lower *L, Val *u) {
  Val t = comp_val(L, u, 0, g_prim[u->ty->comps[0].ty == T_U8 ? P_U8 : P_INT]);
  return to_reg(L, &t);
}

Val variant_field(Lower *L, Val *u, Variant *w, u32 i) {
  Field *f = &w->fields[i];
  Type *t = f->ty;
  ty_need(t);
  Val o = *u;
  o.ty = t;
  type_range(t, &o.lo, &o.hi);
  o.own = false;
  if (u->cat == C_MEM) {
    o.slots = regs(L, t->ncomp);
    for (u32 k = 0; k < t->ncomp; k++) o.slots[k] = comp_off(u, w->slot[f->comp + k]);
    o.off = 0;
    return o;
  }
  u32 *src = to_regs(L, u);
  o.cat = C_REG;
  o.r = regs(L, t->ncomp);
  bool direct = true;
  for (u32 k = 0; k < t->ncomp; k++) {
    u32 s = w->slot[f->comp + k];
    int from = u->ty->comps[s].ty, to = t->comps[k].ty;
    direct &= from == to;
    o.r[k] = recast(L, src[s], from, to);
  }
  if (u->var && !direct) // the others are new, so these have to be: who sets the field must not change u
    for (u32 k = 0; k < t->ncomp; k++)
      if (o.r[k] == src[w->slot[f->comp + k]])
        mov(L, t->comps[k].ty, o.r[k] = comp_reg(L, &t->comps[k]), src[w->slot[f->comp + k]]);
  o.var = direct && u->var;
  o.root = u->root;
  o.c0 = u->c0;
  o.cn = u->cn;
  return o;
}

void write_home(Lower *L, Var *v) {
  Val at = v->at;
  u32 *home = v->home;
  for (u32 i = 0; i < at.ty->ncomp; i++)
    mov(L, L->vty.p[home[i]], home[i], recast(L, at.r[i], at.ty->comps[i].ty, L->vty.p[home[i]]));
}

// ---------------------------------------------------------------- places
static NORETURN void unknown_name(Lower *L, Node *n, Sym *s) {
  Decl *d = find_decl(s, L->m);
  if (!d) clash(L->d, L->m, n, s);
  if (d && d->kind == D_FUN) err(L, n, "%.*s is a function; call it with %.*s(...)", SV(s), SV(s));
  if (d && d->kind == D_REC) err(L, n, "%.*s is a type; make one with %.*s(...)", SV(s), SV(s));
  if (s->bi) err(L, n, "%.*s is a function; call it with %.*s(...)", SV(s), SV(s));
  err(L, n, "there is nothing named %.*s here", SV(s));
}

static Module *used_module(Lower *L, Sym *s) {
  for (u32 i = 0; i < L->m->uses.n; i++)
    if (L->m->uses.p[i]->name == s) return L->m->uses.p[i];
  return NULL;
}

static Val construct(Lower *L, Node *n, Decl *d, Type *want);

static Val const_val(Lower *L, Decl *d, Node *n) {
  const_ready(L, d, n);
  Val v = {.ty = d->cty, .cat = d->ccat, .root = -1};
  switch (d->ccat) {
  case C_INT:
    v.i = d->i;
    v.lo = d->i;
    v.hi = d->i;
    if (d->cty->ir == T_U64 && d->i < 0) {
      v.lo = 0;
      v.hi = INT64_MAX;
    }
    break;
  case C_FLT: v.f = d->f; break;
  case C_STR:
    v.i = d->cdata;
    v.n = d->clen;
    break;
  default: { // a list of numbers in the program's data
    u32 *r = regs(L, 3);
    r[0] = d->clen ? data_ptr(L, d->cdata, d->clen * d->cty->elem->size, 16) : iconst(L, T_PTR, HUZ_EMPTY);
    r[1] = iconst(L, T_I64, d->clen);
    r[2] = iconst(L, T_I64, 0);
    v = vreg_val(d->cty, r);
  }
  }
  return v;
}

static Val decl_value(Lower *L, Decl *d, Node *n, Type *want) {
  if (d->kind == D_CONST) return const_val(L, d, n);
  if (d->kind == D_VARIANT) return construct(L, n, d, want);
  unknown_name(L, n, d->name);
}

// What x, file.x or Kind.x stands for, if it does not begin with a variable.
Decl *named(Lower *L, Node *n) {
  if (n->k == N_ID) return find_var(L, n->sym) ? NULL : find_decl(n->sym, L->m);
  Node *b = n->a;
  if (n->k != N_FIELD || n->op || b->k != N_ID || find_var(L, b->sym)) return NULL;
  Module *m = used_module(L, b->sym);
  if (m) {
    Decl *d = find_decl(n->sym, m);
    if (!d || d->m != m) err(L, n, "%.*s has nothing named %.*s", SV(b->sym), SV(n->sym));
    return d;
  }
  Decl *k = find_decl(b->sym, L->m);
  if (!k || k->kind != D_KIND) return NULL;
  for (u32 i = 0; i < k->nvars; i++)
    if (k->vars[i]->name == n->sym) return k->vars[i];
  err(L, n, "%.*s has no case %.*s", SV(b->sym), SV(n->sym));
}

static Val at_place(Lower *L, Node *n, bool mut);

static Val field_place(Lower *L, Node *n, bool mut) {
  Node *b = n->a;
  Decl *d = named(L, n);
  if (d) return decl_value(L, d, n, NULL);
  Val v = at_place(L, b, mut);
  v = settle(L, v, b);
  if (!n->op && n->sym == S.it) {
    if (v.ty->kind != TY_BOX) err(L, n, ".it opens a box, but this is %s", ty_name(v.ty));
    return unbox(L, &v);
  }
  while (v.ty->kind == TY_BOX) v = unbox(L, &v);
  ty_need(v.ty);
  Type *t = v.ty;
  if (n->op) {
    if (t->kind != TY_TUPLE) err(L, n, "only tuples have numbered parts, and this is %s", ty_name(t));
    if (n->i < 0 || n->i >= t->nfields) err(L, n, "%s has no part .%lld", ty_name(t), (long long)n->i);
    return load_comp_range(L, &v, t->fields[n->i].comp, 0, t->fields[n->i].ty);
  }
  if ((t->kind == TY_STR || t->kind == TY_LIST || t->kind == TY_MAP) && (n->sym == S.len || n->sym == S.cap)) {
    if (mut) err(L, n, "the length cannot be set; use push, pop, truncate or clear");
    if (v.cat == C_STR) return int_val(g_prim[P_INT], n->sym == S.len ? v.n : 0);
    Val o = comp_val(L, &v, n->sym == S.len ? 1 : 2, g_prim[P_INT]);
    o.own = false;
    o.lo = 0;
    o.hi = 1ll << 47;
    return o;
  }
  if (t->kind == TY_REC)
    for (u32 i = 0; i < t->nfields; i++)
      if (t->fields[i].name == n->sym) return load_comp_range(L, &v, t->fields[i].comp, 0, t->fields[i].ty);
  if (t->kind == TY_OPT) err(L, n, "this may be none; test it with 'if x := ...' before using .%.*s", SV(n->sym));
  err(L, n, "%s has no field %.*s", ty_name(t), SV(n->sym));
}

static Val index_place(Lower *L, Node *n, bool mut, bool fill) { // fill: a missing map entry is created
  Val b = place(L, n->a, mut);
  b = settle(L, b, n->a);
  while (b.ty->kind == TY_BOX) b = unbox(L, &b);
  Type *t = b.ty;
  u32 nh = L->holds.n;
  if (n->b->fl & NF_MUTS) hold(L, &b, NULL);
  if (t->kind == TY_MAP) {
    Val k = ex_to(L, key_node(n->b), t->key);
    L->holds.n = nh;
    if (!mut || !fill) return map_find(L, &b, &k, n->b);
    u32 is_new;
    Val p = map_slot(L, &b, &k, &is_new, n->b);
    u32 old = new_label(L);
    jz(L, is_new, old, 0);
    Val z = default_value(L, t->elem, n);
    store(L, &p, to_regs(L, &z));
    label(L, old);
    return p;
  }
  if (t->kind != TY_LIST && t->kind != TY_STR) err(L, n, "%s cannot be indexed", ty_name(t));
  Val i = settle(L, ex(L, n->b, NULL), n->b);
  L->holds.n = nh;
  if (i.ty->kind != TY_INT) err(L, n->b, "an index is a whole number, not %s", ty_name(i.ty));
  if (t->kind == TY_STR && mut) err(L, n, "the bytes of a str cannot be changed one by one; use a [u8] list");
  Type *e = t->kind == TY_STR ? g_prim[P_U8] : t->elem;
  ty_need(e);
  u32 *r = b.cat == C_MEM ? NULL : to_regs(L, &b), p, len = 0;
  bool safe = n->fl & NF_SAFE;
  if (r) {
    p = r[0];
    len = r[1];
  } else {
    emit(L, IR_LD, T_PTR, p = vr(L, T_PTR), b.addr, 0, comp_off(&b, 0))->x = b.ac;
    if (!safe) emit(L, IR_LD, T_I64, len = comp_reg(L, &b.ty->comps[1]), b.addr, 0, comp_off(&b, 1))->x = b.ac;
  }
  u32 ir = to_reg(L, &i);
  if (!safe) {
    if (i.cat == C_INT && i.i < 0) err(L, n->b, "an index cannot be negative");
    emit(L, IR_BOUND, 0, 0, ir, len, 0);
  } else
    emit(L, IR_NOP, 0, 0, ir, 0, 0)->x = 1; // tested in front of the loop, for all its rounds
  Val v = {.ty = e,
           .cat = C_MEM,
           .root = b.root,
           .c0 = b.c0,
           .cn = b.cn,
           .tmp = b.tmp,
           .hfrom = b.hfrom,
           .ac = alias_class(L, &b, false),
           .dc = alias_class(L, &b, true)};
  type_range(e, &v.lo, &v.hi);
  if (e->ncomp == 1 && e->size == (u32)ty_size(e->comps[0].ty)) {
    v.addr = p;
    v.idx = ir;
    if (b.cat == C_REG && (b.var || i.var) &&
        (b.var ? true : i.var)) { /* registers are read right away or after a snapshot */
    }
  } else {
    v.addr = vr(L, T_PTR);
    emit(L, IR_LEA, T_PTR, v.addr, p, ir, e->size);
  }
  return v;
}

static Val at_place(Lower *L, Node *n, bool mut) {
  switch (n->k) {
  case N_ID: {
    u32 vi = L->local_of[n->sym->id];
    if (!vi) {
      Decl *d = find_decl(n->sym, L->m);
      if (!d || (d->kind != D_CONST && d->kind != D_VARIANT)) unknown_name(L, n, n->sym);
      if (mut) err(L, n, "%.*s is a constant", SV(n->sym));
      return decl_value(L, d, n, NULL);
    }
    Var *w = &L->vars.p[--vi];
    if (w->moved) err(L, n, "%.*s was moved away in line %u, so it has no value here", SV(n->sym), w->line);
    Val v = w->at;
    if (w->mode == VM_OWN || w->mode == VM_MUT || w->mode == VM_ITER || v.root == (i32)vi) {
      v.root = (i32)vi;
      v.c0 = 0;
      v.cn = v.ty->ncomp;
    }
    if (v.cat == C_REG) v.var = true;
    if (L->homes) // a part that is being changed under its own name
      for (u32 k = L->vars.n; k-- > vi + 1;)
        if (L->vars.p[k].home && (L->vars.p[k].at.root == (i32)vi || L->vars.p[k].at.root == v.root))
          write_home(L, &L->vars.p[k]);
    if (w->moves && !mut) { // what is taken now must not change when the name is set again
      v.r = own_var_regs(L, &v, v.r).r;
      v.var = false;
    }
    if (mut) {
      if (w->mode == VM_ITER) err(L, n, "%.*s counts the rounds of this loop and cannot be changed", SV(n->sym));
      if (w->mode == VM_BORROW) {
        if (v.root == (i32)vi)
          err(L, n, "%.*s is read-only here; declare the parameter as %.*s! to change it", SV(n->sym), SV(n->sym));
        err(L, n,
            "%.*s only borrows its value; bind it as %.*s! to change it in place, or bind a copy to have your own",
            SV(n->sym), SV(n->sym));
      }
    }
    return v;
  }
  case N_FIELD: return field_place(L, n, mut);
  case N_IDX: return index_place(L, n, mut, true);
  default: {
    Val v = settle(L, ex(L, n, NULL), n);
    if (mut && v.ty->kind != TY_VOID && !v.own) err(L, n, "this is not a variable, so it cannot be changed");
    return v;
  }
  }
}

Val place(Lower *L, Node *n, bool mut) {
  Val v = at_place(L, n, mut);
  if (mut && (n->k == N_ID || n->k == N_FIELD)) check_free(L, &v, n); // not before: another field may be in use
  return v;
}

static Val list_end(Lower *L, Val *l, bool last) { // the first or last element, or none
  Type *e = l->ty->elem, *o = ty_opt(e);
  ty_need(o);
  u32 *r = to_regs(L, l), addr = vr(L, T_PTR), end = new_label(L);
  emit(L, IR_ICONST, T_PTR, addr, 0, 0, 0);
  jcci(L, CC_EQ, T_I64, r[1], 0, end, 0);
  if (!last)
    mov(L, T_PTR, addr, r[0]);
  else
    emit(L, IR_LEA, T_PTR, addr, r[0], op2i(L, IR_SUB, T_I64, r[1], 1, F_SAFE), e->size);
  label(L, end);
  return (Val){.ty = o,
               .cat = C_MAYBE,
               .addr = addr,
               .root = l->root,
               .c0 = l->c0,
               .cn = l->cn,
               .tmp = l->tmp,
               .hfrom = l->hfrom,
               .ac = alias_class(L, l, false),
               .dc = alias_class(L, l, true)};
}

// An optional whose value will change in place: a variable, field or element, m[key], xs.first() or xs.last().
Val optional_place(Lower *L, Node *n) {
  if (n->k == N_IDX) return index_place(L, n, true, false);
  Node *f = n->k == N_CALL && !n->b && n->a->k == N_FIELD && !n->a->op ? n->a : NULL;
  if (!f || (f->sym != S.first && f->sym != S.last)) return place(L, n, true);
  Val l = place(L, f->a, true);
  while (l.ty->kind == TY_BOX) l = unbox(L, &l);
  if (l.ty->kind != TY_LIST) err(L, n, "this is not a variable, so it cannot be changed");
  return list_end(L, &l, f->sym == S.last);
}

Val protect(Lower *L, Val v, Node *later) {
  if (!later || !(later->fl & NF_MUTS) || !v.ty) return v;
  if (v.ty->pod) return snapshot(L, v);
  if (v.cat == C_REG && v.var && v.root < 0) {
    u32 *r = regs(L, v.ty->ncomp);
    for (u32 i = 0; i < v.ty->ncomp; i++) {
      r[i] = comp_reg(L, &v.ty->comps[i]);
      mov(L, v.ty->comps[i].ty, r[i], v.r[i]);
    }
    v.r = r;
    v.var = false;
    if (v.tmp && v.own) L->tmps.p[v.tmp - 1].r = r;
    return v;
  }
  hold(L, &v, NULL);
  return v;
}

// ---------------------------------------------------------------- arithmetic
static const char *op_text(int op) {
  static const char *T[TK_COUNT] = {
      [TK_ADD] = "+",   [TK_SUB] = "-",   [TK_MUL] = "*",   [TK_DIV] = "/",   [TK_REM] = "%",   [TK_ADDW] = "+%",
      [TK_SUBW] = "-%", [TK_MULW] = "*%", [TK_ADDR] = "+~", [TK_SUBR] = "-~", [TK_MULR] = "*~", [TK_AND] = "&",
      [TK_OR] = "|",    [TK_XOR] = "^",   [TK_SHL] = "<<",  [TK_SHR] = ">>",  [TK_EQ] = "==",   [TK_NE] = "!=",
      [TK_LT] = "<",    [TK_LE] = "<=",   [TK_GT] = ">",    [TK_GE] = ">="};
  return T[op] ? T[op] : "?";
}

static void unify(Lower *L, Node *n, int op, Val *a, Val *b) { // one numeric type for both sides
  if (!a->ty && !b->ty) {
    if (a->cat == C_NONE || b->cat == C_NONE) err(L, n, "none has no value to work with");
    if (a->cat == C_FLT && b->cat == C_INT) {
      b->f = b->big ? (double)(u64)b->i : (double)b->i;
      b->cat = C_FLT;
    }
    if (b->cat == C_FLT && a->cat == C_INT) {
      a->f = a->big ? (double)(u64)a->i : (double)a->i;
      a->cat = C_FLT;
    }
    return;
  }
  if (!a->ty && is_lit(a) && is_num(b->ty))
    *a = coerce(L, *a, b->ty, n);
  else if (!b->ty && is_lit(b) && is_num(a->ty))
    *b = coerce(L, *b, a->ty, n);
  if (!a->ty) *a = settle(L, *a, n);
  if (!b->ty) *b = settle(L, *b, n);
  if (a->ty == b->ty) return;
  Type *o = a->ty->kind == TY_OPT ? a->ty : b->ty->kind == TY_OPT ? b->ty : NULL;
  if (o) err(L, n, "one side of %s may be none; unwrap it with 'or', 'if x := ...' or must(...)", op_text(op));
  if (is_num(a->ty) && is_num(b->ty))
    err(L, n, "%s needs two numbers of one type, but got %s and %s; convert one of them", op_text(op), ty_name(a->ty),
        ty_name(b->ty));
  err(L, n, "%s does not work between %s and %s", op_text(op), ty_name(a->ty), ty_name(b->ty));
}

// The four errors below only count in code that can run: if LIMIT > 0: x / LIMIT is fine without a limit.
static Val fold_int(Lower *L, Node *n, int op, Val a, Val b) {
  Type *t = a.ty;
  bool u = t ? t->ir == T_U64 : a.big || b.big;
  i128 x = u ? (i128)(u64)a.i : a.i, y = u ? (i128)(u64)b.i : b.i, r = 0;
  int bits = t ? ty_size(t->ir) * 8 : 64;
  i128 lo = u ? 0 : INT64_MIN, hi = u ? (i128)UINT64_MAX : INT64_MAX;
  if (t && bits < 64) {
    i64 l, h;
    type_range(t, &l, &h);
    lo = l;
    hi = h;
  }
  switch (op) {
  case TK_ADD:
  case TK_ADDW: r = x + y; break;
  case TK_SUB:
  case TK_SUBW: r = x - y; break;
  case TK_MUL:
  case TK_MULW: r = (i128)((unsigned __int128)x * (unsigned __int128)y); break;
  case TK_DIV:
  case TK_REM:
    if (y == 0) {
      if (L->reach && !L->dry) err(L, n, "division by zero");
      y = 1;
    }
    r = op == TK_DIV ? x / y : x % y;
    break;
  case TK_AND: r = x & y; break;
  case TK_OR: r = x | y; break;
  case TK_XOR: r = x ^ y; break;
  case TK_SHL:
  case TK_SHR:
    if (y < 0 || y >= bits) {
      if (L->reach && !L->dry) err(L, n, "shift count out of range");
      y = 0;
    }
    if (op == TK_SHR) {
      r = x >> (int)y;
      break;
    }
    r = (i128)((unsigned __int128)x << (int)y);
    goto wrap;
  default: err(L, n, "%s works on floats only", op_text(op));
  }
  if (op == TK_ADDW || op == TK_SUBW || op == TK_MULW) {
  wrap:;
    u64 m = bits == 64 ? ~0ull : (1ull << bits) - 1, w = (u64)r & m;
    if (!u && lo < 0 && w >> (bits - 1) & 1) w |= ~m;
    r = lo < 0 ? (i128)(i64)w : (i128)w;
  }
  if (r < lo || r > hi) {
    if (!t && r >= 0 && r <= (i128)UINT64_MAX) {
      Val v = int_val(NULL, (i64)(u64)r);
      v.big = true;
      return v;
    }
    if (L->reach && !L->dry) err(L, n, "this overflows %s", t ? ty_name(t) : "int");
    r = 0;
  }
  Val v = int_val(t, (i64)(u64)r);
  v.big = !t && r > INT64_MAX;
  if (u && r > INT64_MAX) {
    v.lo = 0;
    v.hi = INT64_MAX;
  }
  return v;
}

static u32 fn_of(Decl *d) { // library functions are compiled when first used
  static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
  u32 f = __atomic_load_n(&d->fn, __ATOMIC_ACQUIRE);
  if (LIKELY(f)) return f;
  pthread_mutex_lock(&mu);
  if (!(f = d->fn)) {
    FnInst fi = {.kind = FK_USER, .d = d, .ret = d->ret};
    size_t z = d->m->name->len + d->name->len + 2;
    char *nm = malloc(z);
    snprintf(nm, z, "%.*s.%.*s", SV(d->m->name), SV(d->name));
    fi.name = nm;
    f = fn_add(&fi);
    __atomic_store_n(&d->fn, f, __ATOMIC_RELEASE);
  }
  pthread_mutex_unlock(&mu);
  return f;
}

static u32 call_math(Lower *L, Decl *d, u32 n, u32 x, u32 y) { // a library function on f64
  u32 r = vr(L, T_F64);
  call_ir(L, IR_CALL, fn_of(d), (u32[]){x, y}, n, &r, 1);
  L->code.p[L->code.n - 1].x = CALL_QUIET;
  return r;
}

static bool fits_imm(Val *v) { return v->cat == C_INT && v->i == (i32)v->i && !v->big; }

static Val int_op(Lower *L, int op, Type *t, Val *a, Val *b, int fl, i128 lo, i128 hi) {
  u32 r;
  u32 x = to_reg(L, a);
  if (fits_imm(b))
    r = op2i(L, op, t->ir, x, (i32)b->i, fl);
  else
    r = op2(L, op, t->ir, x, to_reg(L, b), fl);
  return with_range(scalar_val(L, t, r), lo, hi);
}

static int log2_of(i64 v) { return v > 0 && (v & (v - 1)) == 0 ? __builtin_ctzll((u64)v) : -1; }

Val arith(Lower *L, Node *n, int op, Val a, Val b) {
  bool shift = op == TK_SHL || op == TK_SHR;
  if (shift) {
    b = settle(L, b, n);
    if (!a.ty && b.cat != C_INT) a = settle(L, a, n);
    if (a.cat == C_FLT || (a.ty && a.ty->kind != TY_INT)) err(L, n, "%s works on whole numbers", op_text(op));
    if (b.ty->kind != TY_INT) err(L, n, "a shift count is a whole number, not %s", ty_name(b.ty));
  } else {
    unify(L, n, op, &a, &b);
  }
  Type *t = a.ty;
  if (a.cat == C_INT && b.cat == C_INT) return fold_int(L, n, op, a, b);
  if (a.cat == C_FLT && b.cat == C_FLT) {
    double r;
    switch (op) {
    case TK_ADD:
    case TK_ADDR: r = a.f + b.f; break;
    case TK_SUB:
    case TK_SUBR: r = a.f - b.f; break;
    case TK_MUL:
    case TK_MULR: r = a.f * b.f; break;
    case TK_DIV: r = a.f / b.f; break;
    case TK_REM: r = fmod(a.f, b.f); break;
    default: err(L, n, "%s does not work on floats", op_text(op));
    }
    if (t && t->ir == T_F32) r = (float)r;
    a.f = r;
    return a;
  }
  if (t->kind == TY_FLOAT) {
    int ir, fl = 0;
    switch (op) {
    case TK_ADDR: fl = F_RELAX; // fall through
    case TK_ADD: ir = IR_FADD; break;
    case TK_SUBR: fl = F_RELAX; // fall through
    case TK_SUB: ir = IR_FSUB; break;
    case TK_MULR: fl = F_RELAX; // fall through
    case TK_MUL: ir = IR_FMUL; break;
    case TK_DIV:
      ir = IR_FDIV;
      if (b.cat == C_FLT) { // dividing by a power of two is an exact multiplication
        int e;
        double m = frexp(fabs(b.f), &e);
        if (m == 0.5 && e > -100 && e < 100) {
          b.f = 1 / b.f;
          ir = IR_FMUL;
        }
      }
      break;
    case TK_REM: {
      u32 x = to_reg(L, &a), y = to_reg(L, &b);
      if (t->ir == T_F32) {
        x = recast(L, x, T_F32, T_F64);
        y = recast(L, y, T_F32, T_F64);
      }
      u32 d = call_math(L, find_decl(sym_c("fmod_"), g_prelude), 2, x, y);
      return scalar_val(L, t, t->ir == T_F32 ? recast(L, d, T_F64, T_F32) : d);
    }
    default: err(L, n, "%s does not work on floats", op_text(op));
    }
    u32 x = to_reg(L, &a), y = to_reg(L, &b);
    return scalar_val(L, t, op2(L, ir, t->ir, x, y, fl));
  }
  if (t->kind != TY_INT) {
    if (t->kind == TY_BOOL && (op == TK_AND || op == TK_OR || op == TK_XOR)) {
      u32 x = to_reg(L, &a), y = to_reg(L, &b);
      return bool_reg(L, op2(L, op == TK_AND ? IR_AND : op == TK_OR ? IR_OR : IR_XOR, T_BOOL, x, y, 0));
    }
    err(L, n, "%s does not work on %s", op_text(op), ty_name(t));
  }
  // Whole numbers. Constants go to the right, and known ranges remove checks.
  if (a.cat == C_INT &&
      (op == TK_ADD || op == TK_MUL || op == TK_ADDW || op == TK_MULW || op == TK_AND || op == TK_OR || op == TK_XOR)) {
    Val x = a;
    a = b;
    b = x;
  }
  i64 tlo, thi;
  type_range(t, &tlo, &thi);
  bool u64s = t->ir == T_U64;
  bool ka = !u64s || a.hi != INT64_MAX, kb = !u64s || b.hi != INT64_MAX; // upper bounds known?
  bool safe = n->fl & NF_SAFE;
  i128 lo, hi;
  int bits = ty_size(t->ir) * 8;
  switch (op) {
  case TK_ADD:
    lo = (i128)a.lo + b.lo;
    hi = (i128)a.hi + b.hi;
    safe |= lo >= tlo && hi <= thi && ka && kb;
    return int_op(L, IR_ADD, t, &a, &b, safe ? F_SAFE : 0, lo, ka && kb ? hi : INT64_MAX);
  case TK_SUB:
    lo = (i128)a.lo - b.hi;
    hi = (i128)a.hi - b.lo;
    safe |= lo >= tlo && hi <= thi && kb;
    if (u64s && !kb) lo = 0;
    return int_op(L, IR_SUB, t, &a, &b, safe ? F_SAFE : 0, lo, ka ? hi : INT64_MAX);
  case TK_MUL: {
    i128 c[4] = {(i128)a.lo * b.lo, (i128)a.lo * b.hi, (i128)a.hi * b.lo, (i128)a.hi * b.hi};
    lo = hi = c[0];
    for (int i = 1; i < 4; i++) {
      if (c[i] < lo) lo = c[i];
      if (c[i] > hi) hi = c[i];
    }
    safe |= lo >= tlo && hi <= thi && ka && kb;
    int k = b.cat == C_INT ? log2_of(b.i) : -1;
    if (k >= 0 && (safe || k == 0)) {
      Val c2 = int_val(t, k);
      return k ? int_op(L, IR_SHL, t, &a, &c2, F_SAFE, lo, hi) : with_range(snapshot(L, a), a.lo, a.hi);
    }
    return int_op(L, IR_MUL, t, &a, &b, safe ? F_SAFE : 0, lo, ka && kb ? hi : INT64_MAX);
  }
  case TK_ADDW:
  case TK_SUBW:
  case TK_MULW: return int_op(L, op == TK_ADDW ? IR_ADDW : op == TK_SUBW ? IR_SUBW : IR_MULW, t, &a, &b, 0, tlo, thi);
  case TK_DIV:
  case TK_REM: {
    if (b.cat == C_INT) {
      if (b.i == 0) {
        if (L->reach && !L->dry) err(L, n, "division by zero");
        b.i = 1;
      }
      bool big = u64s && b.i < 0;
      int k = big ? -1 : log2_of(b.i);
      if (!big && k >= 0 && a.lo >= 0) {
        Val c2 = int_val(t, op == TK_DIV ? k : b.i - 1);
        if (op == TK_DIV)
          return int_op(L, IR_SHR, t, &a, &c2, F_SAFE, a.lo >> k, ka ? a.hi >> k : INT64_MAX >> (k ? k - 1 : 0));
        return int_op(L, IR_AND, t, &a, &c2, 0, 0, b.i - 1);
      }
      safe |= b.i != -1 || a.lo > tlo;
      if (!big && b.i > 0) {
        if (op == TK_DIV) {
          lo = a.lo / b.i;
          hi = ka ? a.hi / b.i : INT64_MAX;
        } else {
          lo = a.lo >= 0 ? 0 : -(b.i - 1);
          hi = b.i - 1;
          if (a.lo >= 0 && ka && a.hi < hi) hi = a.hi;
        }
      } else {
        lo = tlo;
        hi = thi;
      }
      return int_op(L, op == TK_DIV ? IR_DIV : IR_REM, t, &a, &b, safe ? F_SAFE : 0, lo, hi);
    }
    safe |= b.lo > 0;
    lo = tlo;
    hi = thi;
    if (a.lo >= 0 && b.lo >= 0) {
      lo = 0;
      hi = op == TK_REM && kb && (!ka || b.hi - 1 < a.hi) ? b.hi - 1 : a.hi;
    }
    return int_op(L, op == TK_DIV ? IR_DIV : IR_REM, t, &a, &b, safe ? F_SAFE : 0, lo, hi);
  }
  case TK_AND:
    lo = tlo;
    hi = thi;
    if (b.cat == C_INT && b.i >= 0) {
      lo = 0;
      hi = b.i;
      if (a.lo >= 0 && ka && a.hi < hi) hi = a.hi;
    } else if (a.lo >= 0 && b.lo >= 0) {
      lo = 0;
      hi = ka && (!kb || a.hi < b.hi) ? a.hi : b.hi;
    }
    return int_op(L, IR_AND, t, &a, &b, 0, lo, hi);
  case TK_OR:
  case TK_XOR:
    lo = tlo;
    hi = thi;
    if (a.lo >= 0 && b.lo >= 0 && ka && kb) {
      u64 m = (u64)(a.hi | b.hi);
      lo = 0;
      hi = m ? (i128)(~0ull >> __builtin_clzll(m)) : 0;
    }
    return int_op(L, op == TK_OR ? IR_OR : IR_XOR, t, &a, &b, 0, lo, hi);
  case TK_SHL:
  case TK_SHR: {
    if (b.cat == C_INT) {
      if (b.i < 0 || b.i >= bits) {
        if (L->reach && !L->dry) err(L, n, "shift count out of range");
        b.i = 0;
      }
      if (op == TK_SHL) {
        lo = tlo;
        hi = thi;
        if (a.lo >= 0 && ka && ((i128)a.hi << b.i) <= thi) {
          lo = (i128)a.lo << b.i;
          hi = (i128)a.hi << b.i;
        }
        return int_op(L, IR_SHL, t, &a, &b, F_SAFE, lo, hi);
      }
      if (u64s && !ka) {
        lo = 0;
        hi = b.i ? (i128)(UINT64_MAX >> b.i) : INT64_MAX;
      } else {
        lo = a.lo >> b.i;
        hi = a.hi >> b.i;
      }
      return int_op(L, IR_SHR, t, &a, &b, F_SAFE, lo, hi);
    }
    safe = b.lo >= 0 && b.hi < bits;
    u32 c = to_reg(L, &b);
    if (b.ty != t) {
      u32 d = vr(L, t->ir);
      Ins *i = emit(L, IR_CAST, t->ir, d, c, 0, 0);
      i->x = b.ty->ir;
      i->fl = safe ? F_SAFE : 0;
      c = d;
    }
    lo = tlo;
    hi = thi;
    if (op == TK_SHR && a.lo >= 0) {
      lo = 0;
      hi = a.hi;
    }
    u32 x = to_reg(L, &a);
    return with_range(scalar_val(L, t, op2(L, op == TK_SHL ? IR_SHL : IR_SHR, t->ir, x, c, safe ? F_SAFE : 0)), lo, hi);
  }
  }
  err(L, n, "%s works on floats only", op_text(op));
}

Val mul_add(Lower *L, Node *n, int op, Val x, Val p, Val q) { // x + p * q or x - p * q, rounded once
  unify(L, n, op, &x, &p);
  if (p.ty && !q.ty) q = coerce(L, q, p.ty, n);
  if (x.cat == C_FLT && p.cat == C_FLT && q.cat == C_FLT) {
    double a = op == TK_SUB ? -p.f : p.f;
    x.f = x.ty && x.ty->ir == T_F32 ? fmaf((float)a, (float)q.f, (float)x.f) : fma(a, q.f, x.f);
    return x;
  }
  u32 a = to_reg(L, &p), b = to_reg(L, &q), c = to_reg(L, &x), d = vr(L, p.ty->ir);
  emit(L, op == TK_ADD ? IR_FMA : IR_FMS, p.ty->ir, d, a, b, c);
  return scalar_val(L, p.ty, d);
}

// x + p * q and x - p * q round once. mul is the product's node. True if it is an inexact float product:
// without x, out gets p and q for mul_add. Else out is the product alone.
bool fused(Lower *L, Node *n, int op, Val *x, Node *mul, Val *out) {
  Type *h = x && is_num(x->ty) ? x->ty : NULL;
  Val p = ex(L, mul->a, h);
  p = protect(L, p, mul->b);
  Val q = ex(L, mul->b, p.ty ? p.ty : h);
  if (p.ty && p.ty->kind == TY_STR) err(L, mul, "* does not work on str");
  unify(L, mul, TK_MUL, &p, &q);
  if (x && x->ty && x->ty->kind == TY_FLOAT && !p.ty) {
    p = coerce(L, p, x->ty, mul);
    q = coerce(L, q, x->ty, mul);
  }
  bool known = p.cat == C_FLT && q.cat == C_FLT;
  if (known || !p.ty || p.ty->kind != TY_FLOAT) {
    *out = arith(L, mul, TK_MUL, p, q);
    if (!known || fma(p.f, q.f, -out->f) == 0) return false;
  }
  if (x) {
    *out = mul_add(L, n, op, *x, p, q);
    return true;
  }
  out[0] = p;
  out[1] = q;
  return true;
}

static bool is_mul(Node *n) { return n->k == N_BIN && n->op == TK_MUL; }

static bool texty(Lower *L, Node *n) { // surely a str?
  if (n->k == N_STR || n->k == N_INTERP) return true;
  if (n->k == N_BIN && n->op == TK_ADD) return texty(L, n->a) || texty(L, n->b);
  if (n->k == N_ID || n->k == N_FIELD) {
    if (n->k == N_ID && !find_var(L, n->sym)) return false;
    Type *t = n->k == N_ID ? find_var(L, n->sym)->at.ty : NULL;
    return t && t->kind == TY_STR;
  }
  return false;
}

static Val build_text(Lower *L, Node *n);
static Val compare(Lower *L, Node *n);

// A number whose type was open is evaluated again as a t: ~1, 1 << 40 and 200 +% 100 depend on the type.
static Val retype(Lower *L, Node *n, Val v, Type *t) {
  return is_lit(&v) && !v.ty && is_num(t) && (n->k == N_BIN || n->k == N_INV) ? coerce(L, ex(L, n, t), t, n) : v;
}

static Val binary(Lower *L, Node *n, Type *want) {
  int op = n->op;
  if (op >= TK_EQ && op <= TK_GE) return compare(L, n);
  Type *h = num_hint(want);
  bool shift = op == TK_SHL || op == TK_SHR;
  u32 nh = L->holds.n;
  if (op == TK_ADD && texty(L, n)) { // text: append everything to one new buffer
    Val d = build_text(L, n);
    add_tmp(L, &d);
    return d;
  }
  if ((op == TK_ADD || op == TK_SUB) && is_mul(n->b)) {
    Val x = ex(L, n->a, h), r;
    x = protect(L, x, n->b);
    if (x.cat == C_MEM && x.ty->pod) x = snapshot(L, x);
    bool done = fused(L, n, op, &x, n->b, &r);
    L->holds.n = nh;
    return done ? r : arith(L, n, op, x, r);
  }
  if ((op == TK_ADD || op == TK_SUB) && is_mul(n->a)) {
    Val pq[2];
    if (!fused(L, n, op, NULL, n->a, pq)) {
      Val x = protect(L, pq[0], n->b), y = ex(L, n->b, x.ty ? x.ty : h);
      return arith(L, n, op, x, y);
    }
    for (int i = 0; i < 2; i++)
      if (pq[i].cat == C_MEM || (n->b->fl & NF_MUTS)) pq[i] = snapshot(L, pq[i]);
    Val c = ex(L, n->b, pq[0].ty ? pq[0].ty : h);
    unify(L, n, op, &pq[0], &c);
    if (op == TK_SUB) { // p * q - c is p * q + (-c)
      if (c.cat == C_FLT)
        c.f = -c.f;
      else {
        u32 x = to_reg(L, &c), m = vr(L, c.ty->ir);
        emit(L, IR_FNEG, c.ty->ir, m, x, 0, 0);
        c = scalar_val(L, c.ty, m);
      }
    }
    return mul_add(L, n, TK_ADD, c, pq[0], pq[1]);
  }
  Val a = ex(L, n->a, h);
  if (op == TK_ADD && a.ty && a.ty->kind == TY_STR) { // text again, found out later
    Val d;
    if (a.own && a.tmp)
      d = a;
    else {
      Node lit = {.k = N_FMT, .op = 77, .line = n->line, .col = n->col, .n = UINT32_MAX, .d = (Node *)&a};
      d = build_text(L, &lit);
    }
    str_append(L, &d, n->b);
    if (!d.tmp) add_tmp(L, &d);
    return d;
  }
  a = protect(L, a, n->b);
  if (a.cat == C_MEM && a.ty->pod) a = snapshot(L, a);
  Val b = ex(L, n->b, shift ? NULL : a.ty ? a.ty : h);
  L->holds.n = nh;
  if (!shift) a = retype(L, n->a, a, b.ty);
  if (h && h->kind == TY_INT && (shift || (op >= TK_ADDW && op <= TK_MULW))) { // the result depends on the width
    if (is_lit(&a) && !a.ty) a = coerce(L, a, h, n->a);
    if (is_lit(&b) && !b.ty && !shift) b = coerce(L, b, h, n->b);
  }
  return arith(L, n, op, a, b);
}

// ---------------------------------------------------------------- comparisons and conditions
typedef struct {
  bool scalar;
  int cc, ty;
  u32 a, b;
  i32 imm;
  bool is_imm;
  Val v;
} Cmp;

static int swap_cc(int cc) {
  return cc == CC_LT ? CC_GT : cc == CC_GT ? CC_LT : cc == CC_LE ? CC_GE : cc == CC_GE ? CC_LE : cc;
}

static u32 as_int(Lower *L, u32 flag) {
  u32 d = vr(L, T_I64);
  emit(L, IR_CAST, T_I64, d, flag, 0, 0)->x = T_BOOL;
  return d;
}

static Cmp compare_parts(Lower *L, Node *n) {
  int cc = n->op - TK_EQ; // same order as IrCc
  u32 nh = L->holds.n;
  Val a = ex(L, n->a, NULL);
  a = protect(L, a, n->b);
  if (a.cat == C_MEM && a.ty->pod) a = snapshot(L, a);
  Val b = ex(L, n->b, a.ty);
  L->holds.n = nh;
  a = retype(L, n->a, a, b.ty);
  Cmp c = {.cc = cc};
  if (a.cat == C_NONE || b.cat == C_NONE) {
    Val *v = a.cat == C_NONE ? &b : &a;
    if (v->cat == C_NONE) err(L, n, "none compared with none");
    if (v->ty->kind != TY_OPT) err(L, n, "%s is never none", ty_name(v->ty));
    if (cc > CC_NE) err(L, n, "none has no order");
    u32 s = is_some(L, v);
    c.v = cc == CC_NE ? bool_reg(L, s) : bool_reg(L, op2i(L, IR_XOR, T_BOOL, s, 1, 0));
    if (cc == CC_NE && v->cat == C_REG && v->var) c.v.var = true; // it may be the flag in the variable itself
    return c;
  }
  if (a.cat == C_EMPTY && b.ty) a = coerce(L, a, b.ty, n->a);
  if (b.cat == C_EMPTY && a.ty) b = coerce(L, b, a.ty, n->b);
  if (a.ty && b.ty && a.ty != b.ty && cc <= CC_NE) { // T? against T
    if (a.ty->kind == TY_OPT && a.ty->elem == b.ty)
      b = coerce(L, b, a.ty, n->b);
    else if (b.ty->kind == TY_OPT && b.ty->elem == a.ty)
      a = coerce(L, a, b.ty, n->a);
  }
  if (a.ty && a.ty->kind == TY_OPT && !b.ty) b = coerce(L, b, a.ty, n->b);
  if (b.ty && b.ty->kind == TY_OPT && !a.ty) a = coerce(L, a, b.ty, n->a);
  unify(L, n, n->op, &a, &b);
  if (is_lit(&a) && is_lit(&b)) {
    bool r = false;
    if (a.cat == C_FLT)
      r = cc == CC_EQ   ? a.f == b.f
          : cc == CC_NE ? a.f != b.f
          : cc == CC_LT ? a.f < b.f
          : cc == CC_LE ? a.f <= b.f
          : cc == CC_GT ? a.f > b.f
                        : a.f >= b.f;
    else {
      bool u = a.ty ? a.ty->ir == T_U64 : a.big || b.big;
      int o = u ? ((u64)a.i > (u64)b.i) - ((u64)a.i < (u64)b.i) : (a.i > b.i) - (a.i < b.i);
      r = cc == CC_EQ   ? o == 0
          : cc == CC_NE ? o != 0
          : cc == CC_LT ? o < 0
          : cc == CC_LE ? o <= 0
          : cc == CC_GT ? o > 0
                        : o >= 0;
    }
    c.v = bool_const(r);
    return c;
  }
  Type *t = a.ty;
  ty_need(t);
  if (t->kind == TY_INT || t->kind == TY_FLOAT || t->kind == TY_BOOL) {
    if (t->kind == TY_BOOL && cc > CC_NE) { // false comes before true
      a = scalar_val(L, g_prim[P_INT], as_int(L, to_reg(L, &a)));
      b = scalar_val(L, g_prim[P_INT], as_int(L, to_reg(L, &b)));
      t = g_prim[P_INT];
    }
    if (a.cat == C_INT) {
      Val x = a;
      a = b;
      b = x;
      c.cc = swap_cc(cc);
    }
    if (t->kind == TY_INT && b.cat == C_INT && !(t->ir == T_U64 && b.i < 0)) { // decided by the ranges alone?
      bool ka = t->ir != T_U64 || a.hi != INT64_MAX;
      int known = -1;
      switch (c.cc) {
      case CC_LT:
        if (ka && a.hi < b.i)
          known = 1;
        else if (a.lo >= b.i)
          known = 0;
        break;
      case CC_LE:
        if (ka && a.hi <= b.i)
          known = 1;
        else if (a.lo > b.i)
          known = 0;
        break;
      case CC_GT:
        if (a.lo > b.i)
          known = 1;
        else if (ka && a.hi <= b.i)
          known = 0;
        break;
      case CC_GE:
        if (a.lo >= b.i)
          known = 1;
        else if (ka && a.hi < b.i)
          known = 0;
        break;
      }
      if (known >= 0) {
        c.v = bool_const(known);
        return c;
      }
    }
    c.scalar = true;
    c.ty = t->ir;
    c.a = to_reg(L, &a);
    if (fits_imm(&b)) {
      c.is_imm = true;
      c.imm = (i32)b.i;
    } else
      c.b = to_reg(L, &b);
    return c;
  }
  if (cc > CC_NE) {
    if (!ordered(t)) err(L, n, "%s has no order", ty_name(t));
    u32 *x = to_regs(L, &a), *y = to_regs(L, &b);
    c.scalar = true;
    c.ty = T_I64;
    c.a = t->kind == TY_STR ? rt1(L, RT_str_cmp, T_I64, 4, x[0], x[1], y[0], y[1]) : order(L, t, x, y);
    c.is_imm = true;
    return c;
  }
  u32 e = equal(L, t, to_regs(L, &a), to_regs(L, &b));
  c.v = bool_reg(L, cc == CC_EQ ? e : op2i(L, IR_XOR, T_BOOL, e, 1, 0));
  return c;
}

static u32 cmp_reg(Lower *L, Cmp *c) {
  u32 d = vr(L, T_BOOL);
  Ins *i = emit(L, IR_CMP, c->ty, d, c->a, c->is_imm ? (u32)c->imm : c->b, 0);
  i->x = (u8)c->cc;
  i->fl = c->is_imm ? F_IMM : 0;
  return d;
}

static Val compare(Lower *L, Node *n) {
  Cmp c = compare_parts(L, n);
  return c.scalar ? bool_reg(L, cmp_reg(L, &c)) : c.v;
}

static void branch(Lower *L, Val v, u32 lt, u32 lf, u32 fall) {
  if (v.cat == C_INT) {
    u32 to = v.i ? lt : lf;
    if (to != fall)
      jmp(L, to);
    else
      refer(L, to);
    return;
  }
  u32 r = to_reg(L, &v);
  if (fall == lt)
    jz(L, r, lf, 0);
  else {
    jnz(L, r, lt, 0);
    if (fall != lf) jmp(L, lf);
  }
}

// x in a..b is a <= x and x < b, with x looked at once.
typedef struct {
  Val x;
  Node held, part[3];
} Within;

static Node *within(Lower *L, Node *n, Within *w) {
  Node *g = n->b;
  u32 t0 = L->tmps.n;
  w->x = ex(L, n->a, NULL);
  if (w->x.ty && !is_num(w->x.ty)) err(L, n->a, "a range holds numbers, not %s", ty_name(w->x.ty));
  if (w->x.ty) w->x = snapshot(L, w->x);
  flush_tmps(L, t0); // before the comparisons jump away
  w->held = (Node){.k = N_FMT, .op = 77, .line = n->a->line, .col = n->a->col, .d = (Node *)&w->x};
  w->part[0] = (Node){.k = N_BIN, .op = TK_GE, .line = g->a->line, .col = g->a->col, .a = &w->held, .b = g->a};
  w->part[1] = (Node){.k = N_BIN,
                      .op = g->fl & NF_INCL ? TK_LE : TK_LT,
                      .line = g->b->line,
                      .col = g->b->col,
                      .a = &w->held,
                      .b = g->b};
  w->part[2] = (Node){.k = N_ANDAND, .line = n->line, .col = n->col, .a = &w->part[0], .b = &w->part[1]};
  return &w->part[2];
}

void cond(Lower *L, Node *n, u32 lt, u32 lf, u32 fall) {
  u32 t0 = L->tmps.n;
  switch (n->k) {
  case N_NOT: cond(L, n->a, lf, lt, fall); return;
  case N_ANDAND: {
    u32 mid = new_label(L);
    cond(L, n->a, mid, lf, mid);
    label(L, mid);
    if (!L->reach) return; // the left side is known to be false
    u32 mv = L->nmoves;
    cond(L, n->b, lt, lf, fall);
    if (L->nmoves != mv) err(L, n->b, "a value cannot be moved away inside the right side of and/or");
    return;
  }
  case N_OROR: {
    int k = n->a->k;
    if (k == N_ID || k == N_IDX || k == N_FIELD || k == N_CALL || k == N_PICKX || k == N_IFX)
      break; // may be `optional or default`
    u32 mid = new_label(L);
    cond(L, n->a, lt, mid, mid);
    label(L, mid);
    if (!L->reach) return;
    u32 mv = L->nmoves;
    cond(L, n->b, lt, lf, fall);
    if (L->nmoves != mv) err(L, n->b, "a value cannot be moved away inside the right side of and/or");
    return;
  }
  case N_IN: {
    if (n->b->k != N_RANGE) break;
    Within w;
    cond(L, within(L, n, &w), lt, lf, fall);
    return;
  }
  case N_BIN:
    if (n->op >= TK_EQ && n->op <= TK_GE) {
      Cmp c = compare_parts(L, n);
      if (c.scalar && L->tmps.n == t0) {
        u32 b = c.is_imm ? (u32)c.imm : c.b;
        int im = c.is_imm ? F_IMM : 0;
        if (fall == lt)
          jcc(L, c.cc, c.ty, c.a, b, lf, F_NOT | im);
        else {
          jcc(L, c.cc, c.ty, c.a, b, lt, im);
          if (fall != lf) jmp(L, lf);
        }
        return;
      }
      Val v = c.scalar ? bool_reg(L, cmp_reg(L, &c)) : c.v;
      flush_tmps(L, t0);
      branch(L, v, lt, lf, fall);
      return;
    }
    break;
  }
  Val v = ex_to(L, n, g_prim[P_BOOL]);
  if (L->tmps.n > t0) {
    if (v.cat == C_MEM) v = snapshot(L, v);
    flush_tmps(L, t0);
  }
  branch(L, v, lt, lf, fall);
}

// ---------------------------------------------------------------- values that depend on a condition
static bool borrows(Lower *L, Node *n) { // a place or a literal: nothing new is made
  switch (n->k) {
  case N_STR:
  case N_NONE: return true;
  case N_ID: {
    Var *v = find_var(L, n->sym);
    return v || find_decl(n->sym, L->m);
  }
  case N_FIELD:
  case N_SLICE: return borrows(L, n->a);
  case N_IDX: return borrows(L, n->a);
  }
  return false;
}

static bool simple_value(Lower *L, Node *n) {
  if (n->k == N_INT || n->k == N_FLT || n->k == N_BOOL) return true;
  if (n->k != N_ID) return false;
  Var *v = find_var(L, n->sym);
  return v && !v->moved && v->at.ty && v->at.ty->ncomp == 1 && v->at.ty->pod && v->at.cat != C_MEM;
}

static Val result_regs(Lower *L, Type *t) {
  ty_need(t);
  Val d = vreg_val(t, regs(L, t->ncomp));
  for (u32 i = 0; i < t->ncomp; i++) d.r[i] = comp_reg(L, &t->comps[i]);
  return d;
}

static void deliver(Lower *L, Val *dst, Val v, Node *n, bool borrow) { // put one arm's value into dst
  bool isvar = v.cat == C_REG && v.var;
  u32 *r;
  if (v.ty->pod || borrow)
    r = to_regs(L, &v);
  else if (v.own || v.cat == C_STR)
    r = consume(L, &v, n);
  else {
    r = whole_var(L, &v) && L->vars.p[v.root].mode == VM_OWN ? consume(L, &v, n) : copy_regs(L, v.ty, to_regs(L, &v));
  }
  L->noretarget = isvar;
  store(L, dst, r);
  L->noretarget = false;
}

static Val if_expr(Lower *L, Node *n, Type *want) {
  if (simple_value(L, n->b) && simple_value(L, n->c) && !(want && want->kind == TY_OPT)) { // no jump needed
    Val c = ex_to(L, n->a, g_prim[P_BOOL]);
    Val a = ex(L, n->b, want), b = ex(L, n->c, a.ty ? a.ty : want);
    if (!a.ty && b.ty)
      a = coerce(L, a, b.ty, n->b);
    else if (!b.ty && a.ty)
      b = coerce(L, b, a.ty, n->c);
    if (!a.ty && !b.ty) {
      Type *h = num_hint(want);
      if (h) {
        a = coerce(L, a, h, n->b);
        b = coerce(L, b, h, n->c);
      } else {
        unify(L, n, TK_EQ, &a, &b);
        a = settle(L, a, n->b);
        b = settle(L, b, n->c);
      }
    }
    if (a.ty != b.ty)
      err(L, n->c, "both sides of an if need one type, but got %s and %s", ty_name(a.ty), ty_name(b.ty));
    if (c.cat == C_INT) return c.i ? a : b;
    if (a.ty->ncomp != 1) goto jumps;
    u32 cr = to_reg(L, &c), x = to_reg(L, &a), y = to_reg(L, &b), d = comp_reg(L, &a.ty->comps[0]);
    emit(L, IR_SEL, a.ty->comps[0].ty, d, cr, x, y);
    Val v = scalar_val(L, a.ty, d);
    if (a.ty->kind == TY_INT) {
      v.lo = a.lo < b.lo ? a.lo : b.lo;
      v.hi = a.hi > b.hi ? a.hi : b.hi;
    }
    return v;
  }
jumps:;
  u32 yes = new_label(L), no = new_label(L);
  Exits x = {0};
  cond(L, n->a, yes, no, yes);
  u8 *before = moved_now(L);
  bool borrow = borrows(L, n->b) && borrows(L, n->c),
       fixed = true; // fixed: literals and cases without contents, which nobody owns
  Val dst = {.root = -1}, first = {0};
  for (int side = 0; side < 2; side++) {
    Node *e = side ? n->c : n->b;
    set_moved(L, before);
    label(L, side ? no : yes);
    u32 t0 = L->tmps.n;
    Val v = dst.ty ? ex_to(L, e, dst.ty) : ex(L, e, want);
    if (!v.ty) { // a bare number takes the type that is wanted here
      Type *h = num_hint(want);
      v = is_lit(&v) && h ? coerce(L, v, h, e) : want ? coerce(L, v, want, e) : settle(L, v, e);
    }
    if (!dst.ty) {
      if (want && v.ty != want && (want->kind == TY_OPT || !v.ty)) v = coerce(L, v, want, e);
      if (v.ty->kind == TY_VOID && L->reach) err(L, e, "this gives no value");
      if (v.ty->kind == TY_VOID) {
        if (!want) err(L, e, "write the type of this value");
        v = coerce(L, v, want, e);
      }
      dst = result_regs(L, v.ty);
      first = v;
    } else if (borrow && !v.ty->pod && first.root >= 0 && v.root >= 0 && first.root != v.root) {
      err(L, n, "the two sides borrow from different variables; write copy on both");
    }
    fixed &= v.own || v.cat == C_STR || e->k == N_NONE;
    deliver(L, &dst, v, e, borrow);
    if (borrow && !v.ty->pod && v.root >= 0) {
      dst.root = v.root;
      dst.c0 = 0;
      dst.cn = L->vars.p[v.root].at.ty->ncomp;
      dst.dc = alias_class(L, &v, false);
    }
    flush_tmps(L, t0);
    branch_exit(L, &x);
  }
  join(L, &x);
  if (!borrow || fixed) add_tmp(L, &dst);
  return dst;
}

static Val or_default(Lower *L, Node *n, Val a) { // optional or default
  Type *e = a.ty->elem;
  ty_need(e);
  bool borrow = !a.own && !e->pod && borrows(L, n->b);
  Val dst = result_regs(L, e), p;
  Exits x = {0};
  u32 none = new_label(L), t0 = L->tmps.n;
  jz(L, is_some(L, &a), none, 0);
  u8 *before = moved_now(L);
  p = payload(L, &a);
  p.own = a.own;
  if (a.own && !e->pod && a.tmp) L->tmps.p[a.tmp - 1].live = false; // moves on, or is none
  if (a.own && !e->pod)
    store(L, &dst, to_regs(L, &p));
  else
    deliver(L, &dst, p, n->a, borrow);
  if (borrow) {
    dst.root = p.root;
    dst.c0 = p.c0;
    dst.cn = p.cn;
    dst.tmp = p.tmp;
    dst.dc = alias_class(L, &p, false);
  }
  branch_exit(L, &x);
  set_moved(L, before);
  label(L, none);
  Val b = ex_to(L, n->b, e);
  if (borrow && b.root >= 0 && b.root != p.root)
    err(L, n->b, "the default borrows from another variable; write copy on both sides");
  if (L->reach) deliver(L, &dst, b, n->b, borrow);
  flush_tmps(L, t0);
  branch_exit(L, &x);
  join(L, &x);
  if (!borrow) {
    dst.tmp = 0;
    add_tmp(L, &dst);
  }
  return dst;
}

static bool known(Lower *L, Node *n) { // does ex() compute it right now? It does not compare texts.
  switch (n->k) {
  case N_INT:
  case N_FLT:
  case N_BOOL: return true;
  case N_ID: {
    Decl *d = named(L, n);
    return d && d->kind == D_CONST && const_ready(L, d, n)->ccat != C_STR;
  }
  case N_NOT:
  case N_NEG:
  case N_INV: return known(L, n->a);
  case N_BIN:
  case N_ANDAND:
  case N_OROR: return known(L, n->a) && known(L, n->b);
  }
  return false;
}

static Val bool_value(Lower *L, Node *n) { // and/or/not as a value
  if (known(L, n)) {
    Val a = ex_to(L, n->a, g_prim[P_BOOL]);
    if (n->k == N_NOT) return bool_const(!a.i);
    return !a.i == (n->k == N_ANDAND) ? a : ex_to(L, n->b, g_prim[P_BOOL]);
  }
  u32 d = vr(L, T_BOOL), yes = new_label(L), no = new_label(L), end = new_label(L);
  cond(L, n, yes, no, yes);
  label(L, yes);
  emit(L, IR_ICONST, T_BOOL, d, 0, 1, 0);
  jmp(L, end);
  label(L, no);
  emit(L, IR_ICONST, T_BOOL, d, 0, 0, 0);
  label(L, end);
  return bool_reg(L, d);
}

// ---------------------------------------------------------------- making values
Val default_value(Lower *L, Type *t, Node *n) {
  ty_need(t);
  switch (t->kind) {
  case TY_INT:
  case TY_BOOL: return int_val(t, 0);
  case TY_FLOAT: return (Val){.ty = t, .cat = C_FLT, .root = -1};
  case TY_STR:
  case TY_LIST:
  case TY_MAP: {
    u32 *r = regs(L, 3);
    r[0] = iconst(L, T_PTR, HUZ_EMPTY); // never null, never followed
    r[1] = iconst(L, T_I64, 0);
    r[2] = iconst(L, T_I64, 0);
    Val v = vreg_val(t, r);
    v.own = true;
    return v;
  }
  case TY_OPT: return none_of(L, t);
  case TY_REC:
  case TY_TUPLE: {
    u32 *r = regs(L, t->ncomp);
    for (u32 i = 0; i < t->nfields; i++) {
      Val f = default_value(L, t->fields[i].ty, n);
      memcpy(r + t->fields[i].comp, to_regs(L, &f), f.ty->ncomp * sizeof *r);
    }
    Val v = vreg_val(t, r);
    v.own = true;
    return v;
  }
  }
  err(L, n, "%s has no empty value to start from", ty_name(t));
}

// Take values over into one record. v[i] belongs to field i.
Val seq(Lower *L, Type *t, Val *v, Node **at, u32 n, u32 *order) {
  (void)order;
  u32 *r = regs(L, t->ncomp);
  bool var = false;
  Val o = vreg_val(t, r);
  for (u32 i = 0; i < n; i++) {
    var |= v[i].cat == C_REG && v[i].var;
    memcpy(r + t->fields[i].comp, consume(L, &v[i], at[i]), v[i].ty->ncomp * sizeof *r);
  }
  o.var = var;
  add_tmp(L, &o);
  return o;
}

static Val tuple_expr(Lower *L, Node *n, Type *want) {
  Val v[32];
  Node *at[32];
  Type *ty[32];
  u32 k = 0, nh = L->holds.n;
  if (n->n > 32) err(L, n, "a tuple holds at most 32 values");
  bool shaped = want && want->kind == TY_TUPLE && want->nargs == n->n;
  for (Node *x = n->a; x; x = x->next, k++) {
    v[k] = shaped ? ex_to(L, x, want->args[k]) : settle(L, ex(L, x, NULL), x);
    if (v[k].cat == C_MEM && v[k].ty->pod) v[k] = snapshot(L, v[k]);
    for (Node *y = x->next; y; y = y->next)
      if (y->fl & NF_MUTS) {
        v[k] = protect(L, v[k], y);
        break;
      }
    at[k] = x;
    ty[k] = v[k].ty;
    if (!v[k].ty->pod && !v[k].own && v[k].cat != C_STR) {
      Val src = v[k];
      u32 *r = consume(L, &v[k], x);
      v[k] = own_var_regs(L, &v[k], r);
      alias_escape(L, &src, &v[k]); // the new registers lead to the same list
      v[k].var = false;
      add_tmp(L, &v[k]);
    }
  }
  L->holds.n = nh;
  Type *t = ty_tuple(ty, k);
  ty_need(t);
  return seq(L, t, v, at, k, NULL);
}

static u32 *alloc_items(Lower *L, u32 count, Type *e, u32 *out) { // room for a fixed number of elements
  i64 bytes = (i64)count * e->size;
  out[0] = vr(L, T_PTR);
  if (bytes <= HUZ_SMALL_MAX)
    emit(L, IR_NEW, T_PTR, out[0], 0, 0, (u32)(bytes ? bytes : 1));
  else {
    u32 b = iconst(L, T_I64, bytes);
    call_ir(L, IR_RT, RT_alloc, &b, 1, out, 1);
  }
  return out;
}

static void put_item(Lower *L, u32 p, Type *e, i64 i, u32 *r, u8 ac) {
  for (u32 c = 0; c < e->ncomp; c++)
    emit(L, IR_ST, e->comps[c].ty, 0, p, r[c], (u32)(i32)(i * e->size + e->comps[c].off))->x = ac;
}

static Val list_expr(Lower *L, Node *n, Type *want) {
  Type *e = want && want->kind == TY_LIST ? want->elem : NULL;
  if (want && want->kind == TY_OPT && want->elem->kind == TY_LIST) e = want->elem->elem;
  if (!n->n) {
    if (e) return default_value(L, ty_list(e), n);
    return (Val){.cat = C_EMPTY, .root = -1};
  }
  if (n->n > 1u << 20) err(L, n, "this list is too long to write out");
  bool lits = true; // only numbers: copy them from the program's data
  bool flt = false;
  for (Node *x = n->a; x; x = x->next) {
    lits &= x->k == N_INT || x->k == N_FLT;
    flt |= x->k == N_FLT;
  }
  if (lits && n->n > 3) {
    if (!e) e = g_prim[flt ? P_F64 : P_INT];
    if (is_num(e)) {
      u32 sz = e->size;
      u8 *buf = calloc(n->n, sz), *q = buf;
      for (Node *x = n->a; x; x = x->next, q += sz) {
        Val v = ex_to(L, x, e);
        if (v.cat == C_FLT) {
          if (sz == 8)
            memcpy(q, &v.f, 8);
          else {
            float g = (float)v.f;
            memcpy(q, &g, 4);
          }
        } else
          memcpy(q, &v.i, sz);
      }
      u32 at = data_add(buf, n->n * sz, 16);
      free(buf);
      u32 *r = regs(L, 3);
      alloc_items(L, n->n, e, r);
      u32 src = data_ptr(L, at, n->n * sz, 16);
      rt0(L, RT_copy, 3, r[0], src, iconst(L, T_I64, (i64)n->n * sz));
      r[1] = iconst(L, T_I64, n->n);
      r[2] = iconst(L, T_I64, n->n);
      Val v = vreg_val(ty_list(e), r);
      ty_need(v.ty);
      add_tmp(L, &v);
      return v;
    }
  }
  u32 *r = regs(L, 3), k = 0;
  Val out = {0};
  for (Node *x = n->a; x; x = x->next, k++) {
    u32 t0 = L->tmps.n;
    Val v = e ? ex_to(L, x, e) : settle(L, ex(L, x, NULL), x);
    if (!e) {
      e = v.ty;
      if (e->kind == TY_VOID) err(L, x, "this gives no value");
    }
    ty_need(e);
    u32 *q = consume(L, &v, x);
    if (k == 0) { // allocate once the element type is known; the length grows so that nothing leaks
      alloc_items(L, n->n, e, r);
      r[1] = vr(L, T_I64);
      r[2] = iconst(L, T_I64, n->n);
      out = vreg_val(ty_list(e), r);
      ty_need(out.ty);
    }
    put_item(L, r[0], e, k, q, 0);
    (void)t0;
  }
  emit(L, IR_ICONST, T_I64, r[1], 0, n->n, 0);
  add_tmp(L, &out);
  return out;
}

static Val fill_expr(Lower *L, Node *n, Type *want) { // [value: count]
  Type *e = want && want->kind == TY_LIST ? want->elem : NULL;
  Val v = e ? ex_to(L, n->a, e) : settle(L, ex(L, n->a, NULL), n->a);
  e = v.ty;
  ty_need(e);
  if (v.ty->pod && v.cat != C_INT && v.cat != C_FLT) v = snapshot(L, v);
  Val c = ex_to(L, n->b, g_prim[P_INT]);
  u32 len = vr(L, T_I64);
  mov(L, T_I64, len, to_reg(L, &c));
  if (c.lo < 0) {
    u32 neg = vr(L, T_BOOL);
    Ins *i = emit(L, IR_CMP, T_I64, neg, len, 0, 0);
    i->x = CC_LT;
    i->fl = F_IMM;
    emit(L, IR_TRAPIF, 0, 0, neg, 0, TRAP_NEGLEN);
  }
  u32 *r = regs(L, 3), sz = e->size, cap = vr(L, T_I64);
  mov(L, T_I64, cap, len);
  u32 bytes = sz == 1 ? len : op2i(L, IR_MUL, T_I64, len, (i32)sz, 0);
  bool zero = (v.cat == C_INT && v.i == 0) || (v.cat == C_FLT && v.f == 0 && !signbit(v.f));
  r[1] = len;
  r[2] = cap;
  if (zero) {
    r[0] = rt1(L, RT_zalloc, T_PTR, 1, bytes);
  } else if (e->ncomp == 1 && e->size == 1) {
    r[0] = rt1(L, RT_alloc, T_PTR, 1, bytes);
    rt0(L, RT_fill, 3, r[0], to_reg(L, &v), bytes);
  } else {
    r[0] = rt1(L, RT_alloc, T_PTR, 1, bytes);
    u32 *q = to_regs(L, &v), i = vr(L, T_I64), top = new_label(L), end = new_label(L), p = vr(L, T_PTR);
    emit(L, IR_ICONST, T_I64, i, 0, 0, 0);
    jcci(L, CC_LE, T_I64, len, 0, end, F_UNLIKELY);
    emit(L, IR_LOOP, 0, 0, 0, 0, 0);
    L->labref.p[top] |= L->reach;
    label(L, top);
    if (e->ncomp == 1 && e->pod)
      emit(L, IR_STX, e->comps[0].ty, 0, r[0], i, q[0]);
    else {
      emit(L, IR_LEA, T_PTR, p, r[0], i, sz);
      u32 *w = copy_regs(L, e, q);
      for (u32 k = 0; k < e->ncomp; k++) emit(L, IR_ST, e->comps[k].ty, 0, p, w[k], e->comps[k].off);
    }
    emit(L, IR_ADD, T_I64, i, i, 1, 0)->fl = F_SAFE | F_IMM;
    jcc(L, CC_LT, T_I64, i, len, top, F_LIKELY);
    emit(L, IR_ENDLOOP, 0, 0, 0, 0, 0);
    label(L, end);
  }
  Val o = vreg_val(ty_list(e), r);
  ty_need(o.ty);
  add_tmp(L, &o);
  return o;
}

static Val map_expr(Lower *L, Node *n, Type *want) {
  if (want && want->kind == TY_OPT) want = want->elem;
  if (want && want->kind != TY_MAP) want = NULL;
  if (!n->n) {
    if (want) return default_value(L, want, n);
    return (Val){.cat = C_EMPTY, .i = 1, .root = -1};
  }
  Type *kt = want ? want->key : NULL, *vt = want ? want->elem : NULL;
  Val m = {0};
  for (Node *k = n->a; k; k = k->next->next) {
    Node *vn = k->next;
    u32 t0 = L->tmps.n;
    Val kv = kt ? ex_to(L, k, kt) : settle(L, ex(L, k, NULL), k);
    if (kv.cat == C_MEM && kv.ty->pod) kv = snapshot(L, kv);
    Val vv = vt ? ex_to(L, vn, vt) : settle(L, ex(L, vn, NULL), vn);
    kt = kv.ty;
    vt = vv.ty;
    if (!m.ty) {
      m = default_value(L, ty_map(kt, vt), n);
      u32 *r = regs(L, 3);
      for (int i = 0; i < 3; i++) {
        r[i] = comp_reg(L, &m.ty->comps[i]);
        mov(L, m.ty->comps[i].ty, r[i], m.r[i]);
      }
      m.r = r;
    }
    u32 is_new, *vr_ = consume(L, &vv, vn);
    Val p = map_slot(L, &m, &kv, &is_new, k);
    if (!vt->pod) {
      u32 fresh = new_label(L);
      jnz(L, is_new, fresh, 0);
      drop_place(L, &p);
      label(L, fresh);
    }
    store(L, &p, vr_);
    flush_tmps(L, t0);
  }
  add_tmp(L, &m);
  return m;
}

static Val box_expr(Lower *L, Node *n, Type *want) {
  if (want && want->kind == TY_OPT) want = want->elem;
  Type *e = want && want->kind == TY_BOX ? want->elem : NULL;
  Val v = e ? ex_to(L, n->a, e) : settle(L, ex(L, n->a, NULL), n->a);
  e = v.ty;
  if (e->kind == TY_VOID) err(L, n->a, "this gives no value to put in a box");
  ty_need(e);
  u32 *q = consume(L, &v, n->a), *r = regs(L, 1);
  alloc_items(L, 1, e, r);
  put_item(L, r[0], e, 0, q, 0);
  Val o = vreg_val(ty_box(e), r);
  ty_need(o.ty);
  add_tmp(L, &o);
  return o;
}

static Val slice_expr(Lower *L, Node *n) {
  Val b = settle(L, place(L, n->a, false), n->a);
  while (b.ty->kind == TY_BOX) b = unbox(L, &b);
  Type *t = b.ty;
  if (t->kind != TY_LIST && t->kind != TY_STR) err(L, n, "%s cannot be sliced", ty_name(t));
  u32 nh = L->holds.n;
  if ((n->b && n->b->fl & NF_MUTS) || (n->c && n->c->fl & NF_MUTS)) hold(L, &b, NULL);
  u32 *r = to_regs(L, &b), es = t->kind == TY_STR ? 1 : (ty_need(t->elem), t->elem->size);
  Val lo = n->b ? ex_to(L, n->b, g_prim[P_INT]) : int_val(g_prim[P_INT], 0);
  if (lo.cat == C_MEM || (n->c && n->c->fl & NF_MUTS)) lo = snapshot(L, lo);
  Val hi = n->c ? ex_to(L, n->c, g_prim[P_INT]) : scalar_val(L, g_prim[P_INT], r[1]);
  if (n->c) hi = snapshot(L, hi); // a slice from 0 keeps this as its length: a variable may change later
  L->holds.n = nh;
  if (n->c && n->fl & NF_INCL) hi = arith(L, n, TK_ADD, hi, int_val(g_prim[P_INT], 1));
  u32 h = to_reg(L, &hi), *q = regs(L, 3);
  // 0 <= lo <= hi <= len, as unsigned tests
  if (n->c) {
    u32 c = vr(L, T_BOOL);
    emit(L, IR_CMP, T_U64, c, h, r[1], 0)->x = CC_GT;
    emit(L, IR_TRAPIF, 0, 0, c, 0, TRAP_BOUNDS);
  }
  if (lo.cat == C_INT && lo.i == 0) {
    q[0] = r[0];
    q[1] = h;
  } else {
    u32 l = to_reg(L, &lo), c = vr(L, T_BOOL);
    emit(L, IR_CMP, T_U64, c, l, h, 0)->x = CC_GT;
    emit(L, IR_TRAPIF, 0, 0, c, 0, TRAP_BOUNDS);
    q[0] = vr(L, T_PTR);
    emit(L, IR_LEA, T_PTR, q[0], r[0], l, es);
    q[1] = op2(L, IR_SUB, T_I64, h, l, F_SAFE);
  }
  q[2] = iconst(L, T_I64, 0);
  Val o = vreg_val(t, q);
  o.root = b.root;
  o.c0 = b.c0;
  o.cn = b.cn;
  o.tmp = b.tmp;
  o.dc = b.cat == C_MEM ? b.dc : b.dc;
  o.hfrom = b.hfrom;
  o.var = b.cat == C_REG && b.var;
  return o;
}

// [expr for x in xs if cond]: a loop that pushes to a hidden list
static Val comprehension(Lower *L, Node *n, Type *want) {
  static Sym *hidden;
  if (!hidden) hidden = sym_c("(list)");
  Type *e = want && want->kind == TY_LIST ? want->elem : ty_void;
  u32 nv = L->vars.n, *r = regs(L, 3), start = L->code.n;
  bool runs = L->reach, dry = L->dry;
  r[0] = vr(L, T_PTR);
  emit(L, IR_ICONST, T_PTR, r[0], 0, HUZ_EMPTY, 0);
  r[1] = vr(L, T_I64);
  emit(L, IR_ICONST, T_I64, r[1], 0, 0, 0);
  r[2] = vr(L, T_I64);
  emit(L, IR_ICONST, T_I64, r[2], 0, 0, 0);
  Type *lt = ty_list(e);
  ty_need(lt);
  Val at = vreg_val(lt, r);
  at.var = true;
  u32 vi = declare(L, hidden, at, VM_OWN, n);
  L->asg[hidden->id] = L->epoch;
  Node push = {.k = N_FMT, .op = 78, .line = n->line, .col = n->col, .a = n->a};
  Node st = {.k = N_EXPR, .line = n->line, .col = n->col, .a = &push};
  Node test = {.k = N_IF, .line = n->line, .col = n->col, .a = n->b->c, .b = &st};
  Node loop = *n->b;
  loop.c = NULL;
  loop.b = n->b->c ? &test : &st;
  Fill f = {.r = r};
  L->vars.p[vi].fill = &f;
  if (runs) for_stmt(L, &loop, n->b->c ? NULL : &f);
  if (L->vars.p[vi].at.ty->elem == ty_void) { // no element is ever made, but their type is needed
    bool reach = L->reach;
    u32 ncode = L->code.n, nextra = L->extra.n;
    L->reach = L->dry = true;
    loop.b = &st;
    for_stmt(L, &loop, NULL);
    L->reach = reach;
    L->dry = dry;
    L->code.n = ncode;
    L->extra.n = nextra;
  }
  Val o = L->vars.p[vi].at;
  if (f.ready && L->code.n > f.at) {
    Ins *q = &L->code.p[f.at];
    u32 size = o.ty->elem->size;
    q->b = size;
    if (f.rounds > 0 && size && f.rounds <= HUZ_SMALL_MAX / size) { // it certainly runs, and needs one small block
      q[1] = (Ins){.op = IR_NEW, .ty = T_PTR, .dst = r[0], .c = (u32)f.rounds * size, .line = q->line};
      L->code.p[start].op = L->code.p[start + 2].op = IR_NOP;
      L->sized = true;
    }
  }
  if (o.ty->elem == ty_void) err(L, n, "the type of this list is not clear here");
  L->local_of[hidden->id] = L->vars.p[vi].shadow;
  L->vars.n = nv;
  o.var = false;
  o.root = -1;
  add_tmp(L, &o);
  return o;
}

// ---------------------------------------------------------------- lists: push and friends
static void push_value(Lower *L, Val *list, Val *v, Node *vn, bool ready) { // ready: there is room
  Type *e = list->ty->elem;
  ty_need(e);
  Val src = *v;
  u32 *q = consume(L, v, vn), *r = to_regs(L, list);
  u8 ac = alias_class(L, list, false);
  if (ready) {
  } else if (list->cat == C_REG) {
    emit(L, IR_GROW, T_PTR, e->size, r[0], r[2], r[1]);
  } else {
    u32 ok = new_label(L);
    jcc(L, CC_LT, T_I64, r[1], r[2], ok, F_LIKELY);
    rt_grow(L, RT_grow, r[0], r[2], 4, r[0], r[2], r[1], iconst(L, T_I64, e->size));
    emit(L, IR_ST, T_PTR, 0, list->addr, r[0], comp_off(list, 0))->x = list->ac;
    emit(L, IR_ST, T_I64, 0, list->addr, r[2], comp_off(list, 2))->x = list->ac;
    label(L, ok);
  }
  if (e->ncomp == 1 && e->size == (u32)ty_size(e->comps[0].ty)) {
    emit(L, IR_STX, e->comps[0].ty, 0, r[0], r[1], q[0])->x = ac;
  } else {
    u32 p = vr(L, T_PTR);
    emit(L, IR_LEA, T_PTR, p, r[0], r[1], e->size);
    put_item(L, p, e, 0, q, ac);
  }
  if (list->cat == C_REG)
    emit(L, IR_ADD, T_I64, r[1], r[1], 1, 0)->fl = F_SAFE | F_IMM;
  else {
    u32 n1 = op2i(L, IR_ADD, T_I64, r[1], 1, F_SAFE);
    emit(L, IR_ST, T_I64, 0, list->addr, n1, comp_off(list, 1))->x = list->ac;
  }
  alias_escape(L, &src, list);
}

static void set_len(Lower *L, Val *list, u32 len) {
  if (list->cat == C_REG)
    mov(L, T_I64, list->r[1], len);
  else
    emit(L, IR_ST, T_I64, 0, list->addr, len, comp_off(list, 1))->x = list->ac;
}

static Val elem_at(Lower *L, Val *list, u32 p, u32 i) { // no bounds test
  Type *e = list->ty->elem;
  ty_need(e);
  Val v = {.ty = e,
           .cat = C_MEM,
           .root = list->root,
           .c0 = list->c0,
           .cn = list->cn,
           .tmp = list->tmp,
           .hfrom = list->hfrom,
           .ac = alias_class(L, list, false),
           .dc = alias_class(L, list, true)};
  type_range(e, &v.lo, &v.hi);
  if (e->ncomp == 1 && e->size == (u32)ty_size(e->comps[0].ty)) {
    v.addr = p;
    v.idx = i;
    return v;
  }
  v.addr = vr(L, T_PTR);
  emit(L, IR_LEA, T_PTR, v.addr, p, i, e->size);
  return v;
}

static Val pop_value(Lower *L, Val *list) {
  Type *e = list->ty->elem, *o = ty_opt(e);
  ty_need(o);
  u32 *r = to_regs(L, list);
  Val d = none_of(L, o);
  u32 end = new_label(L);
  jcci(L, CC_EQ, T_I64, r[1], 0, end, F_UNLIKELY);
  u32 n1 = op2i(L, IR_SUB, T_I64, r[1], 1, F_SAFE);
  Val x = elem_at(L, list, r[0], n1);
  for (u32 i = 0; i < e->ncomp; i++) {
    Val c = load_comp_range(L, &x, 0, 0, e);
    if (c.idx)
      emit(L, IR_LDX, e->comps[0].ty, d.r[0], c.addr, c.idx, 0)->x = c.ac;
    else
      emit(L, IR_LD, e->comps[i].ty, d.r[i], x.addr, 0, e->comps[i].off)->x = x.ac;
  }
  set_len(L, list, n1);
  if (o->ncomp > e->ncomp) emit(L, IR_ICONST, T_BOOL, d.r[o->ncomp - 1], 0, 1, 0);
  label(L, end);
  d.own = false;
  add_tmp(L, &d);
  return d;
}

// ---------------------------------------------------------------- text
static void room(Lower *L, Val *d, u32 n_reg, i64 n) { // make space for n (constant or register) more bytes
  u32 *r = d->r, ok = new_label(L), have = op2(L, IR_SUBW, T_I64, r[2], r[1], 0);
  if (n_reg)
    jcc(L, CC_GE, T_I64, have, n_reg, ok, F_LIKELY);
  else
    jcci(L, CC_GE, T_I64, have, (i32)n, ok, F_LIKELY);
  rt_grow(L, RT_reserve, r[0], r[2], 5, r[0], r[2], r[1], n_reg ? n_reg : iconst(L, T_I64, n), iconst(L, T_I64, 1));
  label(L, ok);
}

static void add_len(Lower *L, Val *d, u32 n) { emit(L, IR_ADD, T_I64, d->r[1], d->r[1], n, 0)->fl = F_SAFE; }

static u32 text_end(Lower *L, Val *d) {
  u32 p = vr(L, T_PTR);
  emit(L, IR_LEA, T_PTR, p, d->r[0], d->r[1], 1);
  return p;
}

static void app_long(Lower *L, Val *d, u32 p, u32 n) {
  rt_grow(L, RT_append, d->r[0], d->r[2], 5, d->r[0], d->r[2], d->r[1], p, n);
  add_len(L, d, n);
}

// Up to 16 bytes are copied without a call: always 16, of which only n count. checked: there is room for 15 more than n.
static void app_bytes(Lower *L, Val *d, u32 p, u32 n, bool checked) {
  u32 *r = d->r, far = new_label(L), end = new_label(L), w[2];
  if (!checked) jcci(L, CC_LT, T_I64, op2(L, IR_SUBW, T_I64, r[2], r[1], 0), 16, far, F_UNLIKELY);
  first16(L, p, n, far, w);
  u32 e = text_end(L, d);
  emit(L, IR_ST, T_U64, 0, e, w[0], 0);
  emit(L, IR_ST, T_U64, 0, e, w[1], 8);
  jmp(L, end);
  label(L, far);
  if (checked)
    rt0(L, RT_copy, 3, text_end(L, d), p, n);
  else
    rt_grow(L, RT_append, r[0], r[2], 5, r[0], r[2], r[1], p, n);
  label(L, end);
  add_len(L, d, n);
}

static void app_const(Lower *L, Val *d, const char *s, u32 n, bool checked) {
  if (!n) return;
  if (n > 32) {
    u32 p = data_ptr(L, data_add(s, n, 1), n, 1);
    if (!checked) {
      app_long(L, d, p, iconst(L, T_I64, n));
      return;
    }
    rt0(L, RT_copy, 3, text_end(L, d), p, iconst(L, T_I64, n));
  } else { // store the text directly, up to 8 bytes at a time
    if (!checked) room(L, d, 0, n);
    u32 e = text_end(L, d), at = 0;
    while (at < n) {
      u32 left = n - at, w = left >= 8 ? 8 : left >= 4 ? 4 : left >= 2 ? 2 : 1;
      if (left > 4 && left < 8 && n >= 8) {
        at = n - 8;
        w = 8;
      } // overlap the last piece instead
      else if (left == 3 && n >= 4) {
        at = n - 4;
        w = 4;
      }
      u64 v = 0;
      memcpy(&v, s + at, w);
      int t = w == 8 ? T_U64 : w == 4 ? T_U32 : w == 2 ? T_U16 : T_U8;
      emit(L, IR_ST, t, 0, e, iconst(L, t, (i64)v), at);
      at += w;
    }
  }
  emit(L, IR_ADD, T_I64, d->r[1], d->r[1], n, 0)->fl = F_SAFE | F_IMM;
}

typedef struct {
  const char *s;
  u32 n;
  Val v;
  u32 digits;
} Piece; // s: literal text, else v

typedef struct {
  VEC(Piece) p;
} Pieces;

// Where text goes: a str being built, or standard output when d is NULL.
static void sink_const(Lower *L, Val *d, const char *s, u32 n) {
  if (!n) return;
  if (d) {
    app_const(L, d, s, n, false);
    return;
  }
  if (n == 1) {
    rt0(L, RT_out_byte, 1, iconst(L, T_I64, (u8)s[0]));
    return;
  }
  rt0(L, RT_out_str, 2, data_ptr(L, data_add(s, n, 1), n, 1), iconst(L, T_I64, n));
}

static u32 widen(Lower *L, u32 r, int t) { // any integer to a 64-bit register of its signedness
  if (ty_size(t) == 8) return r;
  return recast(L, r, t, ty_is_signed(t) ? T_I64 : T_U64);
}

// The decimal text of 0 <= x < 10^8 without a branch or a call: all digits at once in one word, then
// shifted so that the leading zeros fall off. Two halves of 4 digits, 4 pairs, 8 digits.
static void digits8(Lower *L, Val *d, u32 x,
                    bool four) { // four: x < 10^4. Writes 8 (4) bytes, of which only the digits count
  int U = T_U64;
#define I(op, a, k) op2i(L, IR_##op, U, a, k, 0)
#define K(k) iconst(L, U, (i64)(k))
  u32 v = x, q;
  if (!four) {
    u32 h = op2i(L, IR_SHR, U, op2(L, IR_MULW, U, x, K(3518437209), 0), 45, F_SAFE); // x / 10000
    v = op2(L, IR_OR, U, h, op2i(L, IR_SHL, U, op2(L, IR_SUBW, U, x, I(MULW, h, 10000), 0), 32, F_SAFE), 0);
  }
  q = op2(L, IR_AND, U, op2i(L, IR_SHR, U, I(MULW, v, 10486), 20, F_SAFE), K(four ? 0x7f : 0x7f0000007f), 0); // / 100
  v = op2(L, IR_SUBW, U, op2i(L, IR_SHL, U, v, 16, F_SAFE), op2(L, IR_MULW, U, q, K(6553599), 0), 0);
  q = op2(L, IR_AND, U, op2i(L, IR_SHR, U, I(MULW, v, 103), 10, F_SAFE), K(four ? 0xf000f : 0xf000f000f000f),
          0); // / 10
  v = op2(L, IR_SUBW, U, op2i(L, IR_SHL, U, v, 8, F_SAFE), I(MULW, q, 2559), 0);
  u32 z = vr(L, U), n = four ? 4 : 8, e = text_end(L, d);
  emit(L, IR_CTZ, U, z, op2(L, IR_OR, U, v, K(four ? 1ull << 24 : 1ull << 56), 0), 0, 0);
  v = op2(L, IR_SHR, U, op2(L, IR_OR, U, v, K(four ? 0x30303030 : 0x3030303030303030), 0), I(AND, z, 56), F_SAFE);
  if (four) {
    u32 w = vr(L, T_U32);
    Ins *c = emit(L, IR_CAST, T_U32, w, v, 0, 0);
    c->x = T_U64;
    c->fl = F_WRAP;
    v = w;
  }
  emit(L, IR_ST, four ? T_U32 : U, 0, e, v, 0);
  u32 len = vr(L, T_I64);
  Ins *c = emit(L, IR_CAST, T_I64, len, op2(L, IR_SUBW, U, K(n), op2i(L, IR_SHR, U, z, 3, F_SAFE), 0), 0, 0);
  c->x = T_U64;
  c->fl = F_WRAP;
  add_len(L, d, len);
#undef I
#undef K
}

static void sink_value(Lower *L, Val *d, Val v, u32 digits, bool nested, int depth, bool checked);

static void sink_loop(Lower *L, Val *d, Type *t, u32 *r, int depth) { // elements of a list
  u32 i = vr(L, T_I64), top = new_label(L), end = new_label(L), first = new_label(L);
  emit(L, IR_ICONST, T_I64, i, 0, 0, 0);
  jcci(L, CC_LE, T_I64, r[1], 0, end, 0);
  emit(L, IR_LOOP, 0, 0, 0, 0, 0);
  L->labref.p[top] |= L->reach;
  label(L, top);
  jcci(L, CC_EQ, T_I64, i, 0, first, 0);
  sink_const(L, d, ", ", 2);
  label(L, first);
  Val e = {.ty = t->elem, .cat = C_MEM, .addr = vr(L, T_PTR), .root = -1};
  type_range(e.ty, &e.lo, &e.hi);
  ty_need(e.ty);
  emit(L, IR_LEA, T_PTR, e.addr, r[0], i, e.ty->size);
  sink_value(L, d, e, UINT32_MAX, true, depth + 1, false);
  emit(L, IR_ADD, T_I64, i, i, 1, 0)->fl = F_SAFE | F_IMM;
  jcc(L, CC_LT, T_I64, i, r[1], top, F_LIKELY);
  emit(L, IR_ENDLOOP, 0, 0, 0, 0, 0);
  label(L, end);
}

static void sink_map(Lower *L, Val *d, Type *t, u32 *r, int depth) {
  Type *en = map_entry(t);
  u32 top = new_label(L), end = new_label(L), first = new_label(L), any = vr(L, T_BOOL);
  Walk w;
  emit(L, IR_ICONST, T_BOOL, any, 0, 0, 0);
  jcci(L, CC_LE, T_I64, r[1], 0, end, 0);
  walk_init(L, &w, t, r);
  emit(L, IR_LOOP, 0, 0, 0, 0, 0);
  L->labref.p[top] |= L->reach;
  label(L, top);
  walk_step(L, &w);
  jz(L, any, first, 0);
  sink_const(L, d, ", ", 2);
  label(L, first);
  emit(L, IR_ICONST, T_BOOL, any, 0, 1, 0);
  Val e = {.ty = en, .cat = C_MEM, .addr = w.entry, .root = -1};
  sink_value(L, d, vreg_val(t->key, walk_key(L, t, w.entry)), UINT32_MAX, true, depth + 1, false);
  sink_const(L, d, ": ", 2);
  sink_value(L, d, load_comp_range(L, &e, en->fields[en->nfields - 1].comp, 0, t->elem), UINT32_MAX, true, depth + 1,
             false);
  jmp(L, top);
  label(L, w.done);
  emit(L, IR_ENDLOOP, 0, 0, 0, 0, 0);
  label(L, end);
}

static void sink_name(Lower *L, Val *d, const char *before, Sym *name, const char *after) {
  size_t a = strlen(before), b = strlen(after), n = a + name->len + b;
  char *s = arena_alloc(&L->a, n);
  memcpy(s, before, a);
  memcpy(s + a, name->s, name->len);
  memcpy(s + a + name->len, after, b);
  sink_const(L, d, s, (u32)n);
}

static void sink_fields(Lower *L, Val *d, Val *v, Type *t, Variant *w, int depth) {
  Field *f = w ? w->fields : t->fields;
  u32 n = w ? w->nfields : t->nfields;
  for (u32 i = 0; i < n; i++) {
    if (f[i].name)
      sink_name(L, d, i ? ", " : "", f[i].name, ": ");
    else if (i)
      sink_const(L, d, ", ", 2);
    Val x = w ? variant_field(L, v, w, i) : load_comp_range(L, v, f[i].comp, 0, f[i].ty);
    sink_value(L, d, x, UINT32_MAX, true, depth + 1, false);
  }
}

static i64 max_text(Val *v, u32 digits) { // an upper bound for the text of plain numbers, or -1
  if (!v->ty) return 24;
  if (v->ty->kind == TY_INT) return 24;
  if (v->ty->kind == TY_FLOAT) return digits == UINT32_MAX ? 32 : 360;
  if (v->ty->kind == TY_BOOL) return 5;
  return -1;
}

void text_body(Lower *L, Type *t, u32 *r, Val *d) {
  u32 *q = regs(L, t->ncomp);
  memcpy(q, r, t->ncomp * sizeof *q);
  if (t->kind == TY_LIST) q[2] = iconst(L, T_I64, 0); // not passed
  sink_value(L, d, vreg_val(t, q), UINT32_MAX, true, 0, false);
}

static void sink_value(Lower *L, Val *d, Val v, u32 digits, bool nested, int depth, bool checked) {
  Type *t = v.ty;
  Node at = {.line = L->line, .col = 1};
  ty_need(t);
  if (depth && nested && t->kind != TY_INT && t->kind != TY_FLOAT && t->kind != TY_BOOL && t->kind != TY_STR &&
      t->kind != TY_OPT) {
    text_part(L, t, to_regs(L, &v), d); // compound parts of a value: a function of their own, for recursive types too
    return;
  }
  if (digits != UINT32_MAX && t->kind != TY_FLOAT)
    err(L, &at, "only floats take a number of digits, and this is %s", ty_name(t));
  switch (t->kind) {
  case TY_INT: {
    u32 r = widen(L, to_reg(L, &v), t->ir);
    bool u = !ty_is_signed(t->ir);
    if (!d) {
      rt0(L, u ? RT_out_uint : RT_out_int, 1, r);
      return;
    }
    if (!checked) room(L, d, 0, 24);
    bool known = v.lo >= 0 && v.hi < 100000000;
    u32 end = new_label(L), x = u ? r : recast(L, r, T_I64, T_U64);
    if (!known) {
      u32 small = new_label(L);
      jcci(L, CC_LT, T_U64, x, 100000000, small, F_LIKELY);
      add_len(L, d, rt1(L, u ? RT_fmt_uint : RT_fmt_int, T_I64, 2, text_end(L, d), r));
      jmp(L, end);
      label(L, small);
    }
    digits8(L, d, x, known && v.hi < 10000);
    label(L, end);
    return;
  }
  case TY_FLOAT: {
    u32 r = to_reg(L, &v);
    if (t->ir == T_F32) r = recast(L, r, T_F32, T_F64);
    if (digits != UINT32_MAX) {
      u32 k = iconst(L, T_I64, digits);
      if (!d) {
        rt0(L, RT_out_fix, 2, r, k);
        return;
      }
      if (!checked) room(L, d, 0, 360);
      add_len(L, d, rt1(L, RT_fmt_fix, T_I64, 3, text_end(L, d), r, k));
      return;
    }
    bool single = t->ir == T_F32;
    if (!d) {
      rt0(L, single ? RT_out_f32 : RT_out_f64, 1, r);
      return;
    }
    if (!checked) room(L, d, 0, 32);
    add_len(L, d, rt1(L, single ? RT_fmt_f32 : RT_fmt_f64, T_I64, 2, text_end(L, d), r));
    return;
  }
  case TY_BOOL: {
    if (!d) {
      if (v.cat == C_INT)
        sink_const(L, d, v.i ? "true" : "false", v.i ? 4 : 5);
      else
        rt0(L, RT_out_bool, 1, to_reg(L, &v));
      return;
    }
    if (v.cat == C_INT) {
      app_const(L, d, v.i ? "true" : "false", v.i ? 4 : 5, checked);
      return;
    }
    u32 no = new_label(L), end = new_label(L);
    jz(L, to_reg(L, &v), no, 0);
    app_const(L, d, "true", 4, checked);
    jmp(L, end);
    label(L, no);
    app_const(L, d, "false", 5, checked);
    label(L, end);
    return;
  }
  case TY_STR: {
    if (nested) sink_const(L, d, "\"", 1);
    if (v.cat == C_STR) {
      sink_const(L, d, (char *)g_data + v.i, v.n);
    } else {
      u32 *r = to_regs(L, &v);
      if (d)
        app_bytes(L, d, r[0], r[1], checked);
      else
        rt0(L, RT_out_str, 2, r[0], r[1]);
    }
    if (nested) sink_const(L, d, "\"", 1);
    return;
  }
  case TY_LIST:
    sink_const(L, d, "[", 1);
    sink_loop(L, d, t, to_regs(L, &v), depth);
    sink_const(L, d, "]", 1);
    return;
  case TY_MAP:
    sink_const(L, d, "{", 1);
    sink_map(L, d, t, to_regs(L, &v), depth);
    sink_const(L, d, "}", 1);
    return;
  case TY_OPT: {
    u32 no = new_label(L), end = new_label(L);
    if (v.cat == C_MEM && t->pod) v = snapshot(L, v);
    jz(L, is_some(L, &v), no, 0);
    sink_value(L, d, payload(L, &v), UINT32_MAX, nested, depth + 1, false);
    jmp(L, end);
    label(L, no);
    sink_const(L, d, "none", 4);
    label(L, end);
    return;
  }
  case TY_BOX: sink_value(L, d, unbox(L, &v), UINT32_MAX, nested, depth + 1, false); return;
  case TY_TUPLE:
    sink_const(L, d, "(", 1);
    sink_fields(L, d, &v, t, NULL, depth);
    sink_const(L, d, t->nfields == 1 ? ",)" : ")", t->nfields == 1 ? 2 : 1);
    return;
  case TY_REC: {
    sink_name(L, d, "", t->decl->name, "(");
    sink_fields(L, d, &v, t, NULL, depth);
    sink_const(L, d, ")", 1);
    return;
  }
  case TY_KIND: {
    u32 tag = union_tag(L, &v), end = new_label(L);
    for (u32 i = 0; i < t->nvariants; i++) {
      Variant *w = &t->variants[i];
      u32 next = new_label(L);
      if (i + 1 < t->nvariants) jcci(L, CC_NE, L->vty.p[tag], tag, (i32)i, next, 0);
      sink_name(L, d, "", w->name, w->nfields ? "(" : "");
      if (w->nfields) {
        sink_fields(L, d, &v, t, w, depth);
        sink_const(L, d, ")", 1);
      }
      jmp(L, end);
      label(L, next);
    }
    label(L, end);
    return;
  }
  }
  err(L, &at, "%s has no text form", ty_name(t));
}

static void collect(Lower *L, Node *n, Pieces *ps, Val *dst) { // evaluate every part before writing any
  if (n->k == N_STR) {
    if (n->n) vec_push(&ps->p, ((Piece){.s = n->s, .n = n->n}));
    return;
  }
  if (n->k == N_INTERP) {
    for (Node *x = n->a; x; x = x->next) collect(L, x, ps, dst);
    return;
  }
  if (n->k == N_BIN && n->op == TK_ADD && texty(L, n)) {
    collect(L, n->a, ps, dst);
    collect(L, n->b, ps, dst);
    return;
  }
  u32 digits = UINT32_MAX;
  Node *e = n;
  Val v;
  if (n->k == N_FMT && n->op == 77)
    v = *(Val *)n->d;
  else {
    if (n->k == N_FMT && n->op == 0) {
      digits = n->n;
      e = n->a;
      if (e->k == N_STR || e->k == N_INTERP) {
        collect(L, e, ps, dst);
        return;
      }
    }
    v = settle(L, ex(L, e, NULL), e);
    if (n->k != N_FMT && v.ty->kind != TY_STR) {
      if (v.ty->kind == TY_OPT) err(L, e, "this may be none; unwrap it first");
      err(L, e, "text needs str here, but this is %s; write \"{...}\" to turn it into text", ty_name(v.ty));
    }
  }
  if (v.ty->kind == TY_VOID) err(L, e, "this gives no value");
  if (v.ty->pod)
    v = snapshot(L, v);
  else if (dst && v.cat == C_REG) { // text taken from the very buffer that is about to grow
    bool own = false;
    for (u32 i = 0; i < v.ty->ncomp; i++) own |= v.r[i] == dst->r[0];
    if (own || (v.root >= 0 && v.root == dst->root)) {
      v = vreg_val(v.ty, copy_regs(L, v.ty, v.r));
      add_tmp(L, &v);
    }
  }
  hold(L, &v, NULL);
  vec_push(&ps->p, ((Piece){.v = v, .digits = digits}));
}

// The buffer of a new text, which the first parts fill: n bytes, or as many as the register `more` says.
static void first_block(Lower *L, Val *d, u32 more, i64 n) {
  u32 *r = d->r;
  if (!more) n = n ? (n + 15) & ~15ll : 16;
  if (!more && n <= HUZ_SMALL_MAX) {
    emit(L, IR_NEW, T_PTR, r[0], 0, 0, (u32)n);
    emit(L, IR_ICONST, T_I64, r[2], 0, (u32)n, 0);
    L->sized = true;
  } else {
    if (!more) more = iconst(L, T_I64, n);
    call_ir(L, IR_RT, RT_alloc, &more, 1, r, 1);
    mov(L, T_I64, r[2], more);
  }
  emit(L, IR_ICONST, T_I64, r[1], 0, 0, 0);
}

static void no_block(Lower *L, Val *d) {
  emit(L, IR_ICONST, T_PTR, d->r[0], 0, HUZ_EMPTY, 0);
  emit(L, IR_ICONST, T_I64, d->r[1], 0, 0, 0);
  emit(L, IR_ICONST, T_I64, d->r[2], 0, 0, 0);
}

// The length of many parts is known before they are written, so that one test of the capacity is enough for
// all of them. fresh: d has no buffer yet. Returns the first part that is left.
static u32 write_run(Lower *L, Val *d, Pieces *ps, u32 i, bool fresh) {
  u32 end = i, texts = 0, more = 0;
  i64 sum = 0;
  for (; end < ps->p.n; end++) {
    Piece *q = &ps->p.p[end];
    if (!q->s && q->v.cat == C_STR) {
      q->s = (char *)g_data + q->v.i;
      q->n = q->v.n;
    }
    if (!q->s && q->v.ty && q->v.ty->kind == TY_STR) {
      texts++;
      continue;
    }
    i64 k = q->s ? q->n : max_text(&q->v, q->digits);
    if (k < 0 || sum + k > 4096) break;
    sum += k;
  }
  if (end == i || (texts && end == i + 1 && !fresh)) {
    if (fresh) no_block(L, d);
    return i;
  }
  if (texts) { // their lengths are added up here, and app_bytes may write 15 bytes too many
    for (u32 k = i; k < end; k++) {
      Piece *q = &ps->p.p[k];
      if (q->s || q->v.ty->kind != TY_STR) continue;
      u32 *t = to_regs(L, &q->v);
      q->v = vreg_val(q->v.ty, t);
      more = more ? op2(L, IR_ADDW, T_I64, more, t[1], 0) : t[1];
    }
    more = op2i(L, IR_ADDW, T_I64, more, (i32)sum + 15, 0);
  }
  if (fresh)
    first_block(L, d, more, sum);
  else
    room(L, d, more, sum);
  for (; i < end; i++) {
    Piece *q = &ps->p.p[i];
    if (q->s)
      app_const(L, d, q->s, q->n, true);
    else
      sink_value(L, d, q->v, q->digits, false, 0, true);
  }
  return end;
}

static void write_pieces(Lower *L, Val *d, Pieces *ps, bool newline, bool fresh) {
  char buf[512];
  u32 n = 0, i = 0;
#define FLUSH() (sink_const(L, d, buf, n), n = 0)
  if (fresh && !ps->p.n) no_block(L, d);
  while (i < ps->p.n) {
    if (d) {
      u32 j = write_run(L, d, ps, i, fresh);
      fresh = false;
      if (j > i) {
        i = j;
        continue;
      }
    }
    Piece *q = &ps->p.p[i++];
    if (q->s) {
      if (!d && q->n < sizeof buf - 2) { // join literal text with the text around it
        if (n + q->n > sizeof buf - 2) FLUSH();
        memcpy(buf + n, q->s, q->n);
        n += q->n;
      } else {
        if (n) FLUSH();
        sink_const(L, d, q->s, q->n);
      }
      continue;
    }
    if (n) FLUSH();
    sink_value(L, d, q->v, q->digits, false, 0, false);
  }
  if (newline) buf[n++] = '\n';
  if (n) FLUSH();
#undef FLUSH
}

void str_append(Lower *L, Val *dst, Node *n) {
  Pieces ps = {0};
  u32 nh = L->holds.n;
  collect(L, n, &ps, dst);
  L->holds.n = nh;
  write_pieces(L, dst, &ps, false, false);
  free(ps.p.p);
}

static Val build_text(Lower *L, Node *n) { // everything in a buffer of its own
  Pieces ps = {0};
  u32 nh = L->holds.n, *r = regs(L, 3);
  collect(L, n, &ps, NULL);
  L->holds.n = nh;
  r[0] = vr(L, T_PTR), r[1] = vr(L, T_I64), r[2] = vr(L, T_I64);
  Val d = vreg_val(g_prim[P_STR], r);
  write_pieces(L, &d, &ps, false, true);
  free(ps.p.p);
  return d;
}

void say(Lower *L, Node *n) {
  Pieces ps = {0};
  u32 nh = L->holds.n;
  if (n->a) {
    Node f = {.k = N_FMT, .line = n->a->line, .col = n->a->col, .n = UINT32_MAX, .a = n->a};
    collect(L, n->a->k == N_STR || n->a->k == N_INTERP ? n->a : &f, &ps, NULL);
  }
  L->holds.n = nh;
  write_pieces(L, NULL, &ps, n->fl & NF_NL, false);
  free(ps.p.p);
}

// ---------------------------------------------------------------- calls
static bool infer(Lower *L, Decl *d, Node *tn, Type *t, TBind *b) { // match a written type with a real one
  switch (tn->k) {
  case N_TNAME:
    if (!tn->b && !tn->a)
      for (u32 i = 0; i < d->ntparams; i++)
        if (d->tparams[i] == tn->sym) {
          if (!b[i].ty) b[i].ty = t;
          return true;
        }
    if (tn->a && t->decl && t->decl->name == tn->sym && t->nargs == tn->n) {
      u32 i = 0;
      for (Node *x = tn->a; x; x = x->next)
        if (!infer(L, d, x, t->args[i++], b)) return false;
    }
    return true;
  case N_TLIST: return t->kind == TY_LIST && infer(L, d, tn->a, t->elem, b);
  case N_TOPT: return infer(L, d, tn->a, t->kind == TY_OPT ? t->elem : t, b);
  case N_TBOX: return t->kind == TY_BOX && infer(L, d, tn->a, t->elem, b);
  case N_TMAP: return t->kind == TY_MAP && infer(L, d, tn->a, t->key, b) && infer(L, d, tn->b, t->elem, b);
  case N_TTUP: {
    if (t->kind != TY_TUPLE || t->nargs != tn->n) return false;
    u32 i = 0;
    for (Node *x = tn->a; x; x = x->next)
      if (!infer(L, d, x, t->args[i++], b)) return false;
    return true;
  }
  }
  return false;
}

static bool bound(Decl *d, Node *tn, TBind *b) { // are all type parameters inside tn known?
  if (!tn) return true;
  if (tn->k == N_TNAME && !tn->b)
    for (u32 i = 0; i < d->ntparams; i++)
      if (d->tparams[i] == tn->sym) return b[i].ty != NULL;
  for (Node *x = tn->a; x; x = x->next) {
    if (!bound(d, x, b)) return false;
    if (tn->k != N_TNAME && tn->k != N_TTUP) break;
  }
  return tn->k == N_TMAP ? bound(d, tn->b, b) : true;
}

// Sort arguments into parameter order. at[i] is NULL when the argument is missing.
static void match_args(Lower *L, Node *n, Decl *d, Node *recv, Node **at, u32 *order, u32 *norder, const char *what) {
  u32 k = 0, no = 0;
  memset(at, 0, d->nparams * sizeof *at);
  if (recv) {
    if (!d->nparams) err(L, n, "%.*s takes no arguments", SV(d->name));
    at[0] = recv;
    order[no++] = k++;
  }
  for (Node *x = n->k == N_CALL ? n->b : NULL; x; x = x->next) {
    u32 i = k;
    Node *y = x;
    if (x->k == N_NAMED) {
      for (i = 0; i < d->nparams && d->params[i].name != x->sym; i++) {
      }
      if (i == d->nparams) err(L, x, "%.*s has no %s named %.*s", SV(d->name), what, SV(x->sym));
      y = x->a;
    } else
      k++;
    if (i >= d->nparams)
      err(L, x, "%.*s takes %u %s%s, but more are given", SV(d->name), d->nparams, what, d->nparams == 1 ? "" : "s");
    if (at[i]) err(L, x, "%.*s is given twice", SV(d->params[i].name));
    at[i] = y;
    order[no++] = i;
  }
  for (u32 i = 0; i < d->nparams; i++) {
    if (at[i]) continue;
    if (!d->params[i].def) err(L, n, "%.*s needs %.*s", SV(d->name), SV(d->params[i].name));
    at[i] = d->params[i].def;
    order[no++] = i;
  }
  *norder = no;
}

static Val call_fun(Lower *L, Node *n, Decl *d, Node *recv, Type *want) {
  if (d->bad) longjmp(*L->d->out, 1); // already reported
  if (d->nparams > 32) err(L, n, "too many parameters");
  Node *at[32];
  u32 order[33], no;
  match_args(L, n, d, recv, at, order, &no, "parameter");
  Val v[32];
  u32 *own[32] = {0};
  TBind b[16];
  bool gen = d->ntparams > 0;
  for (u32 i = 0; i < d->ntparams; i++) b[i] = (TBind){d->tparams[i], NULL};
  TyCtx tc = {d->m, L->d, b, d->ntparams};
  Type *pty[32];
  u32 nh = L->holds.n;
  for (u32 q = 0; q < no; q++) {
    u32 i = order[q];
    Param *p = &d->params[i];
    Node *x = at[i];
    Type *t = !gen ? p->ty : bound(d, p->tyn, b) ? ty_resolve(&tc, p->tyn) : NULL;
    bool later = false;
    for (u32 z = q + 1; z < no; z++) later |= at[order[z]]->fl & NF_MUTS || at[order[z]]->k == N_MUT;
    static const Node changes = {.fl = NF_MUTS}, quiet = {0};
    Node *rest = (Node *)(later ? &changes : &quiet);
    if (p->mode == M_MUT) {
      Node *in = x;
      if (x->k == N_MUT)
        in = x->a;
      else if (!(recv && i == 0))
        err(L, x, "%.*s changes %.*s; write the argument with a !", SV(d->name), SV(p->name));
      v[i] = place(L, in, true);
      if (v[i].cat != C_REG && v[i].cat != C_MEM) err(L, in, "this is not a variable, so it cannot be changed");
      if (recv && i == 0)
        while (v[i].ty->kind == TY_BOX && (t ? t != v[i].ty : p->tyn->k != N_TBOX)) v[i] = unbox(L, &v[i]);
      if (v[i].cat == C_REG && v[i].root < 0 && !v[i].own)
        err(L, in, "this is not a variable, so it cannot be changed");
      if (later && v[i].cat == C_MEM) hold(L, &v[i], NULL);
    } else {
      if (x->k == N_MUT) err(L, x, "%.*s does not change %.*s; remove the !", SV(d->name), SV(p->name));
      v[i] = ex(L, x, t);
      if (recv && i == 0 && v[i].ty)
        while (v[i].ty->kind == TY_BOX && (t ? t != v[i].ty : p->tyn->k != N_TBOX)) v[i] = unbox(L, &v[i]);
      if (t)
        v[i] = coerce(L, v[i], t, x);
      else if (is_lit(&v[i]) && gen) { /* the type may follow from other arguments */
      }
      if (v[i].ty && v[i].cat == C_MEM && v[i].ty->pod) v[i] = snapshot(L, v[i]);
    }
    if (gen && v[i].ty && !infer(L, d, p->tyn, v[i].ty, b))
      err(L, x, "%.*s cannot take %s for %.*s", SV(d->name), ty_name(v[i].ty), SV(p->name));
    if (v[i].ty && p->mode == M_READ) v[i] = protect(L, v[i], rest);
    if (v[i].ty && p->mode == M_OWN) {
      Val s = v[i];
      own[i] = consume(L, &v[i], x);
      if (s.ty->pod && s.cat == C_REG && s.var && later) {
        Val z = snapshot(L, s);
        own[i] = z.r;
      }
    }
  }
  L->holds.n = nh;
  Type *ret = d->ret;
  u32 fn;
  if (gen) {
    Type *targs[16];
    for (u32 i = 0; i < d->nparams; i++) // open literals settle the rest
      if (!v[i].ty) {
        if (bound(d, d->params[i].tyn, b))
          v[i] = coerce(L, v[i], ty_resolve(&tc, d->params[i].tyn), at[i]);
        else {
          v[i] = settle(L, v[i], at[i]);
          infer(L, d, d->params[i].tyn, v[i].ty, b);
        }
      }
    if (want && d->retn && !bound(d, d->retn, b)) infer(L, d, d->retn, want, b);
    for (u32 i = 0; i < d->ntparams; i++) {
      if (!b[i].ty) err(L, n, "it is not clear what %.*s is in this call of %.*s", SV(d->tparams[i]), SV(d->name));
      targs[i] = b[i].ty;
    }
    for (u32 i = 0; i < d->nparams; i++) {
      pty[i] = ty_resolve(&tc, d->params[i].tyn);
      if (d->params[i].mode == M_MUT) {
        if (v[i].ty != pty[i]) coerce(L, v[i], pty[i], at[i]);
      } else
        v[i] = coerce(L, v[i], pty[i], at[i]);
      if (d->params[i].mode == M_OWN && !own[i]) own[i] = consume(L, &v[i], at[i]);
    }
    ret = d->retn ? ty_resolve(&tc, d->retn) : ty_void;
    fn = fn_generic(d, targs, pty, ret);
  } else {
    for (u32 i = 0; i < d->nparams; i++) {
      pty[i] = d->params[i].ty;
      if (d->params[i].mode == M_MUT && v[i].ty != pty[i])
        coerce(L, v[i], pty[i], at[i]->k == N_MUT ? at[i]->a : at[i]);
    }
    fn = d->ext ? 0 : fn_of(d);
  }
  ty_need(ret);
  // A value that is changed must not be visible through another argument.
  for (u32 i = 0; i < d->nparams; i++) {
    if (d->params[i].mode != M_MUT || v[i].root < 0) continue;
    for (u32 j = 0; j < d->nparams; j++) {
      if (j == i || v[j].root != v[i].root || (d->params[j].mode != M_MUT && v[j].ty->pod)) continue;
      if (v[j].cat != C_REG && v[j].cat != C_MEM) continue;
      if (v[i].c0 < v[j].c0 + v[j].cn && v[j].c0 < v[i].c0 + v[i].cn)
        err(L, at[i], "%.*s is changed through one argument and used through another",
            SV(L->vars.p[v[i].root].name ? L->vars.p[v[i].root].name : d->name));
    }
  }
  if (d->ext) {
    L->line = n->line;
    return extern_call(L, d, v);
  }
  u32 na = 0, nr = ret->ncomp, args[256], res[256];
  for (u32 i = 0; i < d->nparams; i++) {
    Type *t = pty[i];
    ty_need(t);
    u32 *r = own[i] ? own[i] : to_regs(L, &v[i]);
    u32 k = d->params[i].mode == M_READ && (t->kind == TY_STR || t->kind == TY_LIST) ? 2 : t->ncomp;
    if (na + k > 250) err(L, n, "the arguments of this call are too large; pass a box or a list");
    for (u32 c = 0; c < k; c++) args[na++] = r[c];
  }
  if (nr > 200) err(L, n, "the result of this call is too large; return a box or a list");
  u32 *rr = regs(L, nr);
  for (u32 c = 0; c < nr; c++) res[c] = rr[c] = comp_reg(L, &ret->comps[c]);
  u32 *back[32];
  for (u32 i = 0; i < d->nparams; i++) {
    if (d->params[i].mode != M_MUT) continue;
    Type *t = pty[i];
    if (nr + t->ncomp > 250) err(L, n, "the changed arguments of this call are too large; pass a box or a list");
    back[i] = v[i].cat == C_REG ? v[i].r : regs(L, t->ncomp);
    for (u32 c = 0; c < t->ncomp; c++) {
      if (v[i].cat != C_REG) back[i][c] = comp_reg(L, &t->comps[c]);
      res[nr++] = back[i][c];
    }
  }
  L->line = n->line;
  call_ir(L, IR_CALL, fn, args, na, res, nr);
  if (d->inl) L->code.p[L->code.n - 1].x = CALL_INLINE;
  for (u32 i = 0; i < d->nparams; i++)
    if (d->params[i].mode == M_MUT && v[i].cat != C_REG) store(L, &v[i], back[i]);
  bool none = ret->kind == TY_VOID;
  Val o = none ? (Val){.ty = ty_void, .cat = C_VOID, .root = -1} : vreg_val(ret, rr);
  Val *prev = none || ret->pod ? NULL : &o;
  for (u32 i = 0; i < d->nparams; i++) // buffers may have changed hands inside the call, whatever it gives back
    if (d->params[i].mode != M_READ && !pty[i]->pod) {
      if (prev) {
        alias_escape(L, &v[i], prev);
        alias_escape(L, prev, &v[i]);
      }
      prev = &v[i];
    }
  if (none) return o;
  add_tmp(L, &o);
  return o;
}

static Val construct(Lower *L, Node *n, Decl *d, Type *want) { // record or variant
  Decl *o = d->kind == D_VARIANT ? d->owner : d;
  if (d->bad || o->bad) longjmp(*L->d->out, 1);
  if (d->kind == D_VARIANT && n->k != N_CALL && d->nparams)
    err(L, n, "%.*s holds values; write %.*s(...)", SV(d->name), SV(d->name));
  Node *at[64];
  u32 order[65], no;
  if (d->nparams > 64) err(L, n, "too many fields");
  match_args(L, n, d, NULL, at, order, &no, "field");
  if (want && want->kind == TY_OPT) want = want->elem;
  if (want && want->decl != o) want = NULL;
  Type *t = want ? want : o->ntparams ? NULL : ty_nominal(o, NULL, 0);
  TBind b[16];
  for (u32 i = 0; i < o->ntparams; i++) b[i] = (TBind){o->tparams[i], t ? t->args[i] : NULL};
  TyCtx tc = {o->m, L->d, b, o->ntparams};
  Val v[64];
  u32 nh = L->holds.n;
  Decl fake = *d;
  fake.tparams = o->tparams;
  fake.ntparams = o->ntparams;
  for (u32 q = 0; q < no; q++) {
    u32 i = order[q];
    Node *x = at[i], *tn = d->params[i].tyn;
    Type *ft = bound(&fake, tn, b) ? ty_resolve(&tc, tn) : NULL;
    v[i] = ft ? ex_to(L, x, ft) : ex(L, x, NULL);
    if (!ft && v[i].ty) infer(L, &fake, tn, v[i].ty, b);
    for (u32 z = q + 1; z < no; z++)
      if (at[order[z]]->fl & NF_MUTS) {
        v[i] = protect(L, v[i], at[order[z]]);
        break;
      }
    if (v[i].ty && v[i].cat == C_MEM && v[i].ty->pod) v[i] = snapshot(L, v[i]);
    if (v[i].ty && !v[i].ty->pod && !v[i].own && v[i].cat != C_STR) { // take it now, before later fields run
      Val src = v[i];
      u32 *r = consume(L, &v[i], x);
      v[i] = own_var_regs(L, &v[i], r);
      alias_escape(L, &src, &v[i]); // the new registers lead to the same list
      v[i].var = false;
      add_tmp(L, &v[i]);
    }
  }
  L->holds.n = nh;
  if (!t) {
    Type *ta[16];
    for (u32 i = 0; i < d->nparams; i++)
      if (!v[i].ty) {
        if (!bound(&fake, d->params[i].tyn, b)) {
          v[i] = settle(L, v[i], at[i]);
          infer(L, &fake, d->params[i].tyn, v[i].ty, b);
        }
      }
    for (u32 i = 0; i < o->ntparams; i++) {
      if (!b[i].ty) err(L, n, "it is not clear what %.*s is here; write the type", SV(o->tparams[i]));
      ta[i] = b[i].ty;
    }
    t = ty_nominal(o, ta, o->ntparams);
    for (u32 i = 0; i < d->nparams; i++) v[i] = coerce(L, v[i], ty_resolve(&tc, d->params[i].tyn), at[i]);
  }
  ty_need(t);
  if (d->kind == D_REC) return seq(L, t, v, at, d->nparams, NULL);
  Variant *w = &t->variants[d->tag];
  u32 *r = regs(L, t->ncomp);
  memset(r, 0, t->ncomp * sizeof *r);
  r[0] = iconst(L, t->comps[0].ty, d->tag);
  bool var = false;
  for (u32 i = 0; i < d->nparams; i++) {
    bool vv = v[i].cat == C_REG && v[i].var;
    u32 *q = consume(L, &v[i], at[i]);
    for (u32 c = 0; c < v[i].ty->ncomp; c++) {
      u32 s = w->slot[w->fields[i].comp + c];
      r[s] = recast(L, q[c], v[i].ty->comps[c].ty, t->comps[s].ty);
      var |= vv && r[s] == q[c];
    }
  }
  for (u32 s = 1; s < t->ncomp; s++)
    if (!r[s]) r[s] = ty_is_float(t->comps[s].ty) ? fconst(L, T_F64, 0) : iconst(L, T_I64, 0);
  Val out = vreg_val(t, r);
  out.var = var;
  add_tmp(L, &out);
  return out;
}

static Val fold_cast(Lower *L, Node *n, Val v, Type *t, bool wrap) { // v is a number that is known now
  bool u = v.ty->ir == T_U64;
  if (t->kind == TY_FLOAT) {
    double f = v.cat == C_FLT   ? v.f
               : t->ir == T_F32 ? (u ? (float)(u64)v.i : (float)v.i)
               : u              ? (double)(u64)v.i
                                : (double)v.i;
    return (Val){.ty = t, .cat = C_FLT, .root = -1, .f = t->ir == T_F32 ? (float)f : f};
  }
  i64 lo, hi, r;
  type_range(t, &lo, &hi);
  if (v.cat == C_FLT) {
    double f = trunc(v.f);
    bool below = f < (double)lo, above = f >= (t->ir == T_U64 ? 0x1p64 : (double)hi + 1);
    if (!wrap && (isnan(f) || below || above) && L->reach && !L->dry)
      err(L, n, "this number does not fit %s", ty_name(t));
    r = isnan(f) ? 0 : below ? lo : above ? (t->ir == T_U64 ? -1 : hi) : t->ir == T_U64 ? (i64)(u64)f : (i64)f;
  } else {
    int rest = 64 - ty_size(t->ir) * 8;
    r = ty_is_signed(t->ir) ? (i64)((u64)v.i << rest) >> rest : (i64)((u64)v.i << rest >> rest);
    if (!wrap && (r != v.i || (r < 0 && u != (t->ir == T_U64))) && L->reach && !L->dry) {
      if (u) err(L, n, "%llu does not fit %s", (unsigned long long)v.i, ty_name(t));
      err(L, n, "%lld does not fit %s", (long long)v.i, ty_name(t));
    }
  }
  Val o = int_val(t, r);
  if (t->ir == T_U64 && r < 0) {
    o.lo = 0;
    o.hi = INT64_MAX;
  }
  return o;
}

static Val convert(Lower *L, Node *n, Node *arg, Type *t, bool wrap) { // u8(x), u8%(x), str(x)
  Val v = ex(L, arg, NULL);
  if (t->kind == TY_STR) {
    v = settle(L, v, arg);
    if (v.ty->kind == TY_STR) return v;
    if (v.ty->kind == TY_LIST && v.ty->elem == g_prim[P_U8]) { // the bytes become text
      u32 *r = v.own ? consume(L, &v, arg) : copy_regs(L, v.ty, to_regs(L, &v));
      Val o = vreg_val(t, r);
      o.var = v.own && v.var;
      add_tmp(L, &o);
      return o;
    }
    Node lit = {.k = N_FMT, .op = 77, .line = arg->line, .col = arg->col, .n = UINT32_MAX, .d = (Node *)&v};
    Val d = build_text(L, &lit);
    add_tmp(L, &d);
    return d;
  }
  if (!v.ty && v.cat == C_INT && !v.big && !wrap) return coerce(L, v, t, arg);
  v = settle(L, v, arg);
  if (v.ty->kind == TY_OPT) err(L, arg, "this may be none; unwrap it first");
  if (t->kind == TY_BOOL || (!is_num(v.ty) && v.ty->kind != TY_BOOL)) {
    if (v.ty == t) return v;
    if (v.ty->kind == TY_STR && is_num(t))
      err(L, n, "text turns into a number with .to_int() or .to_f64(), because it may not be one");
    if (v.ty->kind == TY_KIND && t->kind == TY_INT) { // the position of the case
      ty_need(v.ty);
      u32 tag = union_tag(L, &v);
      Val o = scalar_val(L, t, recast(L, tag, L->vty.p[tag], t->ir));
      o.lo = 0;
      o.hi = v.ty->nvariants - 1;
      return o;
    }
    err(L, n, "%s does not convert to %s", ty_name(v.ty), ty_name(t));
  }
  if (v.ty == t) return v;
  if (is_lit(&v)) return fold_cast(L, n, v, t, wrap);
  i64 lo, hi;
  type_range(t, &lo, &hi);
  bool ku = v.ty->ir != T_U64 || v.hi != INT64_MAX;
  bool fits = v.ty->kind != TY_FLOAT && v.lo >= lo && ((v.hi <= hi && ku) || (t->ir == T_U64 && v.lo >= 0));
  u32 a = to_reg(L, &v), d = vr(L, t->ir);
  Ins *i = emit(L, IR_CAST, t->ir, d, a, 0, 0);
  i->x = v.ty->ir;
  i->fl = t->kind == TY_FLOAT ? 0 : wrap ? F_WRAP | (fits ? F_SAFE : 0) : fits ? F_SAFE : 0;
  Val o = scalar_val(L, t, d);
  if (v.ty->kind != TY_FLOAT && t->kind == TY_INT) {
    if (fits)
      o = with_range(o, v.lo, ku ? v.hi : INT64_MAX);
    else if (!wrap)
      o = with_range(o, v.lo, ku ? v.hi : INT64_MAX); // it trapped otherwise
  }
  return o;
}

static Val opt_int(Lower *L, u32 value, u32 some, Type *t) { // optional number from value and flag registers
  Type *o = ty_opt(t);
  ty_need(o);
  u32 *r = regs(L, 2);
  r[0] = value;
  r[1] = some;
  return vreg_val(o, r);
}

static u32 as_bool(Lower *L, u32 r) { // a runtime result that is 0 or 1
  u32 d = vr(L, T_BOOL);
  Ins *i = emit(L, IR_CMP, T_I64, d, r, 0, 0);
  i->x = CC_NE;
  i->fl = F_IMM;
  return d;
}

static NORETURN void arg_count(Lower *L, Node *n, Sym *s, u32 want) {
  err(L, n, "%.*s takes %u argument%s", SV(s), want, want == 1 ? "" : "s");
}

static Val text_value(Lower *L, u32 p, u32 n) { // an owned str whose capacity is its length
  u32 *r = regs(L, 3);
  r[0] = p;
  r[1] = n;
  r[2] = n;
  Val v = vreg_val(g_prim[P_STR], r);
  add_tmp(L, &v);
  return v;
}

static Val maybe_block(Lower *L, Type *t, u32 *q) { // an owned text or list, or none if q[0] is null
  Type *o = ty_opt(t);
  ty_need(o);
  u32 *z = regs(L, 3);
  z[0] = q[0];
  z[1] = q[1];
  z[2] = q[1];
  Val v = vreg_val(o, z);
  add_tmp(L, &v);
  return v;
}

static Val float_arg(Lower *L, Node *n, Type *h, Sym *name) { // an f64, or an f32 if there is a hint or it is one
  Type *t = h && h->kind == TY_FLOAT ? h : g_prim[P_F64];
  Val v = ex(L, n, t);
  if (!v.ty) v = coerce(L, v, t, n);
  if (v.ty->kind != TY_FLOAT)
    err(L, n, "%.*s works on floats, not on %s; convert with f64(...)", SV(name), ty_name(v.ty));
  return v;
}

static Val literal_result(Type *t, int bi, const double *x, u32 n) { // a math function in the value of a constant
  Decl *d = math_fun(bi);
  double r = math_now(d, fn_of(d), x, n);
  return (Val){.ty = t, .cat = C_FLT, .root = -1, .f = t->ir == T_F32 ? (float)r : r};
}

static Val builtin(Lower *L, Node *n, int bi, Node *recv, Type *want) {
  Node *a[4] = {0};
  u32 na = 0;
  Sym *name = n->a->sym;
  if (recv) a[na++] = recv;
  for (Node *x = n->b; x; x = x->next) {
    if (x->k == N_NAMED) err(L, x, "%.*s takes no named arguments", SV(name));
    if (na < 4) a[na] = x;
    na++;
  }
#define NEED(k)                                \
  do {                                         \
    if (na != (k)) arg_count(L, n, name, (k)); \
  } while (0)
  Type *h = num_hint(want);
  switch (bi) {
  case BI_SQRT:
  case BI_FLOOR:
  case BI_CEIL:
  case BI_TRUNC: {
    NEED(1);
    Val v = float_arg(L, a[0], h, name);
    if (v.cat == C_FLT) {
      double f = v.f;
      switch (bi) {
      case BI_SQRT: f = sqrt(f); break;
      case BI_FLOOR: f = floor(f); break;
      case BI_CEIL: f = ceil(f); break;
      case BI_TRUNC: f = trunc(f); break;
      }
      v.f = v.ty->ir == T_F32 ? (float)f : f;
      return v;
    }
    static const u8 OP[] = {[BI_SQRT] = IR_FSQRT, [BI_FLOOR] = IR_FFLOOR, [BI_CEIL] = IR_FCEIL, [BI_TRUNC] = IR_FTRUNC};
    u32 x = to_reg(L, &v), d = vr(L, v.ty->ir);
    emit(L, OP[bi], v.ty->ir, d, x, 0, 0);
    return scalar_val(L, v.ty, d);
  }
  case BI_SIN:
  case BI_COS:
  case BI_TAN:
  case BI_EXP:
  case BI_LOG: {
    NEED(1);
    Val v = float_arg(L, a[0], h, name);
    if (v.cat == C_FLT && L->constant) return literal_result(v.ty, bi, &v.f, 1);
    u32 x = to_reg(L, &v);
    if (v.ty->ir == T_F64) return scalar_val(L, v.ty, call_math(L, math_fun(bi), 1, x, 0));
    return scalar_val(L, v.ty, recast(L, call_math(L, math_fun(bi), 1, recast(L, x, T_F32, T_F64), 0), T_F64, T_F32));
  }
  case BI_ATAN2:
  case BI_POW: {
    NEED(2);
    Val x = ex_to(L, a[0], g_prim[P_F64]);
    x = protect(L, x, a[1]);
    if (x.cat == C_MEM) x = snapshot(L, x);
    Val y = ex_to(L, a[1], g_prim[P_F64]);
    if (x.cat == C_FLT && y.cat == C_FLT && L->constant)
      return literal_result(g_prim[P_F64], bi, (double[]){x.f, y.f}, 2);
    u32 xr = to_reg(L, &x), yr = to_reg(L, &y);
    return scalar_val(L, g_prim[P_F64], call_math(L, math_fun(bi), 2, xr, yr));
  }
  case BI_ABS: {
    NEED(1);
    Val v = settle(L, ex(L, a[0], h), a[0]);
    if (v.cat == C_MEM) v = snapshot(L, v);
    if (v.ty->kind == TY_FLOAT) {
      if (v.cat == C_FLT) {
        v.f = fabs(v.f);
        return v;
      }
      u32 x = to_reg(L, &v), d = vr(L, v.ty->ir);
      emit(L, IR_FABS, v.ty->ir, d, x, 0, 0);
      return scalar_val(L, v.ty, d);
    }
    if (v.ty->kind != TY_INT) err(L, a[0], "abs works on numbers, not on %s", ty_name(v.ty));
    if (v.lo >= 0) return v;
    i64 lo, hi;
    type_range(v.ty, &lo, &hi);
    u32 x = to_reg(L, &v), m = vr(L, v.ty->ir), neg = vr(L, T_BOOL), d = vr(L, v.ty->ir);
    emit(L, IR_NEG, v.ty->ir, m, x, 0, 0)->fl = v.lo > lo ? F_SAFE : 0;
    Ins *i = emit(L, IR_CMP, v.ty->ir, neg, x, 0, 0);
    i->x = CC_LT;
    i->fl = F_IMM;
    emit(L, IR_SEL, v.ty->ir, d, neg, m, x);
    i64 up = v.hi > (v.lo == INT64_MIN ? INT64_MAX : -v.lo) ? v.hi : (v.lo == INT64_MIN ? INT64_MAX : -v.lo);
    return with_range(scalar_val(L, v.ty, d), 0, up);
  }
  case BI_MIN:
  case BI_MAX: {
    if (na < 2 || na > 4) err(L, n, "%.*s takes 2 to 4 values", SV(name));
    Val v = ex(L, a[0], h);
    for (u32 i = 1; i < na; i++) {
      v = protect(L, v, a[i]);
      if (v.cat == C_MEM) v = snapshot(L, v);
      Val w = ex(L, a[i], v.ty ? v.ty : h);
      unify(L, n, bi == BI_MIN ? TK_LT : TK_GT, &v, &w);
      if (!v.ty) {
        Type *t = h ? h : v.cat == C_FLT ? g_prim[P_F64] : g_prim[P_INT];
        v = coerce(L, v, t, a[0]);
        w = coerce(L, w, t, a[i]);
      }
      if (!is_num(v.ty)) err(L, n, "%.*s works on numbers, not on %s", SV(name), ty_name(v.ty));
      u32 x = to_reg(L, &v), y = to_reg(L, &w), c = vr(L, T_BOOL), d = vr(L, v.ty->ir);
      emit(L, IR_CMP, v.ty->ir, c, y, x, 0)->x = bi == BI_MIN ? CC_LT : CC_GT;
      emit(L, IR_SEL, v.ty->ir, d, c, y, x);
      Val o = scalar_val(L, v.ty, d);
      if (v.ty->kind == TY_INT) {
        o.lo = bi == BI_MIN ? (v.lo < w.lo ? v.lo : w.lo) : (v.lo > w.lo ? v.lo : w.lo);
        o.hi = bi == BI_MIN ? (v.hi < w.hi ? v.hi : w.hi) : (v.hi > w.hi ? v.hi : w.hi);
      }
      v = o;
    }
    return v;
  }
  case BI_CLOCK: NEED(0); return scalar_val(L, g_prim[P_INT], rt1(L, RT_clock_ns, T_I64, 0));
  case BI_ARGS: {
    NEED(0);
    Decl *d = find_decl(sym_c("args_list"), g_prelude);
    return call_fun(L, &(Node){.k = N_CALL, .line = n->line, .col = n->col}, d, NULL, NULL);
  }
  case BI_READ: {
    NEED(1);
    Val p = ex_to(L, a[0], g_prim[P_STR]);
    u32 *r = to_regs(L, &p), q[2] = {vr(L, T_PTR), vr(L, T_I64)}, x[2] = {r[0], r[1]};
    call_ir(L, IR_RT, RT_read_file, x, 2, q, 2);
    return maybe_block(L, g_prim[P_STR], q);
  }
  case BI_WRITE: {
    NEED(2);
    Val p = ex_to(L, a[0], g_prim[P_STR]);
    p = protect(L, p, a[1]);
    Val t = ex_to(L, a[1], g_prim[P_STR]);
    u32 *r = to_regs(L, &p), *q = to_regs(L, &t);
    return bool_reg(L, as_bool(L, rt1(L, RT_write_file, T_I64, 4, r[0], r[1], q[0], q[1])));
  }
  case BI_INPUT: {
    NEED(0);
    u32 q[2] = {vr(L, T_PTR), vr(L, T_I64)};
    call_ir(L, IR_RT, RT_read_in, NULL, 0, q, 2);
    return text_value(L, q[0], q[1]);
  }
  case BI_EXIT: {
    if (na > 1) NEED(1);
    Val c = na ? ex_to(L, a[0], g_prim[P_INT]) : int_val(g_prim[P_INT], 0);
    rt0(L, RT_exit, 1, to_reg(L, &c));
    emit(L, IR_TRAP, 0, 0, 0, 0, TRAP_UNREACHABLE);
    L->reach = false;
    return (Val){.ty = ty_void, .cat = C_VOID, .root = -1};
  }
  case BI_PANIC: {
    NEED(1);
    Val m = ex_to(L, a[0], g_prim[P_STR]);
    u32 *r = to_regs(L, &m);
    rt0(L, RT_check_fail, 3, r[0], r[1], iconst(L, T_I64, n->line));
    emit(L, IR_TRAP, 0, 0, 0, 0, TRAP_UNREACHABLE);
    L->reach = false;
    return (Val){.ty = ty_void, .cat = C_VOID, .root = -1};
  }
  case BI_MUST: {
    NEED(1);
    Val v = settle(L, ex(L, a[0], NULL), a[0]);
    if (v.ty->kind != TY_OPT) err(L, a[0], "must unwraps optionals, but this is %s", ty_name(v.ty));
    if (v.cat == C_MEM && v.ty->pod) v = snapshot(L, v);
    u32 none = vr(L, T_BOOL), s = is_some(L, &v);
    emit(L, IR_XOR, T_BOOL, none, s, 1, 0)->fl = F_IMM;
    emit(L, IR_TRAPIF, 0, 0, none, 0, TRAP_NONE);
    Val p = payload(L, &v);
    p.own = v.own;
    if (v.own && v.tmp) {
      L->tmps.p[v.tmp - 1].ty = p.ty;
      L->tmps.p[v.tmp - 1].r = to_regs(L, &p);
    }
    if (p.cat == C_MEM && p.ty->pod) p = snapshot(L, p);
    return p;
  }
  case BI_SWAP: {
    NEED(2);
    Val v[2];
    for (int i = 0; i < 2; i++) {
      Node *x = a[i]->k == N_MUT ? a[i]->a : recv && i == 0 ? a[i] : NULL;
      if (!x) err(L, a[i], "swap changes both arguments; write swap(a!, b!)");
      v[i] = place(L, x, true);
      if (v[i].cat != C_REG && v[i].cat != C_MEM) err(L, x, "this is not a variable");
      if (i == 0 && v[0].cat == C_MEM && a[1]->a && (a[1]->a->fl & NF_MUTS)) hold(L, &v[0], NULL);
    }
    if (v[0].ty != v[1].ty)
      err(L, n, "swap needs two places of one type, but got %s and %s", ty_name(v[0].ty), ty_name(v[1].ty));
    u32 k = v[0].ty->ncomp, *x = regs(L, k), *y = regs(L, k);
    for (int i = 0; i < 2; i++) {
      u32 *r = to_regs(L, &v[i]), *z = i ? y : x;
      for (u32 c = 0; c < k; c++) {
        if (v[i].cat == C_REG) {
          z[c] = comp_reg(L, &v[i].ty->comps[c]);
          mov(L, v[i].ty->comps[c].ty, z[c], r[c]);
        } else
          z[c] = r[c];
      }
    }
    L->noretarget = true;
    store(L, &v[0], y);
    store(L, &v[1], x);
    L->noretarget = false;
    alias_escape(L, &v[0], &v[1]);
    alias_escape(L, &v[1], &v[0]);
    return (Val){.ty = ty_void, .cat = C_VOID, .root = -1};
  }
  case BI_POPCOUNT:
  case BI_CLZ:
  case BI_CTZ: {
    NEED(1);
    Val v = settle(L, ex(L, a[0], NULL), a[0]);
    if (v.ty->kind != TY_INT) err(L, a[0], "%.*s works on whole numbers", SV(name));
    u32 x = to_reg(L, &v), d = vr(L, T_I64);
    emit(L, bi == BI_CLZ ? IR_CLZ : bi == BI_CTZ ? IR_CTZ : IR_POPCNT, v.ty->ir, d, x, 0, 0);
    return with_range(scalar_val(L, g_prim[P_INT], d), 0, 64);
  }
  case BI_MULHI: {
    NEED(2);
    Val x = ex_to(L, a[0], g_prim[P_U64]);
    x = protect(L, x, a[1]);
    if (x.cat == C_MEM) x = snapshot(L, x);
    Val y = ex_to(L, a[1], g_prim[P_U64]);
    u32 xr = to_reg(L, &x), yr = to_reg(L, &y);
    return scalar_val(L, g_prim[P_U64], op2(L, IR_MULHI, T_U64, xr, yr, 0));
  }
  case BI_BITS:
  case BI_FROM_BITS: {
    NEED(1);
    Type *from = g_prim[bi == BI_BITS ? P_F64 : P_U64], *to = g_prim[bi == BI_BITS ? P_U64 : P_F64];
    Val v = ex_to(L, a[0], from);
    u32 x = to_reg(L, &v), d = vr(L, to->ir);
    emit(L, IR_BITS, to->ir, d, x, 0, 0)->x = from->ir;
    return scalar_val(L, to, d);
  }
  case BI_ARGC: NEED(0); return scalar_val(L, g_prim[P_INT], rt1(L, RT_arg_count, T_I64, 0));
  case BI_ARGV: {
    NEED(1);
    Val v = ex_to(L, a[0], g_prim[P_INT]);
    u32 x = to_reg(L, &v), q[2] = {vr(L, T_PTR), vr(L, T_I64)}, r[3];
    call_ir(L, IR_RT, RT_arg, &x, 1, q, 2);
    r[0] = q[0];
    r[1] = q[1];
    r[2] = iconst(L, T_I64, 0);
    Val o = vreg_val(g_prim[P_STR], copy_regs(L, g_prim[P_STR], r));
    add_tmp(L, &o);
    return o;
  }
  case BI_HASH: {
    NEED(1);
    Val v = settle(L, ex(L, a[0], NULL), a[0]);
    return scalar_val(L, g_prim[P_U64], hash_regs(L, v.ty, to_regs(L, &v)));
  }
  }
  err(L, n, "%.*s is not available yet", SV(name));
}

// xs.push(v), text.find(t), map.has(k) ... NULL type when the name is no built-in method of the type
static void not_negative(Lower *L, u32 length) {
  u32 neg = vr(L, T_BOOL);
  Ins *q = emit(L, IR_CMP, T_I64, neg, length, 0, 0);
  q->x = CC_LT;
  q->fl = F_IMM;
  emit(L, IR_TRAPIF, 0, 0, neg, 0, TRAP_NEGLEN);
}

static bool method(Lower *L, Node *n, Type *rt, Type *want, Val *out) {
  Node *rn = n->a->a, *a = n->b, *b = a ? a->next : NULL;
  Sym *s = n->a->sym;
  u32 na = n->n;
  (void)want;
  *out = (Val){.ty = ty_void, .cat = C_VOID, .root = -1};
#define ARGS(k)                             \
  do {                                      \
    if (na != (k)) arg_count(L, n, s, (k)); \
  } while (0)
  while (rt->kind == TY_BOX) rt = rt->elem;
  if ((s == S.valid || s == S.hex || s == S.unhex) &&
      (rt->kind == TY_STR || (rt->kind == TY_LIST && rt->elem == g_prim[P_U8]))) {
    ARGS(0);
    Val t = settle(L, place(L, rn, false), rn);
    while (t.ty->kind == TY_BOX) t = unbox(L, &t);
    u32 *r = to_regs(L, &t), x[2] = {r[0], r[1]}, q[2];
    if (s == S.valid) {
      *out = bool_reg(L, as_bool(L, rt1(L, RT_utf8, T_I64, 2, r[0], r[1])));
      return true;
    }
    q[0] = vr(L, T_PTR);
    q[1] = vr(L, T_I64);
    call_ir(L, IR_RT, s == S.hex ? RT_hex : RT_unhex, x, 2, q, 2);
    if (s == S.hex)
      *out = text_value(L, q[0], q[1]);
    else
      *out = maybe_block(L, ty_list(g_prim[P_U8]), q);
    return true;
  }
  if (s == S.grown_ && extern_huz(L->m) && (rt->kind == TY_STR || rt->kind == TY_LIST)) {
    ARGS(1); // the runtime has written so many more elements into the room that `reserve` has made
    Val x = snapshot(L, ex_to(L, a, g_prim[P_INT])), l = place(L, rn, true);
    while (l.ty->kind == TY_BOX) l = unbox(L, &l);
    u32 *r = to_regs(L, &l), more = to_reg(L, &x), over = vr(L, T_BOOL);
    emit(L, IR_CMP, T_U64, over, more, op2(L, IR_SUBW, T_I64, r[2], r[1], 0), 0)->x = CC_GT;
    emit(L, IR_TRAPIF, 0, 0, over, 0, TRAP_BOUNDS);
    set_len(L, &l, op2(L, IR_ADD, T_I64, r[1], more, F_SAFE));
    return true;
  }
  if (s == S.unpack && rt->kind == TY_LIST && rt->elem == g_prim[P_U8]) {
    ARGS(1);
    if (a->k != N_MUT) err(L, a, "unpack moves this position behind the number; write a ! after it");
    Val t = settle(L, place(L, rn, false), rn), at = place(L, a->a, true);
    while (t.ty->kind == TY_BOX) t = unbox(L, &t);
    if (at.ty != g_prim[P_INT]) err(L, a, "the position must be an int, not %s", ty_name(at.ty));
    u32 *r = to_regs(L, &t), i = to_reg(L, &at), over = vr(L, T_BOOL), in[2] = {vr(L, T_PTR)},
        q[2] = {vr(L, T_U64), vr(L, T_I64)};
    emit(L, IR_CMP, T_U64, over, i, r[1], 0)->x = CC_GT;
    emit(L, IR_TRAPIF, 0, 0, over, 0, TRAP_BOUNDS);
    emit(L, IR_LEA, T_PTR, in[0], r[0], i, 1);
    in[1] = op2(L, IR_SUB, T_I64, r[1], i, F_SAFE);
    call_ir(L, IR_RT, RT_unpack, in, 2, q, 2);
    u32 end = op2(L, IR_ADD, T_I64, i, q[1], F_SAFE), *z = regs(L, 2);
    store(L, &at, &end);
    z[0] = q[0], z[1] = as_bool(L, q[1]);
    Type *o = ty_opt(g_prim[P_U64]);
    ty_need(o);
    *out = vreg_val(o, z);
    return true;
  }
  if (rt->kind == TY_LIST) {
    Type *e = rt->elem;
    ty_need(e);
    if (s == S.pack && e == g_prim[P_U8]) {
      ARGS(1);
      Val v = snapshot(L, ex_to(L, a, g_prim[P_U64])), l = place(L, rn, true);
      while (l.ty->kind == TY_BOX) l = unbox(L, &l);
      Val d = vreg_val(l.ty, to_regs(L, &l));
      room(L, &d, 0, 10);
      add_len(L, &d, rt1(L, RT_pack, T_I64, 2, text_end(L, &d), to_reg(L, &v)));
      if (l.cat != C_REG) store(L, &l, d.r);
      return true;
    }
    if (s == S.push) {
      ARGS(1);
      Val v = ex_to(L, a, e);
      if (v.cat == C_MEM && e->pod) v = snapshot(L, v);
      Val l = place(L, rn, true);
      while (l.ty->kind == TY_BOX) l = unbox(L, &l);
      push_value(L, &l, &v, a, false);
      return true;
    }
    if (s == S.pop || s == S.clear || s == S.insert || s == S.remove || s == S.swap || s == S.reserve ||
        s == S.truncate || (s == S.append && e->pod) || (s == S.sort && (is_num(e) || e == g_prim[P_STR]))) {
      Val x = {0}, y = {0};
      if (s == S.insert || s == S.remove || s == S.swap || s == S.reserve || s == S.truncate) {
        ARGS(s == S.insert || s == S.swap ? 2 : 1);
        x = snapshot(L, ex_to(L, a, g_prim[P_INT]));
        if (s == S.insert) {
          y = ex_to(L, b, e);
          if (y.cat == C_MEM && e->pod) y = snapshot(L, y);
        }
        if (s == S.swap) y = snapshot(L, ex_to(L, b, g_prim[P_INT]));
      } else if (s == S.append) {
        ARGS(1);
        y = ex_to(L, a, rt);
        hold(L, &y, NULL);
      } else
        ARGS(0);
      u32 nh = L->holds.n;
      Val l = place(L, rn, true);
      L->holds.n = s == S.append ? nh - (y.root >= 0) : nh;
      while (l.ty->kind == TY_BOX) l = unbox(L, &l);
      if (s == S.pop) {
        *out = pop_value(L, &l);
        return true;
      }
      u32 *r = to_regs(L, &l);
      if (s == S.sort) {
        if (is_num(e) && e->size < 8) {
          int kind = e->kind == TY_FLOAT ? 2 : ty_is_signed(e->ir);
          rt0(L, RT_sort_narrow, 3, r[0], r[1], iconst(L, T_I64, e->size * 4 + kind));
        } else
          rt0(L,
              e->kind == TY_STR     ? RT_sort_str
              : e->kind == TY_FLOAT ? RT_sort_f64
              : ty_is_signed(e->ir) ? RT_sort_i64
                                    : RT_sort_u64,
              2, r[0], r[1]);
        return true;
      }
      if (s == S.swap) {
        u32 i = to_reg(L, &x), j = to_reg(L, &y);
        emit(L, IR_BOUND, 0, 0, i, r[1], 0);
        emit(L, IR_BOUND, 0, 0, j, r[1], 0);
        Val p = elem_at(L, &l, r[0], i), q = elem_at(L, &l, r[0], j);
        u32 *pr = to_regs(L, &p), *qr = to_regs(L, &q);
        store(L, &p, qr);
        store(L, &q, pr);
        return true;
      }
      if (s == S.clear || s == S.truncate) {
        u32 keep = s == S.clear ? iconst(L, T_I64, 0) : to_reg(L, &x), end = new_label(L);
        if (s == S.truncate) not_negative(L, keep);
        jcc(L, CC_LE, T_I64, r[1], keep, end, 0);
        if (!e->pod) {
          u32 i = vr(L, T_I64), top = new_label(L);
          mov(L, T_I64, i, keep);
          emit(L, IR_LOOP, 0, 0, 0, 0, 0);
          L->labref.p[top] |= L->reach;
          label(L, top);
          Val p = elem_at(L, &l, r[0], i);
          drop_place(L, &p);
          emit(L, IR_ADD, T_I64, i, i, 1, 0)->fl = F_SAFE | F_IMM;
          jcc(L, CC_LT, T_I64, i, r[1], top, F_LIKELY);
          emit(L, IR_ENDLOOP, 0, 0, 0, 0, 0);
        }
        set_len(L, &l, keep);
        label(L, end);
        return true;
      }
      if (s == S.append && e->size == 1) {
        u32 *q = to_regs(L, &y);
        Val d = vreg_val(l.ty, r);
        app_bytes(L, &d, q[0], q[1], false);
        if (l.cat != C_REG) store(L, &l, r);
        return true;
      }
      if (s == S.reserve || s == S.append) {
        u32 extra = s == S.reserve ? to_reg(L, &x) : to_regs(L, &y)[1];
        rt_grow(L, RT_reserve, r[0], r[2], 5, r[0], r[2], r[1], extra, iconst(L, T_I64, e->size));
        if (s == S.append) {
          u32 p = vr(L, T_PTR), bytes = op2i(L, IR_MUL, T_I64, extra, (i32)e->size, F_SAFE);
          emit(L, IR_LEA, T_PTR, p, r[0], r[1], e->size);
          rt0(L, RT_copy, 3, p, to_regs(L, &y)[0], bytes);
          u32 n1 = op2(L, IR_ADD, T_I64, r[1], extra, F_SAFE);
          if (l.cat == C_REG)
            mov(L, T_I64, r[1], n1);
          else
            r[1] = n1;
        }
        if (l.cat != C_REG) store(L, &l, r);
        return true;
      }
      u32 i = to_reg(L, &x);
      if (s == S.insert) {
        Val src = y;
        u32 *q = consume(L, &y, b), over = vr(L, T_BOOL);
        emit(L, IR_CMP, T_U64, over, i, r[1], 0)->x = CC_GT;
        emit(L, IR_TRAPIF, 0, 0, over, 0, TRAP_BOUNDS);
        rt_grow(L, RT_reserve, r[0], r[2], 5, r[0], r[2], r[1], iconst(L, T_I64, 1), iconst(L, T_I64, e->size));
        u32 from = vr(L, T_PTR), to = vr(L, T_PTR), cnt = op2(L, IR_SUB, T_I64, r[1], i, F_SAFE);
        emit(L, IR_LEA, T_PTR, from, r[0], i, e->size);
        emit(L, IR_LEA, T_PTR, to, from, 1, e->size)->fl = F_IMM;
        rt0(L, RT_move, 3, to, from, op2i(L, IR_MUL, T_I64, cnt, (i32)e->size, F_SAFE));
        put_item(L, from, e, 0, q, 0);
        u32 n1 = op2i(L, IR_ADD, T_I64, r[1], 1, F_SAFE);
        if (l.cat == C_REG)
          mov(L, T_I64, r[1], n1);
        else {
          r[1] = n1;
          store(L, &l, r);
        }
        alias_escape(L, &src, &l);
        return true;
      }
      // remove(i) gives the element back
      emit(L, IR_BOUND, 0, 0, i, r[1], 0);
      Val p = elem_at(L, &l, r[0], i);
      u32 *q = to_regs(L, &p), from = vr(L, T_PTR), to = vr(L, T_PTR);
      u32 n1 = op2i(L, IR_SUB, T_I64, r[1], 1, F_SAFE), cnt = op2(L, IR_SUB, T_I64, n1, i, F_SAFE);
      emit(L, IR_LEA, T_PTR, to, r[0], i, e->size);
      emit(L, IR_LEA, T_PTR, from, to, 1, e->size)->fl = F_IMM;
      rt0(L, RT_move, 3, to, from, op2i(L, IR_MUL, T_I64, cnt, (i32)e->size, F_SAFE));
      set_len(L, &l, n1);
      *out = vreg_val(e, q);
      add_tmp(L, out);
      return true;
    }
    if (s == S.last || s == S.first) {
      ARGS(0);
      Val l = settle(L, place(L, rn, false), rn);
      while (l.ty->kind == TY_BOX) l = unbox(L, &l);
      *out = list_end(L, &l, s == S.last);
      return true;
    }
    return false;
  }
  if (rt->kind == TY_STR) {
    if (s == S.clear || s == S.push || s == S.reserve || s == S.truncate || s == S.pop) {
      Val x = {0};
      if (s == S.clear || s == S.pop)
        ARGS(0);
      else {
        ARGS(1);
        x = snapshot(L, ex_to(L, a, g_prim[s == S.push ? P_U8 : P_INT]));
      }
      Val l = place(L, rn, true);
      while (l.ty->kind == TY_BOX) l = unbox(L, &l);
      u32 *r = to_regs(L, &l);
      if (s == S.pop) {
        u32 some = vr(L, T_BOOL), v = vr(L, T_U8), end = new_label(L);
        Ins *q = emit(L, IR_CMP, T_I64, some, r[1], 0, 0);
        q->x = CC_GT;
        q->fl = F_IMM;
        emit(L, IR_ICONST, T_U8, v, 0, 0, 0);
        jz(L, some, end, F_UNLIKELY);
        u32 n1 = op2i(L, IR_SUB, T_I64, r[1], 1, F_SAFE);
        emit(L, IR_LDX, T_U8, v, r[0], n1, 0)->x = alias_class(L, &l, false);
        set_len(L, &l, n1);
        label(L, end);
        *out = opt_int(L, v, some, g_prim[P_U8]);
        return true;
      }
      if (s == S.clear || s == S.truncate) {
        u32 keep = s == S.clear ? iconst(L, T_I64, 0) : to_reg(L, &x), less = vr(L, T_BOOL), n1 = vr(L, T_I64);
        if (s == S.clear) {
          set_len(L, &l, keep);
          return true;
        }
        not_negative(L, keep);
        emit(L, IR_CMP, T_I64, less, keep, r[1], 0)->x = CC_LT;
        emit(L, IR_SEL, T_I64, n1, less, keep, r[1]);
        set_len(L, &l, n1);
        return true;
      }
      if (s == S.push) {
        emit(L, IR_GROW, T_PTR, 1, r[0], r[2], r[1]);
        emit(L, IR_STX, T_U8, 0, r[0], r[1], to_reg(L, &x))->x = alias_class(L, &l, false);
        if (l.cat == C_REG)
          emit(L, IR_ADD, T_I64, r[1], r[1], 1, 0)->fl = F_SAFE | F_IMM;
        else {
          r[1] = op2i(L, IR_ADD, T_I64, r[1], 1, F_SAFE);
          store(L, &l, r);
        }
        return true;
      }
      rt_grow(L, RT_reserve, r[0], r[2], 5, r[0], r[2], r[1], to_reg(L, &x), iconst(L, T_I64, 1));
      if (l.cat != C_REG) store(L, &l, r);
      return true;
    }
    if (s == S.find || s == S.starts || s == S.ends || s == S.has) {
      ARGS(1);
      Val t = settle(L, place(L, rn, false), rn);
      while (t.ty->kind == TY_BOX) t = unbox(L, &t);
      t = protect(L, t, a);
      Val u = ex_to(L, a, g_prim[P_STR]);
      u32 *r = to_regs(L, &t), *q = to_regs(L, &u);
      if (s == S.find || s == S.has) {
        u32 at = rt1(L, RT_str_find, T_I64, 4, r[0], r[1], q[0], q[1]), some = vr(L, T_BOOL);
        Ins *i = emit(L, IR_CMP, T_I64, some, at, 0, 0);
        i->x = CC_GE;
        i->fl = F_IMM;
        *out = s == S.has ? bool_reg(L, some) : opt_int(L, at, some, g_prim[P_INT]);
        return true;
      }
      u32 d = vr(L, T_BOOL), end = new_label(L), p = r[0];
      emit(L, IR_ICONST, T_BOOL, d, 0, 0, 0);
      jcc(L, CC_LT, T_I64, r[1], q[1], end, 0);
      if (s == S.ends) {
        u32 off = op2(L, IR_SUB, T_I64, r[1], q[1], F_SAFE);
        p = vr(L, T_PTR);
        emit(L, IR_LEA, T_PTR, p, r[0], off, 1);
      }
      mov(L, T_BOOL, d, as_bool(L, rt1(L, RT_str_eq, T_I64, 4, p, q[1], q[0], q[1])));
      label(L, end);
      *out = bool_reg(L, d);
      return true;
    }
    if (s == S.to_int || s == S.to_u64 || s == S.to_f64) {
      ARGS(0);
      Val t = settle(L, place(L, rn, false), rn);
      while (t.ty->kind == TY_BOX) t = unbox(L, &t);
      u32 *r = to_regs(L, &t), x[2] = {r[0], r[1]}, q[2] = {vr(L, T_I64), vr(L, T_I64)};
      if (s == S.to_u64) q[0] = vr(L, T_U64);
      call_ir(L, IR_RT, s == S.to_int ? RT_parse_int : s == S.to_u64 ? RT_parse_uint : RT_parse_f64, x, 2, q, 2);
      u32 v = q[0];
      if (s == S.to_f64) {
        v = vr(L, T_F64);
        emit(L, IR_BITS, T_F64, v, q[0], 0, 0)->x = T_I64;
      }
      *out = opt_int(L, v, as_bool(L, q[1]), g_prim[s == S.to_int ? P_INT : s == S.to_u64 ? P_U64 : P_F64]);
      return true;
    }
    if (s == S.bytes) { // the same memory, seen as a list
      ARGS(0);
      Val t = settle(L, place(L, rn, false), rn);
      while (t.ty->kind == TY_BOX) t = unbox(L, &t);
      Val o = vreg_val(ty_list(g_prim[P_U8]), to_regs(L, &t));
      ty_need(o.ty);
      o.root = t.root;
      o.c0 = t.c0;
      o.cn = t.cn;
      o.tmp = t.tmp;
      o.own = t.own;
      o.hfrom = t.hfrom;
      o.var = t.var;
      o.dc = t.dc;
      if (t.own && t.tmp) L->tmps.p[t.tmp - 1].ty = o.ty;
      *out = o;
      return true;
    }
    return false;
  }
  if (rt->kind == TY_MAP) {
    if (s == S.has) {
      ARGS(1);
      Val m = settle(L, place(L, rn, false), rn);
      while (m.ty->kind == TY_BOX) m = unbox(L, &m);
      m = protect(L, m, a);
      Val k = ex_to(L, a, rt->key), f = map_find(L, &m, &k, a);
      *out = bool_reg(L, is_some(L, &f));
      return true;
    }
    if (s == S.remove) {
      ARGS(1);
      Val k = ex_to(L, a, rt->key);
      if (k.ty->pod)
        k = snapshot(L, k);
      else
        hold(L, &k, NULL);
      Val m = place(L, rn, true);
      if (!k.ty->pod && k.root >= 0) L->holds.n--;
      while (m.ty->kind == TY_BOX) m = unbox(L, &m);
      *out = map_remove(L, &m, &k, n);
      return true;
    }
    if (s == S.reserve) {
      ARGS(1);
      Val x = snapshot(L, ex_to(L, a, g_prim[P_INT])), m = place(L, rn, true);
      while (m.ty->kind == TY_BOX) m = unbox(L, &m);
      map_reserve(L, &m, to_reg(L, &x));
      return true;
    }
    if (s == S.clear) {
      ARGS(0);
      Val m = place(L, rn, true);
      while (m.ty->kind == TY_BOX) m = unbox(L, &m);
      drop_place(L, &m);
      Val z = default_value(L, m.ty, n);
      store(L, &m, z.r);
      return true;
    }
    return false;
  }
  return false;
#undef ARGS
}

static Val method_call(Lower *L, Node *n, Type *want) {
  Node *f = n->a, *r = f->a;
  if (r->k == N_ID && !find_var(L, r->sym)) {
    Module *m = used_module(L, r->sym);
    if (m) {
      Decl *d = find_decl(f->sym, m);
      if (!d || d->m != m) err(L, f, "%.*s has nothing named %.*s", SV(r->sym), SV(f->sym));
      if (d->kind == D_FUN) return call_fun(L, n, d, NULL, want);
      if (d->kind == D_REC || d->kind == D_VARIANT) return construct(L, n, d, want);
      err(L, f, "%.*s cannot be called", SV(f->sym));
    }
    Decl *k = find_decl(r->sym, L->m);
    if (k && k->kind == D_KIND) {
      for (u32 i = 0; i < k->nvars; i++)
        if (k->vars[i]->name == f->sym) return construct(L, n, k->vars[i], want);
      err(L, f, "%.*s has no case %.*s", SV(r->sym), SV(f->sym));
    }
  }
  Decl *c = r->k == N_ID || r->k == N_FIELD ? named(L, r) : NULL; // Red.name()
  Type *rt = c && c->kind == D_VARIANT ? NULL : lhs_type(L, r);
  Val v, out;
  Node held;
  if (!rt) { // not a place: evaluate once, then use the value under a node of its own
    v = settle(L, ex(L, r, NULL), r);
    rt = v.ty;
    held = (Node){.k = N_FMT, .op = 77, .line = r->line, .col = r->col, .d = (Node *)&v};
    f->a = &held;
  }
  bool done = method(L, n, rt, want, &out);
  if (!done) {
    Decl *d = find_method(f->sym, L->m, rt);
    if (d && d->kind == D_FUN) {
      while (rt->kind == TY_BOX) rt = rt->elem;
      if (f->sym == S.sort && d->m == g_prelude && rt->kind == TY_LIST && rt->elem->pod)
        d = find_decl(sym_c("sort_plain_"), g_prelude);
      out = call_fun(L, n, d, f->a, want);
    } else if (f->sym->bi)
      out = builtin(L, &(Node){.k = N_CALL, .line = n->line, .col = n->col, .a = f, .b = n->b, .n = n->n}, f->sym->bi,
                    f->a, want);
    else {
      f->a = r;
      clash(L->d, L->m, f, f->sym);
      if (rt->kind == TY_OPT) err(L, f, "this may be none; unwrap it before calling .%.*s", SV(f->sym));
      err(L, f, "%s has no method %.*s, and there is no function with that name", ty_name(rt), SV(f->sym));
    }
  }
  f->a = r;
  return out;
}

static Val call(Lower *L, Node *n, Type *want) {
  Node *f = n->a;
  if (f->k == N_FIELD && !f->op) return method_call(L, n, want);
  if (f->k != N_ID) err(L, f, "only functions and types can be called");
  for (u32 i = 0; i < L->tc.nbinds; i++) // T(0) inside a generic function
    if (L->tc.binds[i].name == f->sym) {
      Type *t = L->tc.binds[i].ty;
      if (n->n != 1 || n->b->k == N_NAMED) arg_count(L, n, f->sym, 1);
      if (!is_num(t) && t->kind != TY_STR && t->kind != TY_BOOL) err(L, n, "%s has no conversion", ty_name(t));
      return convert(L, n, n->b, t, false);
    }
  if (f->sym->prim) {
    if (n->n != 1 || n->b->k == N_NAMED) arg_count(L, n, f->sym, 1);
    return convert(L, n, n->b, g_prim[f->sym->prim - 1], false);
  }
  Decl *d = find_decl(f->sym, L->m);
  if (d) {
    if (d->kind == D_FUN) return call_fun(L, n, d, NULL, want);
    if (d->kind == D_REC || d->kind == D_VARIANT) return construct(L, n, d, want);
    err(L, f, "%.*s cannot be called", SV(f->sym));
  }
  clash(L->d, L->m, f, f->sym);
  if (f->sym->bi) return builtin(L, n, f->sym->bi, NULL, want);
  if (find_var(L, f->sym)) err(L, f, "%.*s is a variable, not a function", SV(f->sym));
  err(L, f, "there is no function named %.*s", SV(f->sym));
}

static Val in_expr(Lower *L, Node *n) { // x in container
  Within w;
  if (n->b->k == N_RANGE) return bool_value(L, within(L, n, &w));
  Type *ct = lhs_type(L, n->b);
  Val x = ex(L, n->a, ct && (ct->kind == TY_MAP) ? ct->key : ct && ct->kind == TY_LIST ? ct->elem : NULL);
  x = protect(L, x, n->b);
  if (x.ty && x.cat == C_MEM && x.ty->pod) x = snapshot(L, x);
  Val c = settle(L, place(L, n->b, false), n->b);
  while (c.ty->kind == TY_BOX) c = unbox(L, &c);
  if (c.ty->kind == TY_MAP) {
    x = coerce(L, x, c.ty->key, n->a);
    Val f = map_find(L, &c, &x, n->a);
    return bool_reg(L, is_some(L, &f));
  }
  if (c.ty->kind == TY_STR) {
    x = settle(L, x, n->a);
    if (x.ty->kind == TY_STR) {
      u32 *r = to_regs(L, &c), *q = to_regs(L, &x), at = rt1(L, RT_str_find, T_I64, 4, r[0], r[1], q[0], q[1]),
          d = vr(L, T_BOOL);
      Ins *i = emit(L, IR_CMP, T_I64, d, at, 0, 0);
      i->x = CC_GE;
      i->fl = F_IMM;
      return bool_reg(L, d);
    }
    err(L, n->a, "in looks for a str inside a str, not for %s", ty_name(x.ty));
  }
  if (c.ty->kind != TY_LIST) err(L, n->b, "in works on lists, maps and strings, not on %s", ty_name(c.ty));
  Type *e = c.ty->elem;
  x = coerce(L, x, e, n->a);
  ty_need(e);
  u32 *r = to_regs(L, &c), *q = to_regs(L, &x), i = vr(L, T_I64), d = vr(L, T_BOOL), top = new_label(L),
      end = new_label(L), out = new_label(L);
  emit(L, IR_ICONST, T_BOOL, d, 0, 0, 0);
  emit(L, IR_ICONST, T_I64, i, 0, 0, 0);
  jcci(L, CC_EQ, T_I64, r[1], 0, end, 0);
  emit(L, IR_LOOP, 0, 0, 0, 0, 0);
  L->labref.p[top] |= L->reach;
  label(L, top);
  Val y = elem_at(L, &c, r[0], i);
  u32 same = equal(L, e, to_regs(L, &y), q);
  jnz(L, same, out, F_UNLIKELY);
  emit(L, IR_ADD, T_I64, i, i, 1, 0)->fl = F_SAFE | F_IMM;
  jcc(L, CC_LT, T_I64, i, r[1], top, F_LIKELY);
  emit(L, IR_ENDLOOP, 0, 0, 0, 0, 0);
  jmp(L, end);
  label(L, out);
  emit(L, IR_ICONST, T_BOOL, d, 0, 1, 0);
  label(L, end);
  return bool_reg(L, d);
}

// ---------------------------------------------------------------- any expression
Val ex_to(Lower *L, Node *n, Type *want) { return coerce(L, ex(L, n, want), want, n); }

Val ex(Lower *L, Node *n, Type *want) {
  if (want && want->kind == TY_OPT) switch (n->k) {
    case N_NEG:
    case N_INV:
    case N_BIN:
    case N_LIST:
    case N_FILL:
    case N_MAPLIT:
    case N_TUPLE:
    case N_BOX: want = want->elem; // coerce() does the rest
    }
  switch (n->k) {
  case N_INT: {
    Val v = int_val(NULL, n->i);
    v.big = n->fl & NF_BIG;
    if (n->op && !want) v.ty = g_prim[P_U8]; // 'a' is a u8 unless another number type is asked for
    return v;
  }
  case N_FLT: return (Val){.cat = C_FLT, .f = n->f, .root = -1};
  case N_BOOL: return bool_const(n->i);
  case N_NONE: return (Val){.cat = C_NONE, .root = -1};
  case N_STR: {
    Val v = {.ty = g_prim[P_STR], .cat = C_STR, .n = n->n, .root = -1};
    v.i = n->n ? data_add(n->s, n->n, 1) : 0;
    return v;
  }
  case N_INTERP: {
    Val d = build_text(L, n);
    add_tmp(L, &d);
    return d;
  }
  case N_ID:
  case N_FIELD: {
    Decl *d = want ? named(L, n) : NULL;
    return d && d->kind == D_VARIANT ? construct(L, n, d, want) : place(L, n, false);
  }
  case N_IDX: return place(L, n, false);
  case N_SLICE: return slice_expr(L, n);
  case N_BIN: return binary(L, n, want);
  case N_NEG: {
    Val v = ex(L, n->a, want);
    if (v.cat == C_FLT) {
      v.f = -v.f;
      return v;
    }
    if (v.cat == C_INT) {
      if (v.ty && !ty_is_signed(v.ty->ir) && v.i) err(L, n, "%s has no negative numbers", ty_name(v.ty));
      if (v.big || v.i == INT64_MIN) err(L, n, "this overflows int");
      Val z = int_val(v.ty, 0);
      return fold_int(L, n, TK_SUB, z, v);
    }
    v = settle(L, v, n);
    if (v.cat == C_MEM) v = snapshot(L, v);
    if (v.ty->kind == TY_FLOAT) {
      u32 x = to_reg(L, &v), d = vr(L, v.ty->ir);
      emit(L, IR_FNEG, v.ty->ir, d, x, 0, 0);
      return scalar_val(L, v.ty, d);
    }
    if (v.ty->kind != TY_INT) err(L, n, "- does not work on %s", ty_name(v.ty));
    if (!ty_is_signed(v.ty->ir)) err(L, n, "%s has no negative numbers", ty_name(v.ty));
    i64 lo, hi;
    type_range(v.ty, &lo, &hi);
    u32 x = to_reg(L, &v), d = vr(L, v.ty->ir);
    emit(L, IR_NEG, v.ty->ir, d, x, 0, 0)->fl = v.lo > lo ? F_SAFE : 0;
    return with_range(scalar_val(L, v.ty, d), -(i128)v.hi, -(i128)v.lo);
  }
  case N_INV: {
    Type *h = num_hint(want);
    Val v = ex(L, n->a, want);
    if (is_lit(&v) && !v.ty && h) v = coerce(L, v, h, n->a);
    if (v.cat != C_INT) v = settle(L, v, n);
    if (v.ty && v.ty->kind != TY_INT) err(L, n, "~ works on whole numbers, not on %s", ty_name(v.ty));
    if (v.cat == C_INT) {
      int bits = v.ty && !ty_is_signed(v.ty->ir) ? ty_size(v.ty->ir) * 8 : 64;
      return fold_int(L, n, TK_XOR, v, int_val(v.ty, bits < 64 ? (1ll << bits) - 1 : -1));
    }
    u32 x = to_reg(L, &v), d = vr(L, v.ty->ir);
    emit(L, IR_NOT, v.ty->ir, d, x, 0, 0);
    return scalar_val(L, v.ty, d);
  }
  case N_NOT: {
    if (n->a->k == N_ANDAND || n->a->k == N_OROR) return bool_value(L, n);
    Val v = ex_to(L, n->a, g_prim[P_BOOL]);
    if (v.cat == C_INT) return bool_const(!v.i);
    return bool_reg(L, op2i(L, IR_XOR, T_BOOL, to_reg(L, &v), 1, 0));
  }
  case N_ANDAND: return bool_value(L, n);
  case N_OROR: {
    int k = n->a->k;
    if (k != N_ID && k != N_IDX && k != N_FIELD && k != N_CALL && k != N_PICKX && k != N_IFX && k != N_OROR &&
        k != N_COPY)
      return bool_value(L, n);
    if (k == N_COPY) { // copy opt or default
      Val a = settle(L, ex(L, n->a, NULL), n->a);
      if (a.ty->kind != TY_OPT)
        err(L, n->a, "'or' needs a bool or an optional on its left side, not %s", ty_name(a.ty));
      return or_default(L, n, a);
    }
    Val a = settle(L, ex(L, n->a, NULL), n->a);
    if (a.ty->kind == TY_OPT) return or_default(L, n, a);
    if (a.ty->kind != TY_BOOL) err(L, n->a, "'or' needs a bool or an optional on its left side, not %s", ty_name(a.ty));
    if (a.cat == C_INT) return a.i ? a : ex_to(L, n->b, g_prim[P_BOOL]);
    u32 d = vr(L, T_BOOL), end = new_label(L), t0 = L->tmps.n, mv = L->nmoves;
    mov(L, T_BOOL, d, to_reg(L, &a));
    jnz(L, d, end, 0);
    Val b = ex_to(L, n->b, g_prim[P_BOOL]);
    mov(L, T_BOOL, d, to_reg(L, &b));
    flush_tmps(L, t0);
    label(L, end);
    if (L->nmoves != mv) err(L, n->b, "a value cannot be moved away inside the right side of and/or");
    return bool_reg(L, d);
  }
  case N_CALL: return call(L, n, want);
  case N_LIST: return n->op == 1 ? comprehension(L, n, want) : list_expr(L, n, want);
  case N_FILL: return fill_expr(L, n, want);
  case N_MAPLIT: return map_expr(L, n, want);
  case N_TUPLE: return tuple_expr(L, n, want);
  case N_IFX: return if_expr(L, n, want);
  case N_PICKX: {
    Val d = {.root = -1};
    pick(L, n, want, &d);
    if (!d.ty) err(L, n, "this pick has no cases");
    d.root = -1;
    add_tmp(L, &d);
    return d;
  }
  case N_MUT: err(L, n, "! only goes with an argument that the called function changes");
  case N_COPY: {
    Val v = settle(L, ex(L, n->a, want), n->a);
    if (v.ty->pod || v.own || v.cat == C_STR) return v.ty->pod ? snapshot(L, v) : v;
    Val o = vreg_val(v.ty, copy_regs(L, v.ty, to_regs(L, &v)));
    add_tmp(L, &o);
    return o;
  }
  case N_BOX: return box_expr(L, n, want);
  case N_IN: return in_expr(L, n);
  case N_WCAST: {
    Type *t = g_prim[n->sym->prim - 1];
    if (!is_num(t)) err(L, n, "only number types have a %% conversion");
    return convert(L, n, n->a, t, true);
  }
  case N_RANGE: err(L, n, "a range only stands in 'for' and in brackets");
  case N_FMT:
    if (n->op == 77) return *(Val *)n->d;
    if (n->op == 78) { // one element of a comprehension
      Sym *hidden = sym_c("(list)");
      u32 vi = L->local_of[hidden->id] - 1;
      Type *lt = L->vars.p[vi].at.ty;
      Val v = lt->elem != ty_void ? ex_to(L, n->a, lt->elem) : settle(L, ex(L, n->a, NULL), n->a);
      if (lt->elem == ty_void) {
        if (v.ty->kind == TY_VOID) err(L, n->a, "this gives no value");
        lt = ty_list(v.ty);
        ty_need(lt);
        L->vars.p[vi].at.ty = lt;
      }
      if (v.cat == C_MEM && v.ty->pod) v = snapshot(L, v);
      Val l = L->vars.p[vi].at;
      l.root = (i32)vi;
      l.c0 = 0;
      l.cn = 3;
      push_value(L, &l, &v, n->a, L->vars.p[vi].fill->ready);
      return (Val){.ty = ty_void, .cat = C_VOID, .root = -1};
    }
    return ex(L, n->a, want);
  case N_NAMED: err(L, n, "names only go with arguments of a call");
  }
  err(L, n, "a value was expected here");
}

// ---------------------------------------------------------------- constants
Decl *const_ready(Lower *L, Decl *d, Node *n) {
  if (d->bad) longjmp(*L->d->out, 1);
  int st = atomic_load_explicit(&d->const_state, memory_order_acquire);
  if (st == 2) return d;
  if (st == 1) err(L, n, "%.*s depends on itself", SV(d->name));
  atomic_store(&d->const_state, 1); // only while the driver evaluates constants, on one thread
  Module *m = L->m;
  TyCtx tc = L->tc;
  bool constant = L->constant;
  L->constant = true;
  L->m = d->m;
  L->tc = (TyCtx){d->m, L->d, NULL, 0};
  Type *t = d->tyn ? ty_resolve(&L->tc, d->tyn) : NULL;
  if (t) ty_need(t);
  Node *e = d->init;
  if (e->k == N_LIST && !e->op && (e->n || (t && t->kind == TY_LIST))) { // a table of numbers
    Type *el = t && t->kind == TY_LIST ? t->elem : NULL;
    u8 *buf = NULL;
    u32 k = 0;
    for (Node *x = e->a; x; x = x->next, k++) {
      Val v = el ? ex_to(L, x, el) : settle(L, ex(L, x, NULL), x);
      if (!el) el = v.ty;
      if (!is_lit(&v)) err(L, x, "a constant list holds numbers that are known before the program runs");
      if (!buf) buf = calloc(e->n, el->size);
      if (v.cat == C_FLT && el->size == 4) {
        float g = (float)v.f;
        memcpy(buf + k * 4, &g, 4);
      } else if (v.cat == C_FLT)
        memcpy(buf + k * 8, &v.f, 8);
      else
        memcpy(buf + (size_t)k * el->size, &v.i, el->size);
    }
    d->cdata = k ? data_add(buf, k * el->size, 16) : 0;
    d->clen = k;
    d->cty = ty_list(el);
    ty_need(d->cty);
    d->ccat = C_REG;
    free(buf);
  } else {
    Val v = t ? ex_to(L, e, t) : settle(L, ex(L, e, NULL), e);
    if (!is_lit(&v) && v.cat != C_STR) err(L, e, "a constant must be known before the program runs");
    d->cty = v.ty;
    d->ccat = v.cat;
    if (v.cat == C_INT)
      d->i = v.i;
    else if (v.cat == C_FLT)
      d->f = v.f;
    else {
      d->cdata = (u32)v.i;
      d->clen = v.n;
    }
  }
  L->m = m;
  L->tc = tc;
  L->constant = constant;
  atomic_store_explicit(&d->const_state, 2, memory_order_release);
  return d;
}
