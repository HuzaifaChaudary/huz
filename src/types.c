// types.c - the shared table of types, and how each type is flattened into scalars.
#include "front.h"

Type *g_prim[P_COUNT], *ty_void, *ty_none, *ty_ptr;
static Sym *ptr_name; // not a word of the language: a program may declare a type of this name
static pthread_mutex_t mu; // recursive: guards creation and layout; reads go through atomics
static Arena ta;
static u32 next_id = 1;

static const struct {
  const char *name;
  u8 kind, ir;
} PRIMS[P_COUNT] = {
    [P_INT] = {"int", TY_INT, T_I64},   [P_I32] = {"i32", TY_INT, T_I32},     [P_I16] = {"i16", TY_INT, T_I16},
    [P_I8] = {"i8", TY_INT, T_I8},      [P_U64] = {"u64", TY_INT, T_U64},     [P_U32] = {"u32", TY_INT, T_U32},
    [P_U16] = {"u16", TY_INT, T_U16},   [P_U8] = {"u8", TY_INT, T_U8},        [P_F64] = {"f64", TY_FLOAT, T_F64},
    [P_F32] = {"f32", TY_FLOAT, T_F32}, [P_BOOL] = {"bool", TY_BOOL, T_BOOL}, [P_STR] = {"str", TY_STR, T_PTR}};

static void *zalloc(size_t n) {
  void *p = arena_alloc(&ta, n);
  memset(p, 0, n);
  return p;
}

static Type *new_type(int kind) {
  Type *t = zalloc(sizeof *t);
  t->kind = (u8)kind;
  t->id = next_id++;
  return t;
}

static void set_three_words(Type *t) { // data pointer, length, capacity
  static Comp c3[3] = {{T_PTR, false, 0}, {T_I64, true, 8}, {T_I64, true, 16}};
  t->ncomp = 3;
  t->comps = c3;
  t->size = 24;
  t->align = 8;
}

void types_init(void) {
  pthread_mutexattr_t at;
  pthread_mutexattr_init(&at);
  pthread_mutexattr_settype(&at, PTHREAD_MUTEX_RECURSIVE);
  pthread_mutex_init(&mu, &at);
  for (int i = 0; i < P_COUNT; i++) {
    Type *t = g_prim[i] = new_type(PRIMS[i].kind);
    t->ir = PRIMS[i].ir;
    t->name = PRIMS[i].name;
    sym_c(t->name)->prim = (u8)(i + 1);
    if (i == P_STR) {
      set_three_words(t);
      t->niche = true;
    } else {
      t->pod = true;
      t->ncomp = 1;
      t->comps = zalloc(sizeof(Comp));
      t->comps[0].ty = t->ir;
      t->size = t->align = (u32)ty_size(t->ir);
    }
    t->ready = 1;
  }
  sym_c("i64")->prim = P_INT + 1; // another name for int
  static Comp address = {.ty = T_PTR};
  ty_ptr = new_type(TY_PTR);
  ty_ptr->name = "ptr";
  ty_ptr->ir = T_PTR;
  ty_ptr->pod = ty_ptr->niche = true;
  ty_ptr->ncomp = 1;
  ty_ptr->comps = &address;
  ty_ptr->size = ty_ptr->align = 8;
  ty_ptr->ready = 1;
  ptr_name = sym_c("ptr");
  ty_void = new_type(TY_VOID);
  ty_void->name = "nothing";
  ty_void->pod = true;
  ty_void->align = 1;
  ty_void->ready = 1;
  ty_none = new_type(TY_NONE);
  ty_none->name = "none";
  ty_none->pod = true;
  ty_none->align = 1;
  ty_none->ready = 1;
}

#define DERIVED(field, make)                                       \
  Type *t = atomic_load_explicit(&e->field, memory_order_acquire); \
  if (LIKELY(t != NULL)) return t;                                 \
  pthread_mutex_lock(&mu);                                         \
  t = atomic_load(&e->field);                                      \
  if (!t) {                                                        \
    make;                                                          \
    t->elem = e;                                                   \
    atomic_store_explicit(&e->field, t, memory_order_release);     \
  }                                                                \
  pthread_mutex_unlock(&mu);                                       \
  return t

Type *ty_list(Type *e) { DERIVED(list_of, t = new_type(TY_LIST)); }

