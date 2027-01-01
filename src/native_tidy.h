// native_tidy.h - part of native_regs.h: shortens the IR of one function before registers are assigned.
//
//   * a value that was computed before is used again, loads included while nothing was stored
//   * a value that never changes inside a loop is computed in front of it
//   * a check that has passed is not made again
//   * a jump to a return becomes that return
//   * code that nothing reads or reaches disappears
//
// One pass to look around, one to rewrite a private copy, one backwards to drop what is unused.
// Every value gets a number; two vregs with the same number hold the same bits. Control flow is
// handled by position alone: a label forgets what was learnt since the first jump to it, a loop
// gives new numbers to everything assigned inside. That is enough because of the rules in ir.h.

typedef struct {   // a vreg
  u32 num;         // number of the value it holds at this point, 0 = none yet
  u32 rep;         // use this vreg instead, 0 = itself
  u32 from;        // it was last copied from this vreg, and still equals it if the numbers match
  u32 def;         // position of its first assignment, 0 = parameter
  u32 mark;        // loop that assigns it again, or that it was moved out of
  u32 nuse;        // uses in the original code
  u32 nnew;        // uses in the new code
  bool seen, many; // assigned at all, assigned more than once
} TV;

typedef struct {
  u32 pos;             // instruction after it, 0 = not seen yet
  u32 first;           // position of the first jump forward to it, 0 = none
  u32 redef, redef_at; // repeated assignments before that jump, and before the label
  u32 loop;            // innermost loop around it
  bool back, reached;  // target of a jump backwards; jumped to from code that is alive
} TLab;

typedef struct { // positions, repeated assignments and writes inside; top = where its new code starts
  u32 start, end, redef, redef_end, write, write_end, top;
  bool inner, entered; // has no loop inside; alive
} TLoop;

typedef struct {
  u32 key, a, b, c, num, holder, pos, next;
} Known;

typedef struct {
  u32 from, to;
} Gap; // positions of a jump and of its label

#define TIDY_BITS 9

typedef struct {
  Ins *src, *o; // the private copy, the new code
  u32 n, no, nex;
  u32 *ex; // private copy of IrFunc.extra
  const u8 *vty;
  TV *v;
  TLab *lab;
  TLoop *loops;
  u32 *stk;     // loops around this point
  u32 *redef;   // every assignment to a vreg that had one before, in order
  u32 *skip;    // skip[i] <= i: redef[skip[i] .. i] have new numbers already
  Known *known; // 0 is not used
  u32 head[1 << TIDY_BITS];
  Gap *gap; // stretches of code that some path to this point has jumped over, in order
  u32 nknown, nv, nloop, ncall, depth, ngap;
  u32 mem, mem_any, mem_class[256]; // number of the memory contents: seen by all, by class 0, by one class
  bool live;
  u32 srccap, ocap, excap, vcap, labcap, loopcap, stkcap, redefcap, skipcap, knowncap, gapcap;
} Tidy;

static inline bool noreturn(const Ins *in) {
  return in->op == IR_RT && (in->a == RT_trap || in->a == RT_check_fail || in->a == RT_exit);
}

static inline bool writes(const Ins *in) { // may it change memory that LD can see?
  if (in->op == IR_ST || in->op == IR_STX || (in->op == IR_CALL && !(in->x & CALL_QUIET))) return true;
  if (in->op != IR_RT) return false;
  switch (in->a) {
  case RT_alloc:
  case RT_zalloc:
  case RT_dup:
  case RT_items:
  case RT_free:
  case RT_out_str:
  case RT_out_int:
  case RT_out_uint:
  case RT_out_f64:
  case RT_out_fix:
  case RT_out_byte:
  case RT_out_bool:
  case RT_str_eq:
  case RT_str_cmp:
  case RT_str_hash:
  case RT_words:
  case RT_str_find:
  case RT_byte_mask:
  case RT_utf8:
  case RT_hex:
  case RT_unhex:
  case RT_unpack:
  case RT_parse_int:
  case RT_parse_uint:
  case RT_parse_f64:
  case RT_arg_count:
  case RT_clock_ns: return false;
  default: return true;
  }
}

