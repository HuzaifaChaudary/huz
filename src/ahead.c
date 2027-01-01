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
//
// The second half of the file does the same for loops that pick their places with a number they step
// themselves (early reads, below).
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
  u8 reads; // early reads: how many reads of memory led to it
  u8 dep;   // early reads: the numbers that the loop steps and that it follows from, one bit each
} Early;

typedef struct { // a list in registers: where it is, how many elements it has, and what they are
  u32 p, len;
  Type *el;
} Room;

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
    Room list; // the name stands for this list
    bool lost; // nothing is known of the name
    bool far;  // it holds what stands at a place that follows from a stepped number, or something made of that
  } k[32];

  u32 nk, base; // names known so far; the function being followed sees those from base on
  int depth, budget;

  // Early reads.
  bool scout, quiet; // the statements of a later round are followed; only the stepped numbers, no places
  u8 deep;           // an element is read if fewer reads than this led to its place, else it is only asked for
  u32 some;          // places asked for
  u32 hits;          // places that follow from a stepped number, each time the round comes to one
  bool turns;        // a condition of the round asks what stands at such a place
  u8 used, feeds[4]; // the stepped numbers that places follow from, and those that each of them follows from

  struct {
    u32 p, at;
    Early v;
    bool have;
  } seen[24]; // elements that this look has read or asked for

  u32 nseen;

  struct {
    u32 from, to;
    Type *ty;
  } cast[16]; // conversions made, so that one place is found to be one place

  u32 ncast;

  struct {
    Node *n;
    u32 call;
    Early v;
    bool have, far;
  } done[32]; // xs[i] and f(x) in the program that this look has dealt with, and in which call

  u32 ndone, call, ncall;
  Room *rooms; // if set: the lists of the places are noted here, up to four
  u32 *nrooms;
} Look;

static bool early(Look *o, Node *n, Type *want, Early *v);
static bool element(Look *o, Node *n, Early *v, bool need);
static bool visit(Look *o, Decl *d, Node *n, Early *v);

static u32 in_reg(Lower *L, Early *v, Type *t) {
  if (!v->ty) v->ty = t;
  if (v->lit) {
    v->r = iconst(L, v->ty->ir, v->i);
    v->lit = false;
  }
  return v->r;
}

static bool note(Look *o, Sym *s, Early v, Room list, bool lost) {
  u32 at = o->nk;
  for (u32 i = o->nk; i-- > o->base;)
    if (o->k[i].name == s) {
      at = i;
      break;
    }
  if (at == 32) return false;
  o->nk += at == o->nk;
  o->k[at].name = s;
  o->k[at].v = v;
  o->k[at].list = list;
  o->k[at].lost = lost;
  o->k[at].far = false;
  return true;
}

static bool know(Look *o, Sym *s, Early v) { return note(o, s, v, (Room){0}, false); }

