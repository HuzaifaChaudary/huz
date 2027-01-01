// ranges.c - which checks can never fail?
//
// For every integer of a function: between which numbers does it always lie? For two integers: is one never
// further above the other than so much? What the program has tested counts from there on, so inside
// `while lo < hi` it is known that lo is below hi. With the answers
//   * checks for overflow, division by zero, shift counts and conversions that cannot fail are marked F_SAFE,
//   * index checks that cannot fail disappear,
//   * a signed division of a number that is never negative becomes an unsigned one, for 2, 4, 8 .. a shift.
//
// How: the function is read once, in an order in which every block comes after those that lead to it, apart
// from the way back in a loop. On the side every assignment gets a value of its own (the code stays as it is),
// and where ways meet, a phi chooses between the values they bring. The intervals of all values start empty and
// grow until nothing changes any more; one that grows again and again is widened to a round limit. Then two more
// rounds make them smaller where they became too wide.
//
// Relations between two values are proved on demand (function below). Such a proof may use for the earlier rounds
// of a loop what it wants to show for the current one: `hi` starts as the length and is only ever set to `mid`,
// which is below hi, so hi is never above the length.
#include "backend.h" // find_safe
#include "front.h"
#include "rt.h"

typedef __int128 i128;

typedef struct {
  i128 lo, hi;
} Rng; // no number at all if lo > hi: nothing gets here

static const Rng NOTHING = {1, 0}, ZERO = {0, 0};
#define S_MIN ((i128)INT64_MIN)
#define S_MAX ((i128)INT64_MAX)
#define U_MAX ((i128)UINT64_MAX)

enum { OPAQUE, MADE, PHI };

typedef struct {
  Rng r;   // all it can be, where it is set
  i64 off; // the value is that of `base` plus this
  u32 base;
  u32 at;    // MADE: the instruction. PHI: number in phi
  u32 place; // where it is set
  u32 facts; // what has been tested about it, the latest first
  u8 how, ty;
  bool uns;   // r is about the bits read as an unsigned number of 64 bits
  bool exact; // the arithmetic that makes it does not wrap around
} Value;

typedef struct {
  u32 up, depth, pre, size, next;
} Place; // a stretch of code. up: the last one that all ways here have in common

typedef struct {
  u32 place, state, next;
} Way; // a jump to a block; state: what the variables hold then

typedef struct {
  u32 from, to;         // its instructions
  u32 rpo, last;        // its number in the order. If a loop starts here, the number of the last block in it
  u32 succ, nsucc;      // where it leads to
  u32 way, nway, nback; // the jumps to it; those from further down come on top
  u32 phi, nphi, order; // what the start of a loop chooses; its first value in the list of all
  u32 place;            // where the loop starts
  u32 state;            // 1 + what the variables hold at its end, if known
} Block;

typedef struct {
  u32 value, var, args, preds, n;
} Phi; // args[i] is its value if control comes from place preds[i]

typedef struct {
  i128 k;
  i64 o[2];
  u32 v[2], next[2], place;
  u8 cc;
  bool uns;
} Fact; // v[0] + o[0] <cc> v[1] + o[1] + k; value 0 is zero

enum { CC_REM = 6 }; // a Fact about a remainder: (v[0] + o[0]) % k lies in [from, to], which are the halves of o[1]

typedef struct {
  u32 at, var;
} Set;

typedef struct {
  u32 v, w;
  i128 c;
} Goal;

typedef struct {
  const IrFunc *f;
  VEC(u8) many, len; // by vreg: how often it is set (0, 1, 2 = more than once); see IrFunc.lens
  VEC(u32)
  var, lab,
      region; // by vreg: 1 + number among those that are set more than once; by label: its block; by block: end of the loop around it
  VEC(Block) block;
  VEC(u32) succ, rpo, stack, back; // rpo: the blocks in order
  VEC(Set) set;                    // every time a variable is set
  VEC(Place) place;
  VEC(Way) way;
  VEC(u32) pool, args, preds, cur, stamp, order; // order: values in the order in which they are computed
  VEC(Phi) phi;
  VEC(Value) val; // first the vregs that are set once, by number
  VEC(Fact) fact;
  VEC(u32) at, oa, ob, oc; // by instruction: place, values of the operands
  VEC(Ins) code;           // new code
  Goal goal[16];
  u32 ngoal, steps, nvar, now;
  const struct Known *know; // by function: what is known about its parameters and results. NULL: nothing
  VEC(u32) flow;            // if so: every call and return: instruction, place, then the values that go there
  VEC(u32) param;           // the values of the parameters
  const struct Held *held;  // by pointer of the whole program: what its list holds. NULL: nothing is known
  const u32 *nodes;         // by function: where its registers start in `held`
  u32 node;                 // of this function
  VEC(u32) puts, gets;      // if so: every store into a list: instruction, place. Every load: instruction, value
} R;

// What all stores of the program put into a list, see "what lists hold" below.
typedef struct Held {
  Rng all, next;       // next: what the closer look finds
  u32 up;              // another pointer to the same list; the first of such a group points to itself
  u32 first, nreader;  // the functions that load from it: Whole.reader[first ..]
  u32 seen;            // 1 + the last function counted among them
  u8 ty, grown;        // the type of its elements, 0: none yet; how often `all` has grown
  bool spoiled, zeros; // not known; it starts full of zeros
} Held;

static inline const Held *group(const Held *h, u32 i) {
  while (h[i].up != i) i = h[i].up;
  return &h[i];
}

// What goes into a function in all calls of the program, and what comes out of it.
typedef struct Known {
  Rng *in, *out;
  Rng *next; // for both: what the closer look finds
  u8 *grown; // how often each of them did
  u32 first, ncaller;
  bool reached, waits;
} Known;

#define ROOM(v, k)                                                                                       \
  do {                                                                                                   \
    if (UNLIKELY((v).cap < (k))) (v).p = realloc((v).p, ((v).cap = (k) + (k) / 2 + 64) * sizeof *(v).p); \
    (v).n = (k);                                                                                         \
  } while (0)
#define ZEROED(v, k)                               \
  do {                                             \
    ROOM(v, k);                                    \
    memset((v).p, 0, (size_t)(k) * sizeof *(v).p); \
  } while (0)

// ---------------------------------------------------------------- intervals
static Rng of_type(int ty) {
  switch (ty) {
  case T_U64:
  case T_PTR: return (Rng){0, U_MAX};
  case T_I32: return (Rng){INT32_MIN, INT32_MAX};
  case T_U32: return (Rng){0, UINT32_MAX};
  case T_I16: return (Rng){INT16_MIN, INT16_MAX};
  case T_U16: return (Rng){0, UINT16_MAX};
  case T_I8: return (Rng){INT8_MIN, INT8_MAX};
  case T_U8: return (Rng){0, UINT8_MAX};
  case T_BOOL: return (Rng){0, 1};
  default: return (Rng){S_MIN, S_MAX};
  }
}

static inline bool none(Rng r) { return r.lo > r.hi; }

static inline bool inside(Rng a, Rng b) { return none(a) || (a.lo >= b.lo && a.hi <= b.hi); }

static inline Rng meet(Rng a, Rng b) {
  Rng r = {a.lo > b.lo ? a.lo : b.lo, a.hi < b.hi ? a.hi : b.hi};
  return none(r) ? NOTHING : r;
}

static inline Rng join(Rng a, Rng b) {
  if (none(a)) return b;
  if (none(b)) return a;
  return (Rng){a.lo < b.lo ? a.lo : b.lo, a.hi > b.hi ? a.hi : b.hi};
}

static Rng as(Rng r, bool uns) { // the same 64 bits, read as an unsigned or a signed number
  if (none(r)) return r;
  if (uns) return r.lo >= 0 ? r : r.hi < 0 ? (Rng){r.lo + U_MAX + 1, r.hi + U_MAX + 1} : (Rng){0, U_MAX};
  return r.hi <= S_MAX ? r : r.lo > S_MAX ? (Rng){r.lo - U_MAX - 1, r.hi - U_MAX - 1} : (Rng){S_MIN, S_MAX};
}

static i128 all_ones(i128 n) { // the smallest 2^k - 1 that is not below n
  u64 m = (u64)n;
  for (int s = 1; s < 64; s *= 2) m |= m >> s;
  return m;
}

// ---------------------------------------------------------------- places
static u32 new_place(R *x, u32 up) {
  Place p = {.up = up, .depth = up == UINT32_MAX ? 0 : x->place.p[up].depth + 1};
  vec_push(&x->place, p);
  return x->place.n - 1;
}

static u32 common(const R *x, u32 a, u32 b) {
  const Place *p = x->place.p;
  while (a != b)
    if (p[a].depth >= p[b].depth)
      a = p[a].up;
    else
      b = p[b].up;
  return a;
}

static inline bool dom(const R *x, u32 a, u32 b) {
  return x->place.p[b].pre - x->place.p[a].pre < x->place.p[a].size;
} // does every way to b lead over a?

static void number_places(R *x) {
  Place *p = x->place.p;
  for (u32 i = x->place.n; i-- > 0;) {
    p[i].size++;
    if (i) p[p[i].up].size += p[i].size;
  }
  for (u32 i = 0; i < x->place.n; i++) {
    p[i].pre = i ? p[p[i].up].next : 0;
    p[i].next = p[i].pre + 1;
    if (i) p[p[i].up].next += p[i].size;
  }
}

// ---------------------------------------------------------------- values
static u32 set(R *x, u32 reg, int how, u32 at, u32 place) { // a new value for this register
  u32 id = reg, var = x->var.p[reg];
  if (var) {
    id = x->val.n;
    ROOM(x->val, id + 1);
    x->cur.p[var] = id;
  }
  int ty = x->f->vty[reg];
  x->val.p[id] = (Value){.base = id,
                         .at = at,
                         .place = place,
                         .how = (u8)how,
                         .ty = (u8)ty,
                         .uns = ty == T_U64 || ty == T_PTR,
                         .exact = true,
                         .r = NOTHING};
  if (how == OPAQUE)
    x->val.p[id].r = x->len.p[reg] ? (Rng){0, HUZ_LENGTH_MAX} : of_type(ty);
  else
    vec_push(&x->order, id);
  return id;
}

static u32 use(R *x, u32 reg, u32 place) {
  u32 var = x->var.p[reg];
  if (!var) return x->val.p[reg].place ? reg : set(x, reg, OPAQUE, 0, place);
  return x->cur.p[var] ? x->cur.p[var] : set(x, reg, OPAQUE, 0, place);
}

static void fact(R *x, u32 place, int cc, bool uns, u32 a, u32 b, i128 k) {
  if (a == b) return;
  vec_push(&x->fact, ((Fact){.k = k, .v = {a, b}, .place = place, .cc = (u8)cc, .uns = uns}));
}

static const u8 MIRROR[] = {
    [CC_EQ] = CC_EQ, [CC_NE] = CC_NE, [CC_LT] = CC_GT, [CC_GT] = CC_LT, [CC_LE] = CC_GE, [CC_GE] = CC_LE};

// A small number that stands in the code, or a parameter or result that can only be one number: known before solve().
static bool constant(const R *x, const Value *v) {
  return (v->how == OPAQUE || (v->how == MADE && x->f->code[v->at].op == IR_ICONST)) && v->r.lo == v->r.hi &&
         v->r.hi <= INT32_MAX && v->r.lo >= INT32_MIN;
}

// `if at % SIDE > 0: ... grid[at - 1]`: what is known of a remainder says something about the number itself. Here:
// it is not a multiple of SIDE, so if it is not negative, it is at least 1. v <cc> w + k was found true, and v is
// u % m for a fixed m; then the fact is about u. at() applies it.
static void learn_rem(R *x, u32 place, u32 v, u32 w, i128 k, int cc) {
  if (!v) return;
  const Value *p = &x->val.p[v];
  if (p->base != v) {
    if (p->off) return;
    p = &x->val.p[p->base];
  }
  if (p->how != MADE || x->f->code[p->at].op != IR_REM) return;
  const Ins *q = &x->f->code[p->at];
  i128 m;
  if (q->fl & F_IMM)
    m = (i32)q->b;
  else if (constant(x, &x->val.p[x->ob.p[p->at]]))
    m = x->val.p[x->ob.p[p->at]].r.lo;
  else
    return;
  if (w) {
    if (!constant(x, &x->val.p[w])) return;
    k += x->val.p[w].r.lo;
  }
  if (m < 2 || k < INT32_MIN || k > INT32_MAX) return;
  i128 from = 0, to = m - 1;
  switch (cc) {
  case CC_EQ: from = to = k; break;
  case CC_NE:
    if (k == 0)
      from = 1;
    else if (k == m - 1)
      to = m - 2;
    else
      return;
    break;
  case CC_LT: to = k - 1; break;
  case CC_LE: to = k; break;
  case CC_GT: from = k + 1; break;
  default: from = k; break;
  }
  if (from < 0) from = 0;
  if (to > m - 1) to = m - 1;
  if (from > to || (from == 0 && to == m - 1)) return; // never true (of a number that is not negative), or always
  vec_push(
      &x->fact,
      ((Fact){
          .k = m, .v = {x->oa.p[p->at], 0}, .o = {0, (i64)((u64)from << 32 | (u64)to)}, .place = place, .cc = CC_REM}));
}

