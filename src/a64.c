// a64.c - IR to arm64 machine code, built for compile speed.
//
// Three linear passes per function, all on tables that live in A64Buf.scratch and are reused:
//   analyse   one live interval per vreg, plus use counts, weights and register hints
//   allocate  linear scan in order of first assignment; also decides which values are folded away
//   emit      machine code; trap code and slow paths go behind the function body
//
// Registers while huz code runs:
//   x0-x15, v0-v7, v16-v28   free for values, lost in calls
//   x19-x27, v8-v15          free for values, kept by calls (saved by the function that uses them)
//   x16, x17, v29-v31        scratch inside one IR instruction
//   x30                      third scratch, but only once the frame has saved it
//   x28                      HuzCtx, x29 frame pointer, x18 never touched
// Arguments and results: the first 8 integers in x0-x7, the first 8 floats in v0-v7, the rest in 8
// byte slots at the caller's sp: first the stack arguments, then the stack results.
#include "backend.h"
#include "rt.h"
#include <arm_neon.h>
#include <stdlib.h>
#include <string.h>

#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t i32;
typedef int64_t i64;

// REL_CALL targets that are not functions but the shared slow paths native.c puts in every image.
// Both keep every register except x16, x17 and x30.
#define A64_STUB_NEW 0xfffffffeu  // x16 = bytes, a multiple of 16 -> x16 = block
#define A64_STUB_GROW 0xffffffffu // [sp] = ptr, cap, len, element size -> [sp] = ptr, cap

enum { S0 = 16, S1 = 17, CTX = 28, FP = 29, LR = 30, ZR = 31, SP = 31 };

enum { FS0 = 29, FS1 = 30, FS2 = 31 };

#define NONE 0xffffffffu

static const u32 CALLER[2] = {0x0000ffffu, 0x1fff00ffu};
static const u32 CALLEE[2] = {0x0ff80000u, 0x0000ff00u};

// Tests lower these to force spills everywhere. Bits are registers that may be handed out.
u32 a64_test_regs[2] = {NONE, NONE};
int a64_test_mode; // first branch mode to try, see Cg.mode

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

#include "a64_inline.h"
#include "a64_tidy.h"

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
} Fix; // branch, or table entry when base != NONE

typedef struct {
  u32 at, kind, arg, back;
} Ool; // out-of-line code: trap kind and line, or O_* and ins

typedef struct {
  u64 bits;
  u32 at, size;
} Lit;

enum { O_NEW = 64, O_GROW, O_MIN };

typedef struct {
  u32 *p, *lim, *base; // next instruction, soft limit, function start
  A64Buf *b;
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
  u32 savesz;                           // bytes for x29, x30 and callee-saved registers
  u32 frame;                            // all bytes between sp and the caller's sp
  u32 slots;                            // offset of the first stack slot from sp
  u32 inargs;                           // bytes of stack arguments this function receives
  u32 cc;                               // condition left in the flags by a fused compare
  u32 savepos, savemask[2], occ[2][32]; // which of them sits in each register at this point
  int mode; // 0: everything in reach, 1: no tbz, 2: conditional branches may be out of reach
  bool calls, framed, far;
  Inl inl;
  Tidy t;
  IrFunc tidied;
} Cg;

// ---------------------------------------------------------------- encoding helpers
enum { EQ, NE, HS, LO, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE };

enum { // x forms; clear bit 31 for w
  ADDI = 0x91000000u,
  ADDSI = 0xb1000000u,
  SUBI = 0xd1000000u,
  SUBSI = 0xf1000000u,
  ADDR = 0x8b000000u,
  ADDSR = 0xab000000u,
  SUBR = 0xcb000000u,
  SUBSR = 0xeb000000u,
  ANDI = 0x92000000u,
  ORRI = 0xb2000000u,
  EORI = 0xd2000000u,
  ANDSI = 0xf2000000u,
  ANDR = 0x8a000000u,
  ORRR = 0xaa000000u,
  EORR = 0xca000000u,
  ANDSR = 0xea000000u,
  ORNR = 0xaa200000u,
  SBFM = 0x93400000u,
  UBFM = 0xd3400000u,
  UDIV = 0x9ac00800u,
  SDIV = 0x9ac00c00u,
  LSLV = 0x9ac02000u,
  LSRV = 0x9ac02400u,
  ASRV = 0x9ac02800u,
  MADD = 0x9b000000u,
  MSUB = 0x9b008000u,
  SMULH = 0x9b407c00u,
  UMULH = 0x9bc07c00u,
  CSEL = 0x9a800000u,
  CSINC = 0x9a800400u,
  STRX = 0xf9000000u,
  LDRX = 0xf9400000u,
  STRD = 0xfd000000u,
  LDRD = 0xfd400000u,
  B_ = 0x14000000u,
  BL = 0x94000000u,
  BCC = 0x54000000u,
  CBZ = 0xb4000000u,
  CBNZ = 0xb5000000u,
  TBZ = 0x36000000u,
  TBNZ = 0x37000000u,
  BR = 0xd61f0000u,
  BLR = 0xd63f0000u,
  RETN = 0xd65f03c0u,
  W = 0x80000000u, // xor to turn an x form into the w form
};

static inline void E(Cg *c, u32 x) { *c->p++ = x; }

static inline void rrr(Cg *c, u32 op, u32 d, u32 n, u32 m) { E(c, op | m << 16 | n << 5 | d); }

static inline void rr(Cg *c, u32 op, u32 d, u32 n) { E(c, op | n << 5 | d); }

static inline u32 here(const Cg *c) { return (u32)(c->p - c->base); }

static inline void mov(Cg *c, u32 d, u32 s) {
  if (d != s) E(c, 0xaa0003e0u | s << 16 | d);
}

static inline void fmov(Cg *c, u32 d, u32 s) {
  if (d != s) E(c, 0x1e604000u | s << 5 | d);
}

static void __attribute__((noinline)) grow_code(Cg *c, u32 words) {
  A64Buf *b = c->b;
  size_t at = (size_t)((u8 *)c->p - b->code), start = (size_t)((u8 *)c->base - b->code);
  size_t need = at + (size_t)words * 4 + 16384, cap = b->cap ? b->cap : 1 << 16;
  while (cap < need) cap *= 2;
  if (cap > 0xfffffff0u) abort();
  b->code = realloc(b->code, cap);
  if (!b->code) abort();
  b->cap = (u32)cap;
  c->p = (u32 *)(void *)(b->code + at);
  c->base = (u32 *)(void *)(b->code + start);
  c->lim = (u32 *)(void *)(b->code + cap) - 2048;
}

// Every IR instruction may write 2048 words without asking; longer ones call this first.
static inline void room(Cg *c, u32 words) {
  if (UNLIKELY(c->p + words > c->lim)) grow_code(c, words);
}

// N:immr:imms of a bitmask immediate with bit 31 set, or 0 if x has no such form
static u32 bitmask(u64 x) {
  if (x == 0 || x == ~0ull) return 0;
  u32 size = 64;
  while (size > 2) { // smallest repeating element
    u32 h = size / 2;
    u64 m = (1ull << h) - 1;
    if ((x & m) != (x >> h & m)) break;
    size = h;
  }
  u64 mask = size == 64 ? ~0ull : (1ull << size) - 1;
  x &= mask;
  u64 inv = ~x & mask;
  u32 rot, ones;
  if (x & 1) { // the ones wrap around the element, or start at bit 0
    u32 lead = (u32)__builtin_clzll(inv) - (64 - size), trail = (u32)__builtin_ctzll(~x);
    ones = lead + trail;
    rot = lead ? size - lead : 0;
    u64 zeros = inv >> trail;
    if (zeros & (zeros + 1)) return 0;
  } else {
    rot = (u32)__builtin_ctzll(x);
    u64 run = x >> rot;
    if (run & (run + 1)) return 0;
    ones = (u32)__builtin_popcountll(run);
  }
  u32 immr = (size - rot) & (size - 1);
  u32 imms = (~(size * 2 - 1) & 0x3f) | (ones - 1);
  return (size == 64 ? 1u << 12 : 0) | immr << 6 | imms | 1u << 31;
}

static void movi(Cg *c, u32 d, u64 x) {
  if (x < 0x10000) {
    E(c, 0xd2800000u | (u32)x << 5 | d);
    return;
  }
  if (~x < 0x10000) {
    E(c, 0x92800000u | (u32)~x << 5 | d);
    return;
  }
  u32 zero = 0, ones = 0;
  for (u32 k = 0; k < 4; k++) {
    u32 h = (u32)(x >> (16 * k)) & 0xffff;
    zero += h == 0;
    ones += h == 0xffff;
  }
  if (zero < 3 && ones < 3) {
    u32 bm = bitmask(x);
    if (bm) {
      E(c, ORRI | (bm & 0x1fff) << 10 | ZR << 5 | d);
      return;
    }
  }
  bool neg = ones > zero, first = true;
  u32 skip = neg ? 0xffff : 0;
  for (u32 k = 0; k < 4; k++) {
    u32 h = (u32)(x >> (16 * k)) & 0xffff;
    if (h == skip) continue;
    if (first)
      E(c, (neg ? 0x92800000u : 0xd2800000u) | k << 21 | ((neg ? ~h : h) & 0xffff) << 5 | d);
    else
      E(c, 0xf2800000u | k << 21 | h << 5 | d);
    first = false;
  }
}

static inline bool arith_imm(i64 k) {
  u64 m = k < 0 ? 0 - (u64)k : (u64)k;
  return m < 4096 || (!(m & 0xfff) && m < 1u << 24);
}

// d = n op k with op one of ADDI ADDSI SUBI SUBSI. The flags are those of the operation as written.
static inline bool alu_imm(Cg *c, u32 op, u32 d, u32 n, i64 k) {
  u64 m = (u64)k;
  if (k < 0) {
    m = 0 - m;
    op ^= 0x40000000u;
  }
  if (m < 4096) {
    E(c, op | (u32)m << 10 | n << 5 | d);
    return true;
  }
  if (!(m & 0xfff) && m < 1u << 24) {
    E(c, op | 1u << 22 | (u32)(m >> 12) << 10 | n << 5 | d);
    return true;
  }
  return false;
}

