// glue.c - code the compiler makes for each type: releasing, copying, comparing, hashing, and maps.
#include "lower.h"

Type *map_entry(
    Type *
        m) { // (key, value); texts: (word, word, length, value), see "maps"; other keys with blocks: (hash, key, value)
  Type *e = __atomic_load_n(&m->entry, __ATOMIC_ACQUIRE);
  if (e) return e;
  ty_need(m->key);
  if (m->key->pod)
    e = ty_tuple((Type *[]){m->key, m->elem}, 2);
  else if (m->key->kind == TY_STR)
    e = ty_tuple((Type *[]){g_prim[P_U64], g_prim[P_U64], g_prim[P_INT], m->elem}, 4);
  else
    e = ty_tuple((Type *[]){g_prim[P_U64], m->key, m->elem}, 3);
  ty_need(e);
  __atomic_store_n(&m->entry, e, __ATOMIC_RELEASE);
  return e;
}

// ---------------------------------------------------------------- calling helpers
static bool texts(Type *m) { return m->key->kind == TY_STR; } // is this a map with texts as keys?

static u32 nfound(Type *m) { return texts(m) ? 5 : 3; } // results of a search

static u32 tail(Type *m) { return texts(m) ? 16 : 8; } // bytes behind the last tag

static u32 key_at(Type *en) { return en->fields[en->nfields - 2].off; }

static u32 value_at(Type *en) { return en->fields[en->nfields - 1].off; }

static u32 passed(Type *t) { return t->kind == TY_STR || t->kind == TY_LIST ? 2 : t->ncomp; } // borrowed: no capacity

static void help(Lower *L, int kind, Type *t, u32 *args, u32 na, u32 *res, u32 nr) {
  if (!L->reach) return;
  call_ir(L, IR_CALL, fn_helper(kind, t), args, na, res, nr);
}

static u32 ld(Lower *L, int ty, u32 p, i32 off) {
  u32 d = vr(L, ty);
  emit(L, IR_LD, ty, d, p, 0, (u32)off);
  return d;
}

static void st(Lower *L, int ty, u32 p, i32 off, u32 v) { emit(L, IR_ST, ty, 0, p, v, (u32)off); }

static u32 lea(Lower *L, u32 p, u32 i, u32 size) {
  u32 d = vr(L, T_PTR);
  emit(L, IR_LEA, T_PTR, d, p, i, size);
  return d;
}

static u32 *ld_all(Lower *L, Type *t, u32 p, i32 off) {
  u32 *r = regs(L, t->ncomp);
  for (u32 i = 0; i < t->ncomp; i++) r[i] = ld(L, t->comps[i].ty, p, off + (i32)t->comps[i].off);
  return r;
}

static void st_all(Lower *L, Type *t, u32 p, i32 off, u32 *r) {
  for (u32 i = 0; i < t->ncomp; i++) st(L, t->comps[i].ty, p, off + (i32)t->comps[i].off, r[i]);
}

static void set(Lower *L, int ty, u32 d, i64 v) { emit(L, IR_ICONST, ty, d, 0, (u32)(u64)v, (u32)((u64)v >> 32)); }

static void loop_top(Lower *L, u32 top) {
  emit(L, IR_LOOP, 0, 0, 0, 0, 0);
  L->labref.p[top] |= L->reach;
  label(L, top);
}

static void loop_done(Lower *L) {
  bool r = L->reach;
  L->reach = true;
  emit(L, IR_ENDLOOP, 0, 0, 0, 0, 0);
  L->reach = r;
}

static void inc(Lower *L, u32 i) { emit(L, IR_ADD, T_I64, i, i, 1, 0)->fl = F_SAFE | F_IMM; }

// maps, see below
static u32 as_u64(Lower *L, u32 r, int from);
static u32 at_entry(Lower *L, u32 p, u32 pos, u32 size);
static u32 table_bytes(Lower *L, Type *m, u32 cap);
static void free_table(Lower *L, Type *m, u32 p, u32 cap);
static void new_table(Lower *L, Type *m, u32 p, u32 cap);
static void drop_key(Lower *L, Type *m, u32 e);

// ---------------------------------------------------------------- release
static void free_buffer(Lower *L, u32 p, u32 cap, u32 size) { // capacity 0: borrowed, constant or empty
  u32 end = new_label(L);
  jcci(L, CC_EQ, T_I64, cap, 0, end, 0);
  rt0(L, RT_free, 2, p, size == 1 ? cap : op2i(L, IR_MULW, T_I64, cap, (i32)size, 0));
  label(L, end);
}

static u32 box_size(Type *t) { return t->elem->size ? t->elem->size : 1; }

static void free_box(Lower *L, Type *t, u32 p) {
  u32 n = box_size(t);
  if (n <= HUZ_SMALL_MAX)
    emit(L, IR_DEL, 0, 0, p, 0, n);
  else
    rt0(L, RT_free, 2, p, iconst(L, T_I64, n));
}

void drop(Lower *L, Type *t, u32 *r) {
  if (t->pod || !L->reach) return;
  switch (t->kind) {
  case TY_STR: free_buffer(L, r[0], r[2], 1); return;
  case TY_LIST:
    ty_need(t->elem);
    if (t->elem->pod) {
      free_buffer(L, r[0], r[2], t->elem->size);
      return;
    }
    break;
  case TY_BOX:
    ty_need(t->elem);
    if (t->elem->pod) {
      free_box(L, t, r[0]);
      return;
    }
    break;
  case TY_OPT: {
    u32 none = new_label(L);
    if (t->elem->niche)
      jcci(L, CC_EQ, T_PTR, r[0], 0, none, 0);
    else
      jz(L, r[t->ncomp - 1], none, 0);
    drop(L, t->elem, r);
    label(L, none);
    return;
  }
  case TY_REC:
  case TY_TUPLE: {
    u32 heavy = 0;
    for (u32 i = 0; i < t->nfields; i++) heavy += !t->fields[i].ty->pod;
    if (heavy > 2) break;
    for (u32 i = 0; i < t->nfields; i++) drop(L, t->fields[i].ty, r + t->fields[i].comp);
    return;
  }
  }
  help(L, FK_DROP, t, r, t->ncomp, NULL, 0);
}

void drop_place(Lower *L, Val *v) {
  if (v->ty->pod) return;
  drop(L, v->ty, to_regs(L, v));
}

static void drop_fields(Lower *L, Type *t, u32 *r) {
  for (u32 i = 0; i < t->nfields; i++) drop(L, t->fields[i].ty, r + t->fields[i].comp);
}

// Is there a field at the end of the box's content that continues a chain of the same box?
static i32 chain_field(Type *box) {
  Type *e = box->elem;
  if (e->kind != TY_REC && e->kind != TY_TUPLE) return -1;
  for (u32 i = e->nfields; i-- > 0;) {
    Type *f = e->fields[i].ty;
    if (f == box || (f->kind == TY_OPT && f->elem == box)) return (i32)i;
  }
  return -1;
}

static void drop_body(Lower *L, Type *t, u32 *r) {
  switch (t->kind) {
  case TY_LIST: {
    u32 i = vr(L, T_I64), top = new_label(L), end = new_label(L);
    set(L, T_I64, i, 0);
    jcci(L, CC_LE, T_I64, r[1], 0, end, 0);
    loop_top(L, top);
    drop(L, t->elem, ld_all(L, t->elem, lea(L, r[0], i, t->elem->size), 0));
    inc(L, i);
    jcc(L, CC_LT, T_I64, i, r[1], top, F_LIKELY);
    loop_done(L);
    label(L, end);
    free_buffer(L, r[0], r[2], t->elem->size);
    return;
  }
  case TY_BOX: {
    Type *e = t->elem;
    i32 next = chain_field(t);
    if (next < 0) {
      u32 *q = ld_all(L, e, r[0], 0);
      free_box(L, t, r[0]);
      drop(L, e, q);
      return;
    }
    u32 top = new_label(L), end = new_label(L), p = vr(L, T_PTR); // walk the chain instead of recursing
    mov(L, T_PTR, p, r[0]);
    loop_top(L, top);
    u32 *q = ld_all(L, e, p, 0);
    free_box(L, t, p);
    for (u32 i = 0; i < e->nfields; i++)
      if ((i32)i != next) drop(L, e->fields[i].ty, q + e->fields[i].comp);
    mov(L, T_PTR, p, q[e->fields[next].comp]);
    jcci(L, CC_NE, T_PTR, p, 0, top, 0);
    loop_done(L);
    label(L, end);
    return;
  }
  case TY_REC:
  case TY_TUPLE: drop_fields(L, t, r); return;
  case TY_KIND: {
    Val u = vreg_val(t, r);
    u32 end = new_label(L);
    for (u32 v = 0; v < t->nvariants; v++) {
      Variant *w = &t->variants[v];
      bool heavy = false;
      for (u32 i = 0; i < w->nfields; i++) heavy |= !w->fields[i].ty->pod;
      if (!heavy) continue;
      u32 skip = new_label(L);
      jcci(L, CC_NE, t->comps[0].ty, r[0], (i32)v, skip, 0);
      for (u32 i = 0; i < w->nfields; i++) {
        if (w->fields[i].ty->pod) continue;
        Val f = variant_field(L, &u, w, i);
        drop(L, f.ty, to_regs(L, &f));
      }
      jmp(L, end);
      label(L, skip);
    }
    label(L, end);
    return;
  }
  case TY_MAP: {
    Type *en = map_entry(t);
    u32 end = new_label(L), empty = new_label(L), top = new_label(L);
    jcci(L, CC_EQ, T_I64, r[2], 0, end, 0);
    ty_need(t->elem);
    if (!t->key->pod || !t->elem->pod) {
      Walk w;
      jcci(L, CC_EQ, T_I64, r[1], 0, empty, 0);
      if (texts(t) && t->elem->pod)
        jcci(L, CC_EQ, T_I64, ld(L, T_I64, lea(L, r[0], r[2], 1), 8), 0, empty, F_LIKELY); // no long keys
      walk_init(L, &w, t, r);
      loop_top(L, top);
      walk_step(L, &w);
      drop_key(L, t, w.entry);
      if (!t->elem->pod) drop(L, t->elem, ld_all(L, t->elem, w.entry, (i32)value_at(en)));
      jmp(L, top);
      loop_done(L);
      label(L, w.done);
      label(L, empty);
    }
    free_table(L, t, r[0], r[2]);
    label(L, end);
    return;
  }
  }
  drop(L, t, r);
}