// A comparison (CMP or JCC) of a and b had this outcome.
static void learn(R *x, u32 place, const Ins *q, u32 a, u32 b, bool yes) {
  static const u8 OPPOSITE[] = {
      [CC_EQ] = CC_NE, [CC_NE] = CC_EQ, [CC_LT] = CC_GE, [CC_GE] = CC_LT, [CC_LE] = CC_GT, [CC_GT] = CC_LE};
  if (ty_is_float(q->ty)) return;
  int cc = yes ? q->x : OPPOSITE[q->x];
  bool uns = q->ty == T_U64 || q->ty == T_PTR;
  i128 k = 0;
  if (q->fl & F_IMM) {
    b = 0;
    k = (i32)q->b;
    if (uns && k < 0) k += U_MAX + 1;
  }
  learn_rem(x, place, a, b, k, cc);
  if (b) learn_rem(x, place, b, a, 0, MIRROR[cc]);
  switch (cc) {
  case CC_EQ:
  case CC_NE:
    fact(x, place, cc, false, a, b, k > S_MAX ? k - U_MAX - 1 : k);
    break; // the same for both ways to read it
  case CC_LT: fact(x, place, CC_LE, uns, a, b, k - 1); break;
  case CC_LE: fact(x, place, CC_LE, uns, a, b, k); break;
  case CC_GT: fact(x, place, CC_LE, uns, b, a, -k - 1); break;
  default: fact(x, place, CC_LE, uns, b, a, -k); break;
  }
}

static void learn_bool(R *x, u32 place, u32 v, bool yes, int deep) {
  Value *p = &x->val.p[x->val.p[v].base];
  if (p->ty != T_BOOL) {
    fact(x, place, yes ? CC_NE : CC_EQ, false, v, 0, 0);
    return;
  }
  if (p->how != MADE || !deep) return;
  const Ins *q = &x->f->code[p->at];
  u32 a = x->oa.p[p->at], b = x->ob.p[p->at];
  if (q->op == IR_CMP)
    learn(x, place, q, a, b, yes);
  else if (q->op == IR_NOT)
    learn_bool(x, place, a, !yes, deep - 1);
  else if (q->op == (yes ? IR_AND : IR_OR) && !(q->fl & F_IMM)) {
    learn_bool(x, place, a, yes, deep - 1);
    learn_bool(x, place, b, yes, deep - 1);
  }
}

// ---------------------------------------------------------------- reading the function
static bool noreturn(const Ins *q) {
  return q->op == IR_RT && (q->a == RT_trap || q->a == RT_check_fail || q->a == RT_exit);
}

static bool ends(const Ins *q) {
  switch (q->op) {
  case IR_JMP:
  case IR_JCC:
  case IR_JNZ:
  case IR_JZ:
  case IR_SWITCH:
  case IR_RET:
  case IR_TRAP: return true;
  default: return noreturn(q);
  }
}

#define EACH_SET(f, q, r, ...)                                                  \
  do {                                                                          \
    u32 r;                                                                      \
    if ((q)->op == IR_GROW) {                                                   \
      r = (q)->a;                                                               \
      __VA_ARGS__;                                                              \
      r = (q)->b;                                                               \
      __VA_ARGS__;                                                              \
    } else if ((q)->op == IR_CALL || (q)->op == IR_RT)                          \
      for (u32 i_ = (q)->c & 0xffff, n_ = i_ + ((q)->c >> 16); i_ < n_; i_++) { \
        r = (f)->extra[(q)->b + i_];                                            \
        __VA_ARGS__;                                                            \
      }                                                                         \
    else {                                                                      \
      if ((q)->op == IR_ADDF || (q)->op == IR_SUBF || (q)->op == IR_MULF) {     \
        r = (q)->c;                                                             \
        __VA_ARGS__;                                                            \
      }                                                                         \
      if ((q)->dst) {                                                           \
        r = (q)->dst;                                                           \
        __VA_ARGS__;                                                            \
      }                                                                         \
    }                                                                           \
  } while (0)

// Is there anything to gain?
static bool worth_it(const IrFunc *f) {
  for (u32 k = 0; k < f->ncode; k++) {
    const Ins *q = &f->code[k];
    switch (q->op) {
    case IR_BOUND: return true;
    case IR_NOP:
      if (q->x) return true;
      break;
    case IR_ADD:
    case IR_SUB:
    case IR_MUL:
    case IR_NEG:
    case IR_SHL:
    case IR_SHR:
      if (!(q->fl & F_SAFE)) return true;
      break;
    case IR_DIV:
    case IR_REM:
      if (!(q->fl & F_SAFE) || ty_is_signed(q->ty)) return true;
      break;
    case IR_CAST:
      if (!(q->fl & (F_SAFE | F_WRAP)) && !ty_is_float(q->ty) && !ty_is_float(q->x)) return true;
      break;
    default: break;
    }
  }
  return false;
}

// Blocks, the ways between them, their order, and the variables: registers that are set more than once.
static bool blocks(R *x) {
  const IrFunc *f = x->f;
  u32 jumps = 0;
  bool open = false;
  ZEROED(x->many, f->nvreg);
  ZEROED(x->len, f->nvreg);
  ZEROED(x->var, f->nvreg);
  ZEROED(x->lab, f->nlabels);
  x->block.n = x->succ.n = x->rpo.n = x->stack.n = x->set.n = x->region.n = x->back.n = 0;
  for (u32 i = 0; i < f->nlens; i++) x->len.p[f->lens[i]] = 1;
  for (u32 i = 0; i < f->nparams; i++) x->many.p[f->params[i]]++;
  // x->back: the loops around this point, where they start. x->region: by block, where its loop starts, 0 = none
  vec_push(&x->back, 0);
  for (u32 k = 0; k < f->ncode; k++) {
    const Ins *q = &f->code[k];
    if (q->op == IR_LABEL && open) {
      Block *b = &x->block.p[x->block.n - 1];
      bool only = true; // labels so far
      for (u32 i = k; only && i-- > b->from;) only = f->code[i].op == IR_LABEL;
      if (!only) {
        b->to = k;
        open = false;
      }
    }
    if (!open) {
      if (q->op == IR_ENDLOOP || q->op == IR_LOOP) { // between a jump and a label
        if (q->op == IR_LOOP)
          vec_push(&x->back, k + 1);
        else if (x->back.n > 1)
          x->back.n--;
        continue;
      }
      vec_push(&x->block, ((Block){.from = k, .rpo = UINT32_MAX}));
      vec_push(&x->region, x->back.p[x->back.n - 1]);
      open = true;
    }
    if (q->op == IR_LABEL)
      x->lab.p[q->a] = x->block.n; // + 1
    else if (q->op == IR_LOOP)
      vec_push(&x->back, k + 1);
    else if (q->op == IR_ENDLOOP) {
      if (x->back.n > 1) x->back.n--;
    }
    EACH_SET(f, q, r, if (x->many.p[r] < 2) x->many.p[r]++);
    if (ends(q)) {
      x->block.p[x->block.n - 1].to = k + 1;
      open = false;
      jumps++;
    }
  }
  if (open) x->block.p[x->block.n - 1].to = f->ncode;
  x->nvar = 0;
  for (u32 i = 0; i < f->nparams; i++)
    if (x->many.p[f->params[i]] > 1 && !x->var.p[f->params[i]]) x->var.p[f->params[i]] = ++x->nvar;
  for (u32 k = 0; k < f->ncode; k++) {
    const Ins *q = &f->code[k];
    EACH_SET(
        f, q, r, if (x->many.p[r] > 1) {
          if (!x->var.p[r]) x->var.p[r] = ++x->nvar;
          vec_push(&x->set, ((Set){k, r}));
        });
  }
  if ((u64)x->nvar * (jumps + 1) * 2 > 1u << 21) return false; // too much to keep in mind
  // where each block leads to
  for (u32 i = 0; i < x->block.n; i++) {
    Block *b = &x->block.p[i];
    const Ins *q = &f->code[b->to - 1];
    b->succ = x->succ.n;
#define TO(l)                   \
  do {                          \
    u32 t_ = x->lab.p[l];       \
    if (!t_) return false;      \
    vec_push(&x->succ, t_ - 1); \
  } while (0)
    switch (q->op) {
    case IR_JMP: TO(q->a); break;
    case IR_JCC:
    case IR_JNZ:
    case IR_JZ:
      if (i + 1 == x->block.n) return false;
      vec_push(&x->succ, i + 1);
      TO(q->c);
      break;
    case IR_SWITCH:
      for (u32 k = 0; k < q->c; k++) TO(f->extra[q->b + k]);
      break;
    case IR_RET:
    case IR_TRAP: break;
    default:
      if (noreturn(q)) break;
      if (i + 1 == x->block.n) return false;
      vec_push(&x->succ, i + 1);
    }
#undef TO
    b = &x->block.p[i];
    b->nsucc = x->succ.n - b->succ;
  }
  // The order: a block is finished when everything behind it is. Later code is looked at first, so that it ends up later.
  ROOM(x->rpo, x->block.n);
  u32 top = x->block.n;
  vec_push(&x->stack, 0);
  x->block.p[0].rpo = 0;
  while (x->stack.n) {
    u32 i = x->stack.p[x->stack.n - 1];
    Block *b = &x->block.p[i];
    if (b->last < b->nsucc) {
      u32 *s = &x->succ.p[b->succ];
      u32 t = b->nsucc == 2 ? (s[0] > s[1]) == !b->last ? s[0] : s[1] : s[b->nsucc - 1 - b->last];
      b->last++;
      if (x->block.p[t].rpo == UINT32_MAX) {
        x->block.p[t].rpo = 0;
        vec_push(&x->stack, t);
      }
      continue;
    }
    x->rpo.p[--top] = i;
    x->stack.n--;
  }
  u32 n = x->block.n - top; // the others are never reached
  memmove(x->rpo.p, x->rpo.p + top, n * sizeof(u32));
  x->rpo.n = n;
  for (u32 i = 0; i < n; i++) x->block.p[x->rpo.p[i]].rpo = i;
  for (u32 i = 0; i < n; i++) {
    Block *b = &x->block.p[x->rpo.p[i]];
    b->last = i;
    for (u32 k = 0; k < b->nsucc; k++) {
      Block *t = &x->block.p[x->succ.p[b->succ + k]];
      if (t->rpo <= i) {
        t->nback++;
        if (t->last < i) t->last = i;
      } // last: end of the loop that starts here
    }
  }
  return true;
}

static void phi(R *x, u32 reg, u32 place, u32 args, u32 preds, u32 n) {
  vec_push(&x->phi, ((Phi){.var = x->var.p[reg], .args = args, .preds = preds, .n = n}));
  u32 v = set(x, reg, PHI, x->phi.n - 1, place);
  x->phi.p[x->phi.n - 1].value = v;
}

static void go(R *x, u32 place, u32 to) { // from here to that block
  Block *b = &x->block.p[to];
  if (b->rpo <= x->now) { // back to the start of a loop
    for (u32 i = b->phi; i < b->phi + b->nphi; i++) {
      Phi *h = &x->phi.p[i];
      x->args.p[h->args + h->n] = x->cur.p[h->var];
      x->preds.p[h->preds + h->n++] = place;
    }
    return;
  }
  u32 at = x->pool.n;
  ROOM(x->pool, at + x->nvar + 1);
  memcpy(x->pool.p + at, x->cur.p, (x->nvar + 1) * sizeof(u32));
  x->block.p[x->rpo.p[x->now]].state = at + 1;
  vec_push(&x->way, ((Way){place, at, b->way}));
  b->way = x->way.n - 1;
  b->nway++;
}