static void forget(Look *o, Sym *s) { note(o, s, (Early){0}, (Room){0}, true); }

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
      if (o->k[i].lost || o->k[i].list.el) return false;
      *v = o->k[i].v;
      return true;
    }
  if (o->depth) return constant(o, n, v);
  if (o->scout && (n->sym == o->a->iv || n->sym == o->a->item)) return false; // a look does not count rounds
  if (n->sym == o->a->iv) {
    *v = (Early){.ty = o->a->ty, .r = o->i};
    return true;
  }
  if (n->sym == o->a->item) {
    Spot s;
    return spot(o, n, &s) && load(o, &s, v) && know(o, n->sym, *v);
  }
  if (L->asg[n->sym->id] == L->epoch) return false; // changes somewhere in this function
  // Computed earlier in the same round. A look has walked those statements itself.
  for (Node *s = o->scout ? NULL : o->a->body; s; s = s->next) {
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
  *v = (Early){.ty = t, .reads = a.reads > b.reads ? a.reads : b.reads, .dep = a.dep | b.dep};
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
                 .r = n->k == N_NEG ? op2(L, IR_SUBW, a.ty->ir, iconst(L, a.ty->ir, 0), x, 0) : vr(L, a.ty->ir),
                 .reads = a.reads,
                 .dep = a.dep};
    if (n->k == N_INV) emit(L, IR_NOT, a.ty->ir, v->r, x, 0, 0);
    return true;
  }
  case N_IDX:
    if (o->scout) return element(o, n, v, true);
    // fallthrough
  case N_FIELD: {
    Spot s;
    return !o->scout && spot(o, n, &s) && load(o, &s, v);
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
      *v = (Early){.ty = t, .reads = a.reads, .dep = a.dep};
      for (u32 i = 0; i < o->ncast; i++)
        if (o->cast[i].from == a.r && o->cast[i].ty == t) {
          v->r = o->cast[i].to;
          return true;
        }
      v->r = vr(L, t->ir);
      Ins *c = emit(L, IR_CAST, t->ir, v->r, a.r, 0, 0);
      c->x = a.ty->ir;
      c->fl = F_WRAP;
      if (o->scout && o->ncast < 16)
        o->cast[o->ncast].from = a.r, o->cast[o->ncast].to = v->r, o->cast[o->ncast++].ty = t;
      return true;
    }
    if (w || find_var(L, f)) return false;
    Decl *d = find_decl(f, L->m);
    // The stepped numbers must be exact, so they take only what follow() takes. Places may be guessed.
    return d && d->kind == D_FUN && (o->scout && !o->quiet ? visit(o, d, n, v) : follow(o, d, n, v));
  }
  }
  return false;
}

// ---------------------------------------------------------------- early reads
// A loop that picks its places with a number it steps itself, as in
//
//     for _ in 0..n
//       x = next(x)
//       a := root(parent!, x % size)
//
// jumps about in its lists, and once these are larger than the cache nearly every round waits for memory. But the
// number of a later round follows from the number of this one by arithmetic alone. So two copies of it run ahead of
// the loop. With the far one, 2 * EARLY rounds ahead, each round asks for the elements whose place follows from
// the number. With the near one, EARLY rounds ahead, it reads those elements, which have arrived by then, and asks
// for the elements that they lead to: parent[parent[i]] or size[parent[i]].
//
// The later round is foreseen, not run. Nothing is stored, a loop inside is taken to make one round, and what an
// `if` may change is forgotten. So a look may ask for the wrong place. That costs time and nothing else: a read
// stays inside its list, asking cannot fail, and the stepped numbers themselves are exact.
#define EARLY 16 // rounds between the two looks, and from the near one to the round itself
#define MANY 256 // a loop with fewer rounds does not earn back the start of the two copies
// Bytes of lists from which a look pays. Smaller lists are mostly in the cache, where a look costs more than it saves.
// Measured with a union-find of 4 to 48 MB: ARM servers and Intel gain 10 to 20% from 4 MB on; AMD's Zen 3 and Apple's
// M2 lose 1 to 6% below 16 MB, are level there and gain above. At 48 MB the loop is 1.2 to 1.7 times as fast on all.
#if defined __aarch64__ && !defined __APPLE__
#define LARGE (4 << 20)
#else
#define LARGE (16 << 20)
#endif
#define STEPS 24 // statements of a round that a look follows

static Room room(Look *o, Node *n) { // the list that a name stands for, also as an argument written xs!
  Room none = {0};
  if (n->k == N_MUT) n = n->a;
  if (n->k != N_ID) return none;
  for (u32 i = o->nk; i-- > o->base;)
    if (o->k[i].name == n->sym) return o->k[i].list;
  if (o->depth) return none;
  Var *w = find_var(o->L, n->sym);
  if (!w || w->moved || w->at.cat != C_REG || w->at.ty->kind != TY_LIST) return none;
  ty_need(w->at.ty->elem);
  return (Room){w->at.r[0], w->at.r[1], w->at.ty->elem};
}

