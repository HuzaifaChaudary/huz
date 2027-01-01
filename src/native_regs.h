// native_regs.h - the part of the instant back end that is the same for every processor. a64.c and x64.c include it.
//
// Three linear passes per function, all on tables that live in CodeBuf.scratch and are reused:
//   analyse   one live interval per vreg, plus use counts, weights and register hints
//   allocate  linear scan in order of first assignment; also decides which values are folded away
//   emit      machine code; trap code and slow paths go behind the function body
//
// Before it includes this, a processor's file defines
//   Unit                what machine code is written in: 4 bytes on arm64, 1 on x86-64
//   S0, FS0 FS1 FS2     scratch registers that never hold a vreg
//   CALLER, CALLEE      registers for vregs by class (0: integers, 1: floats): lost in calls, kept by calls
//   NO_ARGS             those of CALLER that do not pass arguments
//   ARGS_MIN            as many values always fit in registers when they are passed
//   TWO_OPERANDS        most instructions overwrite one of their operands
// and behind it the functions declared under "what each processor has of its own".
#include <stdlib.h>
#include <string.h>

#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t i32;
typedef int64_t i64;

#define NONE 0xffffffffu
#define SLACK (8192 / sizeof(Unit))

// Tests lower these to force spills everywhere. Bits are registers that may be handed out.
u32 native_test_regs[2] = {NONE, NONE};
int native_test_mode; // first branch mode to try, see Cg.mode

static void *grow_tab(void *p, u32 *cap, u32 need, size_t size) {
  u32 n = *cap ? *cap : 64;
  while (n < need) n *= 2;
  p = realloc(p, n * size);
  if (!p) abort();
  *cap = n;
  return p;
}

#define ENSURE(p, cap, need)                                                        \
  do {                                                                              \
    if (UNLIKELY((need) > (cap))) (p) = grow_tab((p), &(cap), (need), sizeof *(p)); \
  } while (0)

// What each op does with its fields: reads vregs a, b (unless F_IMM), c; assigns dst; is pure
enum { A = 1, B = 2, C = 4, D = 8, P = 16, X = 32 /* analyse has a case for it */ };

static const u8 OPK[IR_OP_COUNT] = {
    [IR_ICONST] = D | P,
    [IR_FCONST] = D | P,
    [IR_DATA] = D | P,
    [IR_FNADDR] = D | P,
    [IR_MOV] = A | D | P | X,
    [IR_BITS] = A | D | P,
    [IR_ADD] = A | B | D,
    [IR_SUB] = A | B | D,
    [IR_MUL] = A | B | D,
    [IR_DIV] = A | B | D,
    [IR_REM] = A | B | D,
    [IR_ADDW] = A | B | D | P,
    [IR_SUBW] = A | B | D | P,
    [IR_MULW] = A | B | D | P,
    [IR_ADDF] = A | B | C | D | X,
    [IR_SUBF] = A | B | C | D | X,
    [IR_MULF] = A | B | C | D | X,
    [IR_MULHI] = A | B | D | P,
    [IR_MATCH] = A | B | D | P,
    [IR_CLZ] = A | D | P,
    [IR_CTZ] = A | D | P,
    [IR_POPCNT] = A | D | P,
    [IR_NEG] = A | D,
    [IR_AND] = A | B | D | P,
    [IR_OR] = A | B | D | P,
    [IR_XOR] = A | B | D | P,
    [IR_NOT] = A | D | P,
    [IR_SHL] = A | B | D,
    [IR_SHR] = A | B | D,
    [IR_FADD] = A | B | D | P,
    [IR_FSUB] = A | B | D | P,
    [IR_FMUL] = A | B | D | P,
    [IR_FDIV] = A | B | D | P,
    [IR_FMA] = A | B | C | D | P,
    [IR_FMS] = A | B | C | D | P,
    [IR_FNEG] = A | D | P,
    [IR_FABS] = A | D | P,
    [IR_FSQRT] = A | D | P,
    [IR_FFLOOR] = A | D | P,
    [IR_FCEIL] = A | D | P,
    [IR_FTRUNC] = A | D | P,
    [IR_CMP] = A | B | D | P,
    [IR_SEL] = A | B | C | D | P,
    [IR_CAST] = A | D,
    [IR_LD] = A | D | P,
    [IR_ST] = A | B,
    [IR_LDX] = A | B | D | P,
    [IR_STX] = A | B | C,
    [IR_LEA] = A | B | D | P,
    [IR_BOUND] = A | B,
    [IR_TRAPIF] = A,
    [IR_TRAP] = X,
    [IR_GROW] = A | B | C | X,
    [IR_NEW] = D,
    [IR_DEL] = A,
    [IR_CALL] = X,
    [IR_RT] = X,
    [IR_LABEL] = X,
    [IR_JMP] = X,
    [IR_JCC] = A | B | X,
    [IR_JNZ] = A | X,
    [IR_JZ] = A | X,
    [IR_SWITCH] = A | X,
    [IR_RET] = X,
    [IR_LOOP] = X,
    [IR_ENDLOOP] = X,
    [IR_PREFETCH] = A,
};

#include "native_inline.h"
#include "native_tidy.h"

// ---------------------------------------------------------------- tables
// Where a vreg lives. Below 32: that register for its whole life.
enum {
  H_SPILL = 32, // stack slot
  H_CONST,      // nowhere: made again at every use
  H_DEAD,       // never read
  H_FUSED,      // folded into the instruction right after its definition
  H_ALIAS,      // the next instruction is a MOV from it: write that MOV's target directly
};

enum { VF_INT = 1, VF_FLT = 2, VF_ADDR = 4, VF_CONST = 7, VF_NEEDREG = 8, VF_SAVE = 16 };

typedef struct {
  u32 start, end; // positions: parameters 1, instruction i reads at 2i+2 and writes at 2i+3
  u32 cs, ce;     // calls before start, calls before end
  u64 w;          // how often the program is expected to touch it
  u32 nuse, ndef;
  u32 ext;      // loop number + 1: the interval must reach the end of that loop
  u32 link, to; // vregs this one was moved from, and is moved to; 0 = none
  u32 def;      // instruction that assigned it first
  u32 over;     // calls that assign it, so its old value need not survive them
  u32 slot;
  float score; // weight per position, the lowest is spilled first
  u8 hint, home, flags, cls;
} V;

typedef struct {
  u32 off, at, heat, last;
} Lab; // code offset, index of the LABEL, analysis only (2)

typedef struct {
  u32 start, end, ncall;
  u64 w, wl;
} Loop;

typedef struct {
  u32 at, lab, base;
} Fix; // branch, or entry of a jump table that starts at base