static u32 enter(R *x, u32 bi) { // where ways meet. The place, or UINT32_MAX if this is no code that we understand
  Block *b = &x->block.p[bi];
  if (!b->nway) return UINT32_MAX;
  u32 w = b->way, place = x->way.p[w].place, n = b->nway;
  memcpy(x->cur.p, x->pool.p + x->way.p[w].state, (x->nvar + 1) * sizeof(u32));
  if (n > 1) {
    u32 preds = x->preds.n, i = 0;
    ROOM(x->preds, preds + n);
    for (u32 k = w; k; k = x->way.p[k].next) {
      x->preds.p[preds + i++] = x->way.p[k].place;
      place = common(x, place, x->way.p[k].place);
    }
    place = new_place(x, place);
    for (u32 v = 1; v <= x->nvar; v++) {
      bool same = true, all = x->cur.p[v];
      for (u32 k = x->way.p[w].next; k; k = x->way.p[k].next) {
        u32 o = x->pool.p[x->way.p[k].state + v];
        same &= o == x->cur.p[v];
        all &= o != 0;
      }
      if (same) continue;
      if (!all) {
        x->cur.p[v] = 0;
        continue;
      } // not in use any more
      u32 args = x->args.n;
      ROOM(x->args, args + n);
      i = 0;
      for (u32 k = w; k; k = x->way.p[k].next) x->args.p[args + i++] = x->pool.p[x->way.p[k].state + v];
      phi(x, x->back.p[v], place, args, preds, n);
    }
  }
  if (b->nback) {
    u32 start = x->region.p[bi], preds = x->preds.n, from = place;
    if (!start) return UINT32_MAX;
    place = new_place(x, place);
    ROOM(x->preds, preds + 1 + b->nback);
    x->preds.p[preds] = from;
    b->phi = x->phi.n;
    u32 lo = 0, hi = x->set.n;
    while (lo < hi) {
      u32 m = (lo + hi) / 2;
      if (x->set.p[m].at < start)
        lo = m + 1;
      else
        hi = m;
    }
    u32 deep = 1;
    for (u32 k = start; k < x->f->ncode; k++) { // to the end of this loop
      const Ins *q = &x->f->code[k];
      if (q->op == IR_LOOP)
        deep++;
      else if (q->op == IR_ENDLOOP && !--deep) {
        hi = k;
        break;
      }
    }
    for (; lo < x->set.n && x->set.p[lo].at < hi; lo++) {
      u32 reg = x->set.p[lo].var, v = x->var.p[reg];
      if (x->stamp.p[v] == bi + 1 || !x->cur.p[v]) continue;
      x->stamp.p[v] = bi + 1;
      u32 args = x->args.n;
      ROOM(x->args, args + 1 + b->nback);
      x->args.p[args] = x->cur.p[v];
      phi(x, reg, place, args, preds, 1);
    }
    b = &x->block.p[bi];
    b->place = place;
    b->nphi = x->phi.n - b->phi;
    // each phi has its own list of places, because they are filled one by one
    for (u32 i = b->phi; i < b->phi + b->nphi; i++) x->phi.p[i].preds = preds;
  }
  return place;
}

// The registers hold values. What does this instruction do to them?
static u32 step(R *x, u32 k, u32 place) { // gives the place behind it
  const IrFunc *f = x->f;
  const Ins *q = &f->code[k];
  x->at.p[k] = place;
#define A_ (x->oa.p[k] = use(x, q->a, place))
#define B_ (q->fl & F_IMM ? 0 : (x->ob.p[k] = use(x, q->b, place)))
  switch (q->op) {
  case IR_LABEL:
  case IR_LOOP:
  case IR_ENDLOOP:
  case IR_DEL:
  case IR_PREFETCH: break;
  case IR_NOP:
    if (q->x) (void)A_;
    break; // an index check that is not needed
  case IR_ST:
  case IR_STX:
    (void)A_;
    if (q->op == IR_STX) (void)B_;
    if (x->held && !group(x->held, x->node + q->a)->spoiled) { // the value: operand c of STX, b of ST
      x->oc.p[k] = use(x, q->op == IR_STX ? q->c : q->b, place);
      vec_push(&x->puts, k);
      vec_push(&x->puts, place);
    }
    break;
  case IR_LD:
  case IR_LDX:
  case IR_LEA: {
    (void)A_;
    if (q->op != IR_LD) (void)B_;
    u32 v = set(x, q->dst, OPAQUE, k, place);
    if (q->op != IR_LEA && x->held && f->vty[q->dst] == q->ty) {
      const Held *g = group(x->held, x->node + q->a);
      if (!g->spoiled) { // only what was stored can be there
        x->val.p[v].r = meet(x->val.p[v].r, g->all);
        vec_push(&x->gets, k);
        vec_push(&x->gets, v);
      }
    }
    break;
  }
  case IR_ICONST: {
    u32 v = set(x, q->dst, MADE, k, place);
    x->order.n--; // is known already
    i64 c = (i64)((u64)q->c << 32 | q->b);
    x->val.p[v].r = as((Rng){c, c}, x->val.p[v].uns);
    break;
  }
  case IR_MOV:
  case IR_CAST: {
    if (ty_is_float(q->ty) || (q->op == IR_CAST && ty_is_float(q->x))) {
      set(x, q->dst, OPAQUE, k, place);
      break;
    }
    u32 a = A_, v = set(x, q->dst, MADE, k, place);
    if (!(q->fl & F_WRAP)) {
      x->val.p[v].base = x->val.p[a].base;
      x->val.p[v].off = x->val.p[a].off;
    }
    break;
  }
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_DIV:
  case IR_REM:
  case IR_ADDW:
  case IR_SUBW:
  case IR_MULW:
  case IR_MULHI:
  case IR_AND:
  case IR_OR:
  case IR_XOR:
  case IR_SHL:
  case IR_SHR:
  case IR_CMP: {
    if (q->op == IR_CMP && ty_is_float(q->ty)) {
      set(x, q->dst, OPAQUE, k, place);
      break;
    }
    u32 a = A_, b = B_, v = set(x, q->dst, MADE, k, place);
    if ((q->op != IR_ADD && q->op != IR_SUB) || q->ty == T_U64) break;
    // Plus a number. The sum is right or the program stops, and for 64 bits both readings agree only below 2^63.
    i64 c;
    if (q->fl & F_IMM)
      c = (i32)q->b;
    else {
      const Value *w = &x->val.p[b];
      if (w->how != MADE || f->code[w->at].op != IR_ICONST || w->r.lo < INT32_MIN || w->r.hi > INT32_MAX) break;
      c = (i64)w->r.lo;
    }
    x->val.p[v].base = x->val.p[a].base;
    x->val.p[v].off = x->val.p[a].off + (q->op == IR_ADD ? c : -c);
    break;
  }
  case IR_NEG:
  case IR_NOT:
  case IR_CLZ:
  case IR_CTZ:
  case IR_POPCNT:
    (void)A_;
    set(x, q->dst, MADE, k, place);
    break;
  case IR_ADDF:
  case IR_SUBF:
  case IR_MULF:
    (void)A_;
    (void)B_;
    set(x, q->c, OPAQUE, k, place);
    set(x, q->dst, MADE, k, place);
    break;
  case IR_SEL:
    if (ty_is_float(q->ty)) {
      set(x, q->dst, OPAQUE, k, place);
      break;
    }
    (void)A_;
    x->ob.p[k] = use(x, q->b, place);
    x->oc.p[k] = use(x, q->c, place);
    set(x, q->dst, MADE, k, place);
    break;
  case IR_BOUND: {
    u32 a = A_, b = B_;
    place = new_place(x, place);
    fact(x, place, CC_LE, true, a, b, q->fl & F_IMM ? (i128)(i32)q->b - 1 : -1);
    break;
  }
  case IR_TRAPIF: {
    u32 a = A_;
    place = new_place(x, place);
    learn_bool(x, place, a, false, 6);
    break;
  }
  case IR_GROW: { // the room is above the length now
    u32 n = use(x, q->c, place);
    set(x, q->a, OPAQUE, k, place);
    u32 cap = set(x, q->b, OPAQUE, k, place);
    x->val.p[cap].r = (Rng){0, HUZ_LENGTH_MAX};
    place = new_place(x, place);
    fact(x, place, CC_LE, false, n, cap, -1);
    break;
  }
  case IR_CALL:
  case IR_RT: {
    u32 na = q->c & 0xffff, nr = q->c >> 16;
    const u32 *e = f->extra + q->b + na;
    if (x->know && q->op == IR_CALL) {
      vec_push(&x->flow, k);
      vec_push(&x->flow, place);
      for (u32 i = 0; i < na; i++) {
        u32 v = use(x, f->extra[q->b + i], place);
        vec_push(&x->flow, v);
      }
    }
    for (u32 i = 0; i < nr; i++) {
      u32 v = set(x, e[i], OPAQUE, k, place);
      if (q->op == IR_CALL) {
        if (x->know) x->val.p[v].r = meet(x->val.p[v].r, x->know[q->a].out[i]);
        continue;
      }
      switch (q->a) {
      case RT_str_eq:
      case RT_utf8:
      case RT_write_file: x->val.p[v].r = (Rng){0, 1}; break;
      case RT_str_cmp: x->val.p[v].r = (Rng){-1, 1}; break;
      case RT_str_find: x->val.p[v].r = (Rng){-1, HUZ_LENGTH_MAX}; break;
      case RT_parse_int:
      case RT_parse_uint:
      case RT_parse_f64:
        if (i) x->val.p[v].r = (Rng){0, 1};
        break;
      case RT_arg_count: x->val.p[v].r = (Rng){0, INT32_MAX}; break;
      default: break;
      }
    }
    break;
  }
  default:
    if (q->dst) set(x, q->dst, OPAQUE, k, place); // floats, addresses
  }
#undef A_
#undef B_
  return place;
}

static bool read_code(R *x) {
  const IrFunc *f = x->f;
  if (!blocks(x)) return false;
  x->place.n = x->way.n = x->pool.n = x->args.n = x->preds.n = x->order.n = x->phi.n = x->fact.n = 0;
  ZEROED(x->cur, x->nvar + 1);
  ZEROED(x->stamp, x->nvar + 1);
  ZEROED(x->at, f->ncode);
  ZEROED(x->oa, f->ncode);
  ZEROED(x->ob, f->ncode);
  ROOM(x->oc, f->ncode);
  ZEROED(x->val, f->nvreg);
  ROOM(x->back, x->nvar + 1); // from here on: the register of a variable
  for (u32 v = 1; v < f->nvreg; v++)
    if (x->var.p[v]) x->back.p[x->var.p[v]] = v;
  vec_push(&x->way, (Way){0}); // number 0 is not used, nor is place 0: at[k] == 0 means that nothing gets to k
  vec_push(&x->fact, (Fact){0});
  new_place(x, UINT32_MAX);
  u32 root = new_place(x, 0);
  x->flow.n = x->param.n = x->puts.n = x->gets.n = 0;
  x->node = x->held ? x->nodes[f->index] : 0;
  for (u32 i = 0; i < f->nparams; i++) {
    u32 v = set(x, f->params[i], OPAQUE, 0, root);
    if (x->know) x->val.p[v].r = meet(x->val.p[v].r, x->know[f->index].in[i]);
    vec_push(&x->param, v);
  }
  // The function starts as if something had jumped to its first block.
  Block *first = &x->block.p[0];
  ROOM(x->pool, x->nvar + 1);
  memcpy(x->pool.p, x->cur.p, (x->nvar + 1) * sizeof(u32));
  vec_push(&x->way, ((Way){root, 0, 0}));
  first->way = 1;
  first->nway = 1;
  for (u32 i = 0; i < x->rpo.n; i++) {
    u32 bi = x->rpo.p[i], start = x->order.n;
    x->now = i;
    u32 place = enter(x, bi);
    if (place == UINT32_MAX) return false;
    Block *b = &x->block.p[bi];
    b->order = start;
    for (u32 k = b->from; k + 1 < b->to; k++) place = step(x, k, place);
    u32 k = b->to - 1;
    const Ins *q = &f->code[k];
    u32 *s = &x->succ.p[b->succ];
    switch (q->op) {
    case IR_JCC: {
      u32 a = x->oa.p[k] = use(x, q->a, place), c = q->fl & F_IMM ? 0 : (x->ob.p[k] = use(x, q->b, place));
      x->at.p[k] = place;
      bool yes = !(q->fl & F_NOT);
      u32 t = new_place(x, place), e = new_place(x, place);
      learn(x, t, q, a, c, yes);
      learn(x, e, q, a, c, !yes);
      go(x, e, s[0]);
      go(x, t, s[1]);
      break;
    }
    case IR_JNZ:
    case IR_JZ: {
      u32 a = x->oa.p[k] = use(x, q->a, place), t = new_place(x, place), e = new_place(x, place);
      x->at.p[k] = place;
      learn_bool(x, t, a, q->op == IR_JNZ, 6);
      learn_bool(x, e, a, q->op == IR_JZ, 6);
      go(x, e, s[0]);
      go(x, t, s[1]);
      break;
    }
    case IR_SWITCH: {
      u32 a = use(x, q->a, place);
      for (u32 j = 0; j < b->nsucc; j++) {
        u32 t = new_place(x, place);
        fact(x, t, CC_EQ, false, a, 0, j);
        go(x, t, x->succ.p[x->block.p[bi].succ + j]);
      }
      break;
    }
    case IR_JMP: go(x, place, s[0]); break;
    case IR_RET:
      if (x->know) {
        vec_push(&x->flow, k);
        vec_push(&x->flow, place);
        for (u32 j = 0; j < q->c; j++) {
          u32 v = use(x, f->extra[q->b + j], place);
          vec_push(&x->flow, v);
        }
      }
      break;
    case IR_TRAP: break;
    default:
      place = step(x, k, place);
      if (!noreturn(q)) go(x, place, x->succ.p[x->block.p[bi].succ]);
    }
  }
  return true;
}