// v: what it gave, if anything. far: it is a place that follows from a stepped number.
static void did(Look *o, Node *n, u32 call, const Early *v, bool far) {
  if (o->ndone == 32) return;
  o->done[o->ndone].n = n;
  o->done[o->ndone].call = call;
  o->done[o->ndone].v = v ? *v : (Early){0};
  o->done[o->ndone].far = far;
  o->done[o->ndone++].have = v != NULL;
}

// xs[i] of a later round, if the place follows from a stepped number. need: its value is wanted; if not, a place
// that an earlier look has asked for is left alone.
static bool element(Look *o, Node *n, Early *v, bool need) {
  Lower *L = o->L;
  if (o->quiet) return false;
  for (u32 k = 0; k < o->ndone; k++) // once is enough, and the second time would not look like the same place
    if (o->done[k].n == n && o->done[k].call == o->call) {
      *v = o->done[k].v;
      o->hits += o->done[k].far;
      return o->done[k].have;
    }
  Room l = room(o, n->a);
  Early i;
  if (!l.el || !early(o, n->b, g_prim[P_INT], &i)) return false;
  u32 r = in_reg(L, &i, g_prim[P_INT]);
  if (!i.dep || i.ty->kind != TY_INT || ty_size(i.ty->ir) != 8) return false;
  bool ask = i.reads >= o->deep, read = !ask && need && l.el->kind == TY_INT;
  if (!ask && !read) return false;
  o->hits++;
  for (u32 k = 0; k < o->nseen; k++)
    if (o->seen[k].p == l.p && o->seen[k].at == r) {
      *v = o->seen[k].v;
      did(o, n, o->call, o->seen[k].have ? v : NULL, true);
      return o->seen[k].have;
    }
  jcc(L, CC_GE, T_U64, r, l.len, o->skip, F_UNLIKELY); // also a hint stays inside the list
  if (ask) {
    u32 at = vr(L, T_PTR);
    emit(L, IR_LEA, T_PTR, at, l.p, r, l.el->size);
    emit(L, IR_PREFETCH, 0, 0, at, 0, 0);
  } else {
    *v = (Early){.ty = l.el, .r = vr(L, l.el->ir), .reads = (u8)(i.reads + 1), .dep = i.dep};
    emit(L, IR_LDX, l.el->ir, v->r, l.p, r, 0);
  }
  o->some += ask;
  o->used |= i.dep;
  bool noted = !o->rooms;
  for (u32 k = 0; !noted && k < *o->nrooms; k++) noted = o->rooms[k].p == l.p;
  if (!noted && *o->nrooms < 4) o->rooms[(*o->nrooms)++] = l;
  if (o->nseen < 24) {
    o->seen[o->nseen].p = l.p;
    o->seen[o->nseen].at = r;
    o->seen[o->nseen].v = read ? *v : (Early){0};
    o->seen[o->nseen++].have = read;
  }
  did(o, n, o->call, read ? v : NULL, true);
  return read;
}

static void lose(Look *o, Node *n, bool all) { // forget the names that n may change; with all, also what follows n
  for (; n; n = all ? n->next : NULL) {
    switch (n->k) {
    case N_SET:
    case N_MUT:
      if (n->a->k == N_ID) forget(o, n->a->sym);
      break;
    case N_SETT:
      for (Node *t = n->a->a; t; t = t->next)
        if (t->k == N_ID) forget(o, t->sym);
      break;
    case N_LET:
    case N_BIND:
    case N_FOR: forget(o, n->sym); break;
    case N_LETT:
      for (Node *t = n->b; t; t = t->next) forget(o, t->sym);
      break;
    }
    lose(o, n->a, true);
    lose(o, n->b, true);
    lose(o, n->c, true);
  }
}