// ---------------------------------------------------------------- copy
static void own_length(Lower *L, u32 *q,
                       u32 n) { // registers of their own: n may belong to a variable, and either can change
  for (int i = 1; i < 3; i++) {
    q[i] = vr(L, T_I64);
    mov(L, T_I64, q[i], n);
  }
}

static u32 *copy_buffer(Lower *L, u32 *r, u32 size) { // plain elements; the copy is exactly as large as needed
  u32 *q = regs(L, 3), end = new_label(L);
  q[0] = vr(L, T_PTR);
  q[1] = r[1];
  q[2] = r[1];
  set(L, T_PTR, q[0], HUZ_EMPTY);
  jcci(L, CC_EQ, T_I64, r[1], 0, end, 0);
  u32 bytes = size == 1 ? r[1] : op2i(L, IR_MULW, T_I64, r[1], (i32)size, 0);
  call_ir(L, IR_RT, RT_alloc, &bytes, 1, q, 1);
  rt0(L, RT_copy, 3, q[0], r[0], bytes);
  label(L, end);
  own_length(L, q, r[1]);
  return q;
}

// Reads 16 bytes wherever the text starts. That is safe unless they run into the next memory page, or the
// text is empty: then it may have no memory at all. In these cases, and for longer texts, goes to `slow`.
void first16(Lower *L, u32 p, u32 n, u32 slow, u32 *w) {
  u32 rest = op2(L, IR_SUBW, T_I64, iconst(L, T_I64, 16), n, 0), a = vr(L, T_U64);
  jcci(L, CC_GT, T_U64, as_u64(L, rest, T_I64), 15, slow, F_UNLIKELY);
  emit(L, IR_BITS, T_U64, a, p, 0, 0)->x = T_PTR;
  jcci(L, CC_GT, T_U64, op2i(L, IR_AND, T_U64, a, 4095, 0), 4080, slow, F_UNLIKELY);
  w[0] = ld(L, T_U64, p, 0);
  w[1] = ld(L, T_U64, p, 8);
}

static u32 *copy_text(Lower *L, u32 *r) { // up to 16 bytes without a call
  u32 *q = regs(L, 3);
  q[0] = vr(L, T_PTR);
  own_length(L, q, r[1]);
  if (HUZ_SMALL_MAX < 16) {
    call_ir(L, IR_RT, RT_dup, r, 2, q, 1);
    return q;
  }
  u32 far = new_label(L), end = new_label(L), w[2];
  first16(L, r[0], r[1], far, w);
  emit(L, IR_NEW, T_PTR, q[0], 0, 0, 16);
  st(L, T_U64, q[0], 0, w[0]);
  st(L, T_U64, q[0], 8, w[1]);
  jmp(L, end);
  label(L, far);
  call_ir(L, IR_RT, RT_dup, r, 2, q, 1);
  label(L, end);
  return q;
}

static u32 *copy_box(Lower *L, Type *t, u32 *r) {
  u32 *q = regs(L, 1), n = box_size(t);
  u32 *in = copy_regs(L, t->elem, ld_all(L, t->elem, r[0], 0));
  q[0] = vr(L, T_PTR);
  if (n <= HUZ_SMALL_MAX)
    emit(L, IR_NEW, T_PTR, q[0], 0, 0, n);
  else {
    u32 b = iconst(L, T_I64, n);
    call_ir(L, IR_RT, RT_alloc, &b, 1, q, 1);
  }
  st_all(L, t->elem, q[0], 0, in);
  return q;
}

u32 *copy_regs(Lower *L, Type *t, u32 *r) { // plain values stay in their registers, everything else gets new ones
  if (t->pod) return r;
  switch (t->kind) {
  case TY_STR: return copy_text(L, r);
  case TY_LIST:
    ty_need(t->elem);
    if (t->elem->pod) return copy_buffer(L, r, t->elem->size);
    break;
  case TY_BOX:
    ty_need(t->elem);
    if (t->elem->pod) return copy_box(L, t, r);
    break;
  case TY_REC:
  case TY_TUPLE: {
    u32 *q = regs(L, t->ncomp);
    for (u32 i = 0; i < t->nfields; i++) {
      Field *f = &t->fields[i];
      if (!f->ty->pod) {
        memcpy(q + f->comp, copy_regs(L, f->ty, r + f->comp), f->ty->ncomp * sizeof *q);
        continue;
      }
      for (u32 c = f->comp; c < f->comp + f->ty->ncomp; c++)
        mov(L, t->comps[c].ty, q[c] = comp_reg(L, &t->comps[c]), r[c]); // r may belong to a variable
    }
    return q;
  }
  }
  u32 *q = regs(L, t->ncomp), na = passed(t);
  for (u32 i = 0; i < t->ncomp; i++) q[i] = comp_reg(L, &t->comps[i]);
  if (t->kind == TY_MAP || t->kind == TY_KIND || t->kind == TY_OPT || t->kind == TY_BOX) na = t->ncomp;
  help(L, FK_COPY, t, r, na, q, t->ncomp);
  return q;
}

static u32 *copy_body(Lower *L, Type *t, u32 *r) {
  u32 *q = regs(L, t->ncomp);
  switch (t->kind) {
  case TY_BOX: return copy_box(L, t, r);
  case TY_OPT: {
    u32 none = new_label(L);
    for (u32 i = 0; i < t->ncomp; i++) {
      q[i] = comp_reg(L, &t->comps[i]);
      mov(L, t->comps[i].ty, q[i], r[i]);
    }
    if (t->elem->niche)
      jcci(L, CC_EQ, T_PTR, r[0], 0, none, 0);
    else
      jz(L, r[t->ncomp - 1], none, 0);
    u32 *c = copy_regs(L, t->elem, r);
    for (u32 i = 0; i < t->elem->ncomp; i++) mov(L, t->comps[i].ty, q[i], c[i]);
    label(L, none);
    return q;
  }
  case TY_LIST: {
    Type *e = t->elem;
    u32 i = vr(L, T_I64), top = new_label(L), end = new_label(L);
    q[0] = vr(L, T_PTR);
    q[1] = q[2] = r[1];
    set(L, T_PTR, q[0], HUZ_EMPTY);
    jcci(L, CC_LE, T_I64, r[1], 0, end, 0);
    u32 bytes = op2i(L, IR_MULW, T_I64, r[1], (i32)e->size, 0);
    call_ir(L, IR_RT, RT_alloc, &bytes, 1, q, 1);
    set(L, T_I64, i, 0);
    loop_top(L, top);
    u32 *c = copy_regs(L, e, ld_all(L, e, lea(L, r[0], i, e->size), 0));
    st_all(L, e, lea(L, q[0], i, e->size), 0, c);
    inc(L, i);
    jcc(L, CC_LT, T_I64, i, r[1], top, F_LIKELY);
    loop_done(L);
    label(L, end);
    return q;
  }
  case TY_KIND: {
    Val u = vreg_val(t, r);
    u32 end = new_label(L);
    for (u32 i = 0; i < t->ncomp; i++) {
      q[i] = comp_reg(L, &t->comps[i]);
      mov(L, t->comps[i].ty, q[i], r[i]);
    }
    for (u32 v = 0; v < t->nvariants; v++) {
      Variant *w = &t->variants[v];
      bool heavy = false;
      for (u32 i = 0; i < w->nfields; i++) heavy |= !w->fields[i].ty->pod;
      if (!heavy) continue;
      u32 skip = new_label(L);
      jcci(L, CC_NE, t->comps[0].ty, r[0], (i32)v, skip, 0);
      for (u32 i = 0; i < w->nfields; i++) {
        Type *ft = w->fields[i].ty;
        if (ft->pod) continue;
        Val f = variant_field(L, &u, w, i);
        u32 *c = copy_regs(L, ft, to_regs(L, &f));
        for (u32 k = 0; k < ft->ncomp; k++) {
          u32 s = w->slot[w->fields[i].comp + k];
          int from = ft->comps[k].ty, to = t->comps[s].ty;
          Ins *x = emit(L, from == to ? IR_MOV : from == T_PTR ? IR_BITS : IR_CAST, to, q[s], c[k], 0, 0);
          if (from != to) {
            x->x = (u8)from;
            if (from != T_PTR && !ty_is_float(to)) x->fl = F_WRAP;
          }
        }
      }
      jmp(L, end);
      label(L, skip);
    }
    label(L, end);
    return q;
  }
  case TY_MAP: { // the same table, so every entry keeps its place
    Type *en = map_entry(t);
    u32 end = new_label(L), top = new_label(L);
    q[0] = vr(L, T_PTR);
    q[1] = r[1];
    q[2] = vr(L, T_I64);
    set(L, T_PTR, q[0], HUZ_EMPTY);
    set(L, T_I64, q[2], 0);
    jcci(L, CC_EQ, T_I64, r[1], 0, end, 0);
    mov(L, T_I64, q[2], r[2]);
    new_table(L, t, q[0], r[2]);
    rt0(L, RT_copy, 3, lea(L, q[0], r[2], 0u - en->size), lea(L, r[0], r[2], 0u - en->size), table_bytes(L, t, r[2]));
    ty_need(t->elem);
    if (!t->key->pod || !t->elem->pod) { // then the new entries get blocks of their own
      Walk w;
      if (texts(t) && t->elem->pod)
        jcci(L, CC_EQ, T_I64, ld(L, T_I64, lea(L, r[0], r[2], 1), 8), 0, end, F_LIKELY); // no long keys
      walk_init(L, &w, t, q);
      loop_top(L, top);
      walk_step(L, &w);
      if (texts(t)) {
        u32 n = ld(L, T_I64, w.entry, 16), in = new_label(L);
        jcci(L, CC_LE, T_I64, n, 16, in, 0);
        st(L, T_PTR, w.entry, 0, rt1(L, RT_dup, T_PTR, 2, ld(L, T_PTR, w.entry, 0), n));
        label(L, in);
      } else if (!t->key->pod)
        st_all(L, t->key, w.entry, (i32)key_at(en), copy_regs(L, t->key, ld_all(L, t->key, w.entry, (i32)key_at(en))));
      if (!t->elem->pod)
        st_all(L, t->elem, w.entry, (i32)value_at(en),
               copy_regs(L, t->elem, ld_all(L, t->elem, w.entry, (i32)value_at(en))));
      jmp(L, top);
      loop_done(L);
      label(L, w.done);
    }
    label(L, end);
    return q;
  }
  }
  return copy_regs(L, t, r);
}