// Two counters of one loop that start together and make the same steps stay together: `out.push(x)` inside
// `for i in 0..n`. The second is told by the first.
static void twins(R *x) {
  for (u32 bi = 0; bi < x->block.n; bi++) {
    Block *b = &x->block.p[bi];
    for (u32 i = b->phi; i < b->phi + b->nphi; i++) {
      Phi *h = &x->phi.p[i];
      Value *v = &x->val.p[h->value];
      if (ty_is_float(v->ty) || v->ty == T_BOOL || v->ty == T_U64 || h->n < 2) continue;
      for (u32 j = b->phi; j < i; j++) {
        Phi *g = &x->phi.p[j];
        Value *w = &x->val.p[g->value];
        if (w->base != g->value || ty_is_float(w->ty) || w->ty == T_BOOL || w->ty == T_U64 || g->n != h->n) continue;
        const Value *a = &x->val.p[x->args.p[h->args]], *c = &x->val.p[x->args.p[g->args]];
        // Two numbers, perhaps copied or with something added: their families start at a constant each.
        const Value *m = &x->val.p[a->base], *n = &x->val.p[c->base];
        i64 apart; // at the start
        if (a->base == c->base)
          apart = a->off - c->off;
        else if (constant(x, m) && constant(x, n) && a->off <= INT32_MAX && c->off <= INT32_MAX &&
                 a->off >= INT32_MIN && c->off >= INT32_MIN)
          apart = (i64)(m->r.lo - n->r.lo) + a->off - c->off;
        else
          continue;
        bool same = true;
        for (u32 k = 1; same && k < h->n; k++) {
          const Value *p = &x->val.p[x->args.p[h->args + k]], *r = &x->val.p[x->args.p[g->args + k]];
          same = p->base == h->value && r->base == g->value && p->off == r->off;
        }
        if (same) {
          v->base = g->value;
          v->off = apart;
          break;
        }
      }
    }
  }
  // Everything is said in terms of the first value of its family.
  for (u32 i = 0; i < x->order.n; i++) {
    Value *v = &x->val.p[x->order.p[i]], *b = &x->val.p[v->base];
    if (b->base != v->base) {
      v->off += b->off;
      v->base = b->base;
    }
  }
  for (u32 i = 1; i < x->fact.n; i++) {
    Fact *f = &x->fact.p[i];
    for (u32 s = 0; s < 2; s++)
      if (f->v[s]) {
        const Value *v = &x->val.p[f->v[s]];
        f->o[s] = v->off;
        f->v[s] = v->base;
      }
    if (f->v[0] == f->v[1]) continue;
    if (f->cc == CC_REM) {
      Value *v = &x->val.p[f->v[0]];
      f->next[0] = v->facts;
      v->facts = i;
      continue;
    }
    if (!f->uns) {
      f->k += (i128)f->o[1] - f->o[0];
      f->o[0] = f->o[1] = 0;
    }
    for (u32 s = 0; s < 2; s++)
      if (f->v[s]) {
        Value *v = &x->val.p[f->v[s]];
        f->next[s] = v->facts;
        v->facts = i;
      }
  }
}

// ---------------------------------------------------------------- what is known at a place
enum { FACTS = 48 }; // how many conditions about one value are looked at

static Rng shifted(Rng r, i128 by) { return none(r) ? r : (Rng){r.lo + by, r.hi + by}; }

static Rng at(const R *x, u32 v, u32 place, int deep) {
  if (!v) return ZERO;
  const Value *p = &x->val.p[v];
  Rng r = p->r;
  if (p->base != v)
    return meet(r, as(meet(shifted(as(at(x, p->base, place, deep), false), p->off), of_type(T_I64)), p->uns));
  u32 left = FACTS, nrem = 0;
  const Fact *rem[4];
  for (u32 i = p->facts, side; i && left && !none(r); i = x->fact.p[i].next[side], left--) {
    const Fact *f = &x->fact.p[i];
    side = f->v[0] != v;
    if (!dom(x, f->place, place)) continue;
    if (f->cc == CC_REM) { // when the rest has been said
      if (nrem < 4) rem[nrem++] = f;
      continue;
    }
    u32 other = f->v[!side];
    Rng o = !other ? ZERO : deep ? at(x, other, f->place, deep - 1) : x->val.p[other].r;
    if (none(o)) return NOTHING;
    if (f->uns) {
      Rng t = as(meet(shifted(as(o, false), f->o[!side]), of_type(T_I64)), true); // the other side of the comparison
      if (none(t)) return NOTHING;
      if (!side) {
        i128 most = t.hi + f->k;
        if (most <= S_MAX)
          r = meet(r, as(shifted((Rng){0, most}, -f->o[0]), p->uns));
        else if (p->uns && !f->o[0])
          r = meet(r, (Rng){0, most});
      } else {
        i128 least = t.lo - f->k;
        Rng s = as(r, false);
        if (s.lo + f->o[1] >= 0)
          r = meet(r, as(meet(s, (Rng){least - f->o[1], S_MAX}), p->uns));
        else if (p->uns && !f->o[1])
          r = meet(r, (Rng){least, U_MAX});
      }
      continue;
    }
    Rng s = as(r, false);
    o = as(o, false);
    if (f->cc == CC_NE) {
      if (o.lo != o.hi) continue;
      i128 c = side ? o.lo - f->k : o.lo + f->k;
      if (s.lo == c) s.lo++;
      if (s.hi == c) s.hi--;
    } else {
      if (!side) {
        s.hi = s.hi < o.hi + f->k ? s.hi : o.hi + f->k;
        if (f->cc == CC_EQ && s.lo < o.lo + f->k) s.lo = o.lo + f->k;
      } else {
        s.lo = s.lo > o.lo - f->k ? s.lo : o.lo - f->k;
        if (f->cc == CC_EQ && s.hi > o.hi - f->k) s.hi = o.hi - f->k;
      }
    }
    r = none(s) ? NOTHING : meet(r, as(s, p->uns));
  }
  for (u32 i = 0; i < nrem && !none(r); i++) { // (v + off) % m is in [from, to]: the ends of r move to such numbers
    const Fact *f = rem[i];
    const i128 m = f->k, from = (u32)((u64)f->o[1] >> 32), to = (u32)f->o[1];
    Rng s = shifted(as(r, false), f->o[0]);
    if (s.lo < 0 || s.hi > S_MAX) continue; // the remainder of a negative number is negative
    i128 lo = s.lo % m, hi = s.hi % m;
    if (lo < from)
      s.lo += from - lo;
    else if (lo > to)
      s.lo += m - lo + from;
    if (hi > to)
      s.hi -= hi - to;
    else if (hi < from)
      s.hi -= hi + m - to;
    r = none(s) ? NOTHING : meet(r, as(shifted(s, -f->o[0]), p->uns));
  }
  // i -% 1 in a loop that counts down to 0: what has been tested about i since then counts too, if nothing wraps around.
  if (deep && p->how == MADE && p->exact && p->ty == T_I64 && !none(r)) {
    const Ins *q = &x->f->code[p->at];
    if ((q->op == IR_ADDW || q->op == IR_SUBW) && q->ty == T_I64 && q->fl & F_IMM)
      r = meet(r, meet(shifted(as(at(x, x->oa.p[p->at], place, deep - 1), false),
                               q->op == IR_ADDW ? (i32)q->b : -(i128)(i32)q->b),
                       of_type(T_I64)));
  }
  return r;
}

static inline Rng rd(const R *x, u32 v, u32 place, bool uns) { return as(at(x, v, place, 1), uns); }

static inline Rng second(const R *x, const Ins *q, u32 k, u32 place, bool uns) { // operand b
  return q->fl & F_IMM ? as((Rng){(i32)q->b, (i32)q->b}, uns) : rd(x, x->ob.p[k], place, uns);
}

// Is v never above w + c at this place? Both are read as signed numbers.
static bool below(R *x, u32 v, u32 w, i128 c, u32 place, int deep);

static bool above_all(R *x, u32 v, u32 w, i128 c, u32 place, int deep) { // the same from the side of w: how it was made
  const Value *r = &x->val.p[w];
  if (r->how == PHI) {
    const Phi h = x->phi.p[r->at];
    if (x->val.p[v].place == r->place || !dom(x, x->val.p[v].place, r->place) || x->ngoal == 16) return false;
    x->goal[x->ngoal++] = (Goal){v, w, c};
    bool ok = true;
    for (u32 i = 0; ok && i < h.n; i++) ok = below(x, v, x->args.p[h.args + i], c, x->preds.p[h.preds + i], deep);
    x->ngoal--;
    return ok;
  }
  if (r->how != MADE || !r->exact || (r->ty == T_U64 && r->r.hi > S_MAX)) return false;
  const Ins *q = &x->f->code[r->at];
  u32 a = x->oa.p[r->at], b = x->ob.p[r->at];
  switch (q->op) {
  case IR_ADD:
  case IR_ADDW:
  case IR_ADDF: {
    Rng rb = as(second(x, q, r->at, place, r->uns), false), ra = rd(x, a, place, false);
    if (none(ra) || none(rb)) return false;
    return below(x, v, a, c + rb.lo, place, deep) || (!(q->fl & F_IMM) && below(x, v, b, c + ra.lo, place, deep));
  }
  case IR_SUB:
  case IR_SUBW:
  case IR_SUBF: {
    Rng rb = as(second(x, q, r->at, place, r->uns), false);
    return !none(rb) && rd(x, a, place, r->uns).hi <= S_MAX && below(x, v, a, c - rb.hi, place, deep);
  }
  case IR_MUL:
  case IR_MULW:
  case IR_MULF: {
    Rng rb = as(second(x, q, r->at, place, r->uns), false), ra = rd(x, a, place, false);
    if (none(ra) || none(rb)) return false;
    return (ra.lo >= 0 && rb.lo >= 1 && below(x, v, a, c, place, deep)) ||
           (!(q->fl & F_IMM) && rb.lo >= 0 && ra.lo >= 1 && below(x, v, b, c, place, deep));
  }
  default: return false;
  }
}

static bool half_way(R *x, u32 m, u32 h, u32 w, i128 c, u32 place,
                     int deep) { // m + h, where h may be (q - m) / 2: not above q, and below it if m is
  const Value *p = &x->val.p[h];
  if (p->base != h || p->how != MADE) return false;
  const Ins *q = &x->f->code[p->at];
  if (q->op != IR_DIV && q->op != IR_SHR) return false;
  Rng d = second(x, q, p->at, place, false);
  if (none(d) || d.lo < (q->op == IR_DIV ? 2 : 1)) return false;
  const Value *s = &x->val.p[x->oa.p[p->at]];
  if (s->base != x->oa.p[p->at] || s->how != MADE || x->f->code[s->at].op != IR_SUB || x->f->code[s->at].fl & F_IMM ||
      s->ty == T_U64)
    return false;
  u32 top = x->oa.p[s->at], low = x->ob.p[s->at];
  if (x->val.p[low].base != x->val.p[m].base || x->val.p[low].off != x->val.p[m].off) return false;
  if (below(x, low, top, -1, place, deep)) return below(x, top, w, c + 1, place, deep);
  return below(x, low, top, 0, place, deep) && below(x, top, w, c, place, deep);
}