typedef struct {
  u32 at, kind, arg, back;
} Ool; // out-of-line code: trap kind and line, or kind of slow path and instruction

typedef struct {
  u64 bits;
  u32 at, size;
} Lit; // constant behind the code: 4 or 8 bytes, and the instruction that loads it

typedef struct {
  Unit *p, *lim, *base; // next instruction, soft limit, function start
  CodeBuf *b;
  const IrFunc *f;
  V *v;
  u32 *order, norder;
  Lab *lab;
  Loop *loops;
  u32 *lstk;
  u64 *cw; // cw[k] = summed weight of the first k calls
  Fix *fix;
  Ool *ool;
  Lit *lit;
  u32 *slot_end;
  u32 *save; // vregs in caller-saved registers that calls must save, sorted by start
  u32 nloop, ncall, nfix, nool, nlit, nslot, nsave;
  u32 vcap, ordercap, labcap, loopcap, lstkcap, cwcap, fixcap, oolcap, litcap, slotcap, savecap;
  u32 saved[2];                         // callee-saved registers this function uses
  u32 outsz;                            // bytes at sp for stack arguments and results of calls
  u32 savesz;                           // bytes for the registers that the prologue saves
  u32 frame;                            // all bytes between sp and the caller's sp
  u32 slots;                            // offset of the first stack slot from sp
  u32 inargs;                           // bytes of stack arguments this function receives
  u32 cc;                               // condition left in the flags by a fused compare
  u32 savepos, savemask[2], occ[2][32]; // which of them sits in each register at this point
  int mode; // 0: branches of the shortest reach; if one is too far (far), the function is emitted again with 1 or 2
  bool calls, framed, far;
  Inl inl;
  Tidy t;
  IrFunc tidied;
} Cg;

// ---------------------------------------------------------------- what each processor has of its own
// Register that passes argument (gives result) number k of this class in an IR_CALL or IR_RT; 32 or more: on the stack
static inline u32 arg_reg(u32 op, u32 cl, u32 k);
static inline u32 result_reg(u32 op, u32 cl, u32 k);
// The same for a function of another library: at[k] = the register, or 32 + the offset from sp. Gives the bytes at sp that
// belong to the call. The result is where a runtime function has it.
static u32 c_places(const CFun *f, u32 *at);
static inline float fresh_cost(u32 used);                // of one more callee-saved register beside these
static inline u32 free_regs(const u32 *rend, u32 start); // registers whose current interval ended before start
static bool folds(const Cg *c, const Ins *in, const V *q,
                  u32 which); // can this operand be a constant without a register?
static bool fuse(const Cg *c, const Ins *d, const Ins *u,
                 u32 v);                // can u, the next instruction, compute d's value v too?
static int first_mode(const IrFunc *f); // see Cg.mode

// These leave the flags alone. A slot is 8 bytes at sp + off.
static inline void mov(Cg *c, u32 d, u32 s);
static inline void fmov(Cg *c, u32 d, u32 s);
static void movi(Cg *c, u32 d, u64 x);
static void fconst(Cg *c, u32 r, u32 ty, u64 bits);
static void address(Cg *c, u32 kind, u32 target, u32 r); // of module data or a function
static void slot_load(Cg *c, u32 cl, u32 r, u32 off);
static void slot_store(Cg *c, u32 cl, u32 r, u32 off);
static u32 inz(Cg *c, u32 v, u32 scr); // like in_ for a value that is only stored

static void patch(Cg *c, u32 at, u32 target);    // the branch or load at `at` goes to `target`
static void jump(Cg *c, const Ins *in, u32 lab); // to a label
static void jump_back(Cg *c, u32 to);            // to code that has been written
static void call_image(Cg *c, u32 target);       // see REL_CALL
static void call_rt(Cg *c, u32 id);              // the runtime function with this RtId
static void trap_call(Cg *c, u32 kind);          // RT_trap, the line is in its register
static void slow_path(Cg *c, const Ool *o);      // of a kind from TRAP_COUNT on
static void trap(Cg *c, u32 kind, u32 line);     // always
static void prologue(Cg *c);
static void epilogue(Cg *c);

static void call_c(Cg *c, u32 k);                   // function k of g_cfuns
static void c_store(Cg *c, u32 ty, u32 r, u32 off); // an argument for it goes to sp + off

enum { SAFE, WRAP, TRAP, FLAG }; // what an op does about overflow

static void add_sub(Cg *c, const Ins *in, bool sub, u32 how);
static void mul(Cg *c, const Ins *in, u32 how);
static void mul_high(Cg *c, const Ins *in);
static void divide(Cg *c, const Ins *in, bool rem);
static void negate(Cg *c, const Ins *in);
static void logic(Cg *c, const Ins *in);
static void not_(Cg *c, const Ins *in);
static void shift(Cg *c, const Ins *in, bool left);
static void count_bits(Cg *c, const Ins *in);
static void match(Cg *c, const Ins *in);
static void bits(Cg *c, const Ins *in);
static void float_op(Cg *c, const Ins *in);
static void mul_add(Cg *c, const Ins *in);
static u32 compare(Cg *c, const Ins *in); // for its user, the next instruction; the result goes to Cg.cc
static void set_bool(Cg *c, const Ins *in);
static void select_(Cg *c, const Ins *in);
static void cast(Cg *c, const Ins *in, u32 i);
static void access_(Cg *c, const Ins *in); // LD ST LDX STX
static void lea(Cg *c, const Ins *in);
static void prefetch(Cg *c, const Ins *in);
static void bound(Cg *c, const Ins *in);
static void trap_if(Cg *c, const Ins *in);
static void grow(Cg *c, const Ins *in, u32 i);
static void new_(Cg *c, const Ins *in, u32 i);
static void del(Cg *c, const Ins *in);
static bool cond_jump(Cg *c, const Ins *in); // true: the jump behind it is done, too
static void jump_table(Cg *c, const Ins *in);

// ---------------------------------------------------------------- code buffer and constants
static inline u32 here(const Cg *c) { return (u32)(c->p - c->base); }

static void __attribute__((noinline)) grow_code(Cg *c, u32 units) {
  CodeBuf *b = c->b;
  size_t at = (size_t)((u8 *)c->p - b->code), start = (size_t)((u8 *)c->base - b->code);
  size_t need = at + (size_t)units * sizeof(Unit) + 16384, cap = b->cap ? b->cap : 1 << 16;
  while (cap < need) cap *= 2;
  if (cap > 0xfffffff0u) abort();
  b->code = realloc(b->code, cap);
  if (!b->code) abort();
  b->cap = (u32)cap;
  c->p = (Unit *)(void *)(b->code + at);
  c->base = (Unit *)(void *)(b->code + start);
  c->lim = (Unit *)(void *)(b->code + cap) - SLACK;
}