Type *ty_opt(Type *e) { DERIVED(opt_of, t = new_type(TY_OPT)); }

Type *ty_box(Type *e) { DERIVED(box_of, t = new_type(TY_BOX)); }

static Type **table; // maps, tuples and generic instances
static u32 table_n, table_cap;

static u32 key_hash(int kind, const void *d, Type **v, u32 n) {
  u64 h = (u64)kind * 0x9e3779b97f4a7c15ull ^ (u64)(uintptr_t)d;
  for (u32 i = 0; i < n; i++) h = (h ^ v[i]->id) * 0xd6e8feb86659fd93ull, h ^= h >> 32;
  return (u32)(h ^ h >> 29);
}

static Type *composite(int kind, Decl *d, Type **v, u32 n) {
  pthread_mutex_lock(&mu);
  if (table_n * 2 >= table_cap) {
    u32 cap = table_cap ? table_cap * 2 : 256;
    Type **nt = calloc(cap, sizeof *nt);
    for (u32 i = 0; i < table_cap; i++)
      if (table[i]) {
        u32 h = key_hash(table[i]->kind, table[i]->decl, table[i]->args, table[i]->nargs) & (cap - 1);
        while (nt[h]) h = (h + 1) & (cap - 1);
        nt[h] = table[i];
      }
    free(table);
    table = nt;
    table_cap = cap;
  }
  u32 h = key_hash(kind, d, v, n) & (table_cap - 1);
  Type *t;
  for (; (t = table[h]); h = (h + 1) & (table_cap - 1))
    if (t->kind == kind && t->decl == d && t->nargs == n && !memcmp(t->args, v, n * sizeof *v)) goto done;
  t = table[h] = new_type(kind);
  table_n++;
  t->decl = d;
  t->nargs = n;
  t->args = zalloc(n * sizeof *v + 8);
  memcpy(t->args, v, n * sizeof *v);
  if (kind == TY_MAP) {
    t->key = v[0];
    t->elem = v[1];
  }
done:
  pthread_mutex_unlock(&mu);
  return t;
}

Type *ty_map(Type *k, Type *v) { return composite(TY_MAP, NULL, (Type *[]){k, v}, 2); }

Type *ty_tuple(Type **v, u32 n) { return composite(TY_TUPLE, NULL, v, n); }

Type *ty_nominal(Decl *d, Type **args, u32 n) {
  int kind = d->kind == D_REC ? TY_REC : TY_KIND;
  if (n) return composite(kind, d, args, n);
  Type *t = __atomic_load_n(&d->type0, __ATOMIC_ACQUIRE);
  if (t) return t;
  pthread_mutex_lock(&mu);
  if (!(t = d->type0)) {
    t = new_type(kind);
    t->decl = d;
    __atomic_store_n(&d->type0, t, __ATOMIC_RELEASE);
  }
  pthread_mutex_unlock(&mu);
  return t;
}

// ---------------------------------------------------------------- layout
static u32 align_up(u32 v, u32 a) { return (v + a - 1) / a * a; }

// Lay out fields one after another; `at` and `cn` carry on from earlier content.
static void add_field(Type *t, Comp *cs, u32 *cn, u32 *at, Field *f) {
  ty_need(f->ty);
  u32 al = f->ty->align ? f->ty->align : 1;
  *at = align_up(*at, al);
  if (al > t->align) t->align = al;
  f->comp = *cn;
  f->off = *at;
  for (u32 i = 0; i < f->ty->ncomp; i++)
    cs[(*cn)++] = (Comp){f->ty->comps[i].ty, f->ty->comps[i].len, *at + f->ty->comps[i].off};
  *at += f->ty->size;
}

static jmp_buf *layout_out;
static Diags *layout_diags;

static Type *field_type(Type *t, Decl *d, Param *p) {
  TBind b[16];
  for (u32 i = 0; i < t->nargs; i++) b[i] = (TBind){d->tparams[i], t->args[i]};
  TyCtx c = {d->m, layout_diags, b, t->nargs};
  return ty_resolve(&c, p->tyn);
}