static bool below(R *x, u32 v, u32 w, i128 c, u32 place, int deep) {
  if (v) {
    const Value *p = &x->val.p[v];
    c -= p->off;
    v = p->base;
  }
  if (w) {
    const Value *p = &x->val.p[w];
    c += p->off;
    w = p->base;
  }
  if (v == w) return c >= 0;
  Rng a = v ? rd(x, v, place, false) : ZERO, b = w ? rd(x, w, place, false) : ZERO;
  if (none(a) || none(b)) return false;
  if (a.hi <= b.lo + c) return true;
  if (a.lo > b.hi + c || !v || !w || !deep || !x->steps) return false;
  x->steps--;
  for (u32 i = 0; i < x->ngoal; i++)
    if (x->goal[i].v == v && x->goal[i].w == w) return c >= x->goal[i].c; // see the top of this file
  // what has been tested
  u32 left = FACTS;
  for (u32 i = x->val.p[v].facts, side; i && left; i = x->fact.p[i].next[side], left--) {
    const Fact f = x->fact.p[i];
    side = f.v[0] != v;
    u32 other = f.v[!side];
    if (!other || f.cc == CC_NE || (side && f.cc != CC_EQ) || !dom(x, f.place, place)) continue;
    i128 d = side ? -f.k : f.k; // v <= other + d
    if (f.uns) {
      if (rd(x, other, f.place, false).lo + f.o[1] < 0) continue;
      d = (i128)f.o[1] - f.o[0] + f.k;
    }
    if (below(x, other, w, c - d, place, deep - 1)) return true;
  }
  left = FACTS;
  for (u32 i = x->val.p[w].facts, side; i && left; i = x->fact.p[i].next[side], left--) {
    const Fact f = x->fact.p[i];
    side = f.v[0] != w;
    u32 other = f.v[!side];
    if (!other || f.cc == CC_NE || (!side && f.cc != CC_EQ) || !dom(x, f.place, place)) continue;
    i128 d = side ? -f.k : f.k; // w >= other + d
    if (f.uns) {
      if (rd(x, w, f.place, false).lo + f.o[1] < 0) continue;
      d = (i128)f.o[0] - f.o[1] - f.k;
    }
    if (below(x, v, other, c + d, place, deep - 1)) return true;
  }
  // how v was made
  const Value *p = &x->val.p[v];
  deep--;
  if (p->how == PHI) {
    const Phi h = x->phi.p[p->at];
    const Value *r = &x->val.p[w];
    bool pair = r->how == PHI && r->place == p->place && x->phi.p[r->at].preds == h.preds; // both change together
    if ((pair || (r->place != p->place && dom(x, r->place, p->place))) && x->ngoal < 16) {
      u32 wargs = pair ? x->phi.p[r->at].args : 0;
      x->goal[x->ngoal++] = (Goal){v, w, c};
      bool ok = true;
      for (u32 i = 0; ok && i < h.n; i++)
        ok = below(x, x->args.p[h.args + i], pair ? x->args.p[wargs + i] : w, c, x->preds.p[h.preds + i], deep);
      x->ngoal--;
      if (ok) return true;
    }
  } else if (p->how == MADE && p->exact) {
    const u32 k = p->at, oa = x->oa.p[k], ob = x->ob.p[k];
    const Ins *q = &x->f->code[k];
    Rng ra = {0}, rb = {0};
    if (q->op != IR_SEL && q->op != IR_CMP && q->op != IR_ICONST) {
      ra = rd(x, oa, place, false);
      if (q->op != IR_CAST && q->op != IR_MOV) rb = second(x, q, k, place, false);
      if (none(ra) || none(rb)) return false;
    }
    switch (q->op) {
    case IR_ADD:
    case IR_ADDW:
    case IR_ADDF:
      if (q->ty == T_U64 && p->r.hi > S_MAX) break;
      if (below(x, oa, w, c - rb.hi, place, deep)) return true;
      if (q->fl & F_IMM) break;
      if (below(x, ob, w, c - ra.hi, place, deep)) return true;
      if (half_way(x, oa, ob, w, c, place, deep) || half_way(x, ob, oa, w, c, place, deep)) return true;
      break;
    case IR_SUB:
    case IR_SUBW:
    case IR_SUBF:
      if (q->ty == T_U64 && rd(x, oa, place, true).hi > S_MAX) break;
      if (below(x, oa, w, c + rb.lo, place, deep)) return true;
      break;
    case IR_DIV:
    case IR_SHR: {
      bool half = q->op == IR_DIV ? rb.lo >= 2 : rb.lo >= 1;
      if (ra.lo < 0 || rb.lo < (q->op == IR_DIV)) break;
      if (below(x, oa, w, c + (half && ra.lo >= 1), place, deep)) return true;
      const Value *s = &x->val.p[oa];
      if (!half || s->base != oa || s->how != MADE || !s->exact || s->ty == T_U64 || x->f->code[s->at].op != IR_ADD ||
          x->f->code[s->at].fl & F_IMM)
        break;
      u32 m = x->oa.p[s->at], n = x->ob.p[s->at]; // (m + n) / 2 lies between them
      if ((below(x, m, w, c, place, deep) && below(x, n, w, c + 1, place, deep)) ||
          (below(x, n, w, c, place, deep) && below(x, m, w, c + 1, place, deep)))
        return true;
      break;
    }
    case IR_REM:
      if (rb.lo >= 1 && !(q->fl & F_IMM) && below(x, ob, w, c + 1, place, deep)) return true;
      if (ra.lo >= 0 && rb.lo >= 1 && below(x, oa, w, c, place, deep)) return true;
      break;
    case IR_AND:
      if (rb.lo >= 0 && !(q->fl & F_IMM) && below(x, ob, w, c, place, deep)) return true;
      if (ra.lo >= 0 && below(x, oa, w, c, place, deep)) return true;
      break;
    case IR_SEL: {
      u32 oc = x->oc.p[k];
      const Value *t = &x->val.p[x->val.p[oa].base];
      if (t->how == MADE && x->f->code[t->at].op == IR_CMP && !(x->f->code[t->at].fl & F_IMM)) { // the smaller of two
        const Ins *g = &x->f->code[t->at];
        u32 l = x->oa.p[t->at], m = x->ob.p[t->at];
        if (g->x == CC_GT || g->x == CC_GE) {
          u32 z = l;
          l = m;
          m = z;
        }
        if (g->x >= CC_LT && g->ty != T_U64 && l == ob && m == oc &&
            (below(x, ob, w, c, place, deep) || below(x, oc, w, c, place, deep)))
          return true;
      }
      if (below(x, ob, w, c, place, deep) && below(x, oc, w, c, place, deep)) return true;
      break;
    }
    default: break;
    }
  }
  return above_all(x, v, w, c, place, deep);
}

// ---------------------------------------------------------------- intervals of all values
static int outcome(const Ins *q, Rng a, Rng b) { // of a comparison: 0, 1, or -1 if it depends
  switch (q->x) {
  case CC_EQ: return a.lo == a.hi && b.lo == b.hi && a.lo == b.lo ? 1 : a.hi < b.lo || a.lo > b.hi ? 0 : -1;
  case CC_NE: return a.lo == a.hi && b.lo == b.hi && a.lo == b.lo ? 0 : a.hi < b.lo || a.lo > b.hi ? 1 : -1;
  case CC_LT: return a.hi < b.lo ? 1 : a.lo >= b.hi ? 0 : -1;
  case CC_LE: return a.hi <= b.lo ? 1 : a.lo > b.hi ? 0 : -1;
  case CC_GT: return a.lo > b.hi ? 1 : a.hi <= b.lo ? 0 : -1;
  default: return a.lo >= b.hi ? 1 : a.hi < b.lo ? 0 : -1;
  }
}

// The exact result of a + b, a - b, a * b or -a, before the type cuts it off.
static Rng exactly(int op, Rng a, Rng b) {
  switch (op) {
  case IR_ADD:
  case IR_ADDW:
  case IR_ADDF: return (Rng){a.lo + b.lo, a.hi + b.hi};
  case IR_SUB:
  case IR_SUBW:
  case IR_SUBF: return (Rng){a.lo - b.hi, a.hi - b.lo};
  case IR_NEG: return (Rng){-a.hi, -a.lo};
  default: {
    i128 e[4];
    bool big = false;
    for (int i = 0; i < 4; i++) big |= mul_wide(i & 1 ? a.hi : a.lo, i & 2 ? b.hi : b.lo, &e[i]);
    if (big) return (Rng){a.lo >= 0 && b.lo >= 0 ? 0 : -(U_MAX << 60), U_MAX << 60};
    Rng r = {e[0], e[0]};
    for (int i = 1; i < 4; i++) {
      if (e[i] < r.lo) r.lo = e[i];
      if (e[i] > r.hi) r.hi = e[i];
    }
    return r;
  }
  }
}

static Rng divided(Rng a, Rng d) {
  if (d.lo <= 0) { // the size of the result is not above that of a
    i128 m = -a.lo > a.hi ? -a.lo : a.hi;
    if (m < 0) m = -m;
    return (Rng){-m, m};
  }
  return (Rng){a.lo >= 0 ? a.lo / d.hi : a.lo / d.lo, a.hi >= 0 ? a.hi / d.lo : a.hi / d.hi};
}

static Rng remainder_of(Rng a, Rng d) {
  i128 m = (-d.lo > d.hi ? -d.lo : d.hi) - 1; // below the size of the divisor
  if (m < 0) m = 0;
  if (a.lo >= 0 && d.lo > a.hi) return a;
  return (Rng){a.lo >= 0 ? 0 : -a.lo < m ? a.lo : -m, a.hi <= 0 ? 0 : a.hi < m ? a.hi : m};
}

static Rng clip(Rng r, int cc, Rng o) { // what is left of r if r <cc> o
  switch (cc) {
  case CC_EQ: return meet(r, o);
  case CC_NE: return r;
  case CC_LT: return meet(r, (Rng){r.lo, o.hi - 1});
  case CC_LE: return meet(r, (Rng){r.lo, o.hi});
  case CC_GT: return meet(r, (Rng){o.lo + 1, r.hi});
  default: return meet(r, (Rng){o.lo, r.hi});
  }
}

static bool same(const R *x, u32 a, u32 b) {
  return a && b && x->val.p[a].base == x->val.p[b].base && x->val.p[a].off == x->val.p[b].off;
}