// Every IR instruction may write SLACK units without asking; longer ones call this first.
static inline void room(Cg *c, u32 units) {
  if (UNLIKELY(c->p + units > c->lim)) grow_code(c, units);
}

static void reloc(Cg *c, u32 kind, u32 target) {
  CodeBuf *b = c->b;
  ENSURE(b->rel, b->relcap, b->nrel + 1);
  b->rel[b->nrel++] = (CodeRel){(u32)((u8 *)c->p - b->code), kind, target};
}

static i64 canon_val(u32 ty, i64 x) {
  switch (ty) {
  case T_I32: return (i32)x;
  case T_I16: return (int16_t)x;
  case T_I8: return (int8_t)x;
  case T_U32: return (u32)x;
  case T_U16: return (uint16_t)x;
  case T_U8: return (u8)x;
  case T_BOOL: return x & 1;
  default: return x;
  }
}

// ---------------------------------------------------------------- analysis
#define W0 16u // weight of code that runs once per call; loops multiply it, cold code counts less
#define WMAX (1ull << 34)
#define LOOP_COLD(w) ((w) >> 4 ? (w) >> 4 : 1)
#define COLD(w) ((w) >> 5 ? (w) >> 5 : 1)

static inline i64 cval(const Cg *c, const V *q) { // of a VF_INT vreg
  const Ins *d = &c->f->code[q->def];
  return canon_val(d->ty, (i64)((u64)d->c << 32 | d->b));
}

static inline bool pow2(i64 k) { return k > 0 && !(k & (k - 1)); }

// A use of a vreg from before the innermost loop: it has to survive the whole loop, so that the next
// round finds it. Or a use of a vreg that was never assigned, which only unreachable code has.
static void __attribute__((noinline)) carried(Cg *c, u32 v, u32 pos, u32 depth) {
  V *q = &c->v[v];
  if (q->start == 0) {
    q->start = pos;
    q->cs = q->ce;
    q->def = NONE;
    q->ndef = 2;
    q->cls = ty_is_float(c->f->vty[v]);
    c->order[c->norder++] = v;
  }
  for (u32 k = 0; k < depth; k++)
    if (c->loops[c->lstk[k]].start > q->start) {
      q->ext = c->lstk[k] + 1;
      return;
    }
}

#define USE(vr, which)                                                                      \
  do {                                                                                      \
    V *q_ = &vs[vr];                                                                        \
    q_->nuse++;                                                                             \
    q_->w += w;                                                                             \
    q_->end = pos;                                                                          \
    q_->ce = ncall;                                                                         \
    if (UNLIKELY(q_->start <= lstart)) carried(c, vr, pos, depth);                          \
    if ((q_->flags & (VF_CONST | VF_NEEDREG)) && !(q_->flags & VF_NEEDREG) && (which) != 0) \
      if (!folds(c, in, q_, which)) q_->flags |= VF_NEEDREG;                                \
  } while (0)
#define DEF(vr)                                                               \
  do {                                                                        \
    V *q_ = &vs[vr];                                                          \
    u32 last_ = q_->end;                                                      \
    q_->ndef++;                                                               \
    q_->w += w;                                                               \
    q_->end = pos + 1;                                                        \
    q_->ce = ncall;                                                           \
    if (q_->start == 0) {                                                     \
      q_->start = pos + 1;                                                    \
      q_->cs = ncall;                                                         \
      q_->def = i;                                                            \
      q_->cls = vty[vr] >= T_F64;                                             \
      c->order[c->norder++] = (vr);                                           \
    } else if (q_->start > hole.from && last_ < hole.pos) {                   \
      q_->over += ncall - hole.calls; /* not alive from that label to here */ \
    }                                                                         \
  } while (0)
#define JUMP(lb)                                                           \
  do {                                                                     \
    Lab *l_ = &c->lab[lb];                                                 \
    l_->last = pos;                                                        \
    if (w < wl || (in->fl & F_UNLIKELY)) {                                 \
      if (l_->heat >> 8 < depth) l_->heat = (l_->heat & 255) | depth << 8; \
      l_->heat |= 1;                                                       \
    } else {                                                               \
      l_->heat |= 2;                                                       \
    }                                                                      \
  } while (0)

