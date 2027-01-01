// a64.c - IR to arm64 machine code, built for compile speed. What is the same for every processor is in native_regs.h.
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

// The shared slow paths (native_a64.h) keep every register except x16, x17 and x30:
//   CALL_NEW    x16 = bytes, a multiple of 16 -> x16 = block
//   CALL_GROW   [sp] = ptr, cap, len, element size -> [sp] = ptr, cap

typedef uint32_t Unit;

enum { S0 = 16, S1 = 17, CTX = 28, FP = 29, LR = 30, ZR = 31, SP = 31 };

enum { FS0 = 29, FS1 = 30, FS2 = 31 };

enum { ARGS_MIN = 8, TWO_OPERANDS = 0 };

static const uint32_t CALLER[2] = {0x0000ffffu, 0x1fff00ffu};
static const uint32_t CALLEE[2] = {0x0ff80000u, 0x0000ff00u};
static const uint32_t NO_ARGS[2] = {0x0000ff00u, 0xffff0000u};
#include "native_regs.h"

static inline u32 arg_reg(u32 op, u32 cl, u32 k) {
  (void)op, (void)cl;
  return k < 8 ? k : NONE;
}

static inline u32 result_reg(u32 op, u32 cl, u32 k) { return arg_reg(op, cl, k); }

static u32 c_places(const CFun *f, u32 *at) {
  u32 nr[2] = {0, 0}, stk = 0;
  for (u32 k = 0; k < f->nargs; k++) {
    const u32 cl = ty_is_float(f->arg[k]);
    u32 size = 8;
    bool on_stack = nr[cl] == 8;
#ifdef __APPLE__ // has rules of its own: what the stack gets lies close together, and all of `...` goes there
    if (k == f->nfixed) stk = (stk + 7) & ~7u;
    if (k >= f->nfixed)
      on_stack = true;
    else
      size = (u32)ty_size(f->arg[k]);
#endif
    if (on_stack) {
      stk = (stk + size - 1) & ~(size - 1);
      at[k] = 32 + stk;
      stk += size;
    } else {
      at[k] = nr[cl]++;
    }
  }
  return stk;
}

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

static inline void mov(Cg *c, u32 d, u32 s) {
  if (d != s) E(c, 0xaa0003e0u | s << 16 | d);
}