static Rng compute(R *x, u32 v) {
  Value *const p = &x->val.p[v];
  if (p->how == PHI) {
    const Phi *h = &x->phi.p[p->at];
    Rng r = NOTHING;
    for (u32 i = 0; i < h->n; i++)
      if (x->args.p[h->args + i]) r = join(r, rd(x, x->args.p[h->args + i], x->preds.p[h->preds + i], p->uns));
    return r;
  }
  const u32 k = p->at, place = p->place;
  const Ins *q = &x->f->code[k];
  const bool uns = q->ty == T_U64;
  const Rng t = of_type(q->ty);
  Rng a, b;
  if (q->op == IR_SEL) {
    Rng c = rd(x, x->oa.p[k], place, false);
    a = rd(x, x->ob.p[k], place, uns), b = rd(x, x->oc.p[k], place, uns);
    if (none(c)) return NOTHING;
    if (c.lo == c.hi) return c.lo ? a : b;
    const Value *w = &x->val.p[x->val.p[x->oa.p[k]].base];
    if (w->how == MADE && x->f->code[w->at].op == IR_CMP) { // the larger of two, the size of a number and the like
      static const u8 TURNED[] = {
          [CC_EQ] = CC_EQ, [CC_NE] = CC_NE, [CC_LT] = CC_GT, [CC_GT] = CC_LT, [CC_LE] = CC_GE, [CC_GE] = CC_LE};
      static const u8 OPPOSITE[] = {
          [CC_EQ] = CC_NE, [CC_NE] = CC_EQ, [CC_LT] = CC_GE, [CC_GE] = CC_LT, [CC_LE] = CC_GT, [CC_GT] = CC_LE};
      const Ins *g = &x->f->code[w->at];
      const bool gu = g->ty == T_U64;
      u32 l = x->oa.p[w->at], m = g->fl & F_IMM ? 0 : x->ob.p[w->at];
      Rng rl = rd(x, l, place, gu), rm = second(x, g, w->at, place, gu);
      if (none(rl) || none(rm)) return NOTHING;
      if (gu == uns || (rl.lo >= 0 && rm.lo >= 0 && rl.hi <= S_MAX && rm.hi <= S_MAX)) {
        if (same(x, x->ob.p[k], l)) a = clip(a, g->x, rm);
        if (same(x, x->ob.p[k], m)) a = clip(a, TURNED[g->x], rl);
        if (same(x, x->oc.p[k], l)) b = clip(b, OPPOSITE[g->x], rm);
        if (same(x, x->oc.p[k], m)) b = clip(b, TURNED[OPPOSITE[g->x]], rl);
      }
    }
    return join(a, b);
  }
  if (q->op == IR_CAST) {
    a = rd(x, x->oa.p[k], place, q->x == T_U64);
    return inside(a, t) ? a : q->fl & F_WRAP ? t : meet(a, t);
  }
  a = rd(x, x->oa.p[k], place, uns || (q->op == IR_MULHI));
  if (none(a)) return NOTHING;
  switch (q->op) {
  case IR_MOV: return as(a, p->uns);
  case IR_NOT:
    return q->ty == T_BOOL ? (Rng){1 - a.hi, 1 - a.lo}
           : t.lo          ? (Rng){-a.hi - 1, -a.lo - 1}
                           : (Rng){t.hi - a.hi, t.hi - a.lo};
  case IR_NEG: return meet(exactly(IR_NEG, a, a), t);
  case IR_CLZ:
  case IR_CTZ:
  case IR_POPCNT: return (Rng){0, 8 * ty_size(q->ty)};
  default: break;
  }
  b = second(x, q, k, place, q->op == IR_SHL || q->op == IR_SHR ? false : uns || q->op == IR_MULHI);
  if (none(b)) return NOTHING;
  switch (q->op) {
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_ADDW:
  case IR_SUBW:
  case IR_MULW:
  case IR_ADDF:
  case IR_SUBF:
  case IR_MULF: {
    Rng r = exactly(q->op, a, b);
    if ((q->op == IR_SUB || q->op == IR_SUBW || q->op == IR_SUBF) && r.lo < 0 && r.hi >= 0 && !(q->fl & F_IMM) &&
        a.hi <= S_MAX && b.hi <= S_MAX) {
      x->steps = 24;
      if (below(x, x->ob.p[k], x->oa.p[k], -1, place, 6))
        r.lo = r.hi > 0 ? 1 : 0;
      else if (below(x, x->ob.p[k], x->oa.p[k], 0, place, 6))
        r.lo = 0;
    }
    bool fits = inside(r, t);
    if (q->op <= IR_MUL) return meet(r, t); // or the program stops
    p->exact = fits;
    return fits ? r : t;
  }
  case IR_DIV: return meet(divided(a, b), t);
  case IR_REM: return meet(remainder_of(a, b), t);
  case IR_MULHI: return (Rng){0, (i128)((unsigned __int128)a.hi * (unsigned __int128)b.hi >> 64)};
  case IR_AND:
    return a.lo >= 0 && b.lo >= 0 ? (Rng){0, a.hi < b.hi ? a.hi : b.hi}
           : a.lo >= 0            ? (Rng){0, a.hi}
           : b.lo >= 0            ? (Rng){0, b.hi}
                                  : t;
  case IR_OR:
  case IR_XOR:
    if (a.lo < 0 || b.lo < 0) return t;
    return (Rng){q->op == IR_XOR ? 0 : a.lo > b.lo ? a.lo : b.lo, all_ones(a.hi > b.hi ? a.hi : b.hi)};
  case IR_SHL:
    if (a.lo < 0 || b.lo < 0 || b.hi > 63 || (a.hi << b.hi) > t.hi) return t;
    return (Rng){a.lo << b.lo, a.hi << b.hi};
  case IR_SHR:
    if (b.lo < 0 || b.hi > 63) return a.lo >= 0 ? (Rng){0, a.hi} : t;
    return (Rng){a.lo >= 0 ? a.lo >> b.hi : a.lo >> b.lo, a.hi >= 0 ? a.hi >> b.lo : a.hi >> b.hi};
  case IR_CMP: {
    int o = outcome(q, a, b);
    return o < 0 ? (Rng){0, 1} : (Rng){o, o};
  }
  default: return t;
  }
}

static Rng widen(Rng old, Rng new, int ty) { // it has grown: go to a round limit at once
  Rng t = of_type(ty), r = join(old, new);
  if (new.lo < old.lo) r.lo = new.lo >= 0 ? 0 : new.lo >= -1 ? -1 : new.lo >= -HUZ_LENGTH_MAX ? -HUZ_LENGTH_MAX : t.lo;
  if (new.hi > old.hi) r.hi = new.hi <= HUZ_LENGTH_MAX ? HUZ_LENGTH_MAX : t.hi;
  return meet(r, t);
}

static void solve_part(R *x, u32 from, u32 to) { // a loop with everything in it: order[from .. to]

  enum { ROUNDS = 12 };

  bool moved = true;
  for (u32 round = 0; moved && round < ROUNDS; round++) {
    moved = false;
    for (u32 i = from; i < to; i++) {
      u32 v = x->order.p[i];
      Value *p = &x->val.p[v];
      bool exact = p->exact;
      Rng r = compute(x, v);
      moved |= exact && !p->exact;
      if (inside(r, p->r)) {
        if (p->how != PHI) p->r = r;
        continue;
      }
      moved = true;
      p->r = p->how == PHI && round ? widen(p->r, r, p->ty) : join(p->r, r);
    }
  }
  for (u32 i = from; moved && i < to; i++) { // it does not settle: from the other end, then
    Value *p = &x->val.p[x->order.p[i]];
    p->r = of_type(p->ty);
    p->exact = p->how == PHI || x->f->code[p->at].op <= IR_MUL;
  }
  for (u32 round = 0; round < (moved ? 3 : 2); round++)
    for (u32 i = from; i < to; i++) {
      u32 v = x->order.p[i];
      Rng r = compute(x, v);
      x->val.p[v].r = meet(r, x->val.p[v].r);
    }
}

static void solve(R *x) {
  for (u32 i = 0; i < x->rpo.n; i++) {
    const Block *b = &x->block.p[x->rpo.p[i]];
    u32 last = b->last, end;
    if (b->nback) { // the loop, and those that start in it and end behind it
      for (u32 k = i + 1; k <= last; k++)
        if (x->block.p[x->rpo.p[k]].last > last) last = x->block.p[x->rpo.p[k]].last;
      end = last + 1 < x->rpo.n ? x->block.p[x->rpo.p[last + 1]].order : x->order.n;
      solve_part(x, b->order, end);
      i = last;
      continue;
    }
    end = i + 1 < x->rpo.n ? x->block.p[x->rpo.p[i + 1]].order : x->order.n;
    for (u32 k = b->order; k < end; k++) {
      u32 v = x->order.p[k];
      Rng r = compute(x, v);
      x->val.p[v].r = r;
    }
  }
}

// ---------------------------------------------------------------- use
enum { STEPS = 120, DEEP = 10 };

static bool prove(R *x, u32 v, u32 w, i128 c, u32 place) {
  x->steps = STEPS;
  return below(x, v, w, c, place, DEEP);
}

static void apply(R *x, Ins *code) {
  for (u32 k = 0; k < x->f->ncode; k++) {
    Ins *q = &code[k];
    const u32 place = x->at.p[k];
    if (!place) continue;
    const bool uns = q->ty == T_U64;
    const u32 oa = x->oa.p[k], ob = x->ob.p[k];
    switch (q->op) {
    case IR_ADD:
    case IR_SUB:
    case IR_MUL:
    case IR_NEG: {
      if (q->fl & F_SAFE) break;
      Rng a = as(at(x, oa, place, 2), uns), b = q->op == IR_NEG ? a : second(x, q, k, place, uns);
      if (none(a) || none(b)) break;
      if (inside(exactly(q->op, a, b), of_type(q->ty)))
        q->fl |= F_SAFE;
      else if (q->op == IR_SUB && !ty_is_signed(q->ty) && !(q->fl & F_IMM) && a.hi <= S_MAX && b.hi <= S_MAX &&
               prove(x, ob, oa, 0, place))
        q->fl |= F_SAFE;
      break;
    }
    case IR_DIV:
    case IR_REM: {
      Rng a = as(at(x, oa, place, 2), uns), d = second(x, q, k, place, uns);
      if (none(a) || none(d)) break;
      if ((d.lo > 0 || d.hi < 0) && !(d.lo <= -1 && d.hi >= -1 && a.lo == of_type(q->ty).lo)) q->fl |= F_SAFE;
      if (q->ty == T_I64 && a.lo >= 0 && d.lo >= 1) q->ty = T_U64;
      break;
    }
    case IR_SHL:
    case IR_SHR: {
      if (q->fl & F_SAFE) break;
      Rng n = second(x, q, k, place, false);
      if (!none(n) && n.lo >= 0 && n.hi < 8 * ty_size(q->ty)) q->fl |= F_SAFE;
      break;
    }
    case IR_CAST: {
      if (q->fl & (F_SAFE | F_WRAP) || ty_is_float(q->ty) || ty_is_float(q->x)) break;
      Rng a = as(at(x, oa, place, 2), q->x == T_U64);
      if (!none(a) && inside(a, of_type(q->ty))) q->fl |= F_SAFE;
      break;
    }
    case IR_BOUND: {
      Rng a = as(at(x, oa, place, 2), false);
      if (none(a) || a.lo < 0) break;
      if (q->fl & F_IMM ? a.hi < (i32)q->b : prove(x, oa, ob, -1, place))
        q->op = IR_NOP, q->x = 2; // choose.h may want to know what was checked
      break;
    }
    case IR_TRAPIF: {
      const Value *p = &x->val.p[x->val.p[oa].base];
      Rng a = rd(x, oa, place, false);
      bool never = !none(a) && a.hi == 0;
      if (!never && p->how == MADE && x->f->code[p->at].op == IR_CMP &&
          !(x->f->code[p->at].fl & F_IMM)) { // a > b, but a is never above b
        const Ins *g = &x->f->code[p->at];
        u32 l = x->oa.p[p->at], m = x->ob.p[p->at];
        if (g->x == CC_LT || g->x == CC_LE) {
          u32 z = l;
          l = m;
          m = z;
        }
        if (g->x >= CC_LT &&
            (g->ty != T_U64 || (as(at(x, l, place, 2), false).lo >= 0 && as(at(x, m, place, 2), false).lo >= 0)))
          never = prove(x, l, m, g->x == CC_LE || g->x == CC_GE ? -1 : 0, place);
      }
      if (never) *q = (Ins){.op = IR_NOP, .line = q->line};
      break;
    }
    default: break;
    }
  }
}

#include "choose.h"

#ifdef HUZ_IR_CHECK
// With HUZ_RANGES=check in a checking build: everything claimed here is tested while the program runs, which
// stops with "unreachable" if a claim is wrong. No check is left out then.
typedef struct {
  VEC(Ins) code;
  VEC(u8) vty;
} Tested;

static u32 more_regs(Tested *t, int ty) {
  vec_push(&t->vty, (u8)ty);
  return t->vty.n - 1;
}

static void claim(const R *x, Tested *t, u32 reg, u32 v, u32 line) { // the register holds the value v now
  const Value *p = &x->val.p[v];
  Rng type = of_type(p->ty), c = at(x, v, p->place, 2);
  int ty = p->uns ? T_U64 : T_I64;
  if (p->ty >= T_BOOL || none(c)) return;
  for (int upper = 0; upper < 2; upper++) {
    if (upper ? c.hi >= type.hi : c.lo <= type.lo) continue;
    u64 n = (u64)(upper ? c.hi : c.lo);
    u32 limit = more_regs(t, ty), wrong = more_regs(t, T_BOOL);
    vec_push(&t->code,
             ((Ins){.op = IR_ICONST, .ty = (u8)ty, .dst = limit, .b = (u32)n, .c = (u32)(n >> 32), .line = line}));
    vec_push(
        &t->code,
        ((Ins){
            .op = IR_CMP, .ty = (u8)ty, .x = upper ? CC_GT : CC_LT, .dst = wrong, .a = reg, .b = limit, .line = line}));
    vec_push(&t->code, ((Ins){.op = IR_TRAPIF, .a = wrong, .c = TRAP_UNREACHABLE, .line = line}));
  }
}