static void analyse(Cg *c) {
  const IrFunc *f = c->f;
  const Ins *code = f->code;
  const u8 *vty = f->vty;
  V *vs = c->v;
  u64 w = W0, wl = W0; // weight of this block, and of normal code at this loop depth
  u32 ncall = 0, depth = 0, lstart = 0, outsz = 0, nr[2] = {0, 0}, nstk = 0;
  bool live = true; // control can reach this point from the instruction before

  // A label that only earlier jumps reach, the last of them at `from`: a vreg whose first assignment
  // comes after that jump is dead there. That is the other branch of an if.
  struct {
    u32 pos, from, calls;
  } hole = {0, NONE, 0};

  c->norder = c->nloop = 0;
  c->calls = false;
  ENSURE(c->cw, c->cwcap, 1);
  c->cw[0] = 0;
  for (u32 k = 0; k < f->nparams; k++) {
    u32 v = f->params[k];
    V *q = &vs[v];
    q->cls = ty_is_float(vty[v]);
    u32 r = arg_reg(IR_CALL, q->cls, nr[q->cls]++);
    q->start = q->end = q->ndef = 1;
    q->def = NONE;
    q->w = W0;
    if (r < 32)
      q->hint = (u8)(r + 1);
    else
      nstk++;
    c->order[c->norder++] = v;
  }
  c->inargs = nstk * 8;

  for (u32 i = 0, n = f->ncode; i < n; i++) {
    const Ins *in = &code[i];
    u32 k = OPK[in->op], pos = 2 * i + 2;
    if (k & A) USE(in->a, A);
    if ((k & B) && !(in->fl & F_IMM)) USE(in->b, B);
    if (k & C) USE(in->c, C);
    if (k & X) {
      switch (in->op) {
      case IR_MOV: {
        V *d = &vs[in->dst], *s = &vs[in->a];
        if (!d->start) d->link = in->a;
        if (!s->to) s->to = in->dst;
        break;
      }
      case IR_ADDF:
      case IR_SUBF:
      case IR_MULF: DEF(in->c); break;
      case IR_GROW:
        DEF(in->a);
        DEF(in->b);
        break;
      case IR_CALL:
      case IR_RT: {
        const u32 *ex = f->extra + in->b;
        u32 na = in->c & 0xffff, nres = in->c >> 16, at[CFUN_ARGS];
        const CFun *other = in->op == IR_RT && in->a >= CFUN ? &g_cfuns[in->a - CFUN] : NULL;
        if (other) {
          const u32 bytes = c_places(other, at);
          if (bytes > outsz) outsz = bytes;
        }
        nr[0] = nr[1] = nstk = 0;
        for (u32 j = 0; j < na; j++) {
          u32 v = ex[j], cl = vty[v] >= T_F64, r = other ? at[j] : arg_reg(in->op, cl, nr[cl]++);
          USE(v, 0);
          if (r >= 32)
            nstk++;
          else if (!vs[v].hint)
            vs[v].hint = (u8)(r + 1);
        }
        if (noreturn(in)) {
          live = false;
          break;
        }
        ncall++;
        ENSURE(c->cw, c->cwcap, ncall + 1);
        c->cw[ncall] = c->cw[ncall - 1] + w;
        nr[0] = nr[1] = 0;
        for (u32 j = 0; j < nres; j++) {
          u32 v = ex[na + j], cl = vty[v] >= T_F64, r = result_reg(in->op, cl, nr[cl]++);
          u32 over = vs[v].start ? vs[v].over : NONE;
          DEF(v);
          if (vs[v].over == over) vs[v].over++; // else the hole has counted this call
          if (r >= 32)
            nstk++;
          else if (!vs[v].hint)
            vs[v].hint = (u8)(r + 1);
        }
        if (nstk * 8 > outsz) outsz = nstk * 8;
        break;
      }
      case IR_LABEL: {
        Lab *l = &c->lab[in->a];
        l->at = i;
        if (!live) {
          hole.pos = pos;
          hole.from = l->last ? l->last : NONE;
          hole.calls = ncall;
        }
        if (l->heat & 2)
          w = wl;
        else if (!live)
          w = (l->heat & 1) && l->heat >> 8 <= depth ? COLD(wl) : wl;
        live = true;
        break;
      }
      case IR_JMP:
        JUMP(in->a);
        live = false;
        break;
      case IR_JCC:
      case IR_JNZ:
      case IR_JZ:
        JUMP(in->c);
        if (in->fl & F_LIKELY) w = COLD(w);
        break;
      case IR_SWITCH:
        for (u32 j = 0; j < in->c; j++) JUMP(f->extra[in->b + j]);
        live = false;
        break;
      case IR_TRAP: live = false; break;
      case IR_RET:
        nr[0] = nr[1] = 0;
        for (u32 j = 0; j < in->c; j++) {
          u32 v = f->extra[in->b + j], cl = vty[v] >= T_F64, r = result_reg(IR_CALL, cl, nr[cl]++);
          USE(v, 0);
          if (r < 32 && !vs[v].hint) vs[v].hint = (u8)(r + 1);
        }
        live = false;
        break;
      case IR_LOOP: {
        ENSURE(c->loops, c->loopcap, c->nloop + 1);
        ENSURE(c->lstk, c->lstkcap, depth + 1);
        c->loops[c->nloop] = (Loop){.start = pos, .end = NONE - 1, .w = w, .wl = wl};
        c->lstk[depth++] = c->nloop++;
        lstart = pos;
        wl = in->a == 1 ? LOOP_COLD(w) : w * 8 < WMAX ? w * 8 : WMAX;
        w = wl;
        break;
      }
      case IR_ENDLOOP:
        if (depth) {
          Loop *l = &c->loops[c->lstk[--depth]];
          l->end = pos + 1;
          l->ncall = ncall;
          w = l->w;
          wl = l->wl;
          lstart = depth ? c->loops[c->lstk[depth - 1]].start : 0;
        }
        break;
      }
    }
    if (k & D) {
      if (TWO_OPERANDS && (k & (A | X)) == A && !vs[in->dst].start) vs[in->dst].link = in->a;
      DEF(in->dst);
      V *q = &vs[in->dst];
      if (in->op <= IR_FNADDR && q->ndef == 1) // a constant, if this stays the only assignment
        q->flags |= in->op == IR_ICONST ? VF_INT : in->op == IR_FCONST ? VF_FLT : VF_ADDR;
    }
  }
  c->ncall = ncall;
  c->calls = ncall > 0;
  c->outsz = (outsz + 15) & ~15u;
}

static inline bool bconst(const Cg *c, const Ins *in, i64 *k) { // operand b as a constant of type ty
  if (in->fl & F_IMM) {
    *k = canon_val(in->ty, (i32)in->b);
    return true;
  }
  const V *q = &c->v[in->b];
  if ((q->flags & VF_INT) && q->ndef == 1) {
    *k = cval(c, q);
    return true;
  }
  return false;
}

static inline bool fused(const Cg *c, u32 v) { return c->v[v].home == H_FUSED; }

static inline bool bindex(const Cg *c, const Ins *in, i64 *k) { // operand b as a 64-bit constant
  if (in->fl & F_IMM) {
    *k = (i32)in->b;
    return true;
  }
  const V *q = &c->v[in->b];
  if ((q->flags & VF_INT) && q->ndef == 1) {
    *k = cval(c, q);
    return true;
  }
  return false;
}

// ---------------------------------------------------------------- register allocation
// v is assigned once, by instruction d, and read once, by the instruction after it. Can its value stay
// out of a register? Emission relies on the exact cases accepted here and in fuse.
static u32 absorbed(const Cg *c, const V *q, u32 v) {
  const Ins *d = &c->f->code[q->def], *u = d + 1;
  if (u->op != IR_MOV) return fuse(c, d, u, v) ? H_FUSED : 0;
  if ((OPK[d->op] & (D | C | X)) == D || d->op == IR_MOV || d->op == IR_SEL || d->op == IR_FMA || d->op == IR_FMS)
    return H_ALIAS;
  return 0;
}

static u32 cheapest(const V *vs, const u32 *rv, u32 mask) { // register whose vreg is best spilled
  u32 best = 0;
  float s = 1e30f;
  for (; mask; mask &= mask - 1) {
    u32 r = (u32)__builtin_ctz(mask);
    if (vs[rv[r]].score < s) {
      s = vs[rv[r]].score;
      best = r;
    }
  }
  return best;
}

static void spill(Cg *c, V *q) {
  q->home = (q->flags & VF_CONST) && q->ndef == 1 ? H_CONST : H_SPILL;
  q->flags &= (u8)~VF_SAVE;
  c->framed = true; // on arm64 a third scratch register may be needed around it
}