// ---------------------------------------------------------------- equality
static u32 as_u64(Lower *L, u32 r, int from);

static u32 cmp_eq(Lower *L, int ty, u32 a, u32 b) {
  u32 d = vr(L, T_BOOL);
  emit(L, IR_CMP, ty, d, a, b, 0)->x = CC_EQ;
  return d;
}

static u32 truth(Lower *L, u32 r) {
  u32 d = vr(L, T_BOOL);
  Ins *i = emit(L, IR_CMP, T_I64, d, r, 0, 0);
  i->x = CC_NE;
  i->fl = F_IMM;
  return d;
}

u32 equal(Lower *L, Type *t, u32 *a, u32 *b) {
  ty_need(t);
  switch (t->kind) {
  case TY_INT:
  case TY_FLOAT:
  case TY_BOOL:
  case TY_PTR: return cmp_eq(L, t->ir, a[0], b[0]);
  case TY_STR: { // most strings differ in length
    u32 d = vr(L, T_BOOL), end = new_label(L);
    set(L, T_BOOL, d, 0);
    jcc(L, CC_NE, T_I64, a[1], b[1], end, 0);
    mov(L, T_BOOL, d, truth(L, rt1(L, RT_str_eq, T_I64, 4, a[0], a[1], b[0], b[1])));
    label(L, end);
    return d;
  }
  case TY_REC:
  case TY_TUPLE: {
    if (t->nfields == 0) return iconst(L, T_BOOL, 1);
    if (t->nfields > 6) break;
    if (t->pod && t->ncomp <= 4) { // no jumps
      u32 d = 0;
      for (u32 i = 0; i < t->nfields; i++) {
        u32 e = equal(L, t->fields[i].ty, a + t->fields[i].comp, b + t->fields[i].comp);
        d = d ? op2(L, IR_AND, T_BOOL, d, e, 0) : e;
      }
      return d;
    }
    u32 d = vr(L, T_BOOL), end = new_label(L);
    for (u32 i = 0; i < t->nfields; i++) {
      mov(L, T_BOOL, d, equal(L, t->fields[i].ty, a + t->fields[i].comp, b + t->fields[i].comp));
      if (i + 1 < t->nfields) jz(L, d, end, 0);
    }
    label(L, end);
    return d;
  }
  }
  u32 k = passed(t), *args = regs(L, 2 * k), d = vr(L, T_BOOL);
  memcpy(args, a, k * sizeof *args);
  memcpy(args + k, b, k * sizeof *args);
  help(L, FK_EQ, t, args, 2 * k, &d, 1);
  return d;
}

static u32 eq_body(Lower *L, Type *t, u32 *a, u32 *b) {
  u32 d = vr(L, T_BOOL), end = new_label(L);
  set(L, T_BOOL, d, 0);
  switch (t->kind) {
  case TY_REC:
  case TY_TUPLE:
    for (u32 i = 0; i < t->nfields; i++) {
      mov(L, T_BOOL, d, equal(L, t->fields[i].ty, a + t->fields[i].comp, b + t->fields[i].comp));
      if (i + 1 < t->nfields) jz(L, d, end, 0);
    }
    break;
  case TY_BOX: mov(L, T_BOOL, d, equal(L, t->elem, ld_all(L, t->elem, a[0], 0), ld_all(L, t->elem, b[0], 0))); break;
  case TY_OPT: {
    u32 x, y, n = new_label(L);
    if (t->elem->niche) {
      x = vr(L, T_BOOL);
      y = vr(L, T_BOOL);
      Ins *i = emit(L, IR_CMP, T_PTR, x, a[0], 0, 0);
      i->x = CC_NE;
      i->fl = F_IMM;
      i = emit(L, IR_CMP, T_PTR, y, b[0], 0, 0);
      i->x = CC_NE;
      i->fl = F_IMM;
    } else {
      x = a[t->ncomp - 1];
      y = b[t->ncomp - 1];
    }
    jcc(L, CC_NE, T_BOOL, x, y, end, 0);
    set(L, T_BOOL, d, 1);
    jz(L, x, end, 0);
    label(L, n);
    mov(L, T_BOOL, d, equal(L, t->elem, a, b));
    break;
  }
  case TY_LIST: {
    Type *e = t->elem;
    ty_need(e);
    jcc(L, CC_NE, T_I64, a[1], b[1], end, 0);
    if (e->kind == TY_INT || e->kind == TY_BOOL) {
      u32 n = op2i(L, IR_MULW, T_I64, a[1], (i32)e->size, 0);
      mov(L, T_BOOL, d, truth(L, rt1(L, RT_str_eq, T_I64, 4, a[0], n, b[0], n)));
      break;
    }
    u32 i = vr(L, T_I64), top = new_label(L);
    set(L, T_BOOL, d, 1);
    set(L, T_I64, i, 0);
    jcci(L, CC_LE, T_I64, a[1], 0, end, 0);
    loop_top(L, top);
    mov(L, T_BOOL, d,
        equal(L, e, ld_all(L, e, lea(L, a[0], i, e->size), 0), ld_all(L, e, lea(L, b[0], i, e->size), 0)));
    jz(L, d, end, 0);
    inc(L, i);
    jcc(L, CC_LT, T_I64, i, a[1], top, F_LIKELY);
    loop_done(L);
    break;
  }
  case TY_KIND: {
    Val x = vreg_val(t, a), y = vreg_val(t, b);
    jcc(L, CC_NE, t->comps[0].ty, a[0], b[0], end, 0);
    for (u32 v = 0; v < t->nvariants; v++) {
      Variant *w = &t->variants[v];
      if (!w->nfields) continue;
      u32 skip = new_label(L);
      jcci(L, CC_NE, t->comps[0].ty, a[0], (i32)v, skip, 0);
      for (u32 i = 0; i < w->nfields; i++) {
        Val f = variant_field(L, &x, w, i), g = variant_field(L, &y, w, i);
        mov(L, T_BOOL, d, equal(L, f.ty, to_regs(L, &f), to_regs(L, &g)));
        if (i + 1 < w->nfields) jz(L, d, end, 0);
      }
      jmp(L, end);
      label(L, skip);
    }
    set(L, T_BOOL, d, 1);
    break;
  }
  case TY_MAP: { // the same size, and every entry of a is in b
    Type *en = map_entry(t);
    u32 top = new_label(L), yes = new_label(L);
    Walk w;
    jcc(L, CC_NE, T_I64, a[1], b[1], end, 0);
    jcci(L, CC_EQ, T_I64, a[1], 0, yes, 0);
    walk_init(L, &w, t, a);
    loop_top(L, top);
    walk_step(L, &w);
    Val m = vreg_val(t, b), key = vreg_val(t->key, walk_key(L, t, w.entry)), f = map_find(L, &m, &key, NULL);
    jcci(L, CC_EQ, T_PTR, f.addr, 0, end, 0);
    jz(L, equal(L, t->elem, ld_all(L, t->elem, w.entry, (i32)value_at(en)), ld_all(L, t->elem, f.addr, f.off)), end, 0);
    jmp(L, top);
    loop_done(L);
    label(L, w.done);
    label(L, yes);
    set(L, T_BOOL, d, 1);
    break;
  }
  default: set(L, T_BOOL, d, 1);
  }
  label(L, end);
  return d;
}

// ---------------------------------------------------------------- order
// Compound values: the first difference decides. none comes before a value, a list before a longer one.
static bool ordered_in(Type *t, Type **outer, u32 n) {
  ty_need(t);
  if (t->kind == TY_KIND || t->kind == TY_MAP || n == 16) return false;
  for (u32 i = 0; i < n; i++)
    if (outer[i] == t) return true; // contains itself, in a box or a list
  outer[n++] = t;
  if (t->kind == TY_REC || t->kind == TY_TUPLE) {
    for (u32 i = 0; i < t->nfields; i++)
      if (!ordered_in(t->fields[i].ty, outer, n)) return false;
    return t->nfields > 0;
  }
  return t->kind == TY_BOX || t->kind == TY_OPT || t->kind == TY_LIST
             ? ordered_in(t->elem, outer, n)
             : t->kind == TY_INT || t->kind == TY_FLOAT || t->kind == TY_BOOL || t->kind == TY_STR;
}

bool ordered(Type *t) {
  Type *outer[16];
  return ordered_in(t, outer, 0);
}

static void order_scalars(Lower *L, int ty, u32 a, u32 b, u32 d, u32 end) {
  set(L, T_I64, d, -1);
  jcc(L, CC_LT, ty, a, b, end, 0);
  set(L, T_I64, d, 1);
  jcc(L, CC_GT, ty, a, b, end, 0);
}

// Goes to `end` with the answer in d if a and b differ, goes on behind this code if they are equal.
static void order_step(Lower *L, Type *t, u32 *a, u32 *b, u32 d, u32 end) {
  ty_need(t);
  switch (t->kind) {
  case TY_BOOL: order_scalars(L, T_U64, as_u64(L, a[0], T_BOOL), as_u64(L, b[0], T_BOOL), d, end); return;
  case TY_INT:
  case TY_FLOAT: order_scalars(L, t->ir, a[0], b[0], d, end); return;
  case TY_STR: mov(L, T_I64, d, rt1(L, RT_str_cmp, T_I64, 4, a[0], a[1], b[0], b[1])); break;
  case TY_REC:
  case TY_TUPLE:
    if (t->nfields <= 6) {
      for (u32 i = 0; i < t->nfields; i++)
        order_step(L, t->fields[i].ty, a + t->fields[i].comp, b + t->fields[i].comp, d, end);
      return;
    } // else falls through
  default: {
    u32 k = passed(t), *args = regs(L, 2 * k);
    memcpy(args, a, k * sizeof *args);
    memcpy(args + k, b, k * sizeof *args);
    help(L, FK_ORDER, t, args, 2 * k, &d, 1);
  }
  }
  jcci(L, CC_NE, T_I64, d, 0, end, 0);
}