// d = n + k for any k; t is a free register that may equal d but not n. n may be sp.
static void add_any(Cg *c, u32 d, u32 n, i64 k, u32 t) {
  if (k == 0 && n != SP) {
    mov(c, d, n);
    return;
  }
  if (alu_imm(c, ADDI, d, n, k)) return;
  u64 m = k < 0 ? 0 - (u64)k : (u64)k;
  if (m < 1u << 24) {
    u32 op = k < 0 ? SUBI : ADDI;
    E(c, op | 1u << 22 | (u32)(m >> 12) << 10 | n << 5 | d);
    E(c, op | (u32)(m & 0xfff) << 10 | d << 5 | d);
    return;
  }
  movi(c, t, (u64)k);
  E(c, 0x8b206000u | t << 16 | n << 5 | d); // add d, n, t, uxtx: n may be sp
}

static inline void lsl_imm(Cg *c, u32 d, u32 n, u32 s) {
  E(c, UBFM | ((64 - s) & 63) << 16 | (63 - s) << 10 | n << 5 | d);
}

static inline void lsr_imm(Cg *c, u32 d, u32 n, u32 s) { E(c, UBFM | s << 16 | 63 << 10 | n << 5 | d); }

static inline void asr_imm(Cg *c, u32 d, u32 n, u32 s) { E(c, SBFM | s << 16 | 63 << 10 | n << 5 | d); }