// On x86-64 a division by zero stops the program, and so does the smallest number divided by -1, even if nobody reads
// the result. On arm64 both just give a number.
#ifdef __x86_64__
enum { DIVISION_STOPS = 1 };
#else
enum { DIVISION_STOPS = 0 };
#endif

// Can it be left out when nobody reads the result, and be computed early? (P in OPK, or proven safe.)
static inline bool pure(const Ins *in) {
  if (OPK[in->op] & P) return true;
  switch (in->op) {
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_DIV:
  case IR_REM:
  case IR_NEG:
  case IR_SHL:
  case IR_SHR: return in->fl & F_SAFE;
  case IR_CAST: return (in->fl & (F_SAFE | F_WRAP)) || ty_is_float(in->ty);
  default: return false;
  }
}

// ---------------------------------------------------------------- looking around
// False if the control flow is not what the front end makes; the code is then used as it is.
static bool survey(Tidy *t, const IrFunc *f) {
  u32 n = f->ncode, nredef = 0, nwrite = 0, depth = 0, cur = 0;
  ENSURE(t->src, t->srccap, n);
  ENSURE(t->v, t->vcap, f->nvreg);
  ENSURE(t->lab, t->labcap, f->nlabels);
  ENSURE(t->ex, t->excap, f->nextra + 1);
  memcpy(t->src, f->code, n * sizeof(Ins));
  if (f->nextra) memcpy(t->ex, f->extra, f->nextra * sizeof(u32));
  memset(t->v, 0, f->nvreg * sizeof *t->v);
  memset(t->lab, 0, f->nlabels * sizeof *t->lab);
  t->n = n;
  t->nex = f->nextra;
  t->nloop = t->ncall = 0;
  t->vty = f->vty;
  TV *vs = t->v;
  for (u32 k = 0; k < f->nparams; k++) vs[f->params[k]].seen = true;

#define TDEF(vr)                                                                                                 \
  do {                                                                                                           \
    TV *q_ = &vs[vr];                                                                                            \
    if (q_->seen) {                                                                                              \
      q_->many = true;                                                                                           \
      if (UNLIKELY(nredef >= t->redefcap)) t->redef = grow_tab(t->redef, &t->redefcap, nredef + 1, sizeof(u32)); \
      t->redef[nredef++] = (vr);                                                                                 \
    } else {                                                                                                     \
      q_->seen = true;                                                                                           \
      q_->def = i + 1;                                                                                           \
    }                                                                                                            \
  } while (0)
#define TJUMP(lb)                                \
  do {                                           \
    TLab *l_ = &t->lab[lb];                      \
    if (l_->pos) {                               \
      if (l_->loop != cur || !cur) return false; \
      l_->back = true;                           \
    } else if (!l_->first) {                     \
      l_->first = i + 1;                         \
      l_->redef = nredef;                        \
    }                                            \
  } while (0)

  for (u32 i = 0; i < n; i++) {
    Ins *in = &t->src[i];
    u32 k = OPK[in->op];
    if (k & A) vs[in->a].nuse++;
    if ((k & B) && !(in->fl & F_IMM)) vs[in->b].nuse++;
    if (k & C) vs[in->c].nuse++;
    if (k & X) {
      switch (in->op) {
      case IR_ADDF:
      case IR_SUBF:
      case IR_MULF: TDEF(in->c); break;
      case IR_GROW:
        TDEF(in->a);
        TDEF(in->b);
        break;
      case IR_CALL:
      case IR_RT: {
        const u32 *ex = f->extra + in->b;
        u32 na = in->c & 0xffff, nr = in->c >> 16;
        for (u32 j = 0; j < na; j++) vs[ex[j]].nuse++;
        for (u32 j = 0; j < nr; j++) TDEF(ex[na + j]);
        nwrite += writes(in);
        t->ncall += !noreturn(in);
        break;
      }
      case IR_LABEL: {
        TLab *l = &t->lab[in->a];
        l->pos = i + 1;
        l->redef_at = nredef;
        l->loop = cur;
        if (cur && l->first && l->first <= t->loops[cur - 1].start) return false; // a jump into a loop
        break;
      }
      case IR_JMP: TJUMP(in->a); break;
      case IR_JCC:
      case IR_JNZ:
      case IR_JZ: TJUMP(in->c); break;
      case IR_SWITCH:
        for (u32 j = 0; j < in->c; j++) TJUMP(f->extra[in->b + j]);
        break;
      case IR_RET:
        for (u32 j = 0; j < in->c; j++) vs[f->extra[in->b + j]].nuse++;
        break;
      case IR_LOOP:
        ENSURE(t->loops, t->loopcap, t->nloop + 1);
        ENSURE(t->stk, t->stkcap, depth + 1);
        if (cur) t->loops[cur - 1].inner = false;
        t->loops[t->nloop] = (TLoop){.start = i + 1, .redef = nredef, .write = nwrite, .inner = true};
        t->stk[depth++] = cur;
        in->dst = cur = ++t->nloop;
        break;
      case IR_ENDLOOP:
        if (!cur) return false;
        t->loops[cur - 1].end = i + 1;
        t->loops[cur - 1].redef_end = nredef;
        t->loops[cur - 1].write_end = nwrite;
        in->dst = cur;
        cur = t->stk[--depth];
        break;
      }
    } else if (in->op == IR_ST || in->op == IR_STX) {
      nwrite++;
    }
    if (k & D) TDEF(in->dst);
  }
  if (depth) return false;
  ENSURE(t->skip, t->skipcap, nredef + 1);
  for (u32 i = 0; i < nredef; i++) t->skip[i] = i + 1;
  return true;
}