static void look(Look *o, Node *n, bool all) { // the places in an expression whose value is not needed
  for (; n && o->budget > 0; n = all ? n->next : NULL) {
    Early e;
    switch (n->k) {
    case N_IDX:
      if (!element(o, n, &e, false)) look(o, n->b, true);
      break;
    case N_CALL:
      if (early(o, n, NULL, &e)) break;
      if (n->a->k == N_FIELD) look(o, n->a->a, false);
      look(o, n->b, true);
      break;
    default:
      look(o, n->a, true);
      look(o, n->b, true);
      look(o, n->c, true);
    }
  }
}

static bool mentions(Look *o, Node *n, bool all) { // a name that holds what stands at a far place
  for (; n; n = all ? n->next : NULL) {
    for (u32 i = n->k == N_ID ? o->nk : o->base; i-- > o->base;)
      if (o->k[i].name == n->sym) {
        if (o->k[i].far) return true;
        break;
      }
    if (mentions(o, n->a, true) || mentions(o, n->b, true) || mentions(o, n->c, true)) return true;
  }
  return false;
}

static void tell(Look *o, Sym *s, bool far) { // s got a new value: is it made of what stands at a far place?
  for (u32 i = o->nk; far && i-- > o->base;)
    if (o->k[i].name == s) {
      o->k[i].far = true;
      break;
    }
}

// After one round of a `while`, its condition asks for the next place. If that place follows from what the round
// read, as in a walk along links, only the near look can ask for it. Measured with a walk of up to six links: ARM
// servers gain 10 to 20% from that, Intel, AMD and Apple lose 3 to 15% (there the far look alone is better).
static bool walks(void) {
#ifdef HUZ_IR_CHECK // for tests: on every processor
  const char *how = getenv("HUZ_EARLY");
  if (how && !strcmp(how, "always")) return true;
#endif
#if defined __aarch64__ && !defined __APPLE__
  return true;
#else
  return false;
#endif
}

// The condition of an `if` or a `while`. If it asks what stands at a far place, the round goes one way or another
// with what it reads there, and the processor cannot run ahead through such rounds by itself: it guesses the way, and
// after a wrong guess it starts again. Rounds that only read and compute it runs ahead through well, many at a time.
static void turn(Look *o, Node *cond) {
  u32 hits = o->hits;
  look(o, cond, false);
  o->turns |= o->hits != hits || mentions(o, cond, false);
}

static void walk(Look *o, Node *s, Early *ret, Type *rty, bool *got);

// One statement of the later round. False: the round, or the function, ends here.
static bool stmt(Look *o, Node *s, Early *ret, Type *rty, bool *got) {
  Lower *L = o->L;
  Early e, was;
  u32 hits = o->hits;
  bool far;
  switch (s->k) {
  case N_LET:
    far = mentions(o, s->a, false);
    if (!s->b && !s->op && !(s->fl & NF_BANG) && early(o, s->a, NULL, &e)) {
      in_reg(L, &e, g_prim[P_INT]);
      if (!know(o, s->sym, e)) forget(o, s->sym);
    } else {
      look(o, s->a, false);
      forget(o, s->sym);
    }
    tell(o, s->sym, far || o->hits != hits);
    return true;
  case N_SET:
    if (s->a->k != N_ID) {
      look(o, s->a, false);
      look(o, s->b, false);
      return true;
    }
    far = mentions(o, s->b, false) || (s->op && mentions(o, s->a, false));
    if (name(o, s->a, &was) && was.ty &&
        (s->op ? operation(o, s, s->op, s->a, s->b, was.ty, &e) : early(o, s->b, was.ty, &e)) &&
        (!e.ty || e.ty == was.ty)) {
      in_reg(L, &e, was.ty);
      know(o, s->a->sym, e);
    } else {
      look(o, s->b, false);
      forget(o, s->a->sym);
    }
    tell(o, s->a->sym, far || o->hits != hits);
    return true;
  case N_EXPR: look(o, s->a, false); return true;
  case N_IF: // not followed: which way it goes is not known
    turn(o, s->a);
    lose(o, s->b, true);
    lose(o, s->c, true);
    return true;
  case N_WHILE: { // one round of it, and what it asks then
    turn(o, s->a);
    walk(o, s->b, NULL, NULL, NULL);
    if (o->deep && !walks()) return true;
    u32 call = o->call;
    o->call = ++o->ncall; // as another call: the condition is not the same place any more
    look(o, s->a, false);
    o->call = call;
    return true;
  }
  case N_RET:
    if (ret && s->a && early(o, s->a, rty, &e) && (!e.ty || e.ty == rty)) {
      in_reg(L, &e, rty);
      *ret = e;
      *got = true;
    } else if (s->a)
      look(o, s->a, false);
    return false;
  case N_BREAK:
  case N_CONTINUE: return false;
  default: lose(o, s, false); return true;
  }
}