u32 order(Lower *L, Type *t, u32 *a, u32 *b) {
  u32 d = vr(L, T_I64), end = new_label(L);
  order_step(L, t, a, b, d, end);
  set(L, T_I64, d, 0);
  label(L, end);
  return d;
}

static u32 order_body(Lower *L, Type *t, u32 *a, u32 *b) {
  u32 d = vr(L, T_I64), end = new_label(L);
  switch (t->kind) {
  case TY_REC:
  case TY_TUPLE:
    for (u32 i = 0; i < t->nfields; i++)
      order_step(L, t->fields[i].ty, a + t->fields[i].comp, b + t->fields[i].comp, d, end);
    break;
  case TY_BOX: order_step(L, t->elem, ld_all(L, t->elem, a[0], 0), ld_all(L, t->elem, b[0], 0), d, end); break;
  case TY_OPT: {
    u32 x, y, none = new_label(L);
    if (t->elem->niche) {
      x = vr(L, T_BOOL);
      y = vr(L, T_BOOL);
      Ins *i = emit(L, IR_CMP, T_PTR, x, a[0], 0, 0);
      i->x = CC_NE;
      i->fl = F_IMM;
      i = emit(L, IR_CMP, T_PTR, y, b[0], 0, 0);
      i->x = CC_NE;
      i->fl = F_IMM;
    } else {
      x = a[t->ncomp - 1];
      y = b[t->ncomp - 1];
    }
    order_scalars(L, T_U64, as_u64(L, x, T_BOOL), as_u64(L, y, T_BOOL), d, end);
    jz(L, x, none, 0);
    order_step(L, t->elem, a, b, d, end);
    label(L, none);
    break;
  }
  case TY_LIST: {
    Type *e = t->elem;
    ty_need(e);
    u32 i = vr(L, T_I64), n = vr(L, T_I64), top = new_label(L), shorter = new_label(L), done = new_label(L);
    mov(L, T_I64, n, a[1]);
    jcc(L, CC_LE, T_I64, a[1], b[1], shorter, 0);
    mov(L, T_I64, n, b[1]);
    label(L, shorter);
    set(L, T_I64, i, 0);
    jcci(L, CC_LE, T_I64, n, 0, done, 0);
    loop_top(L, top);
    order_step(L, e, ld_all(L, e, lea(L, a[0], i, e->size), 0), ld_all(L, e, lea(L, b[0], i, e->size), 0), d, end);
    inc(L, i);
    jcc(L, CC_LT, T_I64, i, n, top, F_LIKELY);
    loop_done(L);
    label(L, done);
    order_scalars(L, T_I64, a[1], b[1], d, end);
    break;
  }
  default: break;
  }
  set(L, T_I64, d, 0);
  label(L, end);
  return d;
}

// ---------------------------------------------------------------- hashing
#define K1 0x9e3779b97f4a7c15ull
#define K2 0xd6e8feb86659fd93ull

static u32 as_u64(Lower *L, u32 r, int from) {
  if (from == T_U64) return r;
  u32 d = vr(L, T_U64);
  Ins *i = emit(L, from == T_PTR || from == T_F64 ? IR_BITS : IR_CAST, T_U64, d, r, 0, 0);
  i->x = (u8)from;
  if (i->op == IR_CAST) i->fl = F_WRAP;
  return d;
}

static u32 mix(Lower *L, u32 h, u64 k) { // multiply and fold the high half in
  u32 c = iconst(L, T_U64, (i64)k), lo = op2(L, IR_MULW, T_U64, h, c, 0), hi = op2(L, IR_MULHI, T_U64, h, c, 0);
  return op2(L, IR_XOR, T_U64, lo, hi, 0);
}

u32 hash_regs(Lower *L, Type *t, u32 *r) {
  ty_need(t);
  switch (t->kind) {
  case TY_INT:
  case TY_BOOL:
  case TY_PTR: return mix(L, as_u64(L, r[0], t->ir), K1);
  case TY_STR: return rt1(L, RT_str_hash, T_U64, 2, r[0], r[1]);
  case TY_REC:
  case TY_TUPLE: {
    u32 h = iconst(L, T_U64, (i64)K2);
    for (u32 i = 0; i < t->nfields; i++) {
      u32 x = hash_regs(L, t->fields[i].ty, r + t->fields[i].comp);
      h = mix(L, op2(L, IR_XOR, T_U64, h, x, 0), K2);
    }
    return h;
  }
  case TY_FLOAT:
  case TY_MAP: {
    Node at = {.line = L->line, .col = 1};
    err(L, &at, "%s cannot be a map key", ty_name(t));
  }
  }
  u32 d = vr(L, T_U64);
  help(L, FK_HASH, t, r, passed(t), &d, 1);
  return d;
}

static u32 hash_body(Lower *L, Type *t, u32 *r) {
  u32 h = vr(L, T_U64), end = new_label(L);
  set(L, T_U64, h, (i64)K1);
  switch (t->kind) {
  case TY_BOX: return hash_regs(L, t->elem, ld_all(L, t->elem, r[0], 0));
  case TY_OPT:
    if (t->elem->niche)
      jcci(L, CC_EQ, T_PTR, r[0], 0, end, 0);
    else
      jz(L, r[t->ncomp - 1], end, 0);
    mov(L, T_U64, h, hash_regs(L, t->elem, r));
    break;
  case TY_LIST: {
    u32 i = vr(L, T_I64), top = new_label(L);
    ty_need(t->elem);
    if (t->elem->kind == TY_INT) {
      mov(L, T_U64, h, rt1(L, RT_str_hash, T_U64, 2, r[0], op2i(L, IR_MULW, T_I64, r[1], (i32)t->elem->size, 0)));
      break;
    }
    set(L, T_I64, i, 0);
    jcci(L, CC_LE, T_I64, r[1], 0, end, 0);
    loop_top(L, top);
    u32 x = hash_regs(L, t->elem, ld_all(L, t->elem, lea(L, r[0], i, t->elem->size), 0));
    mov(L, T_U64, h, mix(L, op2(L, IR_XOR, T_U64, h, x, 0), K2));
    inc(L, i);
    jcc(L, CC_LT, T_I64, i, r[1], top, F_LIKELY);
    loop_done(L);
    break;
  }
  case TY_KIND: {
    Val u = vreg_val(t, r);
    u32 tag = as_u64(L, r[0], t->comps[0].ty);
    mov(L, T_U64, h, mix(L, tag, K1));
    for (u32 v = 0; v < t->nvariants; v++) {
      Variant *w = &t->variants[v];
      if (!w->nfields) continue;
      u32 skip = new_label(L);
      jcci(L, CC_NE, t->comps[0].ty, r[0], (i32)v, skip, 0);
      for (u32 i = 0; i < w->nfields; i++) {
        Val f = variant_field(L, &u, w, i);
        u32 x = hash_regs(L, f.ty, to_regs(L, &f));
        mov(L, T_U64, h, mix(L, op2(L, IR_XOR, T_U64, h, x, 0), K2));
      }
      jmp(L, end);
      label(L, skip);
    }
    break;
  }
  }
  label(L, end);
  return h;
}

// ---------------------------------------------------------------- maps
// A map is a pointer to its tags, a length and a capacity (a power of two, at least 8, or 0).
//
//     entry cap-1 | ... | entry 1 | entry 0 | tag 0 | tag 1 | ... | tag cap-1 | tags 0..7 again
//                                           ^ pointer
//
// A tag is 0 for an empty place, otherwise 128 plus 7 bits of the key's hash. A search starts at the
// place that the top bits of the hash name and looks at 8 tags at once. An absent key is almost
// always recognised by its tags alone, which stay in the cache long after the entries do not.
// Removing an entry moves later ones back, so there are no leftovers to clean up.
//
// An entry with a text as its key begins with two words and the length. A text of up to 16 bytes is in
// these words, with zeros behind its end: finding it needs no second look at memory, and storing it no
// block. For a longer text they are the address of its block, which has exactly its length, and its hash.
// Behind the tags such a map has one more word: is there, or was there, a long key?
#define ONES 0x0101010101010101ull
#define HIGH 0x8080808080808080ull

static u32 u64c(Lower *L, u64 v) { return iconst(L, T_U64, (i64)v); }

static u32 ld_word(Lower *L, u32 p, u32 at) { return ld(L, T_U64, lea(L, p, at, 1), 0); }

static u32 at_entry(Lower *L, u32 p, u32 pos, u32 size) { // entries lie below the tags, the first one next to them
  u32 e = vr(L, T_PTR);
  emit(L, IR_LEA, T_PTR, e, lea(L, p, pos, 0u - size), 1, 0u - size)->fl = F_IMM;
  return e;
}

static u32 mask_of(Lower *L, u32 cap) { return as_u64(L, op2i(L, IR_SUB, T_I64, cap, 1, F_SAFE), T_I64); }

static u32 shift_of(Lower *L, u32 cap) { // 64 - log2(cap)
  u32 z = vr(L, T_I64);
  emit(L, IR_CLZ, T_U64, z, as_u64(L, cap, T_I64), 0, 0);
  return as_u64(L, op2i(L, IR_ADD, T_I64, z, 1, F_SAFE), T_I64);
}

static u32 tag_of(Lower *L, u32 h, u32 sh) { // the bits below the ones that chose the place
  u32 s7 = op2i(L, IR_SUB, T_U64, sh, 7, F_SAFE), t = op2(L, IR_SHR, T_U64, h, s7, F_SAFE);
  return op2i(L, IR_OR, T_U64, t, 128, 0); // only the low 8 bits count
}