// ---------------------------------------------------------------- rewriting
static inline u32 now(const Tidy *t, u32 v) { // the vreg to read instead of v
  const TV *q = &t->v[v];
  if (UNLIKELY(q->rep)) q = &t->v[v = q->rep];
  return UNLIKELY(q->from) && t->v[q->from].num == q->num ? q->from : v;
}

static void put(Tidy *t, const Ins *x) {
  ENSURE(t->o, t->ocap, t->no + 1);
  t->o[t->no++] = *x;
  u32 k = OPK[x->op];
  if (k & A) t->v[x->a].nnew++;
  if ((k & B) && !(x->fl & F_IMM)) t->v[x->b].nnew++;
  if (k & C) t->v[x->c].nnew++;
}

static void put_list(Tidy *t, u32 at, u32 n) { // operands of a call or return, in the private list
  for (u32 j = at; j < at + n; j++) t->v[t->ex[j] = now(t, t->ex[j])].nnew++;
}

static void put_return(Tidy *t, Ins r) { // one more copy of a return; it may read other vregs than the first
  ENSURE(t->ex, t->excap, t->nex + r.c);
  memcpy(t->ex + t->nex, t->ex + r.b, r.c * sizeof(u32));
  r.b = t->nex;
  t->nex += r.c;
  put_list(t, r.b, r.c);
  put(t, &r);
}

#define K_SAFE (1u << 31) // in Known.key: the check was proven unnecessary, not made

static inline u32 hashed(u32 key, u32 a, u32 b, u32 c) {
  u64 h = ((u64)((key & ~K_SAFE) * 0x9e3779b1u) ^ a) * 0xff51afd7ed558ccdull;
  h = (h ^ ((u64)c << 32 | b) ^ h >> 29) * 0xc4ceb9fe1a85ec53ull;
  return (u32)(h >> (64 - TIDY_BITS));
}

static void learn(Tidy *t, u32 key, u32 a, u32 b, u32 c, u32 num, u32 holder, u32 pos) {
  u32 h = hashed(key, a, b, c), e = ++t->nknown;
  ENSURE(t->known, t->knowncap, e + 1);
  t->known[e] = (Known){key, a, b, c, num, holder, pos, t->head[h]};
  t->head[h] = e;
}