static void test_claims(R *x, IrFunc *f) {
  Tested t = {0};
  const u32 n = f->ncode;
  Ins *old = malloc(n * sizeof *old);
  u32 *made = calloc(n, sizeof *made); // by instruction

  struct {
    u32 from, to;
  } *phis = calloc(n + 1, sizeof *phis); // order[from .. to]: to be tested in front of an instruction

  memcpy(old, f->code, n * sizeof *old);
  apply(x, f->code);
  for (u32 i = 0; i < f->nvreg; i++) vec_push(&t.vty, f->vty[i]);
  for (u32 i = 0; i < x->order.n; i++) {
    const u32 v = x->order.p[i];
    if (x->val.p[v].how == MADE) made[x->val.p[v].at] = v;
  }
  for (u32 i = 0; i < x->rpo.n; i++) { // the phis of a block, behind its labels
    const Block *b = &x->block.p[x->rpo.p[i]];
    u32 end = i + 1 < x->rpo.n ? x->block.p[x->rpo.p[i + 1]].order : x->order.n, k = b->from;
    while (k < b->to && old[k].op == IR_LABEL) k++;
    phis[k].from = phis[k].to = b->order;
    while (phis[k].to < end && x->val.p[x->order.p[phis[k].to]].how == PHI) phis[k].to++;
  }
  for (u32 i = 0; i < x->gets.n; i += 2) made[x->gets.p[i]] = x->gets.p[i + 1]; // what a load gives
  for (u32 i = 0; x->know && i < f->nparams; i++) claim(x, &t, f->params[i], x->param.p[i], 0);
  for (u32 k = 0; k < n; k++) {
    Ins q = old[k];
    for (u32 i = phis[k].from; i < phis[k].to; i++) {
      u32 v = x->order.p[i];
      claim(x, &t, x->back.p[x->phi.p[x->val.p[v].at].var], v, q.line);
    }
    if (f->code[k].op == IR_NOP && q.op == IR_BOUND) {
      u32 wrong = more_regs(&t, T_BOOL);
      vec_push(
          &t.code,
          ((Ins){.op = IR_CMP, .ty = T_U64, .x = CC_GE, .fl = q.fl, .dst = wrong, .a = q.a, .b = q.b, .line = q.line}));
      q = (Ins){.op = IR_TRAPIF, .a = wrong, .c = TRAP_UNREACHABLE, .line = q.line};
    } else if (f->code[k].op == IR_NOP && q.op == IR_TRAPIF)
      q.c = TRAP_UNREACHABLE;
    vec_push(&t.code, q);
    if (made[k]) claim(x, &t, q.dst, made[k], q.line);
  }
  f->code = t.code.p, f->ncode = t.code.n, f->vty = t.vty.p, f->nvreg = t.vty.n; // never freed
  free(old), free(made), free(phis);
}
#endif

static _Thread_local R mine; // its memory is used again for the next function

void find_safe(IrFunc *f, bool llvm) {
  R *x = &mine;
  if (!worth_it(f)) return;
  x->f = f;
  x->ngoal = 0;
  if (!read_code(x)) return;
  twins(x);
  number_places(x);
  solve(x);
#ifdef HUZ_IR_CHECK
  const char *how = getenv("HUZ_RANGES");
  if (how && !strcmp(how, "check")) {
    test_claims(x, f);
    return;
  }
#endif
  apply(x, f->code);
  if (ON(choose)) choose(x, f, llvm);
}

// ---------------------------------------------------------------- the whole program
// Optimised builds see all functions before the first is compiled. So it is known what goes into a function: only
// what its callers pass. `sift_down(xs!, start, end)` cannot know by itself that start is never negative, and would
// test every index for it. The same holds for what a function returns.
//
// All parameters and results start without any value. The entry is read, what it passes goes to the functions that it
// calls, those are read, and so on. A function is read again when one of its parameters or a result of a function
// that it calls has grown, until nothing grows any more. Then, and only then, what is known is true.
typedef struct {
  Known *know;
  IrFunc **fs;
  u32 *caller; // by function from know[].first on: who calls it
  VEC(u32) work;
  Held *held;  // by pointer: the registers of all functions one after the other, behind each its results
  u32 *node;   // by function: its first
  u32 *reader; // by list from held[].first on: who loads from it
  bool closer; // nothing grows now: what is found goes to `next`, see look_closer
} Whole;

static void again(Whole *w, u32 fi) {
  if (w->closer || w->know[fi].waits || !w->know[fi].reached) return;
  w->know[fi].waits = true;
  vec_push(&w->work, fi);
}

static bool grow(Rng *all, u8 *grown, Rng r, int ty) {
  if (ty_is_float(ty)) r = of_type(ty); // nobody asks
  if (inside(r, *all)) return false;
  *all = *grown < 3 ? join(*all, r) : widen(*all, r, ty);
  if (*grown < 255) ++*grown;
  return true;
}

static void goes_in(Whole *w, u32 fi, const Rng *r) { // r: NULL if it may be anything
  Known *q = &w->know[fi];
  const IrFunc *f = w->fs[fi];
  if (!f) return;
  if (w->closer) {
    for (u32 i = 0; i < f->nparams; i++) {
      int ty = f->vty[f->params[i]];
      q->next[i] = join(q->next[i], r && !ty_is_float(ty) ? r[i] : of_type(ty));
    }
    return;
  }
  bool more = !q->reached;
  q->reached = true;
  for (u32 i = 0; i < f->nparams; i++) {
    int ty = f->vty[f->params[i]];
    more |= grow(&q->in[i], &q->grown[i], r ? r[i] : of_type(ty), ty);
  }
  if (more) again(w, fi);
}

static void comes_out(Whole *w, u32 fi, const Rng *r) {
  Known *q = &w->know[fi];
  const IrFunc *f = w->fs[fi];
  bool more = false;
  for (u32 i = 0; i < f->nrets; i++)
    if (w->closer)
      q->next[f->nparams + i] =
          join(q->next[f->nparams + i], r && !ty_is_float(f->rets[i]) ? r[i] : of_type(f->rets[i]));
    else
      more |= grow(&q->out[i], &q->grown[f->nparams + i], r ? r[i] : of_type(f->rets[i]), f->rets[i]);
  if (more)
    for (u32 i = 0; i < q->ncaller; i++) again(w, w->caller[q->first + i]);
}

// ---------------------------------------------------------------- what lists hold
// `i = parent[i]` in a union-find: the index comes out of the list itself, so no test of it is ever seen. But every
// number that the program stores into that list is a valid index, and so is every number that it loads from it.
//
// Pointers that may be the same list form a group: across copies, choices, calls and returns. A group is spoiled
// when its memory is reached in any way but by stores and loads of whole elements of one type: through a pointer
// that was itself loaded or stored, an address inside the list, a runtime function that may write. For the others, `all`
// collects what every STX of the program stores. It starts with nothing and grows in the same rounds as parameters
// and results. A load gives what was stored.
//
// This rests on two rules of the language: a program reads no element that it has not written (all are below the
// length), and a list has one owner, so no pointer to it hides anywhere.
static Held *top(Held *h, u32 i) {
  u32 r = i;
  while (h[r].up != r) r = h[r].up;
  while (h[i].up != r) {
    u32 next = h[i].up;
    h[i].up = r;
    i = next;
  }
  return &h[r];
}

static void kind(Held *h, u32 i, int ty) { // elements of this type are stored or loaded
  Held *g = top(h, i);
  if (!g->ty) g->ty = (u8)ty;
  if (g->ty != ty || ty_is_float(ty) || ty == T_PTR) g->spoiled = true;
}

static void one_list(Held *h, u32 a, u32 b) {
  Held *g = top(h, a), *o = top(h, b);
  if (g == o) return;
  o->up = (u32)(g - h);
  g->spoiled |= o->spoiled;
  g->zeros |= o->zeros;
  if (o->ty) kind(h, a, o->ty);
}

static void spoil(Held *h, u32 i) { top(h, i)->spoiled = true; }

// Is the address that instruction k makes only a hint to the processor (see ahead.c)? Then the list is neither read
// nor changed through it. True if the next instruction asks for the memory there and no other instruction has the
// number of the register in it, as a register or as anything else.
static bool hint_only(const IrFunc *f, u32 k) {
  const Ins *q = &f->code[k];
  if (k + 1 >= f->ncode || f->code[k + 1].op != IR_PREFETCH || f->code[k + 1].a != q->dst) return false;
  for (u32 i = 0; i < f->ncode; i++) {
    const Ins *n = &f->code[i];
    if (i != k && i != k + 1 && (n->dst == q->dst || n->a == q->dst || n->b == q->dst || n->c == q->dst)) return false;
  }
  for (u32 i = 0; i < f->nextra; i++)
    if (f->extra[i] == q->dst) return false;
  return true;
}

// Which pointers of this function are the same list, and which lists are out of sight.
static void groups(Whole *w, u32 fi) {
  const IrFunc *f = w->fs[fi];
  Held *h = w->held;
  const u32 at = w->node[fi];
#define PTR(v) ((v) && (v) < f->nvreg && f->vty[v] == T_PTR)
  for (u32 k = 0; k < f->ncode; k++) {
    const Ins *q = &f->code[k];
    switch (q->op) {
    case IR_NOP:
    case IR_ICONST: // no list
    case IR_FCONST:
    case IR_LABEL:
    case IR_JMP:
    case IR_JCC:
    case IR_JNZ:
    case IR_JZ:
    case IR_SWITCH:
    case IR_LOOP:
    case IR_ENDLOOP:
    case IR_PREFETCH:
    case IR_BOUND:
    case IR_TRAPIF:
    case IR_TRAP:
    case IR_CMP:
    case IR_NEW: // a new list with nothing in it
    case IR_DEL:
    case IR_GROW: break; // the same elements at another place
    case IR_MOV:
      if (q->ty == T_PTR) one_list(h, at + q->dst, at + q->a);
      break;
    case IR_SEL:
      if (q->ty == T_PTR) one_list(h, at + q->dst, at + q->b), one_list(h, at + q->dst, at + q->c);
      break;
    case IR_LD: // an element at a fixed place, as in `queue := [0]`
    case IR_LDX:
      kind(h, at + q->a, q->ty);
      if (q->ty == T_PTR) spoil(h, at + q->dst);
      if (q->op == IR_LD && (i32)q->c % (i32)ty_size(q->ty)) spoil(h, at + q->a);
      break;
    case IR_ST:
    case IR_STX:
      kind(h, at + q->a, q->ty);
      if (q->ty == T_PTR) spoil(h, at + (q->op == IR_STX ? q->c : q->b));
      if (q->op == IR_ST && (i32)q->c % (i32)ty_size(q->ty)) spoil(h, at + q->a);
      break;
    case IR_DATA: spoil(h, at + q->dst); break; // what stands in the program file is not looked at
    case IR_FNADDR: {                           // called from somewhere out of sight
      const IrFunc *to = w->fs[q->a];
      for (u32 i = 0; to && i < to->nparams; i++)
        if (to->vty[to->params[i]] == T_PTR) spoil(h, w->node[q->a] + to->params[i]);
      for (u32 i = 0; to && i < to->nrets; i++) spoil(h, w->node[q->a] + to->nvreg + i);
      if (PTR(q->dst)) spoil(h, at + q->dst);
      break;
    }
    case IR_RET:
      for (u32 i = 0; i < q->c; i++) {
        u32 v = f->extra[q->b + i];
        if (PTR(v)) one_list(h, at + v, at + f->nvreg + i);
      }
      break;
    case IR_CALL:
    case IR_RT: {
      const u32 na = q->c & 0xffff, nr = q->c >> 16, *e = f->extra + q->b;
      const IrFunc *to = q->op == IR_CALL ? w->fs[q->a] : NULL;
      int how =
          0; // what becomes of the pointers. 0: lost; 1: nothing, they are only read or given back; 2: the list moves
      if (q->op == IR_RT) switch (q->a) {
        case RT_zalloc:
          if (nr && PTR(e[na])) top(h, at + e[na])->zeros = true;
          how = 1;
          break;
        case RT_alloc:
        case RT_items:
        case RT_free:
        case RT_sort_i64:
        case RT_sort_u64:
        case RT_sort_narrow: // the same numbers in another order
        case RT_out_str:
        case RT_str_eq:
        case RT_str_cmp:
        case RT_str_hash:
        case RT_str_find:
        case RT_parse_int:
        case RT_parse_uint:
        case RT_parse_f64:
        case RT_write_file:
        case RT_utf8:
        case RT_byte_mask:
        case RT_words:
        case RT_unpack:
        case RT_trap:
        case RT_check_fail: how = 1; break;
        case RT_grow:
        case RT_reserve: how = 2; break;
        default: break;
        }
      if (how == 2 && na && nr && PTR(e[0]) && PTR(e[na])) {
        one_list(h, at + e[0], at + e[na]);
        break;
      }
      for (u32 i = 0; i < na && how != 1; i++)
        if (PTR(e[i])) {
          if (to && i < to->nparams && to->vty[to->params[i]] == T_PTR)
            one_list(h, at + e[i], w->node[q->a] + to->params[i]);
          else
            spoil(h, at + e[i]);
        }
      for (u32 i = 0; i < nr && how != 1; i++)
        if (PTR(e[na + i])) {
          if (to && i < to->nrets && to->rets[i] == T_PTR)
            one_list(h, at + e[na + i], w->node[q->a] + to->nvreg + i);
          else
            spoil(h, at + e[na + i]);
        }
      break;
    }
    case IR_LEA:
      if (hint_only(f, k)) break;
      // fallthrough
    default: // LEA, BITS, CAST and arithmetic: a pointer that gets there is lost sight of
      if (PTR(q->dst)) spoil(h, at + q->dst);
      if (PTR(q->a)) spoil(h, at + q->a);
      if (!(q->fl & F_IMM) && PTR(q->b)) spoil(h, at + q->b);
    }
  }
#undef PTR
}