static void set_tag(Lower *L, u32 p, u32 mask, u32 pos, u32 tag) { // the first 8 tags exist twice
  u32 t = vr(L, T_U8);
  Ins *q = emit(L, IR_CAST, T_U8, t, tag, 0, 0);
  q->x = T_U64;
  q->fl = F_WRAP;
  u32 again = op2(L, IR_AND, T_U64, op2i(L, IR_SUBW, T_U64, pos, 8, 0), mask, 0);
  emit(L, IR_STX, T_U8, 0, p, again = op2i(L, IR_ADD, T_U64, again, 8, F_SAFE), t);
  emit(L, IR_STX, T_U8, 0, p, pos, t);
}

static bool keeps_hash(Type *k) {
  return !k->pod && k->kind != TY_STR;
} // hashing such keys again would mean following pointers

static u32 words_hash(Lower *L, u32 w0, u32 w1,
                      u32 n) { // of a text of up to 16 bytes; huz_str_hash in rt.c does the same
  u32 x = op2(L, IR_XOR, T_U64, w0, u64c(L, K2), 0), y = op2(L, IR_XOR, T_U64, w1, as_u64(L, n, T_I64), 0);
  y = op2(L, IR_XOR, T_U64, y, u64c(L, K1), 0);
  return op2(L, IR_XOR, T_U64, op2(L, IR_MULW, T_U64, x, y, 0), op2(L, IR_MULHI, T_U64, x, y, 0), 0);
}

static u32 key_hash(Lower *L, Type *k, u32 *r) {
  if (k->kind == TY_INT || k->kind == TY_BOOL) return op2(L, IR_MULW, T_U64, as_u64(L, r[0], k->ir), u64c(L, K1), 0);
  return hash_regs(L, k, r);
}

static u32 entry_hash(Lower *L, Type *m, u32 e) {
  if (!texts(m))
    return keeps_hash(m->key) ? ld(L, T_U64, e, 0)
                              : key_hash(L, m->key, ld_all(L, m->key, e, (i32)key_at(map_entry(m))));
  u32 h = vr(L, T_U64), w0 = ld(L, T_U64, e, 0), w1 = ld(L, T_U64, e, 8), n = ld(L, T_I64, e, 16), end = new_label(L);
  mov(L, T_U64, h, w1);
  jcci(L, CC_GT, T_I64, n, 16, end, F_UNLIKELY);
  mov(L, T_U64, h, words_hash(L, w0, w1, n));
  label(L, end);
  return h;
}

static u32 table_bytes(Lower *L, Type *m, u32 cap) {
  return op2i(L, IR_ADD, T_I64, op2i(L, IR_MULW, T_I64, cap, (i32)map_entry(m)->size + 1, 0), tail(m), F_SAFE);
}

static void free_table(Lower *L, Type *m, u32 p, u32 cap) {
  rt0(L, RT_free, 2, lea(L, p, cap, 0u - map_entry(m)->size), table_bytes(L, m, cap));
}

static void new_table(Lower *L, Type *m, u32 p, u32 cap) { // tags are not set yet
  u32 bytes = table_bytes(L, m, cap), base = vr(L, T_PTR);
  call_ir(L, IR_RT, RT_alloc, &bytes, 1, &base, 1);
  emit(L, IR_LEA, T_PTR, p, base, cap, map_entry(m)->size);
}

static void drop_key(Lower *L, Type *m, u32 e) {
  if (m->key->pod) return;
  if (!texts(m)) {
    drop(L, m->key, ld_all(L, m->key, e, (i32)key_at(map_entry(m))));
    return;
  }
  u32 n = ld(L, T_I64, e, 16), in = new_label(L);
  jcci(L, CC_LE, T_I64, n, 16, in, 0);
  rt0(L, RT_free, 2, ld(L, T_PTR, e, 0), n);
  label(L, in);
}

u32 *walk_key(Lower *L, Type *m, u32 e) {
  if (!texts(m)) return ld_all(L, m->key, e, (i32)key_at(map_entry(m)));
  u32 *k = regs(L, 3), in = vr(L, T_BOOL), p = ld(L, T_PTR, e, 0);
  k[1] = ld(L, T_I64, e, 16);
  Ins *q = emit(L, IR_CMP, T_I64, in, k[1], 16, 0);
  q->x = CC_LE;
  q->fl = F_IMM;
  k[0] = vr(L, T_PTR);
  emit(L, IR_SEL, T_PTR, k[0], in, e, p);
  k[2] = iconst(L, T_I64, 0);
  return k;
}

// Visiting all entries: walk_init, then a loop that starts with walk_step.
void walk_init(Lower *L, Walk *w, Type *map, u32 *r) { // the map is not empty
  *w = (Walk){
      .en = map_entry(map), .ptr = r[0], .cap = r[2], .base = vr(L, T_I64), .bits = vr(L, T_U64), .done = new_label(L)};
  ty_need(w->en);
  set(L, T_I64, w->base, 0);
  emit(L, IR_AND, T_U64, w->bits, ld(L, T_U64, w->ptr, 0), u64c(L, HIGH), 0);
}

void walk_step(Lower *L, Walk *w) { // continues with the next entry, or at w->done
  u32 scan = new_label(L), found = new_label(L);
  jcci(L, CC_NE, T_U64, w->bits, 0, found, F_LIKELY);
  loop_top(L, scan);
  emit(L, IR_ADD, T_I64, w->base, w->base, 8, 0)->fl = F_SAFE | F_IMM;
  jcc(L, CC_GE, T_I64, w->base, w->cap, w->done, 0);
  emit(L, IR_AND, T_U64, w->bits, ld_word(L, w->ptr, w->base), u64c(L, HIGH), 0);
  jcci(L, CC_EQ, T_U64, w->bits, 0, scan, 0);
  loop_done(L);
  label(L, found);
  u32 z = vr(L, T_I64);
  emit(L, IR_CTZ, T_U64, z, w->bits, 0, 0);
  w->pos = op2(L, IR_ADD, T_I64, w->base, op2i(L, IR_SHR, T_I64, z, 3, F_SAFE), F_SAFE);
  emit(L, IR_AND, T_U64, w->bits, w->bits, op2i(L, IR_SUBW, T_U64, w->bits, 1, 0), 0);
  w->entry = at_entry(L, w->ptr, w->pos, w->en->size);
}

// ---- searching
typedef struct { // the key that is looked for
  Type *ty;
  u32 *r, hash;

  enum { NO_TEXT, SHORT_TEXT, LONG_TEXT } text;

  u32 w0, w1; // texts: how their entry begins
} Key;

static u32 *key_regs(Lower *L, Type *k, u32 *r) { // a borrowed key arrives without its capacity
  if (passed(k) == k->ncomp) return r;
  u32 *q = regs(L, 3);
  q[0] = r[0];
  q[1] = r[1];
  q[2] = iconst(L, T_I64, 0);
  return q;
}

static void short_text(Lower *L, Key *k, u32 slow) {
  u32 n = k->r[1], w[2];
  first16(L, k->r[0], n, slow, w);
  u32 t = lea(L, data_ptr(L, g_masks, 32, 16), op2(L, IR_SUBW, T_I64, iconst(L, T_I64, 16), n, 0), 1);
  k->w0 = op2(L, IR_AND, T_U64, w[0], ld(L, T_U64, t, 0), 0);
  k->w1 = op2(L, IR_AND, T_U64, w[1], ld(L, T_U64, t, 8), 0);
  k->hash = words_hash(L, k->w0, k->w1, n);
  k->text = SHORT_TEXT;
}

static void same_key(Lower *L, Type *en, Key *k, u32 e, u32 yes) { // falls through if it is another key
  u32 no = new_label(L);
  if (k->text) { // the length tells short texts from long ones
    u32 x = op2(L, IR_XOR, T_U64, ld(L, T_U64, e, 8), k->w1, 0);
    x = op2(L, IR_OR, T_U64, x, op2(L, IR_XOR, T_U64, ld(L, T_U64, e, 16), as_u64(L, k->r[1], T_I64), 0), 0);
    if (k->text == SHORT_TEXT) {
      x = op2(L, IR_OR, T_U64, x, op2(L, IR_XOR, T_U64, ld(L, T_U64, e, 0), k->w0, 0), 0);
      jcci(L, CC_EQ, T_U64, x, 0, yes, F_LIKELY);
      return;
    }
    jcci(L, CC_NE, T_U64, x, 0, no, F_UNLIKELY);
    u32 have[3] = {ld(L, T_PTR, e, 0), k->r[1], k->r[2]};
    jnz(L, equal(L, k->ty, have, k->r), yes, F_LIKELY);
  } else {
    if (keeps_hash(k->ty)) jcc(L, CC_NE, T_U64, ld(L, T_U64, e, 0), k->hash, no, F_UNLIKELY);
    u32 *have = ld_all(L, k->ty, e, (i32)key_at(en));
    if (k->ty->kind == TY_INT)
      jcc(L, CC_EQ, k->ty->ir, have[0], k->r[0], yes, F_LIKELY);
    else
      jnz(L, equal(L, k->ty, have, k->r), yes, F_LIKELY);
  }
  label(L, no);
}

// Goes to `hit` with the entry's address in e and its place in pos, or to `miss` with the first empty place in pos.
static void search(Lower *L, Type *m, u32 p, u32 cap, Key *k, u32 e, u32 pos, u32 hit, u32 miss) {
  Type *en = map_entry(m);
  u32 mask = mask_of(L, cap), sh = shift_of(L, cap), i = vr(L, T_U64), high = u64c(L, HIGH);
  u32 tag = tag_of(L, k->hash, sh);
  u32 top = new_label(L), again = new_label(L), none = new_label(L), full = new_label(L), bits = vr(L, T_U64),
      z = vr(L, T_I64);
  emit(L, IR_SHR, T_U64, i, k->hash, sh, 0)->fl = F_SAFE;
  loop_top(L, top);
  u32 w = ld_word(L, p, i);
  emit(L, IR_MATCH, T_U64, bits, w, tag, 0); // the places with the right tag
  jcci(L, CC_EQ, T_U64, bits, 0, none, 0);
  loop_top(L, again);
  emit(L, IR_CTZ, T_U64, z, bits, 0, 0);
  emit(L, IR_AND, T_U64, pos, op2(L, IR_ADDW, T_U64, i, as_u64(L, op2i(L, IR_SHR, T_I64, z, 3, F_SAFE), T_I64), 0),
       mask, 0);
  mov(L, T_PTR, e, at_entry(L, p, pos, en->size));
  same_key(L, en, k, e, hit);
  emit(L, IR_AND, T_U64, bits, bits, high, 0); // one bit for each place, and the next one without the lowest
  emit(L, IR_AND, T_U64, bits, bits, op2i(L, IR_SUBW, T_U64, bits, 1, 0), 0);
  jcci(L, CC_NE, T_U64, bits, 0, again, 0);
  loop_done(L);
  label(L, none);
  u32 nw = vr(L, T_U64);
  emit(L, IR_NOT, T_U64, nw, w, 0, 0);
  u32 free_ = op2(L, IR_AND, T_U64, nw, high, 0);
  jcci(L, CC_EQ, T_U64, free_, 0, full, F_UNLIKELY);
  emit(L, IR_CTZ, T_U64, z, free_, 0, 0);
  emit(L, IR_AND, T_U64, pos, op2(L, IR_ADDW, T_U64, i, as_u64(L, op2i(L, IR_SHR, T_I64, z, 3, F_SAFE), T_I64), 0),
       mask, 0);
  jmp(L, miss);
  label(L, full);
  emit(L, IR_AND, T_U64, i, op2i(L, IR_ADDW, T_U64, i, 8, 0), mask, 0);
  jmp(L, top);
  loop_done(L);
}