static void allocate(Cg *c) {
  V *vs = c->v;
  u32 rend[2][32], rv[2][32], used[2] = {0, 0}, avail[2];
  for (u32 cl = 0; cl < 2; cl++) {
    avail[cl] = (CALLER[cl] | CALLEE[cl]) & native_test_regs[cl];
    for (u32 r = 0; r < 32; r++) rend[cl][r] = avail[cl] >> r & 1 ? 0 : NONE;
  }
  c->framed = false;
  for (u32 k = 0, n = c->norder; k < n; k++) {
    u32 v = c->order[k];
    V *q = &vs[v];
    if (q->ext && c->loops[q->ext - 1].end > q->end) {
      q->end = c->loops[q->ext - 1].end;
      q->ce = c->loops[q->ext - 1].ncall;
    }
    if (q->nuse == 0) {
      q->home = H_DEAD;
      continue;
    }
    bool konst = (q->flags & VF_CONST) && q->ndef == 1;
    if (konst && !(q->flags & VF_NEEDREG)) {
      q->home = H_CONST;
      continue;
    }
    if (q->end == q->start + 1 && q->nuse == 1 && q->ndef == 1 && q->def != NONE) {
      u32 h = absorbed(c, q, v);
      if (h) {
        q->home = (u8)h;
        continue;
      }
    }
    u32 cl = q->cls, cross = q->ce - q->cs - q->over, r, m;
    float w = (float)q->w * (konst ? 0.5f : 1.0f);
    float fresh = fresh_cost(used[cl]); // price of one more callee-saved register
    q->score = w / (float)(q->end - q->start + 48);
    u32 *re = rend[cl], fr = free_regs(re, q->start);
    if (LIKELY(!cross)) {
      u32 h = q->hint;
      if (h && fr >> (h - 1) & 1) {
        r = h - 1;
        goto take;
      }
      if (q->link && vs[q->link].home < 32 && vs[q->link].cls == cl && fr >> vs[q->link].home & 1) {
        r = vs[q->link].home;
        goto take;
      }
      if (q->to && vs[q->to].hint && vs[q->to].cls == cl && fr >> (vs[q->to].hint - 1) & 1) {
        r = vs[q->to].hint - 1u;
        goto take;
      }
      if ((m = fr & CALLER[cl])) { // argument registers last, others have hints for them
        u32 hi = m & NO_ARGS[cl];
        r = hi ? (u32)__builtin_ctz(hi) : 31 - (u32)__builtin_clz(m);
        goto take;
      }
      if ((m = fr & used[cl])) {
        r = (u32)__builtin_ctz(m);
        goto take;
      }
      if ((m = fr & CALLEE[cl]) && w > fresh) {
        r = (u32)__builtin_ctz(m);
        goto take;
      }
      m = avail[cl] & ~fr;
      if (m && vs[rv[cl][r = cheapest(vs, rv[cl], m)]].score < q->score) {
        spill(c, &vs[rv[cl][r]]);
        goto take;
      }
      spill(c, q);
      continue;
    } else {
      if (q->link && vs[q->link].home < 32 && vs[q->link].cls == cl && (fr & CALLEE[cl]) >> vs[q->link].home & 1) {
        r = vs[q->link].home;
        goto take;
      }
      if ((m = fr & used[cl])) {
        r = (u32)__builtin_ctz(m);
        goto take;
      }
      // Pick the cheapest of: another callee-saved register, saving around the calls, taking a
      // callee-saved register from someone else, memory.
      float best = w;
      float save = 2.0f * (float)(c->cw[q->ce] - c->cw[q->cs]);
      u32 how = 0;
      if (fr & CALLEE[cl] && fresh < best) {
        how = 1;
        best = fresh;
      }
      if (fr & CALLER[cl] && save < best) {
        how = 2;
        best = save;
      }
      if (!(fr & CALLEE[cl]) && (m = avail[cl] & CALLEE[cl] & ~fr)) {
        u32 x = cheapest(vs, rv[cl], m);
        const V *o = &vs[rv[cl][x]];
        if (o->score < q->score && (float)o->w < best) {
          how = 3;
          r = x;
        }
      }
      if (how == 1) {
        r = (u32)__builtin_ctz(fr & CALLEE[cl]);
        goto take;
      }
      if (how == 2) {
        m = fr & CALLER[cl];
        u32 hi = m & NO_ARGS[cl];
        r = hi ? (u32)__builtin_ctz(hi) : 31 - (u32)__builtin_clz(m);
        q->flags |= VF_SAVE;
        goto take;
      }
      if (how == 3) {
        spill(c, &vs[rv[cl][r]]);
        goto take;
      }
      spill(c, q);
      continue;
    }
  take:
    q->home = (u8)r;
    re[r] = q->end;
    rv[cl][r] = v;
    used[cl] |= 1u << r & CALLEE[cl];
  }

  // Stack slots, reused once their interval is over
  c->nslot = c->nsave = 0;
  if (c->framed || c->calls) {
    for (u32 k = 0, n = c->norder, scan = 0; k < n; k++) {
      u32 v = c->order[k];
      V *q = &vs[v];
      if (q->home != H_SPILL && !(q->flags & VF_SAVE)) continue;
      u32 s = NONE;
      for (u32 t = 0; t < 8 && t < c->nslot; t++) {
        scan = scan + 1 < c->nslot ? scan + 1 : 0;
        if (c->slot_end[scan] < q->start) {
          s = scan;
          break;
        }
      }
      if (s == NONE) {
        s = c->nslot++;
        ENSURE(c->slot_end, c->slotcap, c->nslot);
      }
      c->slot_end[s] = q->end;
      q->slot = s;
      if (q->flags & VF_SAVE) {
        ENSURE(c->save, c->savecap, c->nsave + 1);
        c->save[c->nsave++] = v;
      }
    }
  }
  c->saved[0] = used[0];
  c->saved[1] = used[1];
}

// ---------------------------------------------------------------- operands
static inline u32 slot_off(const Cg *c, const V *q) { return c->slots + q->slot * 8; }

static inline u32 dst(const Cg *c, const Ins *in) { // vreg that in really writes
  u32 d = in->dst;
  while (UNLIKELY(c->v[d].home == H_ALIAS)) d = (++in)->dst;
  return d;
}

static inline u32 dreg(const Cg *c, u32 v, u32 scr) {
  u32 h = c->v[v].home;
  return LIKELY(h < 32) ? h : scr;
}

// The value of constant instruction d in register r. The flags stay as they are.
static void remat(Cg *c, const Ins *d, u32 r) {
  switch (d->op) {
  case IR_ICONST: movi(c, r, (u64)canon_val(d->ty, (i64)((u64)d->c << 32 | d->b))); return;
  case IR_FCONST: fconst(c, r, d->ty, (u64)d->c << 32 | d->b); return;
  case IR_DATA: address(c, REL_DATA, d->b, r); return;
  case IR_FNADDR: address(c, REL_FN, d->a, r); return;
  }
}