static void walk(Look *o, Node *s, Early *ret, Type *rty, bool *got) {
  for (; s && o->budget > 0; s = s->next)
    if (!stmt(o, s, ret, rty, got)) return;
}

// A call in the later round: the numbers and lists it is given, then its statements.
static bool visit(Look *o, Decl *d, Node *n, Early *v) {
  Lower *L = o->L;
  if (d->bad || d->m != L->m || d->ntparams || d->nparams > 6 || n->n != d->nparams) return false;
  if (o->depth >= 3 || d->end - d->body > 1000) return false;
  for (u32 i = 0; i < o->ndone; i++) // a value that is not found is looked at again for its places: not twice
    if (o->done[i].n == n && o->done[i].call == o->call) {
      *v = o->done[i].v;
      return o->done[i].have;
    }
  Early arg[6];
  Room list[6];
  bool num[6], far[6];
  u32 k = 0;
  for (Node *x = n->b; x; x = x->next, k++) {
    Param *p = &d->params[k];
    if (x->k == N_NAMED) return false;
    u32 hits = o->hits;
    far[k] = mentions(o, x, false);
    list[k] = p->ty->kind == TY_LIST ? room(o, x) : (Room){0};
    num[k] = !list[k].el && p->ty->kind == TY_INT && p->mode == M_READ && early(o, x, p->ty, &arg[k]) &&
             (!arg[k].ty || arg[k].ty == p->ty);
    if (num[k])
      in_reg(L, &arg[k], p->ty);
    else if (!list[k].el)
      look(o, x, false);
    far[k] |= o->hits != hits;
  }
  Node *body = read_body(L, d);
  if (!body) return false;
  u32 nk = o->nk, base = o->base, call = o->call;
  o->base = nk;
  o->depth++;
  o->call = ++o->ncall;
  for (u32 i = 0; i < k; i++) {
    note(o, d->params[i].name, num[i] ? arg[i] : (Early){0}, list[i], !num[i] && !list[i].el);
    tell(o, d->params[i].name, far[i]);
  }
  bool got = false, number = d->ret && d->ret->kind == TY_INT;
  walk(o, body, number ? v : NULL, d->ret, &got);
  o->nk = nk;
  o->base = base;
  o->call = call;
  o->depth--;
  did(o, n, call, got ? v : NULL, false);
  return got;
}

static int step_of(Ahead *a, Node *s) { // which stepped number this statement steps, or -1
  for (u32 k = 0; k < a->nstep && s->k == N_SET && s->a->k == N_ID; k++)
    if (a->step[k] == s->a->sym) return (int)k;
  return -1;
}

static void bind(Look *o, const u32 *now) {
  for (u32 k = 0; k < o->a->nstep; k++)
    know(o, o->a->step[k], (Early){.ty = find_var(o->L, o->a->step[k])->at.ty, .r = now[k], .dep = (u8)(1 << k)});
}