void ty_layout(Type *t) {
  pthread_mutex_lock(&mu);
  if (t->ready) {
    pthread_mutex_unlock(&mu);
    return;
  }
  Diags dg = {0};
  jmp_buf jb;
  bool top = !layout_out;
  if (top) {
    layout_out = &jb;
    dg.out = &jb;
    layout_diags = &dg;
    if (setjmp(jb)) {
      diag_print(&dg.list.p[0]);
      exit(1);
    }
  }
  if (t->ir == 0xff) {
    Decl *d = t->decl;
    fail_at(layout_diags, d ? d->m : NULL, d ? d->line : 0, d ? d->col : 0,
            "type %s contains itself; put a box in between, for example ^%s?", ty_name(t), ty_name(t));
  }
  t->ir = 0xff; // being laid out
  t->align = 1;
  switch (t->kind) {
  case TY_LIST:
  case TY_MAP: // the data pointer is never null, even when empty
    set_three_words(t);
    t->niche = true;
    break;
  case TY_BOX: {
    t->comps = zalloc(sizeof(Comp));
    t->comps[0] = (Comp){.ty = T_PTR};
    t->ncomp = 1;
    t->size = t->align = 8;
    t->niche = true;
    break;
  }
  case TY_OPT: {
    Type *e = t->elem;
    ty_need(e);
    if (e->niche) { // none is a null first pointer
      t->comps = e->comps;
      t->ncomp = e->ncomp;
      t->size = e->size;
      t->align = e->align;
    } else {
      t->comps = zalloc((e->ncomp + 1) * sizeof(Comp));
      for (u32 i = 0; i < e->ncomp; i++) t->comps[i] = e->comps[i];
      t->comps[e->ncomp] = (Comp){.ty = T_BOOL, .off = e->size}; // the flag follows the payload
      t->ncomp = e->ncomp + 1;
      t->align = e->align;
      t->size = align_up(e->size + 1, e->align);
    }
    t->pod = e->pod;
    break;
  }
  case TY_REC:
  case TY_TUPLE: {
    Decl *d = t->decl;
    t->nfields = d ? d->nparams : t->nargs;
    t->fields = zalloc(t->nfields * sizeof(Field) + 8);
    t->pod = true;
    u32 total = 0, cn = 0, at = 0;
    for (u32 i = 0; i < t->nfields; i++) {
      Field *f = &t->fields[i];
      if (d)
        *f = (Field){.name = d->params[i].name, .ty = field_type(t, d, &d->params[i]), .def = d->params[i].def};
      else
        f->ty = t->args[i];
      ty_need(f->ty);
      total += f->ty->ncomp;
      t->pod &= f->ty->pod;
    }
    t->comps = zalloc(total * sizeof(Comp) + 8);
    for (u32 i = 0; i < t->nfields; i++) add_field(t, t->comps, &cn, &at, &t->fields[i]);
    t->ncomp = cn;
    t->size = align_up(at ? at : 1, t->align); // never 0: list elements need a place
    t->niche = t->nfields && t->fields[0].ty->niche;
    break;
  }
  case TY_KIND: {
    Decl *d = t->decl;
    t->nvariants = d->nvars;
    t->variants = zalloc(d->nvars * sizeof(Variant) + 8);
    t->pod = true;
    // Payload scalars of all variants share slots: one row of integer slots, one of float slots.
    u32 maxi = 0, maxf = 0;
    for (u32 v = 0; v < d->nvars; v++) {
      Decl *vd = d->vars[v];
      Variant *w = &t->variants[v];
      w->name = vd->name;
      w->owner = vd;
      w->tag = v;
      w->nfields = vd->nparams;
      w->fields = zalloc(vd->nparams * sizeof(Field) + 8);
      u32 ni = 0, nf = 0, total = 0;
      for (u32 i = 0; i < vd->nparams; i++) {
        Param q = vd->params[i];
        Field *f = &w->fields[i];
        TBind b[16];
        for (u32 k = 0; k < t->nargs; k++) b[k] = (TBind){d->tparams[k], t->args[k]};
        TyCtx c = {d->m, layout_diags, b, t->nargs};
        *f = (Field){.name = q.name, .ty = ty_resolve(&c, q.tyn), .def = q.def, .comp = total};
        ty_need(f->ty);
        t->pod &= f->ty->pod;
        total += f->ty->ncomp;
      }
      w->slot = zalloc(total * sizeof(u32) + 8);
      for (u32 i = 0, k = 0; i < vd->nparams; i++)
        for (u32 j = 0; j < w->fields[i].ty->ncomp; j++, k++)
          w->slot[k] = ty_is_float(w->fields[i].ty->comps[j].ty) ? 1u << 31 | nf++ : ni++;
      if (ni > maxi) maxi = ni;
      if (nf > maxf) maxf = nf;
    }
    t->ncomp = 1 + maxi + maxf;
    t->comps = zalloc(t->ncomp * sizeof(Comp));
    t->comps[0] = (Comp){.ty = T_I64};
    for (u32 i = 0; i < maxi + maxf; i++) t->comps[1 + i] = (Comp){.ty = i < maxi ? T_I64 : T_F64, .off = 8 + 8 * i};
    if (maxi + maxf == 0) {
      t->comps[0].ty = T_U8;
      t->size = 1;
    } else {
      t->size = 8 + 8 * (maxi + maxf);
      t->align = 8;
    }
    for (u32 v = 0; v < d->nvars; v++) {
      u32 total = 0;
      for (u32 i = 0; i < t->variants[v].nfields; i++) total += t->variants[v].fields[i].ty->ncomp;
      for (u32 k = 0; k < total; k++) {
        u32 s = t->variants[v].slot[k];
        t->variants[v].slot[k] = s >> 31 ? 1 + maxi + (s & 0x7fffffff) : 1 + s;
      }
    }
    break;
  }
  }
  t->ir = 0;
  atomic_store_explicit(&t->ready, 1, memory_order_release);
  if (top) {
    layout_out = NULL;
    layout_diags = NULL;
  }
  pthread_mutex_unlock(&mu);
}