static inline void fmov(Cg *c, u32 d, u32 s) {
  if (d != s) E(c, 0x1e604000u | s << 5 | d);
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

// Flags of comparing r with the canonical form of its low bits: EQ means r fits the narrow type ty.
static void cmp_fits(Cg *c, u32 ty, u32 r) {
  static const u8 EXT[T_COUNT] = {[T_I32] = 6, [T_U32] = 2, [T_I16] = 5, [T_U16] = 1, [T_I8] = 4, [T_U8] = 0};
  E(c, 0xeb20001fu | r << 16 | (u32)EXT[ty] << 13 | r << 5);
}

// ---------------------------------------------------------------- choices of the register allocation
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

// A store and a load, or nearly nothing if it completes a pair
static inline float fresh_cost(u32 used) { return used && __builtin_popcount(used) & 1 ? 0.5f * W0 : 2.0f * W0; }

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

static bool fuse(const Cg *c, const Ins *d, const Ins *u, u32 v) {
  bool wide = ty_size(d->ty) == 8;
  i64 k;
  if (d->op >= IR_MUL && d->op <= IR_SHR && !(u->fl & F_IMM) && (OPK[u->op] & (A | B)) == (A | B))
    if (c->v[u->a == v ? u->b : u->a].home == H_CONST) return false; // it would need a register
  switch (d->op) {
  case IR_CMP:
    if (u->op == IR_JNZ || u->op == IR_JZ || u->op == IR_TRAPIF) return true;
    if (u->op == IR_SEL && u->a == v) return true;
    if ((u->op == IR_AND || u->op == IR_OR) && u->ty == T_BOOL && !(u->fl & F_IMM)) return true;
    return false;
  case IR_AND: // the only one here whose own operands may be folded: one step at a time
    if (c->v[d->a].home == H_FUSED || (!(d->fl & F_IMM) && c->v[d->b].home == H_FUSED)) return false;
    if (u->op == IR_JNZ || u->op == IR_JZ) return true;
    return u->op == IR_JCC && u->a == v && (u->fl & F_IMM) && u->b == 0 && u->x <= CC_NE;
  case IR_FMUL: return (u->op == IR_FADD || u->op == IR_FSUB) && (d->fl & u->fl & F_RELAX) && d->ty == u->ty;
  case IR_SHL:
  case IR_SHR:
    if (!wide || !bconst(c, d, &k) || (u64)k > 63 || ty_size(u->ty) != 8 || (u->fl & F_IMM)) return false;
    if (u->op == IR_AND || u->op == IR_OR || u->op == IR_XOR || u->op == IR_ADD || u->op == IR_ADDW) return true;
    return (u->op == IR_SUB || u->op == IR_SUBW) && u->b == v;
  case IR_MUL:
  case IR_MULW:
    if (!wide || (d->op == IR_MUL && !(d->fl & F_SAFE)) || ty_size(u->ty) != 8 || (u->fl & F_IMM)) return false;
    if (bconst(c, d, &k) && pow2(k)) { // a shifted operand
      if (u->op == IR_ADD || u->op == IR_ADDW) return true;
      return (u->op == IR_SUB || u->op == IR_SUBW) && u->b == v;
    }
    if (u->op == IR_ADDW || (u->op == IR_ADD && (u->fl & F_SAFE))) return true;
    return (u->op == IR_SUBW || (u->op == IR_SUB && (u->fl & F_SAFE))) && u->b == v;
  }
  return false;
}

// ---------------------------------------------------------------- operands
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

static void slot_load(Cg *c, u32 cl, u32 r, u32 off) { sp_mem(c, cl ? LDRD : LDRX, r, off); }

static void slot_store(Cg *c, u32 cl, u32 r, u32 off) { sp_mem(c, cl ? STRD : STRX, r, off); }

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
  literal(c, here(c), bits, ty == T_F32 ? 4 : 8);
  E(c, op | r);
}

static void address(Cg *c, u32 kind, u32 target, u32 r) {
  reloc(c, kind, target);
  E(c, 0x90000000u | r);
  E(c, ADDI | r << 5 | r);
}

// Like in_, but a constant 0 is xzr. Only where the encoding means xzr by 31.
static u32 inz(Cg *c, u32 v, u32 scr) {
  const V *q = &c->v[v];
  if (LIKELY(q->home < 32)) return q->home;
  if (q->home == H_CONST && (q->flags & VF_INT) && cval(c, q) == 0) return ZR;
  return slow_in(c, v, scr);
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
  to_label(c, here(c), lab);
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
  to_slow(c, here(c), kind, arg);
  E(c, x);
}

static inline void trap_on(Cg *c, u32 cond, u32 kind, const Ins *in) { ool(c, BCC | cond, kind, in->line); }

static void trap(Cg *c, u32 kind, u32 line) { ool(c, B_, kind, line); }

static void jump(Cg *c, const Ins *in, u32 lab) {
  (void)in;
  br_to(c, B_, lab);
}

static void jump_back(Cg *c, u32 to) { E(c, B_ | ((to - here(c)) & 0x3ffffff)); }

static void call_image(Cg *c, u32 target) {
  reloc(c, REL_CALL, target);
  E(c, BL);
}

static void call_rt(Cg *c, u32 id) {
  E(c, LDRX | HUZ_SLOT(id) << 10 | CTX << 5 | S0);
  E(c, BLR | S0 << 5);
}