static void look(Lower *L, Type *m, u32 *a, Key *k, u32 *out, u32 e, u32 hit, u32 miss) {
  mov(L, T_U64, out[2], k->hash);
  if (k->text) {
    mov(L, T_U64, out[3], k->w0);
    mov(L, T_U64, out[4], k->w1);
  }
  jcci(L, CC_EQ, T_I64, a[1], 0, miss, F_UNLIKELY);
  search(L, m, a[0], a[1], k, e, out[1], hit, miss);
}

// ptr, cap, key -> address of the value or 0, place (of the entry, or of the first empty one), hash,
// and for texts the two words that their entry begins with. `any` is for texts that short_text refuses.
static void find_body(Lower *L, Type *m, u32 *a, u32 *out, bool any) {
  Key k = {.ty = m->key, .r = key_regs(L, m->key, a + 2)};
  u32 hit = new_label(L), miss = new_label(L), end = new_label(L), slow = new_label(L), e = vr(L, T_PTR);
  set(L, T_U64, out[1], 0);
  if (!texts(m))
    k.hash = key_hash(L, m->key, k.r);
  else if (!any)
    short_text(L, &k, slow);
  else {
    u32 w[2] = {vr(L, T_U64), vr(L, T_U64)};
    jcci(L, CC_GT, T_I64, k.r[1], 16, slow, 0);
    call_ir(L, IR_RT, RT_words, k.r, 2, w, 2);
    k.w0 = w[0];
    k.w1 = w[1];
    k.hash = words_hash(L, k.w0, k.w1, k.r[1]);
    k.text = SHORT_TEXT;
  }
  look(L, m, a, &k, out, e, hit, miss);
  if (any) {
    label(L, slow);
    k.w0 = vr(L, T_U64);
    emit(L, IR_BITS, T_U64, k.w0, k.r[0], 0, 0)->x = T_PTR;
    k.w1 = k.hash = rt1(L, RT_str_hash, T_U64, 2, k.r[0], k.r[1]);
    k.text = LONG_TEXT;
    look(L, m, a, &k, out, e, hit, miss);
  }
  label(L, hit);
  emit(L, IR_LEA, T_PTR, out[0], e, 1, value_at(map_entry(m)))->fl = F_IMM;
  jmp(L, end);
  label(L, miss);
  set(L, T_PTR, out[0], 0);
  if (texts(m) && !any) {
    jmp(L, end);
    label(L, slow);
    help(L, FK_FINDANY, m, a, 4, out, 5);
  }
  label(L, end);
}

static u32 first_empty(Lower *L, u32 p, u32 mask, u32 sh, u32 h) { // the table has one
  u32 i = vr(L, T_U64), free_ = vr(L, T_U64), z = vr(L, T_I64), top = new_label(L), found = new_label(L),
      nw = vr(L, T_U64);
  emit(L, IR_SHR, T_U64, i, h, sh, 0)->fl = F_SAFE;
  loop_top(L, top);
  emit(L, IR_NOT, T_U64, nw, ld_word(L, p, i), 0, 0);
  emit(L, IR_AND, T_U64, free_, nw, u64c(L, HIGH), 0);
  jcci(L, CC_NE, T_U64, free_, 0, found, F_LIKELY);
  emit(L, IR_AND, T_U64, i, op2i(L, IR_ADDW, T_U64, i, 8, 0), mask, 0);
  jmp(L, top);
  loop_done(L);
  label(L, found);
  emit(L, IR_CTZ, T_U64, z, free_, 0, 0);
  return op2(L, IR_AND, T_U64, op2(L, IR_ADDW, T_U64, i, as_u64(L, op2i(L, IR_SHR, T_I64, z, 3, F_SAFE), T_I64), 0),
             mask, 0);
}

// ---- changing
// ptr, len, cap, place, hash -> ptr, len, cap, address of the new value. The key is stored by the caller.
static void add_body(Lower *L, Type *m, u32 *a, u32 *out) {
  Type *en = map_entry(m);
  u32 fits = new_label(L), p = out[0], cap = out[2], pos = vr(L, T_U64);
  mov(L, T_PTR, p, a[0]);
  mov(L, T_I64, cap, a[2]);
  mov(L, T_U64, pos, a[3]);
  u32 l4 = op2i(L, IR_SHL, T_I64, a[1], 2, F_SAFE),
      c3 = op2(L, IR_ADD, T_I64, a[2], op2i(L, IR_SHL, T_I64, a[2], 1, F_SAFE), F_SAFE);
  jcc(L, CC_LT, T_I64, l4, c3, fits, F_LIKELY); // at most 3/4 full
  u32 args[4] = {a[0], a[1], a[2], iconst(L, T_I64, 0)}, res[2] = {p, cap};
  help(L, FK_GROW, m, args, 4, res, 2);
  mov(L, T_U64, pos, first_empty(L, p, mask_of(L, cap), shift_of(L, cap), a[4]));
  label(L, fits);
  set_tag(L, p, mask_of(L, cap), pos, tag_of(L, a[4], shift_of(L, cap)));
  emit(L, IR_ADD, T_I64, out[1], a[1], 1, 0)->fl = F_SAFE | F_IMM;
  u32 e = at_entry(L, p, pos, en->size);
  if (keeps_hash(m->key)) st(L, T_U64, e, 0, a[4]);
  emit(L, IR_LEA, T_PTR, out[3], e, 1, value_at(en))->fl = F_IMM;
}

static void grow_body(Lower *L, Type *m, u32 *a, u32 *out) { // ptr, len, cap, new cap or 0 -> ptr, cap
  Type *en = map_entry(m);
  u32 p = out[0], cap = out[1], sized = new_label(L), end = new_label(L), top = new_label(L);
  mov(L, T_I64, cap, a[3]);
  jcci(L, CC_NE, T_I64, a[3], 0, sized, 0);
  set(L, T_I64, cap, 8);
  jcci(L, CC_EQ, T_I64, a[2], 0, sized, 0);
  // small tables grow fourfold, large ones twofold
  u32 big = vr(L, T_BOOL), by = vr(L, T_I64);
  Ins *q = emit(L, IR_CMP, T_I64, big, a[2], 4096, 0);
  q->x = CC_GE;
  q->fl = F_IMM;
  emit(L, IR_SEL, T_I64, by, big, iconst(L, T_I64, 1), iconst(L, T_I64, 2));
  emit(L, IR_SHL, T_I64, cap, a[2], by, 0)->fl = F_SAFE;
  label(L, sized);
  new_table(L, m, p, cap);
  rt0(L, RT_fill, 3, p, iconst(L, T_I64, 0), op2i(L, IR_ADD, T_I64, cap, tail(m), F_SAFE));
  jcci(L, CC_EQ, T_I64, a[2], 0, end, 0);
  if (texts(m)) st(L, T_I64, lea(L, p, cap, 1), 8, ld(L, T_I64, lea(L, a[0], a[2], 1), 8));
  u32 mask = mask_of(L, cap), sh = shift_of(L, cap), old = new_label(L);
  jcci(L, CC_EQ, T_I64, a[1], 0, old, 0);
  Walk w;
  walk_init(L, &w, m, a);
  loop_top(L, top);
  walk_step(L, &w);
  u32 h = entry_hash(L, m, w.entry), pos = first_empty(L, p, mask, sh, h);
  set_tag(L, p, mask, pos, tag_of(L, h, sh));
  st_all(L, en, at_entry(L, p, pos, en->size), 0, ld_all(L, en, w.entry, 0));
  jmp(L, top);
  loop_done(L);
  label(L, w.done);
  label(L, old);
  free_table(L, m, a[0], a[2]);
  label(L, end);
}