static u32 __attribute__((noinline)) slow_in(Cg *c, u32 v, u32 r) {
  const V *q = &c->v[v];
  if (q->home < 32) {
    if (q->cls)
      fmov(c, r, q->home);
    else
      mov(c, r, q->home);
  } else if (q->home == H_SPILL)
    slot_load(c, q->cls, r, slot_off(c, q));
  else if (q->home == H_CONST)
    remat(c, &c->f->code[q->def], r);
  else if (q->home == H_FUSED)
    abort(); // fuse has accepted a pair that its user does not know how to compute
  return r;
}

// Register that holds v; a vreg without one is brought into scr
static inline u32 in_(Cg *c, u32 v, u32 scr) {
  u32 h = c->v[v].home;
  return LIKELY(h < 32) ? h : slow_in(c, v, scr);
}

static inline void out(Cg *c, u32 v, u32 r) { // v has been computed in r
  const V *q = &c->v[v];
  if (UNLIKELY(q->home == H_SPILL)) slot_store(c, q->cls, r, slot_off(c, q));
}

// ---------------------------------------------------------------- out-of-line code and constants behind the function
// The branch that is written next goes to label lab, or to a slow path
static inline void to_label(Cg *c, u32 at, u32 lab) {
  ENSURE(c->fix, c->fixcap, c->nfix + 1);
  c->fix[c->nfix++] = (Fix){at, lab, NONE};
}

static inline void to_slow(Cg *c, u32 at, u32 kind, u32 arg) {
  ENSURE(c->ool, c->oolcap, c->nool + 1);
  c->ool[c->nool++] = (Ool){at, kind, arg, 0};
}

static void emit_ool(Cg *c) {
  struct {
    u32 line, off, tail;
  } seen[TRAP_COUNT];

  memset(seen, 0, sizeof seen);
  for (u32 k = 0; k < c->nool; k++) {
    room(c, 0);
    const Ool o = c->ool[k];
    if (o.kind >= TRAP_COUNT) {
      patch(c, o.at, here(c));
      slow_path(c, &o);
      continue;
    }
    if (seen[o.kind].tail && seen[o.kind].line == o.arg) {
      patch(c, o.at, seen[o.kind].off);
      continue;
    }
    seen[o.kind].line = o.arg;
    seen[o.kind].off = here(c);
    patch(c, o.at, here(c));
    movi(c, arg_reg(IR_RT, 0, 1), o.arg);
    if (seen[o.kind].tail) {
      jump_back(c, seen[o.kind].tail);
      continue;
    }
    seen[o.kind].tail = here(c);
    trap_call(c, o.kind);
  }
}

// The 8 (or 4) bytes that the instruction at `at` loads
static void literal(Cg *c, u32 at, u64 bits, u32 size) {
  ENSURE(c->lit, c->litcap, c->nlit + 1);
  c->lit[c->nlit++] = (Lit){bits, at, size};
}

static void emit_literals(Cg *c) {
  if (!c->nlit) return;
  while (here(c) * sizeof(Unit) & 7) *c->p++ = 0;
  for (u32 size = 8; size; size -= 4) { // the 8-byte ones first, they need alignment

    struct {
      u64 bits;
      u32 at;
    } seen[16];

    u32 n = 0;
    for (u32 k = 0; k < c->nlit; k++) {
      const Lit *l = &c->lit[k];
      if (l->size != size) continue;
      u32 to = NONE;
      for (u32 j = 0; j < n && j < 16; j++)
        if (seen[j].bits == l->bits) to = seen[j].at;
      if (to == NONE) {
        room(c, 0);
        to = here(c);
        seen[n & 15].bits = l->bits;
        seen[n++ & 15].at = to;
        memcpy(c->p, &l->bits, size);
        c->p += size / sizeof(Unit);
      }
      patch(c, l->at, to);
    }
  }
}

// ---------------------------------------------------------------- moves and calls
// Register moves that happen at once: from[d] for every d in pend, all d different.
static void moves(Cg *c, u8 *from, u32 pend, bool fp) {
  u8 readers[32] = {0};
  u32 scr = fp ? FS2 : S0, busy = 0;
  for (u32 m = pend; m; m &= m - 1) {
    u32 s = from[__builtin_ctz(m)];
    readers[s]++;
    busy |= 1u << s;
  }
  u32 ready = pend & ~busy;
  while (pend) {
    while (ready) {
      u32 d = (u32)__builtin_ctz(ready), s = from[d];
      ready &= ready - 1;
      pend &= ~(1u << d);
      if (fp)
        fmov(c, d, s);
      else
        mov(c, d, s);
      if (--readers[s] == 0) ready |= pend & 1u << s;
    }
    if (pend) { // a cycle: park one register, its readers take the parked copy
      u32 d = (u32)__builtin_ctz(pend);
      if (fp)
        fmov(c, scr, d);
      else
        mov(c, scr, d);
      for (u32 m = pend; m; m &= m - 1) {
        u32 e = (u32)__builtin_ctz(m);
        if (from[e] == d) from[e] = (u8)scr;
      }
      readers[scr] = readers[d];
      readers[d] = 0;
      ready = 1u << d;
    }
  }
}

// Values into argument or result registers, and into 8-byte slots from sp + stk on.
// op: IR_CALL, IR_RT, IR_RET. other: the function if it is one of another library, and where it wants its arguments
static void moves_out(Cg *c, const u32 *vr, u32 n, u32 stk, u32 op, const CFun *other, const u32 *at) {
  u8 from[2][32];
  u32 pend[2] = {0, 0}, nr[2] = {0, 0}, late[2][32], lm[2] = {0, 0};
  for (u32 k = 0; k < n; k++) {
    u32 v = vr[k];
    const V *q = &c->v[v];
    u32 cl = q->cls, r = other ? at[k] : op == IR_RET ? result_reg(IR_CALL, cl, nr[cl]++) : arg_reg(op, cl, nr[cl]++);
    if (r >= 32) {
      room(c, 0);
      if (other) {
        c_store(c, other->arg[k], cl ? in_(c, v, FS0) : inz(c, v, S0), r - 32);
        continue;
      }
      slot_store(c, cl, cl ? in_(c, v, FS0) : inz(c, v, S0), stk);
      stk += 8;
    } else if (q->home >= 32) {
      late[cl][r] = v;
      lm[cl] |= 1u << r;
    } else if (q->home != r) {
      from[cl][r] = q->home;
      pend[cl] |= 1u << r;
    }
  }
  if (pend[0]) moves(c, from[0], pend[0], false);
  if (pend[1]) moves(c, from[1], pend[1], true);
  for (u32 cl = 0; cl < 2; cl++)
    for (u32 m = lm[cl]; m; m &= m - 1) {
      u32 r = (u32)__builtin_ctz(m);
      slow_in(c, late[cl][r], r);
    }
}