static void call_c(Cg *c, u32 k) {
  E(c, LDRX | HUZ_OFF_CFUN / 8 << 10 | CTX << 5 | S0);
  if (k < 4096) {
    E(c, LDRX | k << 10 | S0 << 5 | S0);
  } else {
    movi(c, S1, k);
    E(c, 0xf8607800u | S1 << 16 | S0 << 5 | S0); // ldr x16, [x16, x17, lsl #3]
  }
  E(c, BLR | S0 << 5);
}

static void c_store(Cg *c, u32 ty, u32 r, u32 off) {
#ifdef __APPLE__ // only so many bytes as it has: what follows it may be there already
  const u32 size = (u32)ty_size(ty), log = (u32)__builtin_ctz(size);
  E(c, log << 30 | (ty_is_float(ty) ? 0x3d000000u : 0x39000000u) | off / size << 10 | SP << 5 | r);
#else
  slot_store(c, ty_is_float(ty), r, off);
#endif
}

static void trap_call(Cg *c, u32 kind) {
  movi(c, 0, kind);
  call_rt(c, RT_trap);
}

enum { O_NEW = TRAP_COUNT, O_GROW, O_MIN };

static void slow_path(Cg *c, const Ool *o) {
  const Ins *in = &c->f->code[o->arg];
  if (o->kind == O_MIN) { // float to i64 gave MIN or MAX: fine only if the float is exactly -2^63
    u32 fa = dreg(c, in->a, FS0), s = in->x == T_F32 ? 0x00400000u : 0;
    movi(c, S1, s ? 0xdf000000u : 0xc3e0000000000000ull);
    rr(c, s ? 0x1e270000u : 0x9e670000u, FS1, S1); // fmov s, w or fmov d, x
    E(c, (0x1e602000u ^ s) | FS1 << 16 | fa << 5);
    E(c, BCC | 2 << 5 | NE);
    jump_back(c, o->back);
    movi(c, 1, in->line);
    trap_call(c, TRAP_CAST);
    return;
  }
  if (!c->framed) E(c, 0xf81f0ffeu); // str x30, [sp, #-16]!
  if (o->kind == O_NEW) {
    u32 d = dreg(c, dst(c, in), S0);
    movi(c, S0, (in->c + 15) / 16 * 16);
    call_image(c, CALL_NEW);
    mov(c, d, S0);
  } else {
    u32 a = in_(c, in->a, S0), b = in_(c, in->b, S1);
    E(c, 0xa9be0000u | b << 10 | SP << 5 | a); // stp a, b, [sp, #-32]!
    const V *q = &c->v[in->c];
    u32 n = q->home < 32 ? q->home : S0;
    if (q->home == H_SPILL)
      slot_load(c, 0, S0, slot_off(c, q) + 32);
    else if (q->home == H_CONST)
      remat(c, &c->f->code[q->def], S0);
    movi(c, S1, in->dst);
    E(c, 0xa9010000u | S1 << 10 | SP << 5 | n); // stp n, x17, [sp, #16]
    call_image(c, CALL_GROW);
    a = dreg(c, in->a, S0);
    b = dreg(c, in->b, S1);
    E(c, 0xa8c20000u | b << 10 | SP << 5 | a); // ldp a, b, [sp], #32
    out(c, in->a, a);
    out(c, in->b, b);
  }
  if (!c->framed) E(c, 0xf84107feu); // ldr x30, [sp], #16
  jump_back(c, o->back);
}

// ---------------------------------------------------------------- the frame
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