// The stepped numbers of a round that starts with `now`: before each of its statements, and after the last. Gives -1,
// or which number is not stepped by arithmetic alone.
static int advance(Look *o, u32 *now, u32 (*before)[4]) {
  Lower *L = o->L;
  Ahead *a = o->a;
  o->quiet = true;
  o->nk = 0;
  bind(o, now);
  u32 j = 0;
  int bad = -1;
  for (Node *s = a->body; s && bad < 0; s = s->next, j++) {
    for (u32 k = 0; before && j < STEPS && k < a->nstep; k++) before[j][k] = now[k];
    int k = step_of(a, s);
    Early e, was;
    if (k >= 0) {
      bool ok = j < STEPS && name(o, s->a, &was) &&
                (s->op ? operation(o, s, s->op, s->a, s->b, was.ty, &e) : early(o, s->b, was.ty, &e)) &&
                (!e.ty || e.ty == was.ty);
      if (ok) {
        now[k] = in_reg(L, &e, was.ty);
        o->feeds[k] |= e.dep;
        bind(o, now);
      } else
        bad = k;
    } else if (s->k == N_LET && !s->b && !s->op && !(s->fl & NF_BANG) && early(o, s->a, NULL, &e)) {
      in_reg(L, &e, g_prim[P_INT]);
      if (!know(o, s->sym, e)) forget(o, s->sym);
    } else
      lose(o, s, false);
  }
  o->quiet = false;
  return bad;
}

static void copies(Lower *L, Ahead *a, u32 *now, int which) { // work on copies: the registers get the result at the end
  for (u32 k = 0; k < a->nstep; k++) {
    int t = find_var(L, a->step[k])->at.ty->ir;
    now[k] = vr(L, t);
    mov(L, t, now[k], a->runner[k][which]);
  }
}

static void put_back(Lower *L, Ahead *a, const u32 *now, int which) {
  for (u32 k = 0; k < a->nstep; k++) mov(L, find_var(L, a->step[k])->at.ty->ir, a->runner[k][which], now[k]);
}

typedef struct {
  u32 asks;          // places asked for
  int bad;           // a number that is not stepped by arithmetic alone, or -1
  u8 used, feeds[4]; // as in Look
  bool turns;        // a condition of the round asks what stands at one of the places
} Seen;

// One look at the round that the copies `which` stand before: its places, as far as `deep` reads lead. The copies
// move on by a round.
static Seen glance(Lower *L, Ahead *a, int which, u8 deep, Room *rooms, u32 *nrooms) {
  Look o = {.L = L,
            .a = a,
            .skip = new_label(L),
            .budget = 400,
            .scout = true,
            .deep = deep,
            .rooms = rooms,
            .nrooms = nrooms};
  u32 now[4], before[STEPS][4];
  copies(L, a, now, which);
  Seen seen = {.bad = advance(&o, now, before)};
  if (seen.bad >= 0) return seen;
  put_back(L, a, now, which);
  o.nk = 0;
  o.budget = 400;
  u32 j = 0;
  for (Node *s = a->body; s && j < STEPS; s = s->next, j++) {
    bind(&o, before[j]);
    if (step_of(a, s) < 0 && !stmt(&o, s, NULL, NULL, NULL)) break;
  }
  label(L, o.skip);
  seen.asks = o.some;
  seen.turns = o.turns;
  seen.used = o.used;
  memcpy(seen.feeds, o.feeds, sizeof seen.feeds);
  return seen;
}

static bool leaves(Node *n, bool all) { // may end a round before its last statement
  for (; n; n = all ? n->next : NULL)
    if (n->k == N_CONTINUE || n->k == N_BREAK || n->k == N_RET || leaves(n->a, true) || leaves(n->b, true) ||
        leaves(n->c, true))
      return true;
  return false;
}