static void remove_body(Lower *L, Type *m, u32 *a, u32 *out) { // ptr, len, cap, key -> len, optional value
  Type *en = map_entry(m), *vt = m->elem, *o = ty_opt(vt);
  ty_need(o);
  u32 end = new_label(L), found[5] = {vr(L, T_PTR)}, args[64] = {a[0], a[2]}, n = passed(m->key);
  mov(L, T_I64, out[0], a[1]);
  for (u32 i = 0; i < o->ncomp; i++) {
    if (ty_is_float(o->comps[i].ty))
      emit(L, IR_FCONST, o->comps[i].ty, out[1 + i], 0, 0, 0);
    else
      set(L, o->comps[i].ty, out[1 + i], 0);
  }
  memcpy(args + 2, a + 3, n * sizeof *a);
  for (u32 i = 1; i < nfound(m); i++) found[i] = vr(L, T_U64);
  help(L, FK_FIND, m, args, 2 + n, found, nfound(m));
  jcci(L, CC_EQ, T_PTR, found[0], 0, end, 0);
  u32 *v = ld_all(L, vt, found[0], 0);
  for (u32 i = 0; i < vt->ncomp; i++) mov(L, vt->comps[i].ty, out[1 + i], v[i]);
  if (o->ncomp > vt->ncomp) set(L, T_BOOL, out[o->ncomp], 1);
  u32 gone = vr(L, T_PTR);
  emit(L, IR_LEA, T_PTR, gone, found[0], 1, 0u - value_at(en))->fl = F_IMM;
  drop_key(L, m, gone);
  emit(L, IR_SUB, T_I64, out[0], a[1], 1, 0)->fl = F_SAFE | F_IMM;
  // Close the gap: move back every later entry whose search would otherwise stop at it.
  u32 mask = mask_of(L, a[2]), sh = shift_of(L, a[2]), hole = vr(L, T_U64), i = vr(L, T_U64), top = new_label(L),
      done = new_label(L), t = vr(L, T_U8);
  mov(L, T_U64, hole, found[1]);
  mov(L, T_U64, i, found[1]);
  loop_top(L, top);
  emit(L, IR_AND, T_U64, i, op2i(L, IR_ADDW, T_U64, i, 1, 0), mask, 0);
  emit(L, IR_LDX, T_U8, t, a[0], i, 0);
  jcci(L, CC_EQ, T_U8, t, 0, done, 0);
  u32 e = at_entry(L, a[0], i, en->size), home = op2(L, IR_SHR, T_U64, entry_hash(L, m, e), sh, F_SAFE);
  u32 far = op2(L, IR_AND, T_U64, op2(L, IR_SUBW, T_U64, i, home, 0), mask, 0);
  u32 gap = op2(L, IR_AND, T_U64, op2(L, IR_SUBW, T_U64, i, hole, 0), mask, 0);
  jcc(L, CC_LT, T_U64, far, gap, top, 0);
  st_all(L, en, at_entry(L, a[0], hole, en->size), 0, ld_all(L, en, e, 0));
  set_tag(L, a[0], mask, hole, as_u64(L, t, T_U8));
  mov(L, T_U64, hole, i);
  jmp(L, top);
  loop_done(L);
  label(L, done);
  set_tag(L, a[0], mask, hole, u64c(L, 0));
  label(L, end);
}

// ---- what the lowering of expressions uses
static void check_key(Lower *L, Type *k, Node *n) {
  Node at = {.line = L->line, .col = 1};
  ty_need(k);
  if (k->kind == TY_FLOAT) err(L, n ? n : &at, "floats cannot be map keys");
}

// One search is enough for programs like
//     if id := ids[name]: ret id
//     ids[copy name] = ids.len
// if nothing has changed the map or the key since then.
static bool key_name(Lower *L, Type *kt, Node *n, u32 *k, KeyName *o) {
  if (n) n = key_node(n);
  *o = (KeyName){.how = KEY_REGS, .n = passed(kt)};
  if (o->n > 4) return false;
  if (n && n->k == N_INT) {
    o->how = KEY_INT;
    o->n = 0;
    o->i = n->i;
    return true;
  }
  if (n && n->k == N_STR) {
    o->how = KEY_TEXT;
    o->n = 0;
    o->i = (i64)(uintptr_t)n->s;
    o->r[0] = n->n;
    return true;
  }
  Var *v = n && n->k == N_ID ? find_var(L, n->sym) : NULL;
  if (v && !v->moved && v->at.ty == kt && v->at.cat == C_REG)
    k = v->at.r;
  else if (v && !v->moved && v->at.ty == kt && v->at.cat == C_MEM && !v->at.slots) {
    o->how = KEY_MEM;
    o->n = 2;
    o->r[0] = v->at.addr;
    o->r[1] = v->at.idx;
    o->i = v->at.off;
    return true;
  } else if (!kt->pod)
    return false;
  memcpy(o->r, k, o->n * sizeof *k);
  return true;
}

static bool same_name(KeyName *a, KeyName *b) {
  if (a->how != b->how || a->n != b->n) return false;
  if (a->how == KEY_TEXT)
    return a->r[0] == b->r[0] && !memcmp((char *)(uintptr_t)a->i, (char *)(uintptr_t)b->i, a->r[0]);
  return a->i == b->i && !memcmp(a->r, b->r, a->n * sizeof *a->r);
}

static bool still_true(Lower *L, Looked *s) { // looks at all code that was made since the search
  u32 fresh[8], nfresh = 0, end = L->code.n;
  int depth = 0;
  if (s->at > end || end - s->at > 400) return false;
  Ins *call = &L->code.p[s->at - 1];
  if (call->op != IR_CALL || L->extra.p[call->b + (call->c & 0xffff)] != s->found[0])
    return false; // that code was thrown away
  for (u32 i = s->at; i < end; i++) {
    Ins *q = &L->code.p[i];
    u32 set[4] = {q->dst}, n = 1, *w = set;
    switch (q->op) {
    case IR_LOOP: depth++; continue;
    case IR_ENDLOOP:
      if (!depth--) return false;
      continue;
    case IR_LABEL:
      if (L->labfrom.p[q->a] < s->at) return false;
      continue; // there is a way here without the search
    case IR_GROW:
      set[0] = q->a;
      set[1] = q->b;
      n = 2;
      break;
    case IR_ADDF:
    case IR_SUBF:
    case IR_MULF:
      set[1] = q->c;
      n = 2;
      break;
    case IR_CALL:
    case IR_RT:
      w = &L->extra.p[q->b + (q->c & 0xffff)];
      n = q->c >> 16;
      break;
    }
    for (u32 k = 0; k < n; k++) {
      if (!w[k]) continue;
      if (w[k] == s->map[0] || w[k] == s->map[1] || w[k] == s->map[2]) return false;
      for (u32 c = 0; c < s->key.n; c++)
        if (w[k] == s->key.r[c]) return false;
    }
    if (s->key.how != KEY_MEM) continue;
    // The key itself is in memory: only blocks that are new since then may be written to.
    if (q->op == IR_NEW || (q->op == IR_RT && (q->a == RT_dup || q->a == RT_alloc))) {
      if (nfresh < 8) fresh[nfresh++] = w[0];
      continue;
    }
    if (q->op == IR_CALL || q->op == IR_RT) return false;
    if (q->op == IR_ST || q->op == IR_STX) {
      bool ok = false;
      for (u32 k = 0; k < nfresh; k++) ok |= fresh[k] == q->a;
      if (!ok) return false;
    }
  }
  return !depth; // else a later round of a loop may come here after a change further down
}

static void find(Lower *L, Val *m, u32 *k, u32 *found, Node *key) {
  Type *kt = m->ty->key;
  u32 *r = to_regs(L, m), args[64] = {r[0], r[2]}, n = passed(kt);
  Looked now;
  bool known = m->cat == C_REG && L->reach && !L->dry && ON(twice) && key_name(L, kt, key, k, &now.key);
  for (u32 i = 0; known && i < 4 && i < L->nlooked; i++) {
    Looked *s = &L->looked[i];
    if (memcmp(s->map, r, sizeof s->map) || !same_name(&s->key, &now.key) || !still_true(L, s)) continue;
    memcpy(found, s->found, nfound(m->ty) * sizeof *found);
    return;
  }
  memcpy(args + 2, k, n * sizeof *k);
  found[0] = vr(L, T_PTR);
  for (u32 i = 1; i < nfound(m->ty); i++) found[i] = vr(L, T_U64);
  help(L, FK_FIND, m->ty, args, 2 + n, found, nfound(m->ty));
  if (!known) return;
  now.at = L->code.n;
  memcpy(now.map, r, sizeof now.map);
  memcpy(now.found, found, nfound(m->ty) * sizeof *found);
  L->looked[L->nlooked++ % 4] = now;
}

Val map_find(Lower *L, Val *m, Val *key, Node *n) {
  Type *o = ty_opt(m->ty->elem);
  ty_need(o);
  check_key(L, m->ty->key, NULL);
  u32 found[5];
  find(L, m, to_regs(L, key), found, n);
  return (Val){.ty = o,
               .cat = C_MAYBE,
               .addr = found[0],
               .root = m->root,
               .c0 = m->c0,
               .cn = m->cn,
               .tmp = m->tmp,
               .hfrom = m->hfrom,
               .ac = alias_class(L, m, false),
               .dc = alias_class(L, m, true)};
}

void map_fetch(Lower *L, Val *m, u32 key) {
  Type *en = map_entry(m->ty);
  ty_need(en);
  u32 pos = op2(L, IR_SHR, T_U64, key_hash(L, m->ty->key, &key), shift_of(L, m->r[2]), F_SAFE);
  emit(L, IR_PREFETCH, 0, 0, at_entry(L, m->r[0], pos, en->size), 0, 0);
  emit(L, IR_PREFETCH, 0, 0, lea(L, m->r[0], pos, 1), 0, 0); // its tags
}

static void put_text(Lower *L, u32 *q, u32 e, u32 *k, u32 *found, bool give) { // the key of a new entry e in map q
  u32 far = new_label(L), end = new_label(L), p = vr(L, T_PTR);
  jcci(L, CC_GT, T_I64, k[1], 16, far, F_UNLIKELY);
  st(L, T_U64, e, 0, found[3]);
  if (give) drop(L, g_prim[P_STR], k);
  jmp(L, end);
  label(L, far);
  if (give) { // its block is taken over if it has the right size
    u32 fits = new_label(L);
    mov(L, T_PTR, p, k[0]);
    jcc(L, CC_EQ, T_I64, k[2], k[1], fits, F_LIKELY);
    call_ir(L, IR_RT, RT_dup, k, 2, &p, 1);
    drop(L, g_prim[P_STR], k);
    label(L, fits);
  } else
    call_ir(L, IR_RT, RT_dup, k, 2, &p, 1);
  st(L, T_PTR, e, 0, p);
  st(L, T_I64, lea(L, q[0], q[2], 1), 8, iconst(L, T_I64, 1));
  label(L, end);
  st(L, T_U64, e, 8, found[4]);
  st(L, T_I64, e, 16, k[1]);
}