// ---------------------------------------------------------------- integer arithmetic
static void overflowed(Cg *c, const Ins *in, u32 how, u32 cond) { // cond holds if it happened
  if (how == TRAP) {
    trap_on(c, cond, TRAP_OVERFLOW, in);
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
    trap(c, TRAP_DIVZERO, in->line);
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
    trap_on(c, EQ, TRAP_OVERFLOW, in);
  }
  u32 op = sg ? SDIV : UDIV, w = ty == T_U32 ? W : 0;
  if (!rem) {
    rrr(c, op ^ w, rd, ra, rb);
    if (check && sg && !wide) {
      cmp_fits(c, ty, rd);
      trap_on(c, NE, TRAP_OVERFLOW, in);
    }
  } else {
    u32 q = ra != S0 && rb != S0 ? S0 : ra != S1 && rb != S1 ? S1 : LR;
    rrr(c, op ^ w, q, ra, rb);
    if (check && sg && !wide) {
      cmp_fits(c, ty, q);
      trap_on(c, NE, TRAP_OVERFLOW, in);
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
    if (check && wide) trap_on(c, VS, TRAP_OVERFLOW, in);
    if (check && !wide) {
      cmp_fits(c, ty, rd);
      trap_on(c, NE, TRAP_OVERFLOW, in);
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
      trap(c, TRAP_SHIFT, in->line);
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
    trap_on(c, HS, TRAP_SHIFT, in);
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

static void not_(Cg *c, const Ins *in) {
  u32 d = dst(c, in), rd = dreg(c, d, S0), ra = in_(c, in->a, S0), ty = in->ty;
  if (ty == T_BOOL || ty == T_U8 || ty == T_U16) // flip the bits the type has
    E(c, 0x52000000u | (ty == T_BOOL ? 0u : ty == T_U8 ? 7u : 15u) << 10 | ra << 5 | rd);
  else
    rrr(c, ORNR ^ (ty == T_U32 ? W : 0), rd, ZR, ra);
  out(c, d, rd);
}

static void mul_high(Cg *c, const Ins *in) {
  u32 d = dst(c, in), rd = dreg(c, d, S0), ra = in_(c, in->a, S0);
  rrr(c, UMULH, rd, ra, factor(c, in, S1));
  out(c, d, rd);
}

static void match(Cg *c, const Ins *in) {
  u32 d = dst(c, in), rd = dreg(c, d, S0);
  rr(c, 0x9e670000u, FS0, in_(c, in->a, S0));     // fmov d, x
  rr(c, 0x0e010c00u, FS1, in_(c, in->b, S0));     // dup v.8b, w
  E(c, 0x2e208c00u | FS1 << 16 | FS0 << 5 | FS0); // cmeq v.8b, v.8b, v.8b
  rr(c, 0x9e660000u, rd, FS0);                    // fmov x, d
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

static void set_bool(Cg *c, const Ins *in) {
  u32 d = dst(c, in), cond = compare(c, in), rd = dreg(c, d, S0);
  E(c, 0x9a9f07e0u | (cond ^ 1) << 12 | rd); // cset
  out(c, d, rd);
}

static void bound(Cg *c, const Ins *in) {
  u32 ra = in_(c, in->a, S0);
  i64 b;
  if (!bindex(c, in, &b) || !alu_imm(c, SUBSI, ZR, ra, b)) rrr(c, SUBSR, ZR, ra, factor(c, in, S1));
  trap_on(c, HS, TRAP_BOUNDS, in);
}

static void trap_if(Cg *c, const Ins *in) {
  if (fused(c, in->a))
    trap_on(c, c->cc, in->c, in);
  else
    ool(c, CBNZ | in_(c, in->a, S0), in->c, in->line);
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
static void float_op(Cg *c, const Ins *in) {
  static const u32 OP[IR_OP_COUNT] = {
      [IR_FADD] = 0x1e602800u,  [IR_FSUB] = 0x1e603800u,  [IR_FMUL] = 0x1e600800u,  [IR_FDIV] = 0x1e601800u,
      [IR_FNEG] = 0x1e614000u,  [IR_FABS] = 0x1e60c000u,  [IR_FSQRT] = 0x1e61c000u, [IR_FFLOOR] = 0x1e654000u,
      [IR_FCEIL] = 0x1e64c000u, [IR_FTRUNC] = 0x1e65c000u};
  u32 d = dst(c, in), rd = dreg(c, d, FS0), op = OP[in->op] ^ single(in->ty);
  bool two = OPK[in->op] & B;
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

static void mul_add(Cg *c, const Ins *in) {
  u32 d = dst(c, in), rd = dreg(c, d, FS0);
  u32 x = in_(c, in->a, FS0), y = in_(c, in->b, FS1), z = in_(c, in->c, FS2);
  E(c, ((in->op == IR_FMA ? 0x1f400000u : 0x1f408000u) ^ single(in->ty)) | y << 16 | z << 10 | x << 5 | rd);
  out(c, d, rd);
}

static void bits(Cg *c, const Ins *in) {
  u32 d = dst(c, in), to = c->v[d].cls, from = c->v[in->a].cls, rd = dreg(c, d, to ? FS0 : S0);
  u32 ra = in_(c, in->a, from ? FS0 : S0);
  if (from != to)
    rr(c, to ? 0x9e670000u : 0x9e660000u, rd, ra); // fmov d, x and fmov x, d
  else if (to)
    fmov(c, rd, ra);
  else
    mov(c, rd, ra);
  out(c, d, rd);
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
          trap_on(c, MI, TRAP_CAST, in);
        }
      } else if (sg && !ty_is_signed(from) && ty_size(from) == 8) {
        lsr_imm(c, S1, ra, (u32)ty_size(to) * 8 - 1);
        ool(c, CBNZ | S1, TRAP_CAST, in->line);
      } else if (to == T_BOOL) {
        E(c, SUBSI | 1 << 10 | ra << 5 | ZR);
        trap_on(c, HI, TRAP_CAST, in);
      } else {
        cmp_fits(c, to, ra);
        trap_on(c, NE, TRAP_CAST, in);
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
    trap_on(c, LE, TRAP_CAST, in); // also if unordered
    rr(c, toint | 0x10000u, rd, fa);
    E(c, ADDSI | 1 << 10 | rd << 5 | ZR); // no float is 2^64 - 1, so that was too big
    trap_on(c, EQ, TRAP_CAST, in);
  } else {
    rr(c, toint, rd, fa);
    cmp_fits(c, to, rd);
    trap_on(c, NE, TRAP_CAST, in);
    E(c, (0x1e602000u ^ s) | fa << 16 | fa << 5);
    trap_on(c, VS, TRAP_CAST, in);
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

static void prefetch(Cg *c, const Ins *in) { mem(c, 0xf9800000u, 0, in_(c, in->a, S0), (i32)in->c, 8); } // pldl1keep

static void grow(Cg *c, const Ins *in, u32 i) {
  u32 len = in_(c, in->c, S0);
  rrr(c, SUBSR, ZR, len, in_(c, in->b, S1));
  ool(c, BCC | GE, O_GROW, i);
  c->ool[c->nool - 1].back = here(c);
}

// The free list for blocks of this size: offset in HuzCtx and base register of a load or store
static inline u32 free_list(const Ins *in) { return (HUZ_OFF_FREE / 8 + (in->c + 15) / 16) << 10 | CTX << 5; }

static void new_(Cg *c, const Ins *in, u32 i) {
  u32 d = dst(c, in), rd = dreg(c, d, S0), head = free_list(in);
  E(c, LDRX | head | rd);
  ool(c, CBZ | rd, O_NEW, i);
  E(c, LDRX | rd << 5 | S1);
  E(c, STRX | head | S1);
  c->ool[c->nool - 1].back = here(c);
  out(c, d, rd);
}

static void del(Cg *c, const Ins *in) {
  u32 ra = in_(c, in->a, S0), head = free_list(in);
  E(c, LDRX | head | S1);
  E(c, STRX | ra << 5 | S1);
  E(c, STRX | head | ra);
}

// 0: everything in reach, 1: no tbz, 2: conditional branches and literals may be out of reach
static int first_mode(const IrFunc *f) { return f->ncode < 3000 ? 0 : f->ncode < 100000 ? 1 : 2; }