static u32 sets(Node *n, Sym *x) { // how often these statements can give x a new value; many if that is not plain
  u32 k = 0;
  for (; n; n = n->next) {
    switch (n->k) {
    case N_SET: k += n->a->k == N_ID && n->a->sym == x; break;
    case N_MUT: k += n->a->k == N_ID && n->a->sym == x ? 100 : 0; break;
    case N_SETT:
      for (Node *t = n->a->a; t; t = t->next) k += t->k == N_ID && t->sym == x ? 100 : 0;
      break;
    case N_LET:
    case N_BIND:
    case N_FOR: k += n->sym == x || (n->k == N_FOR && n->d && n->d->sym == x) ? 100 : 0; break;
    case N_LETT:
      for (Node *t = n->b; t; t = t->next) k += t->sym == x ? 100 : 0;
      break;
    case N_PICK:
    case N_PICKX: // a pattern may take the name
      for (Node *arm = n->b; arm; arm = arm->next)
        for (Node *p = arm->a; p; p = p->next) {
          k += p->sym == x ? 100 : 0;
          for (Node *b = p->op == 3 ? p->a : NULL; b; b = b->next) k += b->sym == x ? 100 : 0;
        }
      break;
    }
    k += sets(n->a, x) + sets(n->b, x) + sets(n->c, x);
  }
  return k;
}

static void run(Lower *L, Ahead *a, int which) { // the copies `which` go EARLY rounds on
  u32 left = vr(L, T_I64), top = new_label(L), now[4];
  mov(L, T_I64, left, iconst(L, T_I64, EARLY));
  emit(L, IR_LOOP, 0, 0, 0, 0, 0);
  L->labref.p[top] |= L->reach;
  label(L, top);
  Look o = {.L = L, .a = a, .budget = 400, .scout = true};
  copies(L, a, now, which);
  (void)advance(&o, now, NULL);
  put_back(L, a, now, which);
  emit(L, IR_SUB, T_I64, left, left, 1, 0)->fl = F_SAFE | F_IMM;
  jcci(L, CC_NE, T_I64, left, 0, top, F_LIKELY);
  emit(L, IR_ENDLOOP, 0, 0, 0, 0, 0);
}