static void readers_again(Whole *w, const Held *g) {
  for (u32 i = 0; i < g->nreader; i++) again(w, w->reader[g->first + i]);
}

// The lists of the whole program, before anything is known of what is stored.
static void find_lists(Whole *w, u32 n) {
  u32 all = 0, loads = 0;
  w->node = malloc((n + 1ull) * sizeof *w->node);
  for (u32 i = 0; i < n; i++) w->node[i] = all, all += w->fs[i] ? w->fs[i]->nvreg + w->fs[i]->nrets : 0;
  Held *h = w->held = calloc(all + 1ull, sizeof *h);
  for (u32 i = 0; i < all; i++) h[i].up = i, h[i].all = NOTHING;
  for (u32 i = 0; i < n; i++)
    if (w->fs[i]) groups(w, i);
  for (u32 i = 0; i < all; i++) top(h, i); // from now on every pointer is one step away from its group
  for (int fill = 0; fill < 2; fill++) {
    for (u32 i = 0; i < n; i++)
      for (u32 k = 0; w->fs[i] && k < w->fs[i]->ncode; k++) {
        const Ins *q = &w->fs[i]->code[k];
        Held *g = q->op == IR_LDX || q->op == IR_LD ? top(h, w->node[i] + q->a) : NULL;
        if (!g || g->spoiled || g->seen == i + 1) continue;
        g->seen = i + 1;
        if (fill)
          w->reader[g->first + g->nreader] = i;
        else
          loads++;
        g->nreader++;
      }
    if (fill) break;
    w->reader = malloc((loads + 1ull) * sizeof *w->reader);
    for (u32 i = 0, at = 0; i < all; i++) {
      Held *g = &h[i];
      if (g->up == i && g->zeros) g->all = ZERO;
      g->first = at, at += g->nreader, g->nreader = 0, g->seen = 0;
    }
  }
}

// What this function stores, after read_flow has found the ranges of its values.
static void read_stores(Whole *w, u32 fi, R *x) {
  const IrFunc *f = w->fs[fi];
  for (u32 i = 0; i < x->puts.n; i += 2) {
    const u32 k = x->puts.p[i];
    const Ins *q = &f->code[k];
    Held *g = top(w->held, w->node[fi] + q->a);
    if (g->spoiled) continue;
    Rng r = rd(x, x->oc.p[k], x->puts.p[i + 1], q->ty == T_U64);
    if (none(r)) continue; // nothing gets here, as far as is known now
    if (!inside(r, of_type(q->ty))) r = of_type(q->ty);
    if (w->closer)
      g->next = join(g->next, r);
    else if (grow(&g->all, &g->grown, r, q->ty))
      readers_again(w, g);
  }
}

static void read_flow(Whole *w, u32 fi) {
  R *x = &mine;
  const IrFunc *f = x->f = w->fs[fi];
  x->ngoal = 0;
  if (!read_code(x)) { // not understood: anything may go anywhere
    for (u32 k = 0; k < f->ncode; k++) {
      if (f->code[k].op == IR_CALL) goes_in(w, f->code[k].a, NULL);
      if ((f->code[k].op == IR_STX || f->code[k].op == IR_ST) && w->held) {
        Held *g = top(w->held, w->node[fi] + f->code[k].a);
        if (!g->spoiled) g->spoiled = true, readers_again(w, g);
      }
    }
    comes_out(w, fi, NULL);
    return;
  }
  twins(x);
  number_places(x);
  solve(x);
  if (w->held) read_stores(w, fi, x);
  static _Thread_local VEC(Rng) r;
  for (u32 i = 0; i < x->flow.n;) {
    const Ins *q = &f->code[x->flow.p[i++]];
    const u32 place = x->flow.p[i++];
    const bool call = q->op == IR_CALL;
    const u32 n = call ? q->c & 0xffff : q->c;
    const IrFunc *to = call ? w->fs[q->a] : f;
    bool never = false;
    ROOM(r, n + 1);
    for (u32 j = 0; j < n; j++) {
      int ty = !to ? T_I64 : call ? to->vty[to->params[j]] : to->rets[j];
      r.p[j] = rd(x, x->flow.p[i + j], place, ty == T_U64 || ty == T_PTR);
      never |= none(r.p[j]); // nothing gets here, as far as is known now
    }
    i += n;
    if (never) continue;
    if (call)
      goes_in(w, q->a, r.p);
    else
      comes_out(w, fi, r.p);
  }
}

// ---------------------------------------------------------------- a closer look
// While the program is read, a range that keeps growing is soon set to a round limit, or the reading would go on for
// as many rounds as a loop has. That limit is often too generous: `at = stack.pop()` may hold any number then, even
// though every number pushed has passed a test. So, when nothing grows any more, everything is read once more, and
// what goes into the functions and lists now is collected apart. That cannot be more than before, since the program
// has been read to the end with what was known before. If it is less, it is only a guess: it holds if reading the
// program with the guess yields nothing outside of it. Then it has been shown in the same way as the first result,
// and the next guess is made from it. At most ROUNDS times.
static void start(Whole *w, u32 n, u32 entry) { // what nobody in the program passes
  goes_in(w, entry, NULL);
  for (u32 i = 0; i < n; i++)
    for (u32 j = 0; w->fs[i] && j < w->fs[i]->ncode; j++)
      if (w->fs[i]->code[j].op == IR_FNADDR) goes_in(w, w->fs[i]->code[j].a, NULL);
}

// How `next` compares to what is known: -1 something lies outside, 0 the same, 1 inside and less somewhere.
static int collect(Whole *w, u32 n, u32 entry, u32 nheld) {
  for (u32 i = 0; i < n; i++)
    for (u32 j = 0; w->fs[i] && j < w->fs[i]->nparams + w->fs[i]->nrets; j++) w->know[i].next[j] = NOTHING;
  for (u32 i = 0; i < nheld; i++) w->held[i].next = w->held[i].zeros ? ZERO : NOTHING;
  w->closer = true;
  start(w, n, entry);
  for (u32 i = 0; i < n; i++)
    if (w->fs[i] && w->know[i].reached) read_flow(w, i);
  w->closer = false;
  int less = 0;
#define COMPARE(now, next)                          \
  do {                                              \
    if (none(next)) next = now; /* never without */ \
    if (!inside(next, now)) return -1;              \
    less |= next.lo != now.lo || next.hi != now.hi; \
  } while (0)
  for (u32 i = 0; i < n; i++)
    for (u32 j = 0; w->fs[i] && w->know[i].reached && j < w->fs[i]->nparams + w->fs[i]->nrets; j++)
      COMPARE(w->know[i].in[j], w->know[i].next[j]);
  for (u32 i = 0; i < nheld; i++)
    if (w->held[i].up == i && !w->held[i].spoiled) COMPARE(w->held[i].all, w->held[i].next);
#undef COMPARE
  return less;
}

static void swap_known(Whole *w, u32 n, u32 nheld, Rng *kept, bool save) { // all of it to `kept` or back
  for (u32 i = 0; i < n; i++)
    for (u32 j = 0; w->fs[i] && j < w->fs[i]->nparams + w->fs[i]->nrets; j++, kept++)
      if (save)
        *kept = w->know[i].in[j];
      else
        w->know[i].in[j] = *kept;
  for (u32 i = 0; i < nheld; i++, kept++)
    if (save)
      *kept = w->held[i].all;
    else
      w->held[i].all = *kept;
}

static void look_closer(Whole *w, u32 n, u32 entry, u32 nheld) {
  enum { ROUNDS = 4 };

  u64 all = nheld;
  for (u32 i = 0; i < n; i++) all += w->fs[i] ? w->fs[i]->nparams + w->fs[i]->nrets : 0;
  Rng *shown = NULL; // the last that was shown to hold
  for (int round = 0; round < ROUNDS; round++) {
    const int less = collect(w, n, entry, nheld);
    if (less < 0) break; // this guess does not hold
    if (!less && !shown) return;
    if (!shown) shown = malloc((all + 1) * sizeof *shown);
    swap_known(w, n, nheld, shown, true);
    if (!less) break;
    for (u32 i = 0; i < n; i++) // the next guess
      for (u32 j = 0; w->fs[i] && w->know[i].reached && j < w->fs[i]->nparams + w->fs[i]->nrets; j++)
        w->know[i].in[j] = w->know[i].next[j];
    for (u32 i = 0; i < nheld; i++)
      if (w->held[i].up == i && !w->held[i].spoiled) w->held[i].all = w->held[i].next;
  }
  if (shown) swap_known(w, n, nheld, shown, false);
  free(shown);
}

void find_safe_all(IrFunc **fs, u32 n, u32 entry) {
  Whole w = {.fs = fs, .know = calloc(n, sizeof *w.know)};
  if (ON(callers)) {
    u32 ncall = 0;
    for (u32 i = 0; i < n; i++) {
      const IrFunc *f = fs[i];
      if (!f) continue;
      Known *q = &w.know[i];
      const u32 k = f->nparams + f->nrets;
      q->in = malloc(2 * (k + 1ull) * sizeof *q->in), q->out = q->in + f->nparams, q->grown = calloc(k + 1, 1);
      q->next = q->in + k + 1;
      for (u32 j = 0; j < k; j++) q->in[j] = NOTHING;
      for (u32 j = 0; j < f->ncode; j++)
        if (f->code[j].op == IR_CALL) w.know[f->code[j].a].ncaller++, ncall++;
    }
    w.caller = malloc((ncall + 1ull) * sizeof *w.caller);
    for (u32 i = 0, at = 0; i < n; i++) w.know[i].first = at, at += w.know[i].ncaller, w.know[i].ncaller = 0;
    for (u32 i = 0; i < n; i++)
      for (u32 j = 0; fs[i] && j < fs[i]->ncode; j++)
        if (fs[i]->code[j].op == IR_CALL) {
          Known *q = &w.know[fs[i]->code[j].a];
          w.caller[q->first + q->ncaller++] = i;
        }
    mine.know = w.know;
    u32 nheld = 0;
    if (ON(holds)) {
      find_lists(&w, n);
      mine.held = w.held, mine.nodes = w.node;
      for (u32 i = 0; i < n; i++) nheld += fs[i] ? fs[i]->nvreg + fs[i]->nrets : 0;
    }
    start(&w, n, entry);
    do {
      while (w.work.n) {
        u32 fi = w.work.p[--w.work.n];
        w.know[fi].waits = false;
        read_flow(&w, fi);
      }
      // A list that is read, but into which nothing is ever stored: then its memory came from somewhere out of sight.
      for (u32 i = 0; i < nheld; i++) {
        Held *g = &w.held[i];
        if (g->up == i && g->nreader && !g->spoiled && none(g->all)) g->spoiled = true, readers_again(&w, g);
      }
    } while (w.work.n);
    if (ON(closer)) look_closer(&w, n, entry, nheld);
    for (u32 i = 0; i < n; i++)
      if (fs[i] && !w.know[i].reached) goes_in(&w, i, NULL), comes_out(&w, i, NULL); // never called
  }
  for (u32 i = 0; i < n; i++) {
    IrFunc *f = fs[i];
    if (!f) continue;
    const Ins *code = f->code;
    const u8 *vty = f->vty;
    find_safe(f, true);
    if (f->code != code)
      f->code = memcpy(malloc((f->ncode + 1ull) * sizeof *f->code), f->code, f->ncode * sizeof *f->code);
    if (f->vty != vty) f->vty = memcpy(malloc(f->nvreg + 8ull), f->vty, f->nvreg);
#ifdef HUZ_IR_CHECK
    ir_check(f);
#endif
  }
  mine.know = NULL, mine.held = NULL, mine.nodes = NULL;
  for (u32 i = 0; i < n; i++) free(w.know[i].in), free(w.know[i].grown);
  free(w.know), free(w.caller), free(w.work.p), free(w.held), free(w.node), free(w.reader);
}