// ---------------------------------------------------------------- names and resolution
const char *ty_name(Type *t) {
  if (t->name) return t->name;
  char b[512];
  size_t n = 0;
#define ADD(...) (n += (size_t)snprintf(b + n, sizeof b - n, __VA_ARGS__), n = n < sizeof b ? n : sizeof b - 1)
  switch (t->kind) {
  case TY_LIST: ADD("[%s]", ty_name(t->elem)); break;
  case TY_OPT: ADD("%s?", ty_name(t->elem)); break;
  case TY_BOX: ADD("^%s", ty_name(t->elem)); break;
  case TY_MAP: ADD("{%s: %s}", ty_name(t->key), ty_name(t->elem)); break;
  case TY_TUPLE:
    ADD("(");
    for (u32 i = 0; i < t->nargs; i++) ADD("%s%s", i ? ", " : "", ty_name(t->args[i]));
    ADD(")");
    break;
  default:
    ADD("%.*s", (int)t->decl->name->len, t->decl->name->s);
    if (t->nargs) {
      ADD("[");
      for (u32 i = 0; i < t->nargs; i++) ADD("%s%s", i ? ", " : "", ty_name(t->args[i]));
      ADD("]");
    }
  }
#undef ADD
  char *s = malloc(n + 1);
  memcpy(s, b, n);
  s[n] = 0;
  t->name = s; // racing threads write equal text
  return s;
}

u32 ty_key(Type *t) {
  u32 h = 2166136261u + (u32)t->kind;
#define MIX(x) (h = (h ^ (u32)(x)) * 16777619u, h ^= h >> 15)
  switch (t->kind) {
  case TY_MAP:
    MIX(ty_key(t->key));
    MIX(ty_key(t->elem));
    break;
  case TY_LIST:
  case TY_OPT:
  case TY_BOX: MIX(ty_key(t->elem)); break;
  case TY_TUPLE:
  case TY_REC:
  case TY_KIND:
    if (t->kind != TY_TUPLE) {
      MIX(t->decl->name->hash);
      if (t->decl->m->index) MIX(t->decl->m->name->hash);
    }
    for (u32 i = 0; i < t->nargs; i++) MIX(ty_key(t->args[i]));
    break;
  default: MIX(t->ir);
  }
#undef MIX
  return h;
}

static bool uses(Module *m, Module *u) {
  for (u32 i = 0; i < m->uses.n; i++)
    if (m->uses.p[i] == u) return true;
  return false;
}