// Before a loop from lo to last, numbers of type t: does it step numbers of its own that lead to places? Then the two
// copies of each start here, if the loop is long and the lists are large. rounds: the register that counts the
// rounds, if the loop has one.
void early_start(Lower *L, Ahead *a, u32 rounds, u32 lo, u32 last, int t) {
  a->nstep = 0;
  if (!a->body || !L->reach) return;
  Node *end = a->body; // the first statement that may end a round early: steps come before it
  while (end && !leaves(end, false)) end = end->next;
  for (Node *s = a->body; s != end && a->nstep < 4; s = s->next) {
    Sym *x = s->k == N_SET && s->a->k == N_ID ? s->a->sym : NULL;
    bool seen = !x || x == a->iv || x == a->item;
    for (u32 k = 0; k < a->nstep; k++) seen |= a->step[k] == x;
    Var *w = seen ? NULL : find_var(L, x);
    if (!w || w->moved || w->mode == VM_ITER || w->at.cat != C_REG || !w->at.var || w->at.ty->kind != TY_INT) continue;
    u32 plain = 0;
    for (Node *t = a->body; t != end; t = t->next) plain += t->k == N_SET && t->a->k == N_ID && t->a->sym == x;
    if (sets(a->body, x) != plain) continue;
    a->runner[a->nstep][0] = a->runner[a->nstep][1] = w->at.r[0]; // for the try below
    a->step[a->nstep++] = x;
  }
  if (!a->nstep) return;
  // Try both looks, to see what they ask for, and throw their code away again. A number that is stepped with more
  // than arithmetic, or that leads to no place, is not followed: try again without it.
  u32 code = L->code.n, extra = L->extra.n, nrooms;
  Room rooms[4];
  bool turns;
  for (;;) {
    nrooms = 0;
    Seen far = glance(L, a, 1, 0, rooms, &nrooms), near = far;
    if (far.bad < 0) near = glance(L, a, 0, 1, rooms, &nrooms);
    L->code.n = code;
    L->extra.n = extra;
    L->reach = true;
    int drop = far.bad;
    turns = far.turns || near.turns;
    if (drop < 0) {
      u8 need = far.used | near.used;
      for (bool more = true; more;) {
        more = false;
        for (u32 k = 0; k < a->nstep; k++)
          if (need >> k & 1 && far.feeds[k] & ~need) need |= far.feeds[k], more = true;
      }
      for (u32 k = a->nstep; k-- > 0;)
        if (!(need >> k & 1)) drop = (int)k;
      a->near = near.asks > 0;
    }
    if (drop < 0) break;
    for (u32 k = (u32)drop; k + 1 < a->nstep; k++) {
      a->step[k] = a->step[k + 1];
      a->runner[k][0] = a->runner[k][1] = a->runner[k + 1][0];
    }
    if (!--a->nstep) return;
  }
  // Loops whose rounds only read gain on some processors and lose on others (a count per place: 1.7 times as fast
  // on Zen 4, a sum of places: 1.3 times as slow on Neoverse N1). They are left as they are.
  if (!turns) {
    a->nstep = 0;
    return;
  }
  if (!rounds) { // last - lo + 1; a range that wraps gives a number that is not MANY
    u32 w[2] = {lo, last};
    for (int i = 0; i < 2 && t != T_I64; i++) {
      w[i] = vr(L, T_I64);
      Ins *c = emit(L, IR_CAST, T_I64, w[i], i ? last : lo, 0, 0);
      c->x = (u8)t;
      c->fl = F_WRAP;
    }
    rounds = op2i(L, IR_ADDW, T_I64, op2(L, IR_SUBW, T_I64, w[1], w[0], 0), 1, 0);
  }
  u32 bytes = iconst(L, T_I64, 0), many = vr(L, T_BOOL), large = vr(L, T_BOOL);
  for (u32 k = 0; k < nrooms; k++)
    bytes = op2(L, IR_ADDW, T_I64, bytes, op2i(L, IR_MULW, T_I64, rooms[k].len, (i32)rooms[k].el->size, 0), 0);
  Ins *q = emit(L, IR_CMP, T_I64, many, rounds, MANY, 0);
  q->x = CC_GE;
  q->fl = F_IMM;
  q = emit(L, IR_CMP, T_U64, large, bytes, LARGE, 0);
  q->x = CC_GE;
  q->fl = F_IMM;
  a->on = op2(L, IR_AND, T_BOOL, many, large, 0);
#ifdef HUZ_IR_CHECK // for tests: with HUZ_EARLY=always also a short loop over small lists looks ahead
  const char *how = getenv("HUZ_EARLY");
  if (how && !strcmp(how, "always")) a->on = iconst(L, T_BOOL, 1);
#endif
  for (u32 k = 0; k < a->nstep; k++) {
    Val *at = &find_var(L, a->step[k])->at;
    for (int which = 0; which < 2; which++) {
      a->runner[k][which] = vr(L, at->ty->ir);
      mov(L, at->ty->ir, a->runner[k][which], at->r[0]);
    }
  }
  u32 off = new_label(L);
  jz(L, a->on, off, 0);
  run(L, a, 1);
  for (u32 k = 0; k < a->nstep; k++) mov(L, find_var(L, a->step[k])->at.ty->ir, a->runner[k][0], a->runner[k][1]);
  run(L, a, 1);
  label(L, off);
}

// At the start of a round: the far look asks, the near look reads and asks on.
void early_look(Lower *L, Ahead *a) {
  u32 off = new_label(L);
  jz(L, a->on, off, 0);
  glance(L, a, 1, 0, NULL, NULL);
  if (a->near) glance(L, a, 0, 1, NULL, NULL);
  label(L, off);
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