// Argument or result registers and slots from sp + stk on, into the homes of the vregs
static void moves_in(Cg *c, const u32 *vr, u32 n, u32 stk, u32 op) { // op: IR_NOP (parameters), IR_CALL, IR_RT
  u8 from[2][32];
  u32 pend[2] = {0, 0}, nr[2] = {0, 0}, late[2][32], lm[2] = {0, 0};
  for (u32 k = 0; k < n; k++) {
    u32 v = vr[k];
    const V *q = &c->v[v];
    u32 cl = q->cls, r = op == IR_NOP ? arg_reg(IR_CALL, cl, nr[cl]++) : result_reg(op, cl, nr[cl]++);
    if (r < 32) {
      if (q->home == H_SPILL)
        slot_store(c, cl, r, slot_off(c, q));
      else if (q->home < 32 && q->home != r) {
        from[cl][q->home] = (u8)r;
        pend[cl] |= 1u << q->home;
      }
      continue;
    }
    if (q->home < 32) {
      late[cl][q->home] = stk;
      lm[cl] |= 1u << q->home;
    } else if (q->home == H_SPILL) {
      room(c, 0);
      u32 t = cl ? FS0 : S0;
      slot_load(c, cl, t, stk);
      slot_store(c, cl, t, slot_off(c, q));
    }
    stk += 8;
  }
  if (pend[0]) moves(c, from[0], pend[0], false);
  if (pend[1]) moves(c, from[1], pend[1], true);
  for (u32 cl = 0; cl < 2; cl++)
    for (u32 m = lm[cl]; m; m &= m - 1) {
      u32 r = (u32)__builtin_ctz(m);
      slot_load(c, cl, r, late[cl][r]);
    }
}

static void emit_call(Cg *c, const Ins *in, u32 i) {
  const u32 *ex = c->f->extra + in->b;
  u32 na = in->c & 0xffff, nres = in->c >> 16, pos = 2 * i + 2, live[2] = {0, 0}, at[CFUN_ARGS];
  const CFun *other = in->op == IR_RT && in->a >= CFUN ? &g_cfuns[in->a - CFUN] : NULL;
  bool dead_end = noreturn(in);
  room(c, 2048 / sizeof(Unit));
  if (c->nsave && !dead_end) {
    for (; c->savepos < c->nsave; c->savepos++) {
      const V *q = &c->v[c->save[c->savepos]];
      if (q->start > pos) break;
      c->occ[q->cls][q->home] = c->save[c->savepos];
      c->savemask[q->cls] |= 1u << q->home;
    }
    for (u32 cl = 0; cl < 2; cl++)
      for (u32 m = c->savemask[cl]; m; m &= m - 1) {
        u32 r = (u32)__builtin_ctz(m);
        if (c->v[c->occ[cl][r]].end > pos) live[cl] |= 1u << r;
      }
    for (u32 k = 0; k < nres; k++) {
      const V *q = &c->v[ex[na + k]];
      if (q->home < 32) live[q->cls] &= ~(1u << q->home);
    }
    for (u32 cl = 0; cl < 2; cl++)
      for (u32 m = live[cl]; m; m &= m - 1) {
        u32 r = (u32)__builtin_ctz(m);
        slot_store(c, cl, r, slot_off(c, &c->v[c->occ[cl][r]]));
      }
  }
  if (other) c_places(other, at);
  moves_out(c, ex, na, 0, in->op, other, at);
  if (in->op == IR_CALL)
    call_image(c, in->a);
  else if (other)
    call_c(c, in->a - CFUN);
  else
    call_rt(c, in->a);
  if (dead_end) return;
  if (nres) {
    u32 nr[2] = {0, 0}, stk = 0;
    if (nres > ARGS_MIN)
      for (u32 k = 0; k < na; k++) {
        u32 cl = c->v[ex[k]].cls;
        stk += arg_reg(in->op, cl, nr[cl]++) >= 32 ? 8 : 0;
      }
    moves_in(c, ex + na, nres, stk, in->op);
  }
  for (u32 cl = 0; cl < 2; cl++)
    for (u32 m = live[cl]; m; m &= m - 1) {
      u32 r = (u32)__builtin_ctz(m);
      slot_load(c, cl, r, slot_off(c, &c->v[c->occ[cl][r]]));
    }
}

// ---------------------------------------------------------------- questions about the code
// Values an integer type holds, as bits without the sign: does every value of `from` fit `to`?
static bool always_fits(u32 from, u32 to) {
  u32 bf = from == T_BOOL ? 1 : (u32)ty_size(from) * 8, bt = to == T_BOOL ? 1 : (u32)ty_size(to) * 8;
  bool sf = ty_is_signed(from), st = ty_is_signed(to);
  return sf == st ? bf <= bt : !sf && bf < bt;
}

// Is control already going to `lab` when it falls through from instruction i?
static bool next_is(const IrFunc *f, u32 i, u32 lab) {
  for (i++; i < f->ncode; i++) {
    const Ins *in = &f->code[i];
    if (in->op == IR_LABEL) {
      if (in->a == lab) return true;
    } else if (in->op != IR_ENDLOOP && in->op != IR_LOOP && in->op != IR_NOP)
      return false;
  }
  return false;
}