// What s stands for in the file m: a declaration of its own, a built-in function, or a declaration of a file it uses, in
// this order: `text.split(",")` stays what it is when somebody writes `use re`. NULL also if two used files declare it.
Decl *find_decl(Sym *s, Module *m) {
  Decl *used = NULL, *prelude = NULL;
  bool two = false;
  for (Decl *d = atomic_load_explicit(&s->decl, memory_order_acquire); d; d = d->same) {
    if (d->m == m) return d;
    if (d->m == g_prelude)
      prelude = d;
    else if (uses(m, d->m)) {
      two |= used && used->m != d->m;
      used = d;
    }
  }
  return prelude || s->bi ? prelude : two ? NULL : used;
}

// The function that x.s(...) calls in the file m, for an x of type t. After the declarations of m come those of the file
// that declares t: the sum of a matrix is the one in matrix.huz.
Decl *find_method(Sym *s, Module *m, Type *t) {
  Decl *d = find_decl(s, m);
  while (t->kind == TY_BOX) t = t->elem;
  if (!t->decl || (d && d->m == m)) return d;
  Decl *with = find_decl(s, t->decl->m);
  return with && with->m == t->decl->m ? with : d;
}

void clash(Diags *dg, Module *m, Node *n, Sym *s) {
  if (s->bi) return; // the built-in function is meant
  Decl *first = NULL;
  for (Decl *d = atomic_load_explicit(&s->decl, memory_order_acquire); d; d = d->same) {
    if (!uses(m, d->m)) continue;
    if (first && first->m != d->m)
      fail_at(dg, m, n->line, n->col, "%.*s is declared in two files; write %.*s.%.*s or %.*s.%.*s", (int)s->len, s->s,
              (int)first->m->name->len, first->m->name->s, (int)s->len, s->s, (int)d->m->name->len, d->m->name->s,
              (int)s->len, s->s);
    first = d;
  }
}

Type *ty_resolve(TyCtx *c, Node *n) {
  switch (n->k) {
  case N_TLIST: return ty_list(ty_resolve(c, n->a));
  case N_TOPT: {
    Type *e = ty_resolve(c, n->a);
    if (e->kind == TY_OPT) fail_at(c->d, c->m, n->line, n->col, "%s? is already optional", ty_name(e->elem));
    return ty_opt(e);
  }
  case N_TBOX: return ty_box(ty_resolve(c, n->a));
  case N_TMAP: {
    Type *k = ty_resolve(c, n->a);
    return ty_map(k, ty_resolve(c, n->b));
  }
  case N_TTUP: {
    Type *v[32];
    u32 i = 0;
    for (Node *x = n->a; x; x = x->next) {
      if (i == 32) fail_at(c->d, c->m, n->line, n->col, "a tuple holds at most 32 values");
      v[i++] = ty_resolve(c, x);
    }
    return ty_tuple(v, i);
  }
  case N_TNAME: {
    Module *m = c->m;
    if (n->b) {
      m = NULL;
      for (u32 i = 0; i < c->m->uses.n; i++)
        if (c->m->uses.p[i]->name == n->b->sym) m = c->m->uses.p[i];
      if (!m)
        fail_at(c->d, c->m, n->line, n->col, "there is no 'use %.*s' in this file", (int)n->b->sym->len, n->b->sym->s);
    } else {
      for (u32 i = 0; i < c->nbinds; i++)
        if (c->binds[i].name == n->sym) return c->binds[i].ty;
      if (n->sym->prim) {
        if (n->a) fail_at(c->d, c->m, n->line, n->col, "%.*s takes no type arguments", (int)n->sym->len, n->sym->s);
        return g_prim[n->sym->prim - 1];
      }
    }
    Decl *d = find_decl(n->sym, m);
    if (!d) clash(c->d, m, n, n->sym);
    if (!d && n->sym == ptr_name && !n->a && !n->b) return ty_ptr;
    if (!d || (d->kind != D_REC && d->kind != D_KIND))
      fail_at(c->d, c->m, n->line, n->col, "there is no type named %.*s", (int)n->sym->len, n->sym->s);
    if (n->n != d->ntparams)
      fail_at(c->d, c->m, n->line, n->col, "%.*s needs %u type argument%s", (int)n->sym->len, n->sym->s, d->ntparams,
              d->ntparams == 1 ? "" : "s");
    Type *v[16];
    u32 i = 0;
    for (Node *x = n->a; x; x = x->next) v[i++] = ty_resolve(c, x);
    return ty_nominal(d, v, i);
  }
  }
  fail_at(c->d, c->m, n->line, n->col, "a type was expected here");
}