static void forget(Tidy *t, u32 from) { // everything learnt at position `from` or later
  while (t->nknown && t->known[t->nknown].pos >= from) {
    const Known *e = &t->known[t->nknown--];
    t->head[hashed(e->key, e->a, e->b, e->c)] = e->next;
  }
}

static u32 recall(const Tidy *t, u32 key, u32 a, u32 b, u32 c) {
  u32 steps = 0;
  for (u32 e = t->head[hashed(key, a, b, c)]; e && steps < 12; e = t->known[e].next, steps++) {
    const Known *q = &t->known[e];
    if (q->a == a && q->b == b && q->c == c && (q->key & ~K_SAFE) == (key & ~K_SAFE) && !(q->key & ~key & K_SAFE))
      return e;
  }
  return 0;
}

// New numbers for the vregs in redef[lo, hi): their value now depends on the path taken
static void renumber(Tidy *t, u32 lo, u32 hi) {
  u32 i = hi;
  while (i > lo) {
    if (t->skip[i - 1] < i) {
      i = t->skip[i - 1];
      continue;
    }
    t->v[t->redef[--i]].num = ++t->nv;
  }
  if (hi > lo) t->skip[hi - 1] = i;
}

static void jumped_over(Tidy *t, u32 from, u32 to) {
  for (; t->ngap && t->gap[t->ngap - 1].to > from; t->ngap--) // join those that overlap
    if (t->gap[t->ngap - 1].from < from) from = t->gap[t->ngap - 1].from;
  ENSURE(t->gap, t->gapcap, t->ngap + 1);
  t->gap[t->ngap++] = (Gap){from, to};
}

static bool passed(const Tidy *t, u32 pos) { // does every path to this point come through that position?
  u32 lo = 0, hi = t->ngap;
  while (lo < hi) { // the last gap that starts before it
    u32 mid = (lo + hi) / 2;
    if (t->gap[mid].from < pos)
      lo = mid + 1;
    else
      hi = mid;
  }
  return !lo || pos > t->gap[lo - 1].to;
}

static inline void memory_changed(Tidy *t) { t->mem = t->mem_any = ++t->nv; }

static inline void assign(Tidy *t, u32 v, u32 num) { // v holds this value from here on, and is a copy of nothing
  t->v[v].num = num;
  t->v[v].from = 0;
}

static inline void changed(Tidy *t, u32 v) { assign(t, v, ++t->nv); } // to a value never seen before

// d = s without any work, if both keep their value for good. Otherwise a MOV.
static void copy_value(Tidy *t, u32 d, u32 s, const Ins *x) {
  TV *q = &t->v[d], *p = &t->v[s];
  if (!q->many && !p->many) {
    q->rep = s;
    q->num = p->num;
    return;
  }
  // It may hold that value already. The number of its first assignment stays when a path goes around it.
  if (q->num == p->num && passed(t, q->def)) return;
  Ins m = {.op = IR_MOV, .ty = t->vty[d], .dst = d, .a = s, .line = x->line};
  put(t, &m);
  q->num = p->num;
  q->from = s;
}

// Does the cast only give the same 64 bits another type?
static bool same_bits(const Ins *x) {
  u32 from = x->x, to = x->ty;
  if (ty_is_float(from) || ty_is_float(to)) return from == to;
  if (to == T_BOOL) return from == T_BOOL || (x->fl & F_SAFE);
  if (x->fl & F_SAFE) return true;
  if ((x->fl & F_WRAP) && ty_size(to) == 8) return true;
  u32 bf = from == T_BOOL ? 1 : (u32)ty_size(from) * 8, bt = (u32)ty_size(to) * 8;
  return ty_is_signed(from) == ty_is_signed(to) ? bf <= bt : !ty_is_signed(from) && bf < bt;
}