// ---------------------------------------------------------------- the emitting pass
static void emit(Cg *c) {
  const IrFunc *f = c->f;
  const V *vs = c->v;
  prologue(c);
  moves_in(c, f->params, f->nparams, c->frame, IR_NOP);
  for (u32 i = 0, n = f->ncode; i < n; i++) {
    const Ins *in = &f->code[i];
    room(c, 0);
    u32 k = OPK[in->op];
    if (k & P) { // nothing to do for values that are never read or live inside their user
      u32 h = vs[in->dst].home;
      if (h == H_ALIAS) h = vs[dst(c, in)].home;
      if (h == H_DEAD || h == H_CONST) continue;
      if (h == H_FUSED) {
        if (in->op == IR_CMP) c->cc = compare(c, in);
        continue;
      }
    }
    switch (in->op) {
    case IR_NOP:
    case IR_LOOP:
    case IR_ENDLOOP: break;
    case IR_ICONST:
    case IR_FCONST:
    case IR_DATA:
    case IR_FNADDR: {
      u32 d = dst(c, in), r = dreg(c, d, vs[d].cls ? FS0 : S0);
      remat(c, in, r);
      out(c, d, r);
      break;
    }
    case IR_MOV: {
      if (vs[in->a].home == H_ALIAS) break; // written in place
      u32 d = dst(c, in);
      if (vs[d].home < 32) {
        slow_in(c, in->a, vs[d].home);
        break;
      }
      out(c, d, in_(c, in->a, vs[d].cls ? FS0 : S0));
      break;
    }
    case IR_BITS: bits(c, in); break;
    case IR_ADD: add_sub(c, in, false, in->fl & F_SAFE ? SAFE : TRAP); break;
    case IR_SUB: add_sub(c, in, true, in->fl & F_SAFE ? SAFE : TRAP); break;
    case IR_MUL:
      if (!fused(c, in->dst)) mul(c, in, in->fl & F_SAFE ? SAFE : TRAP);
      break;
    case IR_DIV: divide(c, in, false); break;
    case IR_REM: divide(c, in, true); break;
    case IR_ADDW: add_sub(c, in, false, WRAP); break;
    case IR_SUBW: add_sub(c, in, true, WRAP); break;
    case IR_MULW: mul(c, in, WRAP); break;
    case IR_ADDF: add_sub(c, in, false, FLAG); break;
    case IR_SUBF: add_sub(c, in, true, FLAG); break;
    case IR_MULF: mul(c, in, FLAG); break;
    case IR_MULHI: mul_high(c, in); break;
    case IR_MATCH: match(c, in); break;
    case IR_CLZ:
    case IR_CTZ:
    case IR_POPCNT: count_bits(c, in); break;
    case IR_NEG: negate(c, in); break;
    case IR_AND:
    case IR_OR:
    case IR_XOR: logic(c, in); break;
    case IR_NOT: not_(c, in); break;
    case IR_SHL:
    case IR_SHR:
      if (!fused(c, in->dst)) shift(c, in, in->op == IR_SHL);
      break;
    case IR_FADD:
    case IR_FSUB:
    case IR_FMUL:
    case IR_FDIV:
    case IR_FNEG:
    case IR_FABS:
    case IR_FSQRT:
    case IR_FFLOOR:
    case IR_FCEIL:
    case IR_FTRUNC: float_op(c, in); break;
    case IR_FMA:
    case IR_FMS: mul_add(c, in); break;
    case IR_CMP: set_bool(c, in); break;
    case IR_SEL: select_(c, in); break;
    case IR_CAST: cast(c, in, i); break;
    case IR_LD:
    case IR_LDX:
    case IR_ST:
    case IR_STX: access_(c, in); break;
    case IR_LEA: lea(c, in); break;
    case IR_PREFETCH: prefetch(c, in); break;
    case IR_BOUND: bound(c, in); break;
    case IR_TRAPIF: trap_if(c, in); break;
    case IR_TRAP: trap(c, in->c, in->line); break;
    case IR_GROW: grow(c, in, i); break;
    case IR_NEW: new_(c, in, i); break;
    case IR_DEL: del(c, in); break;
    case IR_CALL:
    case IR_RT: emit_call(c, in, i); break;
    case IR_LABEL: c->lab[in->a].off = here(c); break;
    case IR_JMP:
      if (!next_is(f, i, in->a)) jump(c, in, in->a);
      break;
    case IR_JCC:
    case IR_JNZ:
    case IR_JZ: i += cond_jump(c, in); break;
    case IR_SWITCH: jump_table(c, in); break;
    case IR_RET:
      moves_out(c, f->extra + in->b, in->c, c->frame + c->inargs, IR_RET, NULL, NULL);
      epilogue(c);
      break;
    }
  }
  emit_ool(c);
  emit_literals(c);
  for (u32 k = 0; k < c->nfix; k++) {
    const Fix *x = &c->fix[k];
    u32 off = c->lab[x->lab].off;
    if (off == NONE) abort(); // a jump to a label that does not exist
    if (x->base == NONE)
      patch(c, x->at, off);
    else {
      u32 distance = (off - x->base) * (u32)sizeof(Unit);
      memcpy(c->base + x->at, &distance, 4);
    }
  }
}

// ---------------------------------------------------------------- the whole function
void native_compile(CodeBuf *b, const IrFunc *f, uint32_t buf_index, CodeFn *res) {
  Cg *c = b->scratch;
  if (!c) {
    c = b->scratch = calloc(1, sizeof *c);
    if (!c) abort();
  }
  c->b = b;
  if (native_callee) f = expand(&c->inl, f, buf_index);
  if (ON(tidy) && survey(&c->t, f)) {
    tidy(&c->t, f, &c->tidied);
    f = &c->tidied;
  }
  c->f = f;
  if (f->nvreg > c->vcap) {
    free(c->v);
    c->v = NULL;
    c->vcap = 0;
    c->v = grow_tab(NULL, &c->vcap, f->nvreg, sizeof *c->v);
  }
  ENSURE(c->order, c->ordercap, f->nvreg);
  ENSURE(c->lab, c->labcap, f->nlabels);
  memset(c->v, 0, f->nvreg * sizeof *c->v);
  memset(c->lab, 0, f->nlabels * sizeof *c->lab);
  while (b->len & 15) b->code[b->len++] = 0;
  analyse(c);
  allocate(c);

  u32 rel = b->nrel;
  bool framed = c->framed;
  c->mode = first_mode(f);
  if (c->mode < native_test_mode) c->mode = native_test_mode;
  for (;; c->mode++) { // again only if some branch did not reach
    c->p = c->base = (Unit *)(void *)(b->code + b->len);
    if (b->code) c->lim = (Unit *)(void *)(b->code + b->cap) - SLACK;
    if (!b->code || c->p > c->lim) grow_code(c, 0);
    b->nrel = rel;
    c->nfix = c->nool = c->nlit = c->savepos = 0;
    c->savemask[0] = c->savemask[1] = 0;
    c->framed = framed;
    c->far = false;
    for (u32 k = 0; k < f->nlabels; k++) c->lab[k].off = NONE;
    emit(c);
    if (!c->far) break;
  }
  res->buf = buf_index;
  res->off = b->len;
  res->len = here(c) * (u32)sizeof(Unit);
  b->len += res->len;
}

void native_buf_free(CodeBuf *b) {
  Cg *c = b->scratch;
  if (c) {
    void *t[] = {c->v, c->order, c->lab, c->loops, c->lstk, c->cw, c->fix, c->ool, c->lit, c->slot_end, c->save};
    for (size_t k = 0; k < sizeof t / sizeof *t; k++) free(t[k]);
    tidy_free(&c->t);
    inl_free(&c->inl);
    free(c);
  }
  free(b->code);
  free(b->rel);
  *b = (CodeBuf){0};
}