// The place for key's value, made if it is not there. A new place holds nothing yet.
Val map_slot(Lower *L, Val *m, Val *key, u32 *is_new, Node *n) {
  Type *t = m->ty, *en = map_entry(t), *kt = t->key;
  check_key(L, kt, n);
  u32 *r = to_regs(L, m), *k = to_regs(L, key), found[5], have = new_label(L), v = vr(L, T_PTR), end = new_label(L);
  find(L, m, k, found, n);
  *is_new = vr(L, T_BOOL);
  mov(L, T_PTR, v, found[0]);
  set(L, T_BOOL, *is_new, 0);
  jcci(L, CC_NE, T_PTR, found[0], 0, have, F_LIKELY);
  bool give = key->own && !kt->pod;
  u32 args[5] = {r[0], r[1], r[2], found[1], found[2]}, *q = r;
  if (m->cat != C_REG) {
    q = regs(L, 3);
    q[0] = vr(L, T_PTR);
    q[1] = vr(L, T_I64);
    q[2] = vr(L, T_I64);
  }
  help(L, FK_ADD, t, args, 5, (u32[]){q[0], q[1], q[2], v}, 4);
  if (m->cat != C_REG) store(L, m, q);
  set(L, T_BOOL, *is_new, 1);
  if (texts(t)) {
    u32 e = vr(L, T_PTR);
    emit(L, IR_LEA, T_PTR, e, v, 1, 0u - value_at(en))->fl = F_IMM;
    put_text(L, q, e, k, found, give);
  } else
    st_all(L, kt, v, (i32)key_at(en) - (i32)value_at(en),
           kt->pod || give ? k : copy_regs(L, kt, k)); // the table keeps its own key
  if (give) jmp(L, end);
  label(L, have);
  if (give) {
    drop(L, kt, k);
    if (key->tmp) L->tmps.p[key->tmp - 1].live = false;
    label(L, end);
  }
  Val o = {.ty = t->elem,
           .cat = C_MEM,
           .addr = v,
           .root = m->root,
           .c0 = m->c0,
           .cn = m->cn,
           .hfrom = m->hfrom,
           .ac = alias_class(L, m, false),
           .dc = alias_class(L, m, true)};
  type_range(o.ty, &o.lo, &o.hi);
  return o;
}

void map_reserve(Lower *L, Val *m, u32 extra) { // room for this many more entries
  u32 *r = to_regs(L, m), end = new_label(L), z = vr(L, T_I64);
  jcci(L, CC_LE, T_I64, extra, 0, end, 0);
  u32 need = op2(L, IR_ADDW, T_I64, r[1], extra, 0);
  u32 most = op2i(L, IR_DIV, T_I64, op2i(L, IR_MULW, T_I64, need, 4, 0), 3, F_SAFE); // see add_body
  emit(L, IR_CLZ, T_U64, z, as_u64(L, op2i(L, IR_OR, T_I64, most, 7, 0), T_I64), 0, 0);
  u32 bits = op2(L, IR_SUB, T_I64, iconst(L, T_I64, 64), z, F_SAFE),
      cap = op2(L, IR_SHL, T_I64, iconst(L, T_I64, 1), bits, F_SAFE);
  jcc(L, CC_LE, T_I64, cap, r[2], end, 0);
  u32 args[4] = {r[0], r[1], r[2], cap},
      res[2] = {m->cat == C_REG ? r[0] : vr(L, T_PTR), m->cat == C_REG ? r[2] : vr(L, T_I64)};
  help(L, FK_GROW, m->ty, args, 4, res, 2);
  if (m->cat != C_REG) store(L, m, (u32[]){res[0], r[1], res[1]});
  label(L, end);
}

Val map_remove(Lower *L, Val *m, Val *key, Node *n) {
  Type *t = m->ty, *kt = t->key, *o = ty_opt(t->elem);
  ty_need(o);
  check_key(L, kt, n);
  u32 *r = to_regs(L, m), *k = to_regs(L, key), args[64] = {r[0], r[1], r[2]}, pn = passed(kt);
  memcpy(args + 3, k, pn * sizeof *k);
  u32 *res = regs(L, 1 + o->ncomp);
  res[0] = m->cat == C_REG ? r[1] : vr(L, T_I64);
  for (u32 i = 0; i < o->ncomp; i++) res[1 + i] = comp_reg(L, &o->comps[i]);
  help(L, FK_REMOVE, t, args, 3 + pn, res, 1 + o->ncomp);
  if (m->cat != C_REG) emit(L, IR_ST, T_I64, 0, m->addr, res[0], comp_off(m, 1))->x = m->ac;
  Val v = vreg_val(o, res + 1);
  add_tmp(L, &v);
  return v;
}

// ---------------------------------------------------------------- the bodies of helper functions
void text_part(Lower *L, Type *t, u32 *r, Val *d) {
  u32 n = passed(t), *a = regs(L, n + 3);
  if (d) memcpy(a, d->r, 3 * sizeof *a);
  memcpy(a + (d ? 3 : 0), r, n * sizeof *a);
  help(L, d ? FK_TEXT : FK_SAY, t, a, n + (d ? 3 : 0), d ? d->r : NULL, d ? 3 : 0);
}

void lower_glue(Lower *L, FnInst *fi) {
  Type *t = fi->ty;
  if (t) ty_need(t);
  u32 room =
      2 * (t ? t->ncomp +
                   (t->kind == TY_MAP ? (ty_need(t->key), t->key->ncomp) + (ty_need(t->elem), t->elem->ncomp) : 0)
             : 0) +
      8;
  u32 *tys = regs(L, room), n = 0, *rty = regs(L, room), nr = 0;
  bool list2 = t && (t->kind == TY_STR || t->kind == TY_LIST);
#define ALL(ty_, arr, k_, from) \
  for (u32 i_ = 0; i_ < (from); i_++) arr[k_++] = (ty_)->comps[i_].ty
  switch (fi->kind) {
  case FK_TESTS: { // never runs as compiled code; tests are called one by one
    emit(L, IR_RET, 0, 0, 0, 0, 0);
    return;
  }
  case FK_DROP: ALL(t, tys, n, t->ncomp); break;
  case FK_COPY:
    ALL(t, tys, n, list2 ? 2 : t->ncomp);
    ALL(t, rty, nr, t->ncomp);
    break;
  case FK_EQ:
    ALL(t, tys, n, list2 ? 2 : t->ncomp);
    ALL(t, tys, n, list2 ? 2 : t->ncomp);
    rty[nr++] = T_BOOL;
    break;
  case FK_ORDER:
    ALL(t, tys, n, list2 ? 2 : t->ncomp);
    ALL(t, tys, n, list2 ? 2 : t->ncomp);
    rty[nr++] = T_I64;
    break;
  case FK_HASH:
    ALL(t, tys, n, list2 ? 2 : t->ncomp);
    rty[nr++] = T_U64;
    break;
  case FK_TEXT: ALL(g_prim[P_STR], tys, n, 3); ALL(g_prim[P_STR], rty, nr, 3); // fall through
  case FK_SAY: ALL(t, tys, n, passed(t)); break;
  case FK_FIND:
  case FK_FINDANY:
    tys[n++] = T_PTR;
    tys[n++] = T_I64;
    ty_need(t->key);
    ALL(t->key, tys, n, passed(t->key));
    rty[nr++] = T_PTR;
    for (u32 i = 1; i < nfound(t); i++) rty[nr++] = T_U64;
    break;
  case FK_ADD:
    tys[n++] = T_PTR;
    tys[n++] = T_I64;
    tys[n++] = T_I64;
    tys[n++] = T_U64;
    tys[n++] = T_U64;
    rty[nr++] = T_PTR;
    rty[nr++] = T_I64;
    rty[nr++] = T_I64;
    rty[nr++] = T_PTR;
    break;
  case FK_GROW:
    tys[n++] = T_PTR;
    tys[n++] = T_I64;
    tys[n++] = T_I64;
    tys[n++] = T_I64;
    rty[nr++] = T_PTR;
    rty[nr++] = T_I64;
    break;
  case FK_REMOVE: {
    Type *o = ty_opt(t->elem);
    ty_need(t->key);
    ty_need(o);
    tys[n++] = T_PTR;
    tys[n++] = T_I64;
    tys[n++] = T_I64;
    ALL(t->key, tys, n, passed(t->key));
    rty[nr++] = T_I64;
    ALL(o, rty, nr, o->ncomp);
    break;
  }
  }
  u32 *a = regs(L, n + 4), *out = regs(L, nr);
  L->f.params = arena_alloc(L->ir, (n + 1) * sizeof(u32));
  for (u32 i = 0; i < n; i++) L->f.params[i] = a[i] = vr(L, (int)tys[i]);
  L->f.nparams = n;
  L->f.rets = arena_alloc(L->ir, nr + 1);
  for (u32 i = 0; i < nr; i++) {
    L->f.rets[i] = (u8)rty[i];
    out[i] = vr(L, (int)rty[i]);
  }
  L->f.nrets = nr;
  switch (fi->kind) {
  case FK_DROP: drop_body(L, t, a); break;
  case FK_COPY: {
    u32 *q = copy_body(L, t, a);
    memcpy(out, q, nr * sizeof *q);
    break;
  }
  case FK_EQ: out[0] = eq_body(L, t, a, a + n / 2); break;
  case FK_ORDER: out[0] = order_body(L, t, a, a + n / 2); break;
  case FK_HASH: out[0] = hash_body(L, t, a); break;
  case FK_SAY: text_body(L, t, a, NULL); break;
  case FK_TEXT: {
    Val d = vreg_val(g_prim[P_STR], out);
    for (u32 i = 0; i < 3; i++) mov(L, tys[i], out[i], a[i]);
    text_body(L, t, a + 3, &d);
    break;
  }
  case FK_FIND:
    find_body(L, t, a, out, false);
    L->f.flags |= FN_INLINE;
    break;
  case FK_FINDANY:
    find_body(L, t, a, out, true);
    L->f.flags |= FN_NOINLINE;
    break;
  case FK_ADD:
    add_body(L, t, a, out);
    L->f.flags |= FN_INLINE;
    break;
  case FK_GROW:
    grow_body(L, t, a, out);
    L->f.flags |= FN_NOINLINE;
    break;
  case FK_REMOVE: remove_body(L, t, a, out); break;
  }
  u32 at = L->extra.n;
  for (u32 i = 0; i < nr; i++) vec_push(&L->extra, out[i]);
  emit(L, IR_RET, 0, 0, 0, at, nr);
  L->reach = false;
}