// Bring the low bits of s into the canonical form of type ty.
static void canon(Cg *c, u32 ty, u32 d, u32 s) {
  switch (ty) {
  case T_I32: E(c, 0x93407c00u | s << 5 | d); return; // sxtw
  case T_I16: E(c, 0x93403c00u | s << 5 | d); return;
  case T_I8: E(c, 0x93401c00u | s << 5 | d); return;
  case T_U32: E(c, 0x2a0003e0u | s << 16 | d); return; // mov w, w
  case T_U16: E(c, 0x53003c00u | s << 5 | d); return;
  case T_U8: E(c, 0x53001c00u | s << 5 | d); return;
  case T_BOOL: E(c, 0x12000000u | s << 5 | d); return; // and w, w, #1
  default: mov(c, d, s);
  }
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

// Flags of comparing r with the canonical form of its low bits: EQ means r fits the narrow type ty.
static void cmp_fits(Cg *c, u32 ty, u32 r) {
  static const u8 EXT[T_COUNT] = {[T_I32] = 6, [T_U32] = 2, [T_I16] = 5, [T_U16] = 1, [T_I8] = 4, [T_U8] = 0};
  E(c, 0xeb20001fu | r << 16 | (u32)EXT[ty] << 13 | r << 5);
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

// Can this operand be a constant that has no register?
static bool folds(const Cg *c, const Ins *in, const V *q, u32 which) {
  if (in->op == IR_MOV) return true;
  if (q->flags & VF_FLT) {
    const Ins *d = &c->f->code[q->def];
    return which == B && (in->op == IR_CMP || in->op == IR_JCC) && !d->b && !(d->c << 1);
  }
  if (!(q->flags & VF_INT)) return false;
  i64 k = cval(c, q);
  switch (in->op) {
  case IR_ADD:
  case IR_SUB:
  case IR_ADDW:
  case IR_SUBW:
  case IR_ADDF:
  case IR_SUBF:
  case IR_CMP:
  case IR_JCC:
  case IR_BOUND: return which == B && arith_imm(k);
  case IR_AND:
  case IR_OR:
  case IR_XOR: return which == B && bitmask((u64)k);
  case IR_SHL:
  case IR_SHR: return which == B;
  case IR_LDX:
  case IR_LEA: return which == B && k == (i32)k;
  case IR_STX: return which == B ? k == (i32)k : which == C && k == 0;
  case IR_ST: return which == B && k == 0;
  case IR_MUL:
  case IR_MULW:
  case IR_DIV:
  case IR_REM: return which == B && pow2(k);
  case IR_SEL: return which != A && k == 0;
  default: return false;
  }
}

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
    u32 r = nr[q->cls]++;
    q->start = q->end = q->ndef = 1;
    q->def = NONE;
    q->w = W0;
    if (r < 8)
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
        u32 na = in->c & 0xffff, nres = in->c >> 16;
        nr[0] = nr[1] = nstk = 0;
        for (u32 j = 0; j < na; j++) {
          u32 v = ex[j], cl = vty[v] >= T_F64, r = nr[cl]++;
          USE(v, 0);
          if (r >= 8)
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
          u32 v = ex[na + j], cl = vty[v] >= T_F64, r = nr[cl]++;
          u32 over = vs[v].start ? vs[v].over : NONE;
          DEF(v);
          if (vs[v].over == over) vs[v].over++; // else the hole has counted this call
          if (r >= 8)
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
          u32 v = f->extra[in->b + j], cl = vty[v] >= T_F64, r = nr[cl]++;
          USE(v, 0);
          if (r < 8 && !vs[v].hint) vs[v].hint = (u8)(r + 1);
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

// ---------------------------------------------------------------- register allocation
// Registers whose current interval ended before `start`
static inline u32 free_regs(const u32 *rend, u32 start) {
  uint32x4_t s = vdupq_n_u32(start);
  uint16x8_t a = vcombine_u16(vmovn_u32(vcgtq_u32(s, vld1q_u32(rend))), vmovn_u32(vcgtq_u32(s, vld1q_u32(rend + 4))));
  uint16x8_t b =
      vcombine_u16(vmovn_u32(vcgtq_u32(s, vld1q_u32(rend + 8))), vmovn_u32(vcgtq_u32(s, vld1q_u32(rend + 12))));
  uint16x8_t d =
      vcombine_u16(vmovn_u32(vcgtq_u32(s, vld1q_u32(rend + 16))), vmovn_u32(vcgtq_u32(s, vld1q_u32(rend + 20))));
  uint16x8_t e =
      vcombine_u16(vmovn_u32(vcgtq_u32(s, vld1q_u32(rend + 24))), vmovn_u32(vcgtq_u32(s, vld1q_u32(rend + 28))));
  static const u8 BIT[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
  uint8x16_t m = vld1q_u8(BIT);
  uint8x16_t lo = vandq_u8(vcombine_u8(vmovn_u16(a), vmovn_u16(b)), m);
  uint8x16_t hi = vandq_u8(vcombine_u8(vmovn_u16(d), vmovn_u16(e)), m);
  uint8x16_t t = vpaddq_u8(lo, hi);
  t = vpaddq_u8(t, t);
  t = vpaddq_u8(t, t);
  return vgetq_lane_u32(vreinterpretq_u32_u8(t), 0);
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

// v is assigned once, by instruction d, and read once, by the instruction after it. Can its value stay
// out of a register? Emission relies on the exact cases accepted here.
static u32 fuse(const Cg *c, const V *q, u32 v) {
  const Ins *d = &c->f->code[q->def], *u = d + 1;
  bool wide = ty_size(d->ty) == 8;
  i64 k;
  if (d->op >= IR_MUL && d->op <= IR_SHR && !(u->fl & F_IMM) && (OPK[u->op] & (A | B)) == (A | B))
    if (c->v[u->a == v ? u->b : u->a].home == H_CONST) return 0; // it would need a register
  if (u->op == IR_MOV)
    return (OPK[d->op] & (D | C | X)) == D || d->op == IR_MOV || d->op == IR_SEL || d->op == IR_FMA || d->op == IR_FMS
               ? H_ALIAS
               : 0;
  switch (d->op) {
  case IR_CMP:
    if (u->op == IR_JNZ || u->op == IR_JZ || u->op == IR_TRAPIF) return H_FUSED;
    if (u->op == IR_SEL && u->a == v) return H_FUSED;
    if ((u->op == IR_AND || u->op == IR_OR) && u->ty == T_BOOL && !(u->fl & F_IMM)) return H_FUSED;
    return 0;
  case IR_AND: // the only one here whose own operands may be folded: one step at a time
    if (c->v[d->a].home == H_FUSED || (!(d->fl & F_IMM) && c->v[d->b].home == H_FUSED)) return 0;
    if (u->op == IR_JNZ || u->op == IR_JZ) return H_FUSED;
    return u->op == IR_JCC && u->a == v && (u->fl & F_IMM) && u->b == 0 && u->x <= CC_NE ? H_FUSED : 0;
  case IR_FMUL:
    return (u->op == IR_FADD || u->op == IR_FSUB) && (d->fl & u->fl & F_RELAX) && d->ty == u->ty ? H_FUSED : 0;
  case IR_SHL:
  case IR_SHR:
    if (!wide || !bconst(c, d, &k) || (u64)k > 63 || ty_size(u->ty) != 8 || (u->fl & F_IMM)) return 0;
    if (u->op == IR_AND || u->op == IR_OR || u->op == IR_XOR || u->op == IR_ADD || u->op == IR_ADDW) return H_FUSED;
    return (u->op == IR_SUB || u->op == IR_SUBW) && u->b == v ? H_FUSED : 0;
  case IR_MUL:
  case IR_MULW:
    if (!wide || (d->op == IR_MUL && !(d->fl & F_SAFE)) || ty_size(u->ty) != 8 || (u->fl & F_IMM)) return 0;
    if (bconst(c, d, &k) && pow2(k)) { // a shifted operand
      if (u->op == IR_ADD || u->op == IR_ADDW) return H_FUSED;
      return (u->op == IR_SUB || u->op == IR_SUBW) && u->b == v ? H_FUSED : 0;
    }
    if (u->op == IR_ADDW || (u->op == IR_ADD && (u->fl & F_SAFE))) return H_FUSED;
    return (u->op == IR_SUBW || (u->op == IR_SUB && (u->fl & F_SAFE))) && u->b == v ? H_FUSED : 0;
  }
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
  c->framed = true; // a third scratch register may be needed around it
}

static void allocate(Cg *c) {
  V *vs = c->v;
  u32 rend[2][32], rv[2][32], used[2] = {0, 0}, avail[2];
  for (u32 cl = 0; cl < 2; cl++) {
    avail[cl] = (CALLER[cl] | CALLEE[cl]) & a64_test_regs[cl];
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
      u32 h = fuse(c, q, v);
      if (h) {
        q->home = (u8)h;
        continue;
      }
    }
    u32 cl = q->cls, cross = q->ce - q->cs - q->over, r, m;
    float w = (float)q->w * (konst ? 0.5f : 1.0f);
    // Price of one more callee-saved register: a store and a load, or nearly nothing if it completes a pair
    float fresh = used[cl] && __builtin_popcount(used[cl]) & 1 ? 0.5f * W0 : 2.0f * W0;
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
        u32 hi = m & (cl ? 0xffff0000u : 0xff00u);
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
        u32 hi = m & (cl ? 0xffff0000u : 0xff00u);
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
static void reloc(Cg *c, u32 kind, u32 target) {
  A64Buf *b = c->b;
  ENSURE(b->rel, b->relcap, b->nrel + 1);
  b->rel[b->nrel++] = (A64Rel){(u32)((u8 *)c->p - b->code), kind, target};
}

// Load or store 8 bytes (LDRX STRX LDRD STRD) at sp + off
static void sp_mem(Cg *c, u32 op, u32 r, u32 off) {
  if (LIKELY(off <= 32760)) {
    E(c, op | (off >> 3) << 10 | SP << 5 | r);
    return;
  }
  u32 t = c->framed ? LR : S1;
  add_any(c, t, SP, off & ~4095u, t);
  E(c, op | (off & 4095) >> 3 << 10 | t << 5 | r);
}

static inline u32 slot_off(const Cg *c, const V *q) { return c->slots + q->slot * 8; }

static void fconst(Cg *c, u32 r, u32 ty, u64 bits) {
  if (ty == T_F32) {
    double d;
    memcpy(&d, &bits, 8);
    float f = (float)d;
    u32 b;
    memcpy(&b, &f, 4);
    u32 e = b >> 25 & 0x3f;
    if (b && !(b & 0x7ffff) && (e == 0x20 || e == 0x1f)) {
      E(c, 0x1e201000u | (b >> 31 << 7 | (e == 0x1f ? 0x40 : 0) | (b >> 19 & 0x3f)) << 13 | r);
      return;
    }
    bits = b;
  } else {
    u32 e = bits >> 54 & 0x1ff;
    if (!(bits << 16) && (e == 0x100 || e == 0xff)) {
      E(c, 0x1e601000u | ((u32)(bits >> 63) << 7 | (e == 0xff ? 0x40 : 0) | (bits >> 48 & 0x3f)) << 13 | r);
      return;
    }
  }
  if (!bits) {
    E(c, 0x2f00e400u | r);
    return;
  } // movi d, #0
  u32 op = ty == T_F32 ? 0x1c000000u : 0x5c000000u; // ldr s/d, literal
  if (c->mode == 2) {                               // the pool may be out of reach: put the number right here
    E(c, op | 2 << 5 | r);
    E(c, B_ | (ty == T_F32 ? 2 : 3));
    E(c, (u32)bits);
    if (ty != T_F32) E(c, (u32)(bits >> 32));
    return;
  }
  ENSURE(c->lit, c->litcap, c->nlit + 1);
  c->lit[c->nlit++] = (Lit){bits, here(c), ty == T_F32 ? 1 : 2};
  E(c, op | r);
}

// The value of constant instruction d in register r
static void remat(Cg *c, const Ins *d, u32 r) {
  switch (d->op) {
  case IR_ICONST: movi(c, r, (u64)canon_val(d->ty, (i64)((u64)d->c << 32 | d->b))); return;
  case IR_FCONST: fconst(c, r, d->ty, (u64)d->c << 32 | d->b); return;
  case IR_DATA:
  case IR_FNADDR:
    reloc(c, d->op == IR_DATA ? REL_DATA : REL_FN, d->op == IR_DATA ? d->b : d->a);
    E(c, 0x90000000u | r);
    E(c, ADDI | r << 5 | r);
    return;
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
    sp_mem(c, q->cls ? LDRD : LDRX, r, slot_off(c, q));
  else if (q->home == H_CONST)
    remat(c, &c->f->code[q->def], r);
  return r;
}

// Register that holds v; a vreg without one is brought into scr
static inline u32 in_(Cg *c, u32 v, u32 scr) {
  u32 h = c->v[v].home;
  return LIKELY(h < 32) ? h : slow_in(c, v, scr);
}

// The same, but a constant 0 is xzr. Only where the encoding means xzr by 31.
static inline u32 inz(Cg *c, u32 v, u32 scr) {
  const V *q = &c->v[v];
  if (LIKELY(q->home < 32)) return q->home;
  if (q->home == H_CONST && (q->flags & VF_INT) && cval(c, q) == 0) return ZR;
  return slow_in(c, v, scr);
}

static inline u32 dst(const Cg *c, const Ins *in) { // vreg that in really writes
  u32 d = in->dst;
  while (UNLIKELY(c->v[d].home == H_ALIAS)) d = (++in)->dst;
  return d;
}

static inline u32 dreg(const Cg *c, u32 v, u32 scr) {
  u32 h = c->v[v].home;
  return LIKELY(h < 32) ? h : scr;
}

static inline void out(Cg *c, u32 v, u32 r) { // v has been computed in r
  const V *q = &c->v[v];
  if (UNLIKELY(q->home == H_SPILL)) sp_mem(c, q->cls ? STRD : STRX, r, slot_off(c, q));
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

// ---------------------------------------------------------------- branches and out-of-line code
static inline u32 inverted(u32 x) { return x >> 24 == BCC >> 24 ? x ^ 1 : x ^ 1u << 24; }

static inline bool far_reaching(u32 x) { return (x & 0x7c000000u) == B_; }

// Branch x, its displacement still 0, to a label
static void br_to(Cg *c, u32 x, u32 lab) {
  u32 off = c->lab[lab].off;
  bool cond = !far_reaching(x);
  if (off != NONE) {
    i64 d = (i64)off - here(c);
    if (!cond) {
      E(c, x | ((u32)d & 0x3ffffff));
      return;
    }
    u32 bits = (x & 0x7e000000u) == TBZ ? 14 : 19;
    if (d >= -(1ll << (bits - 1))) {
      E(c, x | ((u32)d & ((1u << bits) - 1)) << 5);
      return;
    }
    E(c, inverted(x) | 2 << 5);
    E(c, B_ | ((u32)(d - 1) & 0x3ffffff));
    return;
  }
  if (cond && c->mode == 2) {
    E(c, inverted(x) | 2 << 5);
    x = B_;
  }
  ENSURE(c->fix, c->fixcap, c->nfix + 1);
  c->fix[c->nfix++] = (Fix){here(c), lab, NONE};
  E(c, x);
}

static void patch(Cg *c, u32 at, u32 target) {
  u32 *p = c->base + at, x = *p;
  i64 d = (i64)target - at;
  if (far_reaching(x)) {
    *p = x | ((u32)d & 0x3ffffff);
    return;
  }
  u32 bits = (x & 0x7e000000u) == TBZ ? 14 : 19;
  if (d >= 1ll << (bits - 1) || d < -(1ll << (bits - 1))) {
    c->far = true;
    return;
  }
  *p = x | ((u32)d & ((1u << bits) - 1)) << 5;
}

// Branch x goes to code behind the function
static void ool(Cg *c, u32 x, u32 kind, u32 arg) {
  if (c->mode == 2 && !far_reaching(x)) {
    E(c, inverted(x) | 2 << 5);
    x = B_;
  }
  ENSURE(c->ool, c->oolcap, c->nool + 1);
  c->ool[c->nool++] = (Ool){here(c), kind, arg, 0};
  E(c, x);
}

static inline void trap_if(Cg *c, u32 cond, u32 kind, const Ins *in) { ool(c, BCC | cond, kind, in->line); }

static void emit_ool(Cg *c) {
  struct {
    u32 line, off, tail;
  } seen[TRAP_COUNT];

  memset(seen, 0, sizeof seen);
  for (u32 k = 0; k < c->nool; k++) {
    room(c, 0);
    const Ool o = c->ool[k];
    if (o.kind < TRAP_COUNT) {
      if (seen[o.kind].tail && seen[o.kind].line == o.arg) {
        patch(c, o.at, seen[o.kind].off);
        continue;
      }
      seen[o.kind].line = o.arg;
      seen[o.kind].off = here(c);
      patch(c, o.at, here(c));
      movi(c, 1, o.arg);
      if (seen[o.kind].tail) {
        E(c, B_ | ((seen[o.kind].tail - here(c)) & 0x3ffffff));
        continue;
      }
      seen[o.kind].tail = here(c);
      movi(c, 0, o.kind);
      E(c, LDRX | (u32)RT_trap << 10 | CTX << 5 | S0);
      E(c, BLR | S0 << 5);
      continue;
    }
    const Ins *in = &c->f->code[o.arg];
    patch(c, o.at, here(c));
    if (o.kind == O_MIN) { // float to i64 gave MIN or MAX: fine only if the float is exactly -2^63
      u32 fa = dreg(c, in->a, FS0), s = in->x == T_F32 ? 0x00400000u : 0;
      movi(c, S1, s ? 0xdf000000u : 0xc3e0000000000000ull);
      rr(c, s ? 0x1e270000u : 0x9e670000u, FS1, S1); // fmov s, w or fmov d, x
      E(c, (0x1e602000u ^ s) | FS1 << 16 | fa << 5);
      E(c, BCC | 2 << 5 | NE);
      E(c, B_ | ((o.back - here(c)) & 0x3ffffff));
      movi(c, 1, in->line);
      movi(c, 0, TRAP_CAST);
      E(c, LDRX | (u32)RT_trap << 10 | CTX << 5 | S0);
      E(c, BLR | S0 << 5);
      continue;
    }
    if (!c->framed) E(c, 0xf81f0ffeu); // str x30, [sp, #-16]!
    if (o.kind == O_NEW) {
      u32 d = dreg(c, dst(c, in), S0);
      movi(c, S0, (in->c + 15) / 16 * 16);
      reloc(c, REL_CALL, A64_STUB_NEW);
      E(c, BL);
      mov(c, d, S0);
    } else {
      u32 a = in_(c, in->a, S0), b = in_(c, in->b, S1);
      E(c, 0xa9be0000u | b << 10 | SP << 5 | a); // stp a, b, [sp, #-32]!
      const V *q = &c->v[in->c];
      u32 n = q->home < 32 ? q->home : S0;
      if (q->home == H_SPILL)
        sp_mem(c, LDRX, S0, slot_off(c, q) + 32);
      else if (q->home == H_CONST)
        remat(c, &c->f->code[q->def], S0);
      movi(c, S1, in->dst);
      E(c, 0xa9010000u | S1 << 10 | SP << 5 | n); // stp n, x17, [sp, #16]
      reloc(c, REL_CALL, A64_STUB_GROW);
      E(c, BL);
      a = dreg(c, in->a, S0);
      b = dreg(c, in->b, S1);
      E(c, 0xa8c20000u | b << 10 | SP << 5 | a); // ldp a, b, [sp], #32
      out(c, in->a, a);
      out(c, in->b, b);
    }
    if (!c->framed) E(c, 0xf84107feu); // ldr x30, [sp], #16
    E(c, B_ | ((o.back - here(c)) & 0x3ffffff));
  }
}

static void emit_literals(Cg *c) {
  if (!c->nlit) return;
  if (here(c) & 1) E(c, 0);
  for (u32 words = 2; words; words--) { // the 8-byte ones first, they need alignment

    struct {
      u64 bits;
      u32 at;
    } seen[16];

    u32 n = 0;
    for (u32 k = 0; k < c->nlit; k++) {
      const Lit *l = &c->lit[k];
      if (l->size != words) continue;
      u32 to = NONE;
      for (u32 j = 0; j < n && j < 16; j++)
        if (seen[j].bits == l->bits) to = seen[j].at;
      if (to == NONE) {
        room(c, 0);
        to = here(c);
        seen[n & 15].bits = l->bits;
        seen[n++ & 15].at = to;
        E(c, (u32)l->bits);
        if (words == 2) E(c, (u32)(l->bits >> 32));
      }
      patch(c, l->at, to);
    }
  }
}

// ---------------------------------------------------------------- moves, calls and the frame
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

// Values into argument or result registers, and into 8-byte slots from sp + stk on
static void moves_out(Cg *c, const u32 *vr, u32 n, u32 stk) {
  u8 from[2][32];
  u32 pend[2] = {0, 0}, nr[2] = {0, 0}, late[2][8], lm[2] = {0, 0};
  for (u32 k = 0; k < n; k++) {
    u32 v = vr[k];
    const V *q = &c->v[v];
    u32 cl = q->cls, r = nr[cl]++;
    if (r >= 8) {
      room(c, 0);
      sp_mem(c, cl ? STRD : STRX, cl ? in_(c, v, FS0) : inz(c, v, S0), stk);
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
static void moves_in(Cg *c, const u32 *vr, u32 n, u32 stk) {
  u8 from[2][32];
  u32 pend[2] = {0, 0}, nr[2] = {0, 0}, late[2][32], lm[2] = {0, 0};
  for (u32 k = 0; k < n; k++) {
    u32 v = vr[k];
    const V *q = &c->v[v];
    u32 cl = q->cls, r = nr[cl]++;
    if (r < 8) {
      if (q->home == H_SPILL)
        sp_mem(c, cl ? STRD : STRX, r, slot_off(c, q));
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
      sp_mem(c, cl ? LDRD : LDRX, t, stk);
      sp_mem(c, cl ? STRD : STRX, t, slot_off(c, q));
    }
    stk += 8;
  }
  if (pend[0]) moves(c, from[0], pend[0], false);
  if (pend[1]) moves(c, from[1], pend[1], true);
  for (u32 cl = 0; cl < 2; cl++)
    for (u32 m = lm[cl]; m; m &= m - 1) {
      u32 r = (u32)__builtin_ctz(m);
      sp_mem(c, cl ? LDRD : LDRX, r, late[cl][r]);
    }
}

// Callee-saved registers in pairs behind x29, x30
static void saved_regs(Cg *c, bool load) {
  u32 off = 16;
  for (u32 cl = 0; cl < 2; cl++) {
    u32 pair = cl ? 0x6d000000u : 0xa9000000u, one = cl ? STRD : STRX;
    if (load) {
      pair |= 1u << 22;
      one |= 1u << 22;
    }
    for (u32 m = c->saved[cl]; m; off += 16) {
      u32 a = (u32)__builtin_ctz(m);
      m &= m - 1;
      if (m) {
        u32 b = (u32)__builtin_ctz(m);
        m &= m - 1;
        E(c, pair | off / 8 << 15 | b << 10 | SP << 5 | a);
      } else {
        E(c, one | off / 8 << 10 | SP << 5 | a);
      }
    }
  }
}

static void prologue(Cg *c) {
  u32 ni = (u32)__builtin_popcount(c->saved[0]), nf = (u32)__builtin_popcount(c->saved[1]);
  c->framed = c->framed || c->calls || ni || nf;
  c->savesz = c->frame = 0;
  if (!c->framed) return;
  c->savesz = 16 + (ni + 1) / 2 * 16 + (nf + 1) / 2 * 16;
  u32 rest = c->outsz + (c->nslot + 1) / 2 * 16;
  c->frame = c->savesz + rest;
  c->slots = c->outsz;
  if (!c->outsz && c->frame <= 504) { // small: everything with one change of sp, slots on top
    c->slots = c->savesz;
    c->savesz = c->frame;
    rest = 0;
  }
  E(c, 0xa9800000u | ((0 - c->savesz / 8) & 127) << 15 | LR << 10 | SP << 5 | FP); // stp x29, x30, [sp, #-savesz]!
  saved_regs(c, false);
  E(c, ADDI | SP << 5 | FP); // mov x29, sp
  // Touch every page of a big frame in order, so that a stack overflow hits the guard page
  u32 pages = rest / 16384;
  if (pages > 8) {
    movi(c, S0, pages);
    E(c, SUBI | 1u << 22 | 4 << 10 | SP << 5 | SP);
    E(c, STRX | SP << 5 | ZR);
    E(c, SUBSI | 1 << 10 | S0 << 5 | S0);
    E(c, BCC | ((0u - 3) & 0x7ffff) << 5 | NE);
  } else {
    for (u32 k = 0; k < pages; k++) {
      E(c, SUBI | 1u << 22 | 4 << 10 | SP << 5 | SP);
      E(c, STRX | SP << 5 | ZR);
    }
  }
  rest -= pages * 16384;
  if (rest) add_any(c, SP, SP, -(i64)rest, S0);
}

static void epilogue(Cg *c) {
  if (c->framed) {
    if (c->frame != c->savesz) E(c, ADDI | FP << 5 | SP); // mov sp, x29
    saved_regs(c, true);
    E(c, 0xa8c00000u | (c->savesz / 8) << 15 | LR << 10 | SP << 5 | FP); // ldp x29, x30, [sp], #savesz
  }
  E(c, RETN);
}

static void emit_call(Cg *c, const Ins *in, u32 i) {
  const u32 *ex = c->f->extra + in->b;
  u32 na = in->c & 0xffff, nres = in->c >> 16, pos = 2 * i + 2, live[2] = {0, 0};
  bool dead_end = noreturn(in);
  room(c, 512);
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
        sp_mem(c, cl ? STRD : STRX, r, slot_off(c, &c->v[c->occ[cl][r]]));
      }
  }
  moves_out(c, ex, na, 0);
  if (in->op == IR_CALL) {
    reloc(c, REL_CALL, in->a);
    E(c, BL);
  } else {
    E(c, LDRX | in->a << 10 | CTX << 5 | S0);
    E(c, BLR | S0 << 5);
  }
  if (dead_end) return;
  if (nres) {
    u32 nr[2] = {0, 0}, stk = 0;
    if (nres > 8)
      for (u32 k = 0; k < na; k++) stk += nr[c->v[ex[k]].cls]++ >= 8 ? 8 : 0;
    moves_in(c, ex + na, nres, stk);
  }
  for (u32 cl = 0; cl < 2; cl++)
    for (u32 m = live[cl]; m; m &= m - 1) {
      u32 r = (u32)__builtin_ctz(m);
      sp_mem(c, cl ? LDRD : LDRX, r, slot_off(c, &c->v[c->occ[cl][r]]));
    }
}

// ---------------------------------------------------------------- integer arithmetic
enum { SAFE, WRAP, TRAP, FLAG }; // what an op does about overflow

static void overflowed(Cg *c, const Ins *in, u32 how, u32 cond) { // cond holds if it happened
  if (how == TRAP) {
    trap_if(c, cond, TRAP_OVERFLOW, in);
    return;
  }
  u32 f = in_(c, in->c, S1);
  E(c, CSINC | ZR << 16 | (cond ^ 1) << 12 | f << 5 | f); // f = overflow ? 0 + 1 : f
  out(c, in->c, f);
}

// Is m a shift by a constant (or a multiplication by a power of two) folded into its user?
static bool shift_of(const Cg *c, const Ins *m, u32 *type, u32 *by) {
  i64 k;
  if (m->op == IR_SHL || m->op == IR_SHR) {
    bconst(c, m, &k);
    *type = m->op == IR_SHL ? 0 : ty_is_signed(m->ty) ? 2 : 1;
    *by = (u32)k;
    return true;
  }
  if ((m->op == IR_MUL || m->op == IR_MULW) && bconst(c, m, &k) && pow2(k)) {
    *type = 0;
    *by = (u32)__builtin_ctzll((u64)k);
    return true;
  }
  return false;
}

static u32 factor(Cg *c, const Ins *in, u32 scr) { // operand b in a register, constant or not
  i64 k;
  if (!(in->fl & F_IMM)) return in_(c, in->b, scr);
  bconst(c, in, &k);
  movi(c, scr, (u64)k);
  return scr;
}

static void add_sub(Cg *c, const Ins *in, bool sub, u32 how) {
  u32 ty = in->ty, d = dst(c, in), rd = dreg(c, d, S0);
  bool wide = ty_size(ty) == 8, flags = how >= TRAP && (wide || ty == T_U32);
  if (fused(c, in->a) || (!(in->fl & F_IMM) && fused(c, in->b))) {
    const Ins *m = in - 1;
    u32 other = fused(c, in->a) ? in->b : in->a, type, by;
    if (shift_of(c, m, &type, &by)) {
      u32 rm = in_(c, m->a, S0), rn = in_(c, other, S1);
      u32 op = sub ? (flags ? SUBSR : SUBR) : flags ? ADDSR : ADDR;
      E(c, op | type << 22 | rm << 16 | by << 10 | rn << 5 | rd);
    } else {
      u32 x = in_(c, m->a, S0), y = factor(c, m, S1), z = in_(c, other, LR);
      E(c, (sub ? MSUB : MADD) | y << 16 | z << 10 | x << 5 | rd);
    }
  } else {
    u32 ra = in_(c, in->a, S0), w = ty == T_U32 && how != SAFE ? W : 0;
    i64 k;
    bool con = bconst(c, in, &k);
    u32 op = sub ? (flags ? SUBSI : SUBI) : flags ? ADDSI : ADDI;
    if (!con || !alu_imm(c, op ^ w, rd, ra, k)) {
      u32 rb = factor(c, in, S1);
      op = sub ? (flags ? SUBSR : SUBR) : flags ? ADDSR : ADDR;
      rrr(c, op ^ w, rd, ra, rb);
    }
  }
  if (flags) {
    overflowed(c, in, how, ty_is_signed(ty) ? VS : sub ? LO : HS);
  } else if (!wide && how >= TRAP) {
    cmp_fits(c, ty, rd);
    overflowed(c, in, how, NE);
    if (how == FLAG) canon(c, ty, rd, rd);
  } else if (!wide && how == WRAP && ty != T_U32) {
    canon(c, ty, rd, rd);
  }
  out(c, d, rd);
}

static void mul(Cg *c, const Ins *in, u32 how) {
  u32 ty = in->ty, d = dst(c, in), rd = dreg(c, d, S0), ra = in_(c, in->a, S0);
  bool wide = ty_size(ty) == 8, sg = ty_is_signed(ty);
  i64 k;
  bool con = bconst(c, in, &k);
  if (con && pow2(k) && how <= WRAP) {
    lsl_imm(c, rd, ra, (u32)__builtin_ctzll((u64)k));
    if (how == WRAP && !wide) canon(c, ty, rd, rd);
    out(c, d, rd);
    return;
  }
  u32 rb = factor(c, in, S1);
  if (!wide || how <= WRAP) { // the full product fits 64 bits, or only its low half counts
    E(c, MADD | rb << 16 | ZR << 10 | ra << 5 | rd);
    if (!wide && how == WRAP) canon(c, ty, rd, rd);
    if (!wide && how >= TRAP) {
      cmp_fits(c, ty, rd);
      overflowed(c, in, how, NE);
      if (how == FLAG) canon(c, ty, rd, rd);
    }
    out(c, d, rd);
    return;
  }
  bool real = c->v[d].home < 32, low_first = false;
  u32 hi;
  if (ra != S0 && rb != S0) {
    hi = S0;
    if (!real) rd = S1;
  } else if (ra != S1 && rb != S1) {
    hi = S1;
    if (!real) rd = S0;
  } else if (real) {
    hi = S0;
    low_first = true;
  } else {
    hi = LR;
    rd = S0;
  }
  if (low_first) E(c, MADD | rb << 16 | ZR << 10 | ra << 5 | rd);
  rrr(c, sg ? SMULH : UMULH, hi, ra, rb);
  if (!low_first) E(c, MADD | rb << 16 | ZR << 10 | ra << 5 | rd);
  if (sg) {
    E(c, SUBSR | 2 << 22 | rd << 16 | 63 << 10 | hi << 5 | ZR); // cmp hi, rd, asr #63
    if (how == FLAG && rd == S1) {
      mov(c, S0, rd);
      rd = S0;
    } // mov keeps the flags
    overflowed(c, in, how, NE);
  } else if (how == TRAP) {
    ool(c, CBNZ | hi, TRAP_OVERFLOW, in->line);
  } else {
    E(c, SUBSI | hi << 5 | ZR);
    if (rd == S1) {
      mov(c, S0, rd);
      rd = S0;
    }
    overflowed(c, in, how, NE);
  }
  out(c, d, rd);
}

// rd = ra / k or ra % k for a constant k >= 3 that is no power of two: multiply by a rounded-up
// reciprocal, keep the high part, and correct the sign.
static void div_const(Cg *c, u32 ty, u32 rd, u32 ra, u64 k, bool rem) {
  typedef unsigned __int128 u128;
  bool narrow = ty_size(ty) < 8, sg = ty_is_signed(ty);
  u32 t = ra == S0 ? LR : S0, q = S1, qd = rem ? S1 : rd, p = 63 - (u32)__builtin_clzll(k);
  if (narrow) {
    u64 num = 1ull << (32 + p), m = num / k + 1, e = k - num % k;
    if (sg || e < 1ull << p) { // the product fits 64 bits
      movi(c, q, m);
      E(c, MADD | q << 16 | ZR << 10 | ra << 5 | q);
      if (sg) {
        asr_imm(c, t, q, 32 + p);
        E(c, ADDR | 1 << 22 | q << 16 | 63 << 10 | t << 5 | qd); // + (product < 0)
      } else {
        lsr_imm(c, qd, q, 32 + p);
      }
    } else {
      movi(c, q, ~0ull / k + 1);
      rrr(c, UMULH, qd, ra, q);
    }
  } else if (sg) {
    u128 num = (u128)1 << (63 + p);
    u64 m = (u64)(num / k), r = (u64)(num - (u128)m * k);
    bool add = k - r >= 1ull << p;
    if (add) m *= 2; // one bit more; r <= k - 2^p and k < 2^(p+1), so 2r < k and nothing carries
    movi(c, q, m + 1);
    rrr(c, SMULH, q, ra, q);
    if (add) rrr(c, ADDR, q, q, ra);
    u32 s = add ? p : p - 1, h = q;
    if (s) {
      asr_imm(c, t, q, s);
      h = t;
    }
    E(c, ADDR | 1 << 22 | q << 16 | 63 << 10 | h << 5 | qd);
  } else {
    u32 pre = 0, n = ra;
    u128 num = (u128)1 << (64 + p);
    u64 m = (u64)(num / k), r = (u64)(num - (u128)m * k);
    bool add = k - r >= 1ull << p;
    if (add && !(k & 1)) { // an even divisor: halve both sides first, that always fits
      pre = (u32)__builtin_ctzll(k);
      u64 odd = k >> pre;
      p = 63 - (u32)__builtin_clzll(odd);
      m = (u64)(((u128)1 << (64 + p)) / odd);
      add = false;
    }
    if (add) m *= 2;
    movi(c, q, m + 1);
    if (pre) {
      lsr_imm(c, t, ra, pre);
      n = t;
    }
    rrr(c, UMULH, !add && !p ? qd : q, n, q);
    if (add) {
      rrr(c, SUBR, t, ra, q);
      E(c, ADDR | 1 << 22 | t << 16 | 1 << 10 | q << 5 | q);
    }
    if (add || p) lsr_imm(c, qd, q, p);
  }
  if (rem) {
    movi(c, t, k);
    E(c, MSUB | t << 16 | ra << 10 | q << 5 | rd);
  }
}

static void divide(Cg *c, const Ins *in, bool rem) {
  u32 ty = in->ty, d = dst(c, in), rd = dreg(c, d, S0), ra = in_(c, in->a, S0);
  bool sg = ty_is_signed(ty), check = !(in->fl & F_SAFE), wide = ty_size(ty) == 8;
  i64 k;
  bool con = bconst(c, in, &k);
  if (con && k == 0 && check) {
    ool(c, B_, TRAP_DIVZERO, in->line);
    return;
  }
  if (con && k == 1) {
    if (rem)
      movi(c, rd, 0);
    else
      mov(c, rd, ra);
    out(c, d, rd);
    return;
  }
  if (con && (pow2(k) || (!sg && (u64)k == 1ull << 63))) {
    u32 s = (u32)__builtin_ctzll((u64)k), t = ra == S1 ? S0 : S1;
    if (!sg) {
      if (rem)
        E(c, ANDI | 1u << 22 | (s - 1) << 10 | ra << 5 | rd); // low s bits
      else
        lsr_imm(c, rd, ra, s);
    } else { // negative numbers round towards zero
      asr_imm(c, t, ra, 63);
      E(c, ADDR | 1 << 22 | t << 16 | (64 - s) << 10 | ra << 5 | t);
      if (rem) {
        E(c, ANDI | 1u << 22 | (64 - s) << 16 | (63 - s) << 10 | t << 5 | t);
        rrr(c, SUBR, rd, ra, t);
      } else {
        asr_imm(c, rd, t, s);
      }
    }
    out(c, d, rd);
    return;
  }
  if (con && (k > 2 || (!sg && k < 0))) {
    div_const(c, ty, rd, ra, (u64)k, rem);
    out(c, d, rd);
    return;
  }
  u32 rb = factor(c, in, S1);
  if (check && !con) ool(c, CBZ | rb, TRAP_DIVZERO, in->line);
  if (check && sg && wide) {                          // MIN / -1
    rrr(c, SUBSR, ZR, ZR, ra);                        // V if a is MIN
    E(c, 0xba400800u | 1 << 16 | VS << 12 | rb << 5); // then compare b with -1, else "not equal"
    trap_if(c, EQ, TRAP_OVERFLOW, in);
  }
  u32 op = sg ? SDIV : UDIV, w = ty == T_U32 ? W : 0;
  if (!rem) {
    rrr(c, op ^ w, rd, ra, rb);
    if (check && sg && !wide) {
      cmp_fits(c, ty, rd);
      trap_if(c, NE, TRAP_OVERFLOW, in);
    }
  } else {
    u32 q = ra != S0 && rb != S0 ? S0 : ra != S1 && rb != S1 ? S1 : LR;
    rrr(c, op ^ w, q, ra, rb);
    if (check && sg && !wide) {
      cmp_fits(c, ty, q);
      trap_if(c, NE, TRAP_OVERFLOW, in);
    }
    E(c, MSUB | rb << 16 | ra << 10 | q << 5 | rd);
  }
  out(c, d, rd);
}

static void negate(Cg *c, const Ins *in) {
  u32 ty = in->ty, d = dst(c, in), rd = dreg(c, d, S0), ra = in_(c, in->a, S0);
  bool check = !(in->fl & F_SAFE), wide = ty_size(ty) == 8;
  if (check && !ty_is_signed(ty)) {
    ool(c, CBNZ | ra, TRAP_OVERFLOW, in->line);
    movi(c, rd, 0);
  } else {
    rrr(c, check && wide ? SUBSR : SUBR, rd, ZR, ra);
    if (check && wide) trap_if(c, VS, TRAP_OVERFLOW, in);
    if (check && !wide) {
      cmp_fits(c, ty, rd);
      trap_if(c, NE, TRAP_OVERFLOW, in);
    }
  }
  out(c, d, rd);
}

static void shift(Cg *c, const Ins *in, bool left) {
  u32 ty = in->ty, d = dst(c, in), rd = dreg(c, d, S0), ra = in_(c, in->a, S0), bits = (u32)ty_size(ty) * 8;
  bool sg = ty_is_signed(ty);
  i64 k;
  if (bconst(c, in, &k)) {
    if ((u64)k >= bits) {
      ool(c, B_, TRAP_SHIFT, in->line);
      return;
    }
    u32 s = (u32)k;
    if (!left) {
      if (sg)
        asr_imm(c, rd, ra, s);
      else
        lsr_imm(c, rd, ra, s);
    } else if (bits == 64)
      lsl_imm(c, rd, ra, s);
    else
      E(c, (sg ? SBFM : UBFM) | ((64 - s) & 63) << 16 | (bits - s - 1) << 10 | ra << 5 | rd); // sbfiz, ubfiz
    out(c, d, rd);
    return;
  }
  u32 rb = in_(c, in->b, S1);
  if (!(in->fl & F_SAFE)) {
    E(c, SUBSI | bits << 10 | rb << 5 | ZR);
    trap_if(c, HS, TRAP_SHIFT, in);
  }
  rrr(c, left ? LSLV : sg ? ASRV : LSRV, rd, ra, rb);
  if (left && bits < 64) canon(c, ty, rd, rd);
  out(c, d, rd);
}

static void logic(Cg *c, const Ins *in) {
  static const u32 REG[3] = {ANDR, ORRR, EORR}, IMM[3] = {ANDI, ORRI, EORI};
  u32 o = in->op - IR_AND, d = dst(c, in), rd = dreg(c, d, S0), type, by;
  bool fa = fused(c, in->a), fb = !(in->fl & F_IMM) && fused(c, in->b);
  if (fa || fb) {
    const Ins *m = in - 1;
    u32 other = fa ? in->b : in->a;
    if (m->op == IR_CMP) { // a bool and the result of a compare
      u32 rn = in_(c, other, S0);
      if (in->op == IR_AND)
        E(c, CSEL | ZR << 16 | c->cc << 12 | rn << 5 | rd);
      else
        E(c, CSINC | ZR << 16 | (c->cc ^ 1) << 12 | rn << 5 | rd);
    } else {
      shift_of(c, m, &type, &by);
      u32 rm = in_(c, m->a, S0), rn = in_(c, other, S1);
      E(c, REG[o] | type << 22 | rm << 16 | by << 10 | rn << 5 | rd);
    }
    out(c, d, rd);
    return;
  }
  u32 ra = in_(c, in->a, S0);
  i64 k;
  if (bconst(c, in, &k)) {
    u32 bm = bitmask((u64)k);
    if (bm) {
      E(c, IMM[o] | (bm & 0x1fff) << 10 | ra << 5 | rd);
      out(c, d, rd);
      return;
    }
  }
  rrr(c, REG[o], rd, ra, factor(c, in, S1));
  out(c, d, rd);
}

static void count_bits(Cg *c, const Ins *in) {
  u32 ty = in->ty, d = dst(c, in), rd = dreg(c, d, S0), ra = in_(c, in->a, S0), bits = (u32)ty_size(ty) * 8;
  u32 w = bits == 64 ? 0 : W;
  if (in->op == IR_CTZ) {
    if (bits < 32) {                                        // a one just above the value stops the count
      E(c, 0x32000000u | (32 - bits) << 16 | ra << 5 | rd); // orr w, w, #1 << bits
      ra = rd;
    }
    rr(c, 0xdac00000u ^ w, rd, ra); // rbit
    rr(c, 0xdac01000u ^ w, rd, rd); // clz
  } else {
    if (bits < 64 && ty_is_signed(ty) && (in->op == IR_POPCNT || bits < 32)) {
      canon(c, bits == 32 ? T_U32 : bits == 16 ? T_U16 : T_U8, rd, ra);
      ra = rd;
    }
    if (in->op == IR_CLZ) {
      rr(c, 0xdac01000u ^ w, rd, ra);
      if (bits < 32) E(c, SUBI | (32 - bits) << 10 | rd << 5 | rd);
    } else {
      rr(c, 0x9e670000u, FS0, ra);  // fmov d, x
      rr(c, 0x0e205800u, FS0, FS0); // cnt v.8b
      rr(c, 0x0e31b800u, FS0, FS0); // addv b, v.8b
      rr(c, 0x1e260000u, rd, FS0);  // fmov w, s
    }
  }
  out(c, d, rd);
}

// ---------------------------------------------------------------- comparing and branching
static inline u32 single(u32 ty) { return ty == T_F32 ? 0x00400000u : 0; } // xor turns d forms into s forms

// Set the flags for `a <x> b`; returns the condition that holds exactly when the comparison does.
static u32 compare(Cg *c, const Ins *in) {
  static const u8 SC[6] = {EQ, NE, LT, LE, GT, GE}, UC[6] = {EQ, NE, LO, LS, HI, HS}, FC[6] = {EQ, NE, MI, LS, GT, GE};
  if (ty_is_float(in->ty)) {
    u32 ra = in_(c, in->a, FS0);
    const V *q = &c->v[in->b];
    if (q->home == H_CONST && folds(c, in, q, B))
      E(c, (0x1e602008u ^ single(in->ty)) | ra << 5); // fcmp a, #0.0
    else
      E(c, (0x1e602000u ^ single(in->ty)) | in_(c, in->b, FS1) << 16 | ra << 5);
    return FC[in->x];
  }
  u32 ra = in_(c, in->a, S0);
  i64 k;
  if (!bconst(c, in, &k) || !alu_imm(c, SUBSI, ZR, ra, k)) rrr(c, SUBSR, ZR, ra, factor(c, in, S1));
  return (ty_is_signed(in->ty) ? SC : UC)[in->x];
}

// Branch to lab if a & b is (not) zero, for the AND instruction m
static void br_bits(Cg *c, const Ins *m, bool nonzero, u32 lab) {
  u32 ra = in_(c, m->a, S0);
  i64 k;
  if (bconst(c, m, &k)) {
    u64 u = (u64)k;
    if (u && !(u & (u - 1)) && c->mode == 0) {
      u32 bit = (u32)__builtin_ctzll(u);
      br_to(c, (nonzero ? TBNZ : TBZ) | bit >> 5 << 31 | (bit & 31) << 19 | ra, lab);
      return;
    }
    u32 bm = bitmask(u);
    if (bm)
      E(c, ANDSI | (bm & 0x1fff) << 10 | ra << 5 | ZR);
    else {
      movi(c, S1, u);
      rrr(c, ANDSR, ZR, ra, S1);
    }
  } else {
    rrr(c, ANDSR, ZR, ra, in_(c, m->b, S1));
  }
  br_to(c, BCC | (nonzero ? NE : EQ), lab);
}

// A conditional jump. When it only hops over an unconditional one, the two become one: returns true
// if the next instruction has been taken care of.
static bool cond_jump(Cg *c, const Ins *in) {
  bool hop = c->f->code + c->f->ncode - in > 2 && in[1].op == IR_JMP && in[2].op == IR_LABEL && in[2].a == in->c;
  bool neg = hop != (in->op == IR_JZ || (in->op == IR_JCC && (in->fl & F_NOT)));
  u32 lab = hop ? in[1].a : in->c;
  if (fused(c, in->a)) {
    if (in[-1].op == IR_CMP)
      br_to(c, BCC | (c->cc ^ neg), lab);
    else
      br_bits(c, in - 1, neg != (in->op != IR_JCC || in->x == CC_NE), lab);
    return hop;
  }
  if (in->op != IR_JCC) {
    br_to(c, (neg ? CBZ : CBNZ) | in_(c, in->a, S0), lab);
    return hop;
  }
  i64 k;
  if (!ty_is_float(in->ty) && bconst(c, in, &k) && k >= -1 && k <= 1) {
    bool sg = ty_is_signed(in->ty);
    u32 x = in->x;
    int zero = -1; // 1: jump if a == 0, 0: jump if a != 0
    if (k == 0 && (x == CC_EQ || (!sg && x == CC_LE))) zero = 1;
    if (k == 0 && (x == CC_NE || (!sg && x == CC_GT))) zero = 0;
    if (k == 1 && !sg && x == CC_LT) zero = 1;
    if (k == 1 && !sg && x == CC_GE) zero = 0;
    if (zero >= 0) {
      br_to(c, ((zero != 0) != neg ? CBZ : CBNZ) | in_(c, in->a, S0), lab);
      return hop;
    }
    if (sg && c->mode == 0) { // the sign bit decides
      int minus = -1;
      if ((k == 0 && x == CC_LT) || (k == -1 && x == CC_LE)) minus = 1;
      if ((k == 0 && x == CC_GE) || (k == -1 && x == CC_GT)) minus = 0;
      if (minus >= 0) {
        br_to(c, ((minus != 0) != neg ? TBNZ : TBZ) | 1u << 31 | 31 << 19 | in_(c, in->a, S0), lab);
        return hop;
      }
    }
  }
  br_to(c, BCC | (compare(c, in) ^ neg), lab);
  return hop;
}

static void jump_table(Cg *c, const Ins *in) {
  const u32 *to = c->f->extra + in->b;
  u32 ra = in_(c, in->a, S0), n = in->c;
  if (n <= 4) {
    for (u32 k = 0; k + 1 < n; k++) {
      if (k == 0) {
        br_to(c, CBZ | ra, to[0]);
        continue;
      }
      E(c, SUBSI | k << 10 | ra << 5 | ZR);
      br_to(c, BCC | EQ, to[k]);
    }
    if (n) br_to(c, B_, to[n - 1]);
    return;
  }
  room(c, n + 16);
  E(c, 0x10000000u | 4 << 5 | S1);             // adr x17, table
  E(c, 0xb8a07800u | ra << 16 | S1 << 5 | S0); // ldrsw x16, [x17, a, lsl #2]
  rrr(c, ADDR, S1, S1, S0);
  E(c, BR | S1 << 5);
  u32 base = here(c);
  ENSURE(c->fix, c->fixcap, c->nfix + n);
  for (u32 k = 0; k < n; k++) {
    c->fix[c->nfix++] = (Fix){here(c), to[k], base};
    E(c, 0);
  }
}

static void select_(Cg *c, const Ins *in) {
  u32 d = dst(c, in), cond = NE;
  if (fused(c, in->a))
    cond = c->cc;
  else
    E(c, SUBSI | in_(c, in->a, S0) << 5 | ZR);
  if (ty_is_float(in->ty)) {
    u32 rd = dreg(c, d, FS0), rb = in_(c, in->b, FS0), rc = in_(c, in->c, FS1);
    E(c, 0x1e600c00u | rc << 16 | cond << 12 | rb << 5 | rd);
    out(c, d, rd);
  } else {
    u32 rd = dreg(c, d, S0), rb = inz(c, in->b, S0), rc = inz(c, in->c, S1);
    E(c, CSEL | rc << 16 | cond << 12 | rb << 5 | rd);
    out(c, d, rd);
  }
}

// ---------------------------------------------------------------- floats and conversions
static void float_op(Cg *c, const Ins *in, u32 op, bool two) {
  u32 d = dst(c, in), rd = dreg(c, d, FS0);
  op ^= single(in->ty);
  if (two && (fused(c, in->a) || fused(c, in->b))) { // relaxed a * b + c
    const Ins *m = in - 1;
    bool first = fused(c, in->a);
    u32 x = in_(c, m->a, FS0), y = in_(c, m->b, FS1), z = in_(c, first ? in->b : in->a, FS2);
    op = in->op == IR_FADD ? 0x1f400000u : first ? 0x1f608000u : 0x1f408000u; // fmadd fnmsub fmsub
    E(c, (op ^ single(in->ty)) | y << 16 | z << 10 | x << 5 | rd);
  } else {
    u32 ra = in_(c, in->a, FS0);
    E(c, op | (two ? in_(c, in->b, FS1) << 16 : 0) | ra << 5 | rd);
  }
  out(c, d, rd);
}

// Values an integer type holds, as bits without the sign: does every value of `from` fit `to`?
static bool always_fits(u32 from, u32 to) {
  u32 bf = from == T_BOOL ? 1 : (u32)ty_size(from) * 8, bt = to == T_BOOL ? 1 : (u32)ty_size(to) * 8;
  bool sf = ty_is_signed(from), st = ty_is_signed(to);
  return sf == st ? bf <= bt : !sf && bf < bt;
}

static void cast(Cg *c, const Ins *in, u32 i) {
  u32 from = in->x, to = in->ty, d = dst(c, in);
  bool ff = ty_is_float(from), wide = ty_size(to) == 8, sg = ty_is_signed(to);
  if (ty_is_float(to)) {
    u32 rd = dreg(c, d, FS0), ra = in_(c, in->a, ff ? FS0 : S0);
    if (!ff)
      rr(c, (ty_is_signed(from) ? 0x9e620000u : 0x9e630000u) ^ single(to), rd, ra); // scvtf ucvtf
    else if (from == to)
      fmov(c, rd, ra);
    else
      rr(c, to == T_F32 ? 0x1e624000u : 0x1e22c000u, rd, ra); // fcvt
    out(c, d, rd);
    return;
  }
  u32 rd = dreg(c, d, S0);
  if (!ff) {
    u32 ra = in_(c, in->a, S0);
    if (always_fits(from, to) || (in->fl & F_SAFE)) {
      mov(c, rd, ra);
    } else if (in->fl & F_WRAP) {
      canon(c, to, rd, ra);
    } else {
      if (wide) { // only the top bit can be wrong
        if (c->mode == 0)
          ool(c, TBNZ | 1u << 31 | 31 << 19 | ra, TRAP_CAST, in->line);
        else {
          E(c, SUBSI | ra << 5 | ZR);
          trap_if(c, MI, TRAP_CAST, in);
        }
      } else if (sg && !ty_is_signed(from) && ty_size(from) == 8) {
        lsr_imm(c, S1, ra, (u32)ty_size(to) * 8 - 1);
        ool(c, CBNZ | S1, TRAP_CAST, in->line);
      } else if (to == T_BOOL) {
        E(c, SUBSI | 1 << 10 | ra << 5 | ZR);
        trap_if(c, HI, TRAP_CAST, in);
      } else {
        cmp_fits(c, to, ra);
        trap_if(c, NE, TRAP_CAST, in);
      }
      mov(c, rd, ra);
    }
    out(c, d, rd);
    return;
  }
  u32 fa = in_(c, in->a, FS0), s = single(from), toint = 0x9e780000u ^ s; // fcvtzs x, d; +0x10000 is fcvtzu
  if (in->fl & F_WRAP) { // these instructions saturate and turn NaN into 0
    u32 bits = (u32)ty_size(to) * 8;
    rr(c, (toint | (sg ? 0 : 0x10000u)) ^ (bits == 32 ? W : 0), rd, fa);
    if (bits < 32) {
      movi(c, S1, sg ? (1ull << (bits - 1)) - 1 : (1ull << bits) - 1);
      rrr(c, SUBSR, ZR, rd, S1);
      E(c, CSEL | S1 << 16 | (sg ? LT : LO) << 12 | rd << 5 | rd);
      if (sg) {
        movi(c, S1, 0 - (1ull << (bits - 1)));
        rrr(c, SUBSR, ZR, rd, S1);
        E(c, CSEL | S1 << 16 | GT << 12 | rd << 5 | rd);
      }
    } else if (to == T_I32) {
      canon(c, to, rd, rd);
    }
  } else if (in->fl & F_SAFE) {
    rr(c, toint | (wide && !sg ? 0x10000u : 0), rd, fa);
  } else if (wide && sg) { // out of range gives MIN or MAX; MIN itself is looked at out of line
    rr(c, toint, rd, fa);
    E(c, (0x1e602000u ^ s) | fa << 16 | fa << 5);     // V if NaN
    E(c, 0xfa400801u | 1 << 16 | VC << 12 | rd << 5); // ccmp rd, #1, V, vc: V if MIN
    E(c, 0xba400801u | 1 << 16 | VC << 12 | rd << 5); // ccmn rd, #1, V, vc: V if MAX
    ool(c, BCC | VS, O_MIN, i);
    c->ool[c->nool - 1].back = here(c);
  } else if (wide) {
    E(c, (0x1e601000u ^ s) | 0xf0 << 13 | FS1); // -1.0
    E(c, (0x1e602000u ^ s) | FS1 << 16 | fa << 5);
    trap_if(c, LE, TRAP_CAST, in); // also if unordered
    rr(c, toint | 0x10000u, rd, fa);
    E(c, ADDSI | 1 << 10 | rd << 5 | ZR); // no float is 2^64 - 1, so that was too big
    trap_if(c, EQ, TRAP_CAST, in);
  } else {
    rr(c, toint, rd, fa);
    cmp_fits(c, to, rd);
    trap_if(c, NE, TRAP_CAST, in);
    E(c, (0x1e602000u ^ s) | fa << 16 | fa << 5);
    trap_if(c, VS, TRAP_CAST, in);
  }
  out(c, d, rd);
}

// ---------------------------------------------------------------- memory
static const u32 LOAD[T_COUNT] = {
    [T_I64] = LDRX,        [T_U64] = LDRX,         [T_PTR] = LDRX,        [T_I32] = 0xb9800000u,
    [T_U32] = 0xb9400000u, [T_I16] = 0x79800000u,  [T_U16] = 0x79400000u, [T_I8] = 0x39800000u,
    [T_U8] = 0x39400000u,  [T_BOOL] = 0x39400000u, [T_F64] = LDRD,        [T_F32] = 0xbd400000u};
static const u32 STORE[T_COUNT] = {
    [T_I64] = STRX,        [T_U64] = STRX,         [T_PTR] = STRX,        [T_I32] = 0xb9000000u,
    [T_U32] = 0xb9000000u, [T_I16] = 0x79000000u,  [T_U16] = 0x79000000u, [T_I8] = 0x39000000u,
    [T_U8] = 0x39000000u,  [T_BOOL] = 0x39000000u, [T_F64] = STRD,        [T_F32] = 0xbd000000u};

// Load or store r (never x16) at base + off
static void mem(Cg *c, u32 op, u32 r, u32 base, i64 off, u32 size) {
  if (off >= 0 && !(off & (size - 1)) && off < 4096ll * size) {
    E(c, op | (u32)(off / size) << 10 | base << 5 | r);
  } else if (off >= -256 && off < 256) {
    E(c, (op ^ 0x01000000u) | ((u32)off & 511) << 12 | base << 5 | r);
  } else {
    add_any(c, S0, base, off, base == S0 ? LR : S0);
    E(c, op | S0 << 5 | r);
  }
}

static void access_(Cg *c, const Ins *in) { // LD ST LDX STX
  u32 ty = in->ty, size = (u32)ty_size(ty), op;
  bool load = in->op == IR_LD || in->op == IR_LDX, indexed = in->op == IR_LDX || in->op == IR_STX, fp = ty_is_float(ty);
  u32 base = in_(c, in->a, S0), d = 0, r, idx = 0;
  i64 off = (i32)in->c, k;
  bool reg_index = indexed && !bindex(c, in, &k);
  if (reg_index)
    idx = in_(c, in->b, S1);
  else if (indexed)
    off = (i64)((u64)k * size);
  if (load) {
    d = dst(c, in);
    r = dreg(c, d, fp ? FS0 : S1);
    op = LOAD[ty];
  } else {
    u32 v = indexed ? in->c : in->b;
    r = fp ? in_(c, v, FS0) : inz(c, v, reg_index ? LR : S1);
    op = STORE[ty];
  }
  if (reg_index)
    E(c, (op ^ 0x01000000u) | 0x00206800u | idx << 16 | (size > 1 ? 1 << 12 : 0) | base << 5 | r);
  else
    mem(c, op, r, base, off, size);
  if (load) out(c, d, r);
}

static void lea(Cg *c, const Ins *in) {
  u32 d = dst(c, in), rd = dreg(c, d, S0), ra = in_(c, in->a, S0);
  i64 k, size = (i32)in->c;
  if (bindex(c, in, &k)) {
    add_any(c, rd, ra, (i64)((u64)k * (u64)size), S1);
    out(c, d, rd);
    return;
  }
  u64 abs = size < 0 ? 0 - (u64)size : (u64)size;
  u32 rb = in_(c, in->b, S1), s = size ? (u32)__builtin_ctzll(abs) : 0, op = size < 0 ? SUBR : ADDR;
  u64 odd = abs >> s;
  if (odd == 1) {
    E(c, op | rb << 16 | s << 10 | ra << 5 | rd);
  } else if (odd == 3 || odd == 5 || odd == 9) { // b * (2^n + 1), then shifted
    E(c, ADDR | rb << 16 | (odd == 3 ? 1 : odd == 5 ? 2 : 3) << 10 | rb << 5 | S1);
    E(c, op | S1 << 16 | s << 10 | ra << 5 | rd);
  } else {
    u32 t = rb != S1 ? S1 : ra != S0 ? S0 : LR;
    movi(c, t, (u64)size);
    E(c, MADD | t << 16 | ra << 10 | rb << 5 | rd);
  }
  out(c, d, rd);
}

// ---------------------------------------------------------------- the emitting pass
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

static void emit(Cg *c) {
  const IrFunc *f = c->f;
  const V *vs = c->v;
  prologue(c);
  moves_in(c, f->params, f->nparams, c->frame);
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
    case IR_BITS: {
      u32 d = dst(c, in), to = vs[d].cls, from = vs[in->a].cls, rd = dreg(c, d, to ? FS0 : S0);
      u32 ra = in_(c, in->a, from ? FS0 : S0);
      if (from != to)
        rr(c, to ? 0x9e670000u : 0x9e660000u, rd, ra); // fmov d, x and fmov x, d
      else if (to)
        fmov(c, rd, ra);
      else
        mov(c, rd, ra);
      out(c, d, rd);
      break;
    }
    case IR_ADD: add_sub(c, in, false, in->fl & F_SAFE ? SAFE : TRAP); break;
    case IR_SUB: add_sub(c, in, true, in->fl & F_SAFE ? SAFE : TRAP); break;
    case IR_MUL:
      if (!(fused(c, in->dst))) mul(c, in, in->fl & F_SAFE ? SAFE : TRAP);
      break;
    case IR_DIV: divide(c, in, false); break;
    case IR_REM: divide(c, in, true); break;
    case IR_ADDW: add_sub(c, in, false, WRAP); break;
    case IR_SUBW: add_sub(c, in, true, WRAP); break;
    case IR_MULW: mul(c, in, WRAP); break;
    case IR_ADDF: add_sub(c, in, false, FLAG); break;
    case IR_SUBF: add_sub(c, in, true, FLAG); break;
    case IR_MULF: mul(c, in, FLAG); break;
    case IR_MULHI: {
      u32 d = dst(c, in), rd = dreg(c, d, S0), ra = in_(c, in->a, S0);
      rrr(c, UMULH, rd, ra, factor(c, in, S1));
      out(c, d, rd);
      break;
    }
    case IR_MATCH: {
      u32 d = dst(c, in), rd = dreg(c, d, S0);
      rr(c, 0x9e670000u, FS0, in_(c, in->a, S0));     // fmov d, x
      rr(c, 0x0e010c00u, FS1, in_(c, in->b, S0));     // dup v.8b, w
      E(c, 0x2e208c00u | FS1 << 16 | FS0 << 5 | FS0); // cmeq v.8b, v.8b, v.8b
      rr(c, 0x9e660000u, rd, FS0);                    // fmov x, d
      out(c, d, rd);
      break;
    }
    case IR_CLZ:
    case IR_CTZ:
    case IR_POPCNT: count_bits(c, in); break;
    case IR_NEG: negate(c, in); break;
    case IR_AND:
    case IR_OR:
    case IR_XOR: logic(c, in); break;
    case IR_NOT: {
      u32 d = dst(c, in), rd = dreg(c, d, S0), ra = in_(c, in->a, S0), ty = in->ty;
      if (ty == T_BOOL || ty == T_U8 || ty == T_U16) // flip the bits the type has
        E(c, 0x52000000u | (ty == T_BOOL ? 0u : ty == T_U8 ? 7u : 15u) << 10 | ra << 5 | rd);
      else
        rrr(c, ORNR ^ (ty == T_U32 ? W : 0), rd, ZR, ra);
      out(c, d, rd);
      break;
    }
    case IR_SHL:
    case IR_SHR:
      if (!fused(c, in->dst)) shift(c, in, in->op == IR_SHL);
      break;
    case IR_FADD: float_op(c, in, 0x1e602800u, true); break;
    case IR_FSUB: float_op(c, in, 0x1e603800u, true); break;
    case IR_FMUL: float_op(c, in, 0x1e600800u, true); break;
    case IR_FDIV: float_op(c, in, 0x1e601800u, true); break;
    case IR_FMA:
    case IR_FMS: {
      u32 d = dst(c, in), rd = dreg(c, d, FS0);
      u32 x = in_(c, in->a, FS0), y = in_(c, in->b, FS1), z = in_(c, in->c, FS2);
      E(c, ((in->op == IR_FMA ? 0x1f400000u : 0x1f408000u) ^ single(in->ty)) | y << 16 | z << 10 | x << 5 | rd);
      out(c, d, rd);
      break;
    }
    case IR_FNEG: float_op(c, in, 0x1e614000u, false); break;
    case IR_FABS: float_op(c, in, 0x1e60c000u, false); break;
    case IR_FSQRT: float_op(c, in, 0x1e61c000u, false); break;
    case IR_FFLOOR: float_op(c, in, 0x1e654000u, false); break;
    case IR_FCEIL: float_op(c, in, 0x1e64c000u, false); break;
    case IR_FTRUNC: float_op(c, in, 0x1e65c000u, false); break;
    case IR_CMP: {
      u32 d = dst(c, in), cond = compare(c, in), rd = dreg(c, d, S0);
      E(c, 0x9a9f07e0u | (cond ^ 1) << 12 | rd); // cset
      out(c, d, rd);
      break;
    }
    case IR_SEL: select_(c, in); break;
    case IR_CAST: cast(c, in, i); break;
    case IR_LD:
    case IR_LDX:
    case IR_ST:
    case IR_STX: access_(c, in); break;
    case IR_LEA: lea(c, in); break;
    case IR_PREFETCH: mem(c, 0xf9800000u, 0, in_(c, in->a, S0), (i32)in->c, 8); break; // prfm pldl1keep
    case IR_BOUND: {
      u32 ra = in_(c, in->a, S0);
      i64 b;
      if (!bindex(c, in, &b) || !alu_imm(c, SUBSI, ZR, ra, b)) rrr(c, SUBSR, ZR, ra, factor(c, in, S1));
      trap_if(c, HS, TRAP_BOUNDS, in);
      break;
    }
    case IR_TRAPIF:
      if (fused(c, in->a))
        trap_if(c, c->cc, in->c, in);
      else
        ool(c, CBNZ | in_(c, in->a, S0), in->c, in->line);
      break;
    case IR_TRAP: ool(c, B_, in->c, in->line); break;
    case IR_GROW: {
      u32 len = in_(c, in->c, S0);
      rrr(c, SUBSR, ZR, len, in_(c, in->b, S1));
      ool(c, BCC | GE, O_GROW, i);
      c->ool[c->nool - 1].back = here(c);
      break;
    }
    case IR_NEW: {
      u32 d = dst(c, in), rd = dreg(c, d, S0), head = (HUZ_OFF_FREE / 8 + (in->c + 15) / 16) << 10 | CTX << 5;
      E(c, LDRX | head | rd);
      ool(c, CBZ | rd, O_NEW, i);
      E(c, LDRX | rd << 5 | S1);
      E(c, STRX | head | S1);
      c->ool[c->nool - 1].back = here(c);
      out(c, d, rd);
      break;
    }
    case IR_DEL: {
      u32 ra = in_(c, in->a, S0), head = (HUZ_OFF_FREE / 8 + (in->c + 15) / 16) << 10 | CTX << 5;
      E(c, LDRX | head | S1);
      E(c, STRX | ra << 5 | S1);
      E(c, STRX | head | ra);
      break;
    }
    case IR_CALL:
    case IR_RT: emit_call(c, in, i); break;
    case IR_LABEL: c->lab[in->a].off = here(c); break;
    case IR_JMP:
      if (!next_is(f, i, in->a)) br_to(c, B_, in->a);
      break;
    case IR_JCC:
    case IR_JNZ:
    case IR_JZ: i += cond_jump(c, in); break;
    case IR_SWITCH: jump_table(c, in); break;
    case IR_RET:
      moves_out(c, f->extra + in->b, in->c, c->frame + c->inargs);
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
    else
      c->base[x->at] = (off - x->base) * 4;
  }
}

void a64_compile(A64Buf *b, const IrFunc *f, uint32_t buf_index, A64Fn *res) {
  Cg *c = b->scratch;
  if (!c) {
    c = b->scratch = calloc(1, sizeof *c);
    if (!c) abort();
  }
  c->b = b;
  if (a64_callee) f = expand(&c->inl, f, buf_index);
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
  c->mode = f->ncode < 3000 ? 0 : f->ncode < 100000 ? 1 : 2;
  if (c->mode < a64_test_mode) c->mode = a64_test_mode;
  for (;; c->mode++) { // again only if some branch did not reach
    c->p = c->base = (u32 *)(void *)(b->code + b->len);
    if (b->code) c->lim = (u32 *)(void *)(b->code + b->cap) - 2048;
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
  res->len = here(c) * 4;
  b->len += res->len;
}

void a64_buf_free(A64Buf *b) {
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
  *b = (A64Buf){0};
}