// An instruction that makes a value and does nothing else, except perhaps trap
static void value(Tidy *t, Ins *x, u32 pos) {
  TV *vs = t->v;
  u32 k = OPK[x->op], d = x->dst;
  if (k & A) x->a = now(t, x->a);
  if ((k & B) && !(x->fl & F_IMM)) x->b = now(t, x->b);
  if (k & C) x->c = now(t, x->c);
  if (x->op == IR_MOV || (x->op == IR_CAST && same_bits(x))) {
    copy_value(t, d, x->a, x);
    return;
  }
  if (x->op == IR_LEA && (x->fl & F_IMM) && x->b == 0) {
    copy_value(t, d, x->a, x);
    return;
  }

  u32 key = x->op | (u32)x->ty << 8 | (u32)x->x << 16 | (u32)(x->fl & F_IMM) << 24 | (u32)(x->fl & F_WRAP) << 19;
  if (x->fl & F_SAFE) key |= K_SAFE;
  u32 a = k & A ? vs[x->a].num : x->a, b = (k & B) && !(x->fl & F_IMM) ? vs[x->b].num
                                           : k & B || x->op <= IR_DATA ? x->b
                                                                       : 0;
  u32 c = k & C ? vs[x->c].num : x->op <= IR_DATA || x->op == IR_LEA ? x->c : 0;
  bool konst = x->op <= IR_FNADDR;
  if (konst) {
    if (x->op != IR_FNADDR) a = 0;
  }
  switch (x->op) {
  case IR_LD:
  case IR_LDX: {
    u32 seen = x->x == 0 ? t->mem_any : t->mem_class[x->x] > t->mem ? t->mem_class[x->x] : t->mem;
    if (x->op == IR_LDX && (x->fl & F_IMM)) { // the same as LD if the offset fits
      i64 off = (i64)(i32)x->b * ty_size(x->ty);
      if (off == (i32)off) {
        x->op = IR_LD;
        x->fl = 0;
        x->b = 0;
        x->c = (u32)off;
        key = IR_LD | (u32)x->ty << 8 | (u32)x->x << 16;
      }
    }
    if (x->op == IR_LD) {
      b = seen;
      c = x->c;
    } else
      c = seen;
    break;
  }
  case IR_ADD:
  case IR_ADDW:
  case IR_MUL:
  case IR_MULW:
  case IR_MULHI:
  case IR_AND:
  case IR_OR:
  case IR_XOR:
  case IR_FADD:
  case IR_FMUL:
    if (!(x->fl & F_IMM) && a > b) {
      u32 s = a;
      a = b;
      b = s;
    }
    break;
  }
  u32 e = recall(t, key, a, b, c);
  if (!e) {
    put(t, x);
    changed(t, d);
    learn(t, key, a, b, c, vs[d].num, d, pos);
    return;
  }
  u32 num = t->known[e].num, h = t->known[e].holder;
  TV *q = &vs[d];
  if (q->num == num && q->many && (h == d || passed(t, q->def))) return; // the variable has this value already
  if (vs[h].num == num) {
    if (!vs[h].many && !q->many) {
      q->rep = h;
      q->num = num;
      return;
    }
    if (!konst) {
      copy_value(t, d, h, x);
      goto held;
    }
  }
  put(t, x); // again: the vreg that had the value is gone
  assign(t, d, num);
held:
  learn(t, key, a, b, c, num, d, pos);
}

// ---------------------------------------------------------------- loops
static inline bool fixed_in(const Tidy *t, u32 v, u32 loop, u32 start) { // has v one value during the whole loop?
  const TV *q = &t->v[v];
  return q->many ? q->def < start && q->mark != loop : q->def < start || q->mark == loop;
}

// p[x + i] with x fixed in the loop: p + x is computed in front of it. in is the add, whose result
// must be used by nothing but accesses through p, all close behind.
static bool rebase(Tidy *t, u32 at, u32 loop, u32 start) {
  Ins *in = &t->src[at];
  if ((in->fl & F_IMM) || ty_size(in->ty) != 8 || (in->op == IR_ADD && !(in->fl & F_SAFE))) return false;
  bool fa = fixed_in(t, now(t, in->a), loop, start), fb = fixed_in(t, now(t, in->b), loop, start);
  if (fa == fb) return false;
  u32 x = fa ? in->a : in->b, i = fa ? in->b : in->a, d = in->dst, left = t->v[d].nuse, base = 0;
  int size = 0;
  if (!left || left > 6) return false;
  u32 end = at + 40 < t->n ? at + 40 : t->n;
  for (int round = 0; round < 2; round++) { // check, then change
    u32 todo = left;
    for (u32 j = at + 1; j < end && todo; j++) {
      Ins *u = &t->src[j];
      u32 k = OPK[u->op];
      if (k & X) {
        if (u->op == IR_CALL || u->op == IR_RT || u->op == IR_ADDF || u->op == IR_SUBF || u->op == IR_MULF ||
            u->op == IR_GROW || u->op == IR_LOOP)
          return false;
      }
      bool uses = ((k & A) && u->a == d) || ((k & B) && !(u->fl & F_IMM) && u->b == d) || ((k & C) && u->c == d);
      if (uses) {
        if ((u->op != IR_LDX && u->op != IR_STX) || (u->fl & F_IMM) || u->b != d || u->a == d || ((k & C) && u->c == d))
          return false;
        if (!base) {
          base = u->a;
          size = ty_size(u->ty);
          if (!fixed_in(t, now(t, base), loop, start)) return false;
        }
        if (u->a != base || ty_size(u->ty) != size) return false;
        if (round) {
          u->a = d;
          u->b = i;
        }
        todo--;
      }
      if ((k & D) && u->dst == i && todo) return false;
    }
    if (todo) return false;
  }
  t->v[i].nuse += left - 1;
  in->op = IR_LEA;
  in->fl = 0;
  in->ty = T_PTR;
  in->a = base;
  in->b = x;
  in->c = (u32)size;
  return true;
}

static void enter_loop(Tidy *t, u32 at) {
  Ins *in = &t->src[at];
  u32 id = in->dst, start = at + 1;
  TLoop *l = &t->loops[id - 1];
  l->entered = true;
  t->stk[t->depth++] = id;
  for (u32 i = l->redef; i < l->redef_end; i++) { // these change from round to round
    TV *q = &t->v[t->redef[i]];
    q->num = ++t->nv;
    q->mark = id;
  }
  bool cold = in->a == 1;
  if (cold || t->depth > 6) {
    if (l->write_end > l->write) memory_changed(t);
  } else {
    u32 room_for[2] = {l->inner ? 12 : 8, 8};
    for (u32 j = at + 1; j < l->end - 1; j++) {
      Ins *u = &t->src[j];
      u32 k = OPK[u->op];
      if (writes(u)) {
        if ((u->op == IR_ST || u->op == IR_STX) && u->x)
          t->mem_any = t->mem_class[u->x] = ++t->nv;
        else
          memory_changed(t);
        continue;
      }
      if (!(k & D) || u->op == IR_NOP) continue;
      TV *q = &t->v[u->dst];
      if (q->many || u->op == IR_LD || u->op == IR_LDX) continue;
      u32 cl = t->vty[u->dst] >= T_F64;
      if (!room_for[cl]) continue;
      if ((u->op == IR_ADD || u->op == IR_ADDW) && rebase(t, j, id, start)) k = OPK[IR_LEA];
      if (!pure(u)) continue;
      // What makes a division safe where it stands, such as the test of the loop, may not hold in front of the loop.
      if (DIVISION_STOPS && (u->op == IR_DIV || u->op == IR_REM) && (!(u->fl & F_IMM) || u->b + 1 < 2)) continue;
      if (u->op == IR_ICONST && !l->inner && !u->c && u->b < 65536) continue; // one instruction either way
      if ((k & A) && !fixed_in(t, now(t, u->a), id, start)) continue;
      if ((k & B) && !(u->fl & F_IMM) && !fixed_in(t, now(t, u->b), id, start)) continue;
      if ((k & C) && !fixed_in(t, now(t, u->c), id, start)) continue;
      Ins x = *u;
      u->op = IR_NOP;
      u32 before = t->no;
      q->def = start;
      q->mark = id;
      value(t, &x, start);
      room_for[cl] -= t->no != before;
    }
  }
  put(t, in);
  l->top = t->no;
}

static void at_label(Tidy *t, const Ins *in) {
  TLab *l = &t->lab[in->a];
  const TLoop *lp = l->loop ? &t->loops[l->loop - 1] : NULL;
  bool back = l->back && lp->entered;
  if (!l->reached && !back) return; // only the code before it gets here, if that is alive
  if (l->first) {
    forget(t, l->first);
    renumber(t, l->redef, l->redef_at);
    jumped_over(t, l->first, l->pos);
  }
  if (back && !(t->live && t->no == lp->top)) { // entered from below, and it is not the top of the loop
    forget(t, lp->start + 1);
    for (u32 i = lp->redef; i < lp->redef_end; i++) t->v[t->redef[i]].num = ++t->nv;
  }
  t->live = true;
  put(t, in);
}

// ---------------------------------------------------------------- the pass
static void stored(Tidy *t, const Ins *x, u32 val_ty, u32 pos) { // a load right after this store gives the same value
  u32 num = ++t->nv, v = x->op == IR_ST ? x->b : x->c;
  if (x->x)
    t->mem_any = t->mem_class[x->x] = num;
  else
    t->mem = t->mem_any = num;
  if (val_ty != x->ty && ty_size(x->ty) < 8) return; // the register may hold more than was stored
  u32 key = (u32)x->ty << 8 | (u32)x->x << 16, a = t->v[x->a].num;
  if (x->op == IR_ST)
    learn(t, key | IR_LD, a, num, x->c, t->v[v].num, v, pos);
  else if (!(x->fl & F_IMM))
    learn(t, key | IR_LDX, a, t->v[x->b].num, num, t->v[v].num, v, pos);
}

static const Ins *return_at(const Tidy *t, u32 lab, u32 here) { // does this label lead straight to a return?
  u32 i = t->lab[lab].pos;
  if (i < here) return NULL; // that return has been rewritten for its own place
  while (i < t->n && (t->src[i].op == IR_LABEL || t->src[i].op == IR_NOP || t->src[i].op == IR_ENDLOOP)) i++;
  return i < t->n && t->src[i].op == IR_RET && t->src[i].c <= 8 ? &t->src[i] : NULL;
}

static void tidy(Tidy *t, const IrFunc *f, IrFunc *g) {
  TV *vs = t->v;
  if (t->nv > 1u << 30) {
    t->nv = 0;
    memset(t->mem_class, 0, sizeof t->mem_class);
  }
  memory_changed(t);
  for (u32 k = 0; k < f->nparams; k++) vs[f->params[k]].num = ++t->nv;
  t->no = t->depth = t->ngap = 0;
  t->live = true;
  for (u32 i = 0; i < t->n; i++) {
    Ins *in = &t->src[i];
    switch (in->op) {
    case IR_NOP: continue;
    case IR_LABEL: at_label(t, in); continue;
    case IR_LOOP:
      if (t->live) enter_loop(t, i);
      continue;
    case IR_ENDLOOP:
      if (t->loops[in->dst - 1].entered) {
        t->depth--;
        put(t, in);
      }
      continue;
    }
    if (!t->live) continue;
    switch (in->op) {
    case IR_JMP: {
      const Ins *r = return_at(t, in->a, i);
      if (r)
        put_return(t, *r);
      else {
        t->lab[in->a].reached = true;
        put(t, in);
      }
      t->live = false;
      break;
    }
    case IR_JCC:
    case IR_JNZ:
    case IR_JZ:
      in->a = now(t, in->a);
      if (in->op == IR_JCC && !(in->fl & F_IMM)) in->b = now(t, in->b);
      t->lab[in->c].reached = true;
      put(t, in);
      break;
    case IR_SWITCH:
      in->a = now(t, in->a);
      for (u32 j = 0; j < in->c; j++) t->lab[t->ex[in->b + j]].reached = true;
      put(t, in);
      t->live = false;
      break;
    case IR_RET:
      put_list(t, in->b, in->c);
      put(t, in);
      t->live = false;
      break;
    case IR_TRAP:
      put(t, in);
      t->live = false;
      break;
    case IR_CALL:
    case IR_RT: {
      u32 na = in->c & 0xffff, nr = in->c >> 16;
      put_list(t, in->b, na);
      put(t, in);
      for (u32 j = 0; j < nr; j++) changed(t, t->ex[in->b + na + j]);
      if (writes(in)) memory_changed(t);
      if (noreturn(in)) t->live = false;
      break;
    }
    case IR_GROW:
      in->c = now(t, in->c);
      put(t, in);
      changed(t, in->a);
      changed(t, in->b);
      break;
    case IR_ADDF:
    case IR_SUBF:
    case IR_MULF:
      in->a = now(t, in->a);
      if (!(in->fl & F_IMM)) in->b = now(t, in->b);
      put(t, in);
      changed(t, in->dst);
      changed(t, in->c);
      break;
    case IR_NEW:
      put(t, in);
      changed(t, in->dst);
      break;
    case IR_DEL:
    case IR_TRAPIF:
    case IR_PREFETCH:
      in->a = now(t, in->a);
      put(t, in);
      break;
    case IR_ST: {
      u32 ty = t->vty[in->b];
      in->a = now(t, in->a);
      in->b = now(t, in->b);
      put(t, in);
      stored(t, in, ty, i + 1);
      break;
    }
    case IR_STX: {
      u32 ty = t->vty[in->c];
      in->a = now(t, in->a);
      in->c = now(t, in->c);
      if (in->fl & F_IMM) {
        i64 off = (i64)(i32)in->b * ty_size(in->ty);
        if (off == (i32)off) {
          in->op = IR_ST;
          in->fl = 0;
          in->b = in->c;
          in->c = (u32)off;
        }
      } else {
        in->b = now(t, in->b);
      }
      put(t, in);
      stored(t, in, ty, i + 1);
      break;
    }
    case IR_BOUND: {
      in->a = now(t, in->a);
      if (!(in->fl & F_IMM)) in->b = now(t, in->b);
      u32 key = IR_BOUND | (u32)(in->fl & F_IMM) << 24, a = vs[in->a].num, b = in->fl & F_IMM ? in->b : vs[in->b].num;
      if (recall(t, key, a, b, 0)) break;
      put(t, in);
      learn(t, key, a, b, 0, 0, 0, i + 1);
      break;
    }
    default: value(t, in, i + 1);
    }
  }
  forget(t, 0);

  u32 w = t->no; // drop what is not read, moving the rest to the end of the array
  for (u32 i = t->no; i-- > 0;) {
    const Ins *x = &t->o[i];
    u32 k = OPK[x->op];
    if ((k & D) && vs[x->dst].nnew == 0 && pure(x)) {
      if (k & A) vs[x->a].nnew--;
      if ((k & B) && !(x->fl & F_IMM)) vs[x->b].nnew--;
      if (k & C) vs[x->c].nnew--;
      continue;
    }
    if (--w != i) t->o[w] = *x;
  }
  *g = *f;
  g->code = t->o + w;
  g->ncode = t->no - w;
  g->extra = t->ex;
  g->nextra = t->nex;
}

static void tidy_free(Tidy *t) {
  void *p[] = {t->src, t->o, t->ex, t->v, t->lab, t->loops, t->stk, t->redef, t->skip, t->known, t->gap};
  for (size_t k = 0; k < sizeof p / sizeof *p; k++) free(p[k]);
}
