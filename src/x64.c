// x64.c - IR to x86-64 machine code, built for compile speed. What is the same for every processor is in native_regs.h.
//
// Registers while huz code runs:
//   rcx, rsi, rdi, r8-r11, xmm0-xmm12   free for values, lost in calls
//   rbx, rbp, r12-r14                   free for values, kept by calls (saved by the function that uses them)
//   rax, rdx, xmm13-xmm15               scratch inside one IR instruction
//   r15                                 HuzCtx
// Arguments and results of huz functions: the first 7 integers in rdi, rsi, rcx, r8-r11, the first 8 floats in
// xmm0-xmm7, the rest in 8 byte slots at the caller's rsp: first the stack arguments, then the stack results.
// Runtime functions follow the System V convention on every system.
//
// The code needs a processor of level x86-64-v3: AVX, FMA, BMI1, BMI2, LZCNT.
#include "backend.h"
#include "rt.h"
#include <immintrin.h>

// The shared slow paths (native_x64.h) keep every register except rax and rdx:
//   CALL_NEW    rax = bytes, a multiple of 16 -> rax = block
//   CALL_GROW   [rsp] = ptr, cap, len, element size -> [rsp] = ptr, cap

typedef uint8_t Unit;

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };

enum { S0 = RAX, S1 = RDX, CTX = R15, FS0 = 13, FS1 = 14, FS2 = 15 };

enum { ARGS_MIN = 7, TWO_OPERANDS = 1 };

static const uint32_t CALLER[2] = {0x0fc2u, 0x1fffu};
static const uint32_t CALLEE[2] = {0x7028u, 0};
static const uint32_t NO_ARGS[2] = {0, 0x1f00u};
#include "native_regs.h"

static inline u32 arg_reg(u32 op, u32 cl, u32 k) {
  static const u8 HUZ[7] = {RDI, RSI, RCX, R8, R9, R10, R11}, C_[6] = {RDI, RSI, RDX, RCX, R8, R9};
  if (cl) return k < 8 ? k : NONE;
  if (op == IR_RT) return k < 6 ? C_[k] : NONE;
  return k < 7 ? HUZ[k] : NONE;
}

static inline u32 result_reg(u32 op, u32 cl, u32 k) {
  if (op == IR_RT && !cl) return k ? RDX : RAX;
  return arg_reg(op, cl, k);
}

#ifdef _WIN32 // a place in the list is a register of either kind
static const u8 C_INTS[4] = {RCX, RDX, R8, R9};

static u32 c_places(const CFun *f, u32 *at) {
  for (u32 k = 0; k < f->nargs; k++) at[k] = k >= 4 ? 32 + 8 * k : ty_is_float(f->arg[k]) ? k : C_INTS[k];
  return 8 * (f->nargs > 4 ? f->nargs : 4); // the function may use the first four slots
}
#else
static u32 c_places(const CFun *f, u32 *at) {
  u32 nr[2] = {0, 0}, stk = 0;
  for (u32 k = 0; k < f->nargs; k++) {
    const u32 cl = ty_is_float(f->arg[k]), r = arg_reg(IR_RT, cl, nr[cl]++);
    at[k] = r < 32 ? r : 32 + stk;
    if (r >= 32) stk += 8;
  }
  return stk;
}
#endif

// ---------------------------------------------------------------- encoding helpers
// Conditions as the processor numbers them. x ^ 1 is the opposite of x.
enum {
  O_ = 0,
  NO_ = 1,
  LO = 2, // unsigned <, and the carry
  HS = 3,
  EQ = 4,
  NE = 5,
  LS = 6,
  HI = 7,
  MI = 8,
  PL = 9,
  UN = 10, // floats: one is NaN
  OR_ = 11,
  LT = 12,
  GE = 13,
  LE = 14,
  GT = 15,
  FEQ = 16,   // floats: EQ and not UN
  FNE = 17,   // floats: NE or UN
  BLEND = 18, // the compare has not been made yet, see compare
  ALWAYS = 20,
};

// Instructions: the opcode byte, and in the bits above it which prefixes it has
enum {
  P66 = 0x100, // with a prefix 66, F3 or F2
  PF3 = 0x200,
  PF2 = 0x300,
  M0F = 0x400, // opcode map 0F, 0F 38 or 0F 3A
  M38 = 0x800,
  M3A = 0xc00,
  W = 0x1000,    // 64 bits
  BREG = 0x2000, // the register operand is a byte
  BRM = 0x4000,  // the other one is
  // general registers: reg, r/m
  MOV = 0x8b,
  MOV_TO = 0x89, // r/m, reg
  LEA = 0x8d,
  TEST = 0x85,
  IMUL = M0F | 0xaf,
  SXTW = W | 0x63, // movsxd
  SXTH = W | M0F | 0xbf,
  SXTB = W | M0F | BRM | 0xbe,
  UXTH = M0F | 0xb7,
  UXTB = M0F | BRM | 0xb6,
  POPCNT = PF3 | M0F | 0xb8,
  TZCNT = PF3 | M0F | 0xbc,
  LZCNT = PF3 | M0F | 0xbd,
  // floats: add single() for f32
  FLOAD = PF2 | M0F | 0x10,
  FSTORE = PF2 | M0F | 0x11,
  FCMP = P66 | M0F | 0x2e,
  FTOINT = PF2 | M0F | 0x2c, // cvttsd2si
  FROMINT = PF2 | M0F | 0x2a,
  FXOR = M0F | 0x57,
  FAND = M0F | 0x54,
  FMOVE = M0F | 0x28,
  TO_X = P66 | M0F | W | 0x6e,   // movq xmm, r/m
  FROM_X = P66 | M0F | W | 0x7e, // movq r/m, xmm
};

enum { ADD, OR, ADC, SBB, AND, SUB, XOR, CMP }; // op reg, r/m is ALU(op); op r/m, imm is alu_imm

#define ALU(op) ((u32)(op) << 3 | 3)

enum { NOT = 2, NEG = 3, UMUL = 4, SMUL = 5, UDIV = 6, SDIV = 7 }; // unary, opcode F7

enum { SHL = 4, SHR = 5, SAR = 7 };

// A register, a place in memory, or a constant behind the code
typedef struct {
  u8 base, index, shift, kind;
  i32 off;
} Rm;

enum { REG, MEM, LIT };

enum { NO_INDEX = RSP };

static inline Rm R(u32 r) { return (Rm){(u8)r, 0, 0, REG, 0}; }

static inline Rm at(u32 base, i32 off) { return (Rm){(u8)base, NO_INDEX, 0, MEM, off}; }

static inline Rm at_index(u32 base, u32 index, u32 shift) { return (Rm){(u8)base, (u8)index, (u8)shift, MEM, 0}; }

static inline bool is(Rm m, u32 r) { return m.kind == REG && m.base == r; }

static Rm lit(Cg *c, u64 bits, u32 size) { // an instruction with an immediate cannot use it
  literal(c, 0, bits, size);
  return (Rm){0, 0, 0, LIT, (i32)(c->nlit - 1)};
}

static inline void byte(Cg *c, u32 x) { *c->p++ = (u8)x; }

static inline void word(Cg *c, u32 x) {
  memcpy(c->p, &x, 4);
  c->p += 4;
}

// ModR/M, SIB and distance
static inline u8 *operands(Cg *c, u8 *p, u32 reg, Rm m) {
  reg = (reg & 7) << 3;
  u32 b = m.base & 7;
  if (LIKELY(m.kind == REG)) {
    *p = (u8)(0xc0 | reg | b);
    return p + 1;
  }
  if (m.kind == LIT) { // [rip + distance]
    *p++ = (u8)(5 | reg);
    c->lit[m.off].at = (u32)(p - c->base);
    return p + 4;
  }
  bool sib = m.index != NO_INDEX || b == RSP;
  u32 mod = m.off == 0 && b != RBP ? 0 : m.off == (int8_t)m.off ? 1 : 2;
  p[0] = (u8)(mod << 6 | reg | (sib ? 4 : b));
  p[1] = (u8)((u32)m.shift << 6 | (m.index & 7u) << 3 | b);
  p += 1 + sib;
  memcpy(p, &m.off, 4);
  return p + (mod == 2 ? 4 : mod);
}

static inline __attribute__((always_inline)) void encode(Cg *c, u32 op, u32 reg, Rm m) {
  static const u8 PREFIX[4] = {0, 0x66, 0xf3, 0xf2};
  u8 *p = c->p; // a local copy: the bytes written could be part of c for all the compiler knows
  u32 rex = (op & W) >> 9 | (reg & 8) >> 1 | (m.index & 8u) >> 2 | (m.base & 8u) >> 3;
  if (((op & BREG) && reg >= 4) || ((op & BRM) && m.kind == REG && m.base >= 4)) rex |= 0x40; // sil, not dh
  if (op & PF2) *p++ = PREFIX[op >> 8 & 3];
  *p = (u8)(0x40 | rex);
  p += rex != 0;
  if (op & M3A) {
    *p++ = 0x0f;
    if ((op & M3A) != M0F) *p++ = (op & M3A) == M38 ? 0x38 : 0x3a;
  }
  *p++ = (u8)op;
  c->p = operands(c, p, reg, m);
}

static void __attribute__((noinline)) ins(Cg *c, u32 op, u32 reg, Rm m) { encode(c, op, reg, m); }

// The same if both are registers, which the compiler makes a few instructions of when it knows op
static inline __attribute__((always_inline)) void ins_rr(Cg *c, u32 op, u32 reg, u32 r) { encode(c, op, reg, R(r)); }

// The same with three operands: reg = v op m
static void vex(Cg *c, u32 op, u32 reg, u32 v, Rm m) {
  u8 *p = c->p;
  u32 r = ~reg << 4 & 0x80, tail = (~v & 15) << 3 | (op >> 8 & 3);
  if ((op & (M3A | W)) == M0F && !((m.index | m.base) & 8)) {
    p[0] = 0xc5;
    p[1] = (u8)(r | tail);
    p += 2;
  } else {
    p[0] = 0xc4;
    p[1] = (u8)(r | (~(u32)m.index << 3 & 0x40) | (~(u32)m.base << 2 & 0x20) | (op >> 10 & 3));
    p[2] = (u8)((op & W) >> 5 | tail);
    p += 3;
  }
  *p++ = (u8)op;
  c->p = operands(c, p, reg, m);
}

static inline void mov(Cg *c, u32 d, u32 s) {
  if (d != s) ins_rr(c, W | MOV, d, s);
}

static inline void fmov(Cg *c, u32 d, u32 s) {
  if (d != s) vex(c, FMOVE, d, 0, R(s));
}

static void movi(Cg *c, u32 d, u64 x) {
  if (x >> 32 && x == (u64)(i64)(i32)x) {
    ins_rr(c, W | 0xc7, 0, d);
    word(c, (u32)x);
    return;
  }
  u32 rex = (x >> 32 ? 8 : 0) | d >> 3;
  if (rex) byte(c, 0x40 | rex);
  byte(c, 0xb8 | (d & 7));
  word(c, (u32)x);
  if (x >> 32) word(c, (u32)(x >> 32));
}

static void alu_imm(Cg *c, u32 w, u32 op, Rm m, i32 k) { // m = m op k
  bool small = k == (int8_t)k;
  ins(c, w | (small ? 0x83 : 0x81), op, m);
  if (small)
    byte(c, (u32)k);
  else
    word(c, (u32)k);
}

static void shift_imm(Cg *c, u32 w, u32 op, u32 r, u32 by) { // r = r op by
  if (!by) return;
  ins_rr(c, w | (by == 1 ? 0xd1 : 0xc1), op, r);
  if (by != 1) byte(c, by);
}

// Bring the low bits of s into the canonical form of type ty.
static void extend(Cg *c, u32 ty, u32 d, Rm s) {
  static const u32 OP[T_COUNT] = {
      [T_I64] = W | MOV, [T_U64] = W | MOV, [T_PTR] = W | MOV, [T_I32] = SXTW, [T_U32] = MOV,
      [T_I16] = SXTH,    [T_U16] = UXTH,    [T_I8] = SXTB,     [T_U8] = UXTB,  [T_BOOL] = UXTB};
  ins(c, OP[ty], d, s);
}

static void canon(Cg *c, u32 ty, u32 d, u32 s) {
  if (ty_size(ty) == 8) {
    mov(c, d, s);
    return;
  }
  extend(c, ty, d, R(s));
  if (ty == T_BOOL) alu_imm(c, 0, AND, R(d), 1);
}

// Flags of comparing r (not rdx) with the canonical form of its low bits: EQ means r fits the narrow type ty.
static void cmp_fits(Cg *c, u32 ty, u32 r) {
  extend(c, ty, S1, R(r));
  ins_rr(c, W | ALU(CMP), S1, r);
}

// ---------------------------------------------------------------- choices of the register allocation
// Can k be the immediate of an instruction that computes in this type?
static inline bool fits(u32 ty, i64 k) { return ty_size(ty) < 8 || k == (i32)k; }

static bool folds(const Cg *c, const Ins *in, const V *q, u32 which) {
  if (in->op == IR_MOV) return true;
  if (q->flags & VF_FLT) {
    const Ins *d = &c->f->code[q->def];
    return which == (in->op == IR_ST ? B : C) && (in->op == IR_ST || in->op == IR_STX) &&
           (d->ty == T_F32 || (!d->b && !d->c));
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
  case IR_OR:
  case IR_XOR:
  case IR_MUL:
  case IR_MULW:
  case IR_MULF:
  case IR_ST: return which == B && fits(in->ty, k);
  case IR_AND: return which == B && (fits(in->ty, k) || !((u64)k >> 32));
  case IR_BOUND:
  case IR_LDX:
  case IR_LEA: return which == B && k == (i32)k;
  case IR_STX: return (which == B && k == (i32)k) || (which == C && fits(in->ty, k));
  case IR_SHL:
  case IR_SHR: return which == B;
  case IR_DIV:
  case IR_REM: return which == B && k > 0;
  case IR_SEL: return which != A;
  default: return false;
  }
}

static inline float fresh_cost(u32 used) { // a push and a pop
  (void)used;
  return 2.0f * W0;
}

static inline u32 free_regs(const u32 *rend, u32 start) {
  __m256i s = _mm256_set1_epi32((int)start), a = _mm256_loadu_si256((const __m256i *)(const void *)rend),
          b = _mm256_loadu_si256((const __m256i *)(const void *)(rend + 8));
  __m256i x = _mm256_cmpeq_epi32(_mm256_max_epu32(a, s), a), y = _mm256_cmpeq_epi32(_mm256_max_epu32(b, s), b);
  u32 busy = (u32)_mm256_movemask_ps(_mm256_castsi256_ps(x)) | (u32)_mm256_movemask_ps(_mm256_castsi256_ps(y)) << 8;
  return ~busy & 0xffff;
}

// Is m a multiplication by 2, 4 or 8, or a shift that does the same?
static bool scale_of(const Cg *c, const Ins *m, u32 *by) {
  i64 k;
  if (!bconst(c, m, &k)) return false;
  *by = m->op == IR_SHL ? (u32)k : k == 2 ? 1 : k == 4 ? 2 : k == 8 ? 3 : 0;
  return *by >= 1 && *by <= 3 && (m->op != IR_SHL || (u64)k <= 3);
}

static inline bool loads(const Ins *in) { return in->op == IR_LD || in->op == IR_LDX; }

// Can u read what the load d gives it as v from memory itself? Arithmetic only on 8 bytes: narrower integers are often
// computed in more bits than they have.
static bool reads_memory(const Cg *c, const Ins *d, const Ins *u, u32 v) {
  bool imm = u->fl & F_IMM;
  i64 k;
  switch (u->op) {
  case IR_FMUL: // if it becomes part of a fused a * b + c, it needs registers
    if ((u->fl & F_RELAX) && (u[1].op == IR_FADD || u[1].op == IR_FSUB)) return false;
    // fall through
  case IR_FADD:
  case IR_FSUB:
  case IR_FDIV: return u->b == v;
  case IR_CMP:
  case IR_JCC:
    if (ty_is_float(u->ty)) return false;
    // fall through
  case IR_BOUND:
    // A compare reads 8 bytes of memory if its own type has 8, and 4 otherwise. The load may be narrower than that
    // type: a cast that only passes the 64 bits of a register on is gone by now (same_bits).
    if (ty_size(d->ty) != (u->op == IR_BOUND || ty_size(u->ty) == 8 ? 8 : 4)) return false;
    return imm || u->b == v || (bconst(c, u, &k) && k == (i32)k);
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_ADDW:
  case IR_SUBW:
  case IR_MULW:
  case IR_AND:
  case IR_OR:
  case IR_XOR: return !imm && u->b == v && ty_size(d->ty) == 8 && ty_size(u->ty) == 8;
  }
  return false;
}

static bool fuse(const Cg *c, const Ins *d, const Ins *u, u32 v) {
  u32 by;
  switch (d->op) {
  case IR_LD:
  case IR_LDX: return reads_memory(c, d, u, v);
  case IR_CMP: return u->op == IR_JNZ || u->op == IR_JZ || u->op == IR_TRAPIF || (u->op == IR_SEL && u->a == v);
  case IR_AND:
    if (u->op == IR_JNZ || u->op == IR_JZ) return true;
    return u->op == IR_JCC && u->a == v && (u->fl & F_IMM) && u->b == 0 && u->x <= CC_NE;
  case IR_FMUL: return (u->op == IR_FADD || u->op == IR_FSUB) && (d->fl & u->fl & F_RELAX) && d->ty == u->ty;
  case IR_MUL:
    if (!(d->fl & F_SAFE)) return false;
    // fall through
  case IR_SHL:
  case IR_MULW: // the scaled operand of lea
    if (ty_size(d->ty) != 8 || ty_size(u->ty) != 8 || (u->fl & F_IMM)) return false;
    return (u->op == IR_ADDW || (u->op == IR_ADD && (u->fl & F_SAFE))) && scale_of(c, d, &by);
  }
  return false;
}

// ---------------------------------------------------------------- operands
static inline Rm slot(const Cg *c, const V *q) { return at(RSP, (i32)slot_off(c, q)); }

static void slot_load(Cg *c, u32 cl, u32 r, u32 off) {
  if (cl)
    vex(c, FLOAD, r, 0, at(RSP, (i32)off));
  else
    ins(c, W | MOV, r, at(RSP, (i32)off));
}

static void slot_store(Cg *c, u32 cl, u32 r, u32 off) {
  if (cl)
    vex(c, FSTORE, r, 0, at(RSP, (i32)off));
  else
    ins(c, W | MOV_TO, r, at(RSP, (i32)off));
}

static inline u32 single(u32 ty) { return ty == T_F32 ? 0x100u : 0; } // xor turns F2 forms into F3 forms

static u64 float_bits(const Ins *d) { // of an FCONST, in its own type
  u64 bits = (u64)d->c << 32 | d->b;
  if (d->ty != T_F32) return bits;
  double x;
  memcpy(&x, &bits, 8);
  float f = (float)x;
  u32 b;
  memcpy(&b, &f, 4);
  return b;
}

static void float_const(Cg *c, u32 r, u32 ty, u64 bits) { // bits in type ty
  if (bits)
    vex(c, FLOAD ^ single(ty), r, 0, lit(c, bits, ty == T_F32 ? 4 : 8));
  else
    vex(c, FXOR, r, r, R(r));
}

static void fconst(Cg *c, u32 r, u32 ty, u64 bits) {
  Ins d = {.ty = (u8)ty, .b = (u32)bits, .c = (u32)(bits >> 32)};
  float_const(c, r, ty, float_bits(&d));
}

static void address(Cg *c, u32 kind, u32 target, u32 r) { // lea r, [rip + distance]
  byte(c, 0x48 | r >> 3 << 2);
  byte(c, LEA);
  byte(c, 5 | (r & 7) << 3);
  reloc(c, kind, target);
  word(c, 0);
}

static u32 inz(Cg *c, u32 v, u32 scr) { return in_(c, v, scr); }

// The place that a load or store reaches. It may need rax for the base and rdx for the index.
static Rm place(Cg *c, const Ins *in) {
  u32 base = in_(c, in->a, S0), index = S1;
  i64 k, size = ty_size(in->ty);
  if (in->op == IR_LD || in->op == IR_ST) return at(base, (i32)in->c);
  bool con = bindex(c, in, &k);
  if (con && k * size == (i32)(k * size)) return at(base, (i32)(k * size));
  if (con)
    movi(c, S1, (u64)k);
  else
    index = in_(c, in->b, S1);
  return at_index(base, index, (u32)__builtin_ctz((u32)size));
}

static Rm __attribute__((noinline)) load_operand(Cg *c, const V *q) { // of a load that its user makes, see reads_memory
  const Ins *in = &c->f->code[q->def];
  Rm m = place(c, in);
  if (q->cls || (m.base != S0 && m.index != S1)) return m;
  ins(c, W | MOV, S1, m); // the user may need rax
  return R(S1);
}

// v as an operand that may be in memory. A constant is brought into scr.
static inline Rm rm_(Cg *c, u32 v, u32 scr) {
  const V *q = &c->v[v];
  if (LIKELY(q->home < 32)) return R(q->home);
  if (q->home == H_SPILL) return slot(c, q);
  if (q->home == H_FUSED) return load_operand(c, q);
  return R(slow_in(c, v, scr));
}

static Rm float_rm(Cg *c, u32 v, u32 scr) { // the same for floats, whose constants are in memory, too
  const V *q = &c->v[v];
  if (q->home != H_CONST) return rm_(c, v, scr);
  const Ins *d = &c->f->code[q->def];
  u64 bits = float_bits(d);
  if (bits) return lit(c, bits, d->ty == T_F32 ? 4 : 8);
  return R(slow_in(c, v, scr));
}

static inline void load(Cg *c, u32 v, u32 r) { // r = v
  u32 h = c->v[v].home;
  if (h != r) slow_in(c, v, r);
}

// r = a, before an instruction that computes r = r op b. b must not need the old r any more.
static inline void load_beside(Cg *c, u32 a, u32 r, Rm *b) {
  if (b->kind == MEM && (b->base == r || b->index == r)) {
    ins(c, W | MOV, S1, *b);
    *b = R(S1);
  }
  load(c, a, r);
}

static Rm operand_b(Cg *c, const Ins *in, u32 scr) { // constant or not
  i64 k;
  if (!(in->fl & F_IMM)) return rm_(c, in->b, scr);
  bconst(c, in, &k);
  movi(c, scr, (u64)k);
  return R(scr);
}

// ---------------------------------------------------------------- branches and out-of-line code
#define SHORT 0x80000000u // in Fix.at: the distance is one byte

enum { NEAR = 10 }; // labels so many instructions ahead are taken to be in reach of a short branch

static void branch(Cg *c, u32 cond, i64 d) { // over d bytes, counted from the start of this instruction
  if (d - 2 >= -128 && c->mode < 2) {
    byte(c, cond == ALWAYS ? 0xeb : 0x70 | cond);
    byte(c, (u32)(d - 2));
  } else if (cond == ALWAYS) {
    byte(c, 0xe9);
    word(c, (u32)(d - 5));
  } else {
    byte(c, 0x0f);
    byte(c, 0x80 | cond);
    word(c, (u32)(d - 6));
  }
}

static void br_to(Cg *c, const Ins *in, u32 cond, u32 lab) { // in: the instruction being compiled
  const Lab *l = &c->lab[lab];
  if (l->off != NONE) {
    branch(c, cond, (i64)l->off - here(c));
  } else if (c->mode == 0 && l->at - (u32)(in - c->f->code) <= NEAR) {
    byte(c, cond == ALWAYS ? 0xeb : 0x70 | cond);
    to_label(c, here(c) | SHORT, lab);
    byte(c, 0);
  } else {
    if (cond != ALWAYS) byte(c, 0x0f);
    byte(c, cond == ALWAYS ? 0xe9 : 0x80 | cond);
    to_label(c, here(c), lab);
    word(c, 0);
  }
}

static void br_if(Cg *c, const Ins *in, u32 cond, u32 lab) {
  if (cond == FEQ) {
    byte(c, 0x70 | UN); // over the next one
    u8 *over = c->p;
    byte(c, 0);
    br_to(c, in, EQ, lab);
    *over = (u8)(c->p - over - 1);
  } else if (cond == FNE) {
    br_to(c, in, NE, lab);
    br_to(c, in, UN, lab);
  } else {
    br_to(c, in, cond, lab);
  }
}

static void patch(Cg *c, u32 at, u32 target) {
  if (at & SHORT) {
    at &= ~SHORT;
    u32 d = target - at - 1;
    if (d > 127) c->far = true;
    c->base[at] = (u8)d;
  } else {
    u32 d = target - at - 4;
    memcpy(c->base + at, &d, 4);
  }
}

static void ool(Cg *c, u32 cond, u32 kind, u32 arg) { // to code behind the function
  if (cond != ALWAYS) byte(c, 0x0f);
  byte(c, cond == ALWAYS ? 0xe9 : 0x80 | cond);
  to_slow(c, here(c), kind, arg);
  word(c, 0);
}

static void trap_on(Cg *c, u32 cond, u32 kind, const Ins *in) {
  if (cond == FEQ) {
    byte(c, 0x70 | UN);
    byte(c, 6); // over the next one
    cond = EQ;
  } else if (cond == FNE) {
    ool(c, UN, kind, in->line);
    cond = NE;
  }
  ool(c, cond, kind, in->line);
}

static void trap(Cg *c, u32 kind, u32 line) { ool(c, ALWAYS, kind, line); }

static void jump(Cg *c, const Ins *in, u32 lab) { br_to(c, in, ALWAYS, lab); }

static void back_if(Cg *c, u32 cond, u32 to) { branch(c, cond, (i64)to - here(c)); }

static void jump_back(Cg *c, u32 to) { back_if(c, ALWAYS, to); }

static void call_image(Cg *c, u32 target) {
  byte(c, 0xe8);
  reloc(c, REL_CALL, target);
  word(c, 0);
}

static void call_rt(Cg *c, u32 id) {
  if (!c->calls) alu_imm(c, W, AND, R(RSP), -16); // this one does not return, and the frame was not made for it
  ins(c, 0xff, 2, at(CTX, (i32)HUZ_SLOT(id) * 8));
}

static void call_c(Cg *c, u32 k) {
  const CFun *f = &g_cfuns[k];
  if (f->more) { // printf and the like do not know what they get
#ifdef _WIN32
    for (u32 j = 0; j < 4 && j < f->nargs; j++)
      if (ty_is_float(f->arg[j])) ins(c, FROM_X, j, R(C_INTS[j]));
#else
    u32 floats = 0;
    for (u32 j = 0; j < f->nargs; j++) floats += ty_is_float(f->arg[j]);
    movi(c, RAX, floats < 8 ? floats : 8);
#endif
  }
  ins(c, W | MOV, R11, at(CTX, HUZ_OFF_CFUN)); // passes nothing, and what was in it has been saved
  ins(c, 0xff, 2, at(R11, (i32)k * 8));
}

static void c_store(Cg *c, u32 ty, u32 r, u32 off) { slot_store(c, ty_is_float(ty), r, off); }

static void trap_call(Cg *c, u32 kind) {
  movi(c, RDI, kind);
  call_rt(c, RT_trap);
}

static void push(Cg *c, u32 r) {
  if (r >= 8) byte(c, 0x41);
  byte(c, 0x50 | (r & 7));
}

static void pop(Cg *c, u32 r) {
  if (r >= 8) byte(c, 0x41);
  byte(c, 0x58 | (r & 7));
}

// ---------------------------------------------------------------- the frame
// From rsp up: arguments and results of calls, slots, saved registers, return address
static void prologue(Cg *c) {
  c->savesz = 8 + 8 * (u32)__builtin_popcount(c->saved[0]);
  c->frame = c->savesz + c->outsz + c->nslot * 8;
  c->slots = c->outsz;
  if (c->calls && c->frame & 8) c->frame += 8; // C functions want rsp to be a multiple of 16
  for (u32 m = c->saved[0]; m; m &= m - 1) push(c, (u32)__builtin_ctz(m));
  // Touch every page of a big frame in order, so that a stack overflow hits the guard page
  u32 rest = c->frame - c->savesz, pages = rest / 4096;
  if (pages > 4) {
    movi(c, S0, pages);
    u32 top = here(c);
    alu_imm(c, W, SUB, R(RSP), 4096);
    ins(c, W | MOV_TO, S0, at(RSP, 0));
    alu_imm(c, 0, SUB, R(S0), 1);
    back_if(c, NE, top);
  } else {
    for (u32 k = 0; k < pages; k++) {
      alu_imm(c, W, SUB, R(RSP), 4096);
      ins(c, W | MOV_TO, S0, at(RSP, 0));
    }
  }
  rest -= pages * 4096;
  if (rest) alu_imm(c, W, SUB, R(RSP), (i32)rest);
}

static void epilogue(Cg *c) {
  if (c->frame != c->savesz) alu_imm(c, W, ADD, R(RSP), (i32)(c->frame - c->savesz));
  for (u32 m = c->saved[0]; m;) {
    u32 r = 31 - (u32)__builtin_clz(m);
    m ^= 1u << r;
    pop(c, r);
  }
  byte(c, 0xc3);
}

// ---------------------------------------------------------------- integer arithmetic
static void overflowed(Cg *c, const Ins *in, u32 how, u32 cond) { // cond holds if it happened
  if (how == TRAP) {
    trap_on(c, cond, TRAP_OVERFLOW, in);
    return;
  }
  const V *q = &c->v[in->c]; // |= cond
  ins_rr(c, M0F | BRM | 0x90 | cond, 0, S1);
  if (q->home < 32)
    ins_rr(c, BREG | 0x0a, q->home, S1);
  else if (q->home == H_SPILL)
    ins(c, BREG | 0x08, S1, slot(c, q));
}

static void add_sub(Cg *c, const Ins *in, bool sub, u32 how) {
  u32 ty = in->ty, d = dst(c, in), rd = dreg(c, d, S0), size = (u32)ty_size(ty), t = rd;
  bool sg = ty_is_signed(ty), checked = how >= TRAP;
  u32 w = size == 8 || (sg && (how == SAFE || size < 4)) ? W : 0;
  if ((fused(c, in->a) || (!(in->fl & F_IMM) && fused(c, in->b))) && !loads(in - 1)) { // other + x * 2, 4 or 8
    const Ins *m = in - 1;
    u32 by = 0, x = in_(c, m->a, S1), other = in_(c, fused(c, in->a) ? in->b : in->a, S0);
    scale_of(c, m, &by);
    ins(c, W | LEA, rd, at_index(other, x, by));
    out(c, d, rd);
    return;
  }
  i64 k;
  u32 ha = c->v[in->a].home;
  if (bconst(c, in, &k) && fits(ty, k)) {
    if (!checked && ha < 32 && ha != rd && (i32)k != INT32_MIN) {
      ins(c, w | LEA, rd, at(ha, sub ? -(i32)k : (i32)k));
    } else {
      load(c, in->a, rd);
      alu_imm(c, w, sub ? SUB : ADD, R(rd), (i32)k);
    }
  } else {
    Rm b = operand_b(c, in, S1);
    if (!checked && !sub && ha < 32 && ha != rd && b.kind == REG && b.base != rd) {
      ins(c, w | LEA, rd, at_index(ha, b.base, 0));
    } else {
      if (is(b, rd) && !sub) { // rd = a + rd
        b = rm_(c, in->a, S0);
      } else {
        if (is(b, rd)) t = S0;
        load_beside(c, in->a, t, &b);
      }
      ins(c, w | ALU(sub ? SUB : ADD), t, b);
    }
  }
  if (checked && size >= 4) {
    overflowed(c, in, how, sg ? O_ : LO);
    if (ty == T_I32) canon(c, ty, t, t);
  } else if (checked) {
    cmp_fits(c, ty, t);
    overflowed(c, in, how, NE);
    if (how == FLAG) canon(c, ty, t, t);
  } else if (how == WRAP && size < 8 && ty != T_U32) {
    canon(c, ty, t, t);
  }
  mov(c, rd, t);
  out(c, d, rd);
}

static void mul(Cg *c, const Ins *in, u32 how) {
  u32 ty = in->ty, d = dst(c, in), rd = dreg(c, d, S0), size = (u32)ty_size(ty);
  bool sg = ty_is_signed(ty), checked = how >= TRAP, half = checked && ty == T_I32;
  u32 w = size == 8 || (how != WRAP && !half) ? W : 0;
  i64 k;
  bool con = bconst(c, in, &k);
  if (size == 8 && !sg && checked) { // rdx:rax = rax * b
    Rm b = operand_b(c, in, S1);
    load_beside(c, in->a, S0, &b);
    ins(c, W | 0xf7, UMUL, b);
    overflowed(c, in, how, O_);
    mov(c, rd, S0);
    out(c, d, rd);
    return;
  }
  if (con && !checked && pow2(k)) {
    load(c, in->a, rd);
    shift_imm(c, w, SHL, rd, (u32)__builtin_ctzll((u64)k));
  } else if (con && !checked && (k == 3 || k == 5 || k == 9)) {
    u32 ra = in_(c, in->a, S0);
    ins(c, w | LEA, rd, at_index(ra, ra, k == 3 ? 1 : k == 5 ? 2 : 3));
  } else if (con && (k == (i32)k || !w)) {
    Rm a = rm_(c, in->a, S0);
    bool small = (i32)k == (int8_t)k;
    ins(c, w | (small ? 0x6b : 0x69), rd, a);
    if (small)
      byte(c, (u32)k);
    else
      word(c, (u32)k);
  } else {
    Rm b = operand_b(c, in, S1);
    if (is(b, rd))
      b = rm_(c, in->a, S0);
    else
      load_beside(c, in->a, rd, &b);
    ins(c, w | IMUL, rd, b);
  }
  if (checked) {
    if (!half && size < 8) cmp_fits(c, ty, rd);
    overflowed(c, in, how, half || size == 8 ? O_ : NE);
    if (half || how == FLAG) canon(c, ty, rd, rd);
  } else if (how == WRAP && size < 8 && ty != T_U32) {
    canon(c, ty, rd, rd);
  }
  out(c, d, rd);
}

static void mul_high(Cg *c, const Ins *in) {
  u32 d = dst(c, in), rd = dreg(c, d, S0);
  Rm b = operand_b(c, in, S0);
  load(c, in->a, S1);
  vex(c, PF2 | M38 | W | 0xf6, rd, S0, b); // mulx
  out(c, d, rd);
}

// rd = a / k or a % k for a constant k >= 3 that is no power of two: multiply by a rounded-up
// reciprocal, keep the high part, and correct the sign. The quotient is made in rdx.
static void div_const(Cg *c, const Ins *in, u32 rd, u64 k, bool rem) {
  typedef unsigned __int128 u128;
  bool narrow = ty_size(in->ty) < 8, sg = ty_is_signed(in->ty), round = sg;
  u32 p = 63 - (u32)__builtin_clzll(k);
  if (narrow) {
    u64 num = 1ull << (32 + p), m = num / k + 1, e = k - num % k;
    if (sg || e < 1ull << p) { // the product fits 64 bits
      Rm a = rm_(c, in->a, S0);
      movi(c, S1, m);
      ins(c, W | IMUL, S1, a);
      if (!sg) shift_imm(c, W, SHR, S1, 32 + p);
      p += 32;
    } else {
      Rm a = rm_(c, in->a, S1);
      movi(c, S0, ~0ull / k + 1);
      ins(c, W | 0xf7, UMUL, a);
    }
  } else if (sg) {
    u128 num = (u128)1 << (63 + p);
    u64 m = (u64)(num / k), r = (u64)(num - (u128)m * k);
    bool add = k - r >= 1ull << p;
    if (add) m *= 2; // one bit more; r <= k - 2^p and k < 2^(p+1), so 2r < k and nothing carries
    Rm a = rm_(c, in->a, S1);
    movi(c, S0, m + 1);
    ins(c, W | 0xf7, SMUL, a);
    if (add) ins(c, W | ALU(ADD), S1, rm_(c, in->a, S0));
    if (!add) p--;
  } else {
    u32 pre = 0;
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
    Rm a = R(S1);
    if (pre) {
      load(c, in->a, S1);
      shift_imm(c, W, SHR, S1, pre);
    } else {
      a = rm_(c, in->a, S1);
    }
    movi(c, S0, m + 1);
    ins(c, W | 0xf7, UMUL, a);
    if (add) {
      load(c, in->a, S0);
      ins_rr(c, W | ALU(SUB), S0, S1);
      shift_imm(c, W, SHR, S0, 1);
      ins_rr(c, W | ALU(ADD), S1, S0);
    }
    shift_imm(c, W, SHR, S1, p);
  }
  if (round) { // rdx = (rdx >> p) + (rdx < 0)
    mov(c, S0, S1);
    shift_imm(c, W, SAR, S0, p);
    shift_imm(c, W, SHR, S1, 63);
    ins_rr(c, W | ALU(ADD), S1, S0);
  }
  if (!rem) {
    mov(c, rd, S1);
    return;
  }
  if (k <= INT32_MAX) {
    ins_rr(c, W | 0x69, S1, S1);
    word(c, (u32)k);
  } else {
    movi(c, S0, k);
    ins_rr(c, W | IMUL, S1, S0);
  }
  load(c, in->a, rd);
  ins_rr(c, W | ALU(SUB), rd, S1);
}

enum { O_NEW = TRAP_COUNT, O_GROW, O_DIV, O_FROM_U64, O_TO_INT };

static void divide(Cg *c, const Ins *in, bool rem) {
  u32 ty = in->ty, d = dst(c, in), rd = dreg(c, d, S0), size = (u32)ty_size(ty);
  bool sg = ty_is_signed(ty), check = !(in->fl & F_SAFE), wide = size == 8;
  i64 k = 0;
  bool con = bconst(c, in, &k);
  if (con && k == 0 && check) {
    trap(c, TRAP_DIVZERO, in->line);
    return;
  }
  if (con && k == 1) {
    if (rem)
      movi(c, rd, 0);
    else
      load(c, in->a, rd);
    out(c, d, rd);
    return;
  }
  if (con && (pow2(k) || (!sg && (u64)k == 1ull << 63))) {
    u32 s = (u32)__builtin_ctzll((u64)k);
    if (!sg) {
      load(c, in->a, rd);
      if (!rem)
        shift_imm(c, W, SHR, rd, s);
      else if (s < 32)
        alu_imm(c, 0, AND, R(rd), (i32)((1u << s) - 1));
      else {
        movi(c, S1, s);
        vex(c, M38 | W | 0xf5, rd, S1, R(rd)); // bzhi: the low s bits
      }
    } else { // negative numbers round towards zero
      u32 ra = in_(c, in->a, S0);
      mov(c, S1, ra);
      if (s > 1) shift_imm(c, W, SAR, S1, 63);
      shift_imm(c, W, SHR, S1, 64 - s);
      ins_rr(c, W | ALU(ADD), S1, ra);
      if (!rem) {
        shift_imm(c, W, SAR, S1, s);
        mov(c, rd, S1);
      } else {
        if (s < 32) {
          alu_imm(c, W, AND, R(S1), (i32)(0 - (1u << s)));
        } else {
          shift_imm(c, W, SHR, S1, s);
          shift_imm(c, W, SHL, S1, s);
        }
        mov(c, rd, ra);
        ins_rr(c, W | ALU(SUB), rd, S1);
      }
    }
    out(c, d, rd);
    return;
  }
  if (con && (k > 2 || (!sg && k < 0))) {
    div_const(c, in, rd, (u64)k, rem);
    out(c, d, rd);
    return;
  }
  if (con && k == -1) { // -a, and MIN has none
    load(c, in->a, S0);
    ins_rr(c, (size == 4 ? 0 : W) | 0xf7, NEG, S0);
    if (check) {
      if (size < 4) cmp_fits(c, ty, S0);
      trap_on(c, size < 4 ? NE : O_, TRAP_OVERFLOW, in);
    }
    if (rem)
      movi(c, rd, 0);
    else
      canon(c, ty, rd, S0);
    out(c, d, rd);
    return;
  }
  // rax, rdx = rdx:rax / b, rdx:rax % b
  u32 w = wide ? W : 0;
  Rm b = con ? lit(c, (u64)k, 8) : rm_(c, in->b, S1);
  if (check && !con) {
    if (b.kind == REG)
      ins(c, w | TEST, b.base, b);
    else
      alu_imm(c, w, CMP, b, 0);
    trap_on(c, EQ, TRAP_DIVZERO, in);
  }
  load(c, in->a, S0);
  if (wide && !con) { // most numbers are small, and many processors divide 32 bits much faster
    mov(c, S1, S0);
    ins(c, W | ALU(OR), S1, b);
    shift_imm(c, W, SHR, S1, 32);
    ool(c, NE, O_DIV, (u32)(in - c->f->code));
    ins(c, 0xf7, UDIV, b);
    c->ool[c->nool - 1].back = here(c);
  } else if (sg) {
    bool one = check && !con && size == 4; // MIN / -1 would stop the program with a signal
    if (one) {
      alu_imm(c, 0, CMP, b, -1);
      ool(c, EQ, O_DIV, (u32)(in - c->f->code));
    }
    if (wide) byte(c, 0x48);
    byte(c, 0x99); // cdq, cqo
    ins(c, w | 0xf7, SDIV, b);
    if (one) c->ool[c->nool - 1].back = here(c);
    if (check && !con && size < 4) {
      alu_imm(c, 0, CMP, R(S0), 1 << (size * 8 - 1));
      trap_on(c, EQ, TRAP_OVERFLOW, in);
    }
  } else {
    ins_rr(c, ALU(XOR), S1, S1);
    ins(c, w | 0xf7, UDIV, b);
  }
  canon(c, sg && !wide ? T_I32 : T_I64, rd, rem ? S1 : S0);
  out(c, d, rd);
}

static void slow_divide(Cg *c, const Ins *in, u32 back) { // rax = a; b is -1, or something does not fit 32 bits
  bool sg = ty_is_signed(in->ty), wide = ty_size(in->ty) == 8;
  u32 w = wide ? W : 0;
  Rm b = rm_(c, in->b, S1);
  if (sg && !(in->fl & F_SAFE)) {
    u8 *over = NULL;
    if (wide) {
      alu_imm(c, W, CMP, b, -1);
      byte(c, 0x70 | NE);
      over = c->p;
      byte(c, 0);
    }
    ins_rr(c, w | 0xf7, NEG, S0);
    trap_on(c, O_, TRAP_OVERFLOW, in);
    ins_rr(c, ALU(XOR), S1, S1);
    jump_back(c, back);
    if (!wide) return;
    *over = (u8)(c->p - over - 1);
  }
  if (sg) {
    byte(c, 0x48);
    byte(c, 0x99); // cqo
  } else {
    ins_rr(c, ALU(XOR), S1, S1);
  }
  ins(c, W | 0xf7, sg ? SDIV : UDIV, b);
  jump_back(c, back);
}

static void test_zero(Cg *c, u32 v) { // EQ if v is 0
  u32 w = ty_size(c->f->vty[v]) == 8 ? W : 0;
  Rm m = rm_(c, v, S0);
  if (m.kind == REG)
    ins(c, w | TEST, m.base, m);
  else
    alu_imm(c, w, CMP, m, 0);
}

static void negate(Cg *c, const Ins *in) {
  u32 ty = in->ty, d = dst(c, in), rd = dreg(c, d, S0), size = (u32)ty_size(ty);
  bool check = !(in->fl & F_SAFE);
  if (check && !ty_is_signed(ty)) {
    test_zero(c, in->a);
    trap_on(c, NE, TRAP_OVERFLOW, in);
    movi(c, rd, 0);
  } else {
    load(c, in->a, rd);
    ins_rr(c, (check && size == 4 ? 0 : W) | 0xf7, NEG, rd);
    if (check) {
      if (size < 4) cmp_fits(c, ty, rd);
      trap_on(c, size < 4 ? NE : O_, TRAP_OVERFLOW, in);
      if (size == 4) canon(c, ty, rd, rd);
    }
  }
  out(c, d, rd);
}

static void shift(Cg *c, const Ins *in, bool left) {
  u32 ty = in->ty, d = dst(c, in), rd = dreg(c, d, S0), bits = (u32)ty_size(ty) * 8;
  bool sg = ty_is_signed(ty);
  i64 k;
  if (bconst(c, in, &k)) {
    if ((u64)k >= bits) {
      trap(c, TRAP_SHIFT, in->line);
      return;
    }
    load(c, in->a, rd);
    shift_imm(c, left && bits < 64 ? 0 : W, left ? SHL : sg ? SAR : SHR, rd, (u32)k);
  } else {
    u32 rb = in_(c, in->b, S1);
    if (!(in->fl & F_SAFE)) {
      alu_imm(c, W, CMP, R(rb), (i32)bits);
      trap_on(c, HS, TRAP_SHIFT, in);
    }
    vex(c, (left ? P66 : sg ? PF3 : PF2) | M38 | W | 0xf7, rd, rb, rm_(c, in->a, S0)); // shlx sarx shrx
  }
  if (left && bits < 64) canon(c, ty, rd, rd);
  out(c, d, rd);
}

static void logic(Cg *c, const Ins *in) {
  u32 ty = in->ty, d = dst(c, in), rd = dreg(c, d, S0), op = in->op == IR_AND ? AND : in->op == IR_OR ? OR : XOR;
  u32 w = ty_size(ty) == 8 || ty_is_signed(ty) ? W : 0;
  i64 k;
  if (bconst(c, in, &k) && (fits(ty, k) || (op == AND && !((u64)k >> 32)))) {
    if (op == AND && !((u64)k >> 32)) w = 0;
    if (op == AND && (k == 0xff || k == 0xffff || k == 0xffffffff)) {
      extend(c, k == 0xff ? T_U8 : k == 0xffff ? T_U16 : T_U32, rd, rm_(c, in->a, S0));
    } else {
      load(c, in->a, rd);
      alu_imm(c, w, op, R(rd), (i32)k);
    }
  } else {
    Rm b = operand_b(c, in, S1);
    if (is(b, rd))
      b = rm_(c, in->a, S0);
    else
      load_beside(c, in->a, rd, &b);
    ins(c, w | ALU(op), rd, b);
  }
  out(c, d, rd);
}

static void not_(Cg *c, const Ins *in) {
  u32 ty = in->ty, d = dst(c, in), rd = dreg(c, d, S0);
  load(c, in->a, rd);
  if (ty == T_BOOL || ty == T_U8 || ty == T_U16) // flip the bits the type has
    alu_imm(c, 0, XOR, R(rd), ty == T_BOOL ? 1 : ty == T_U8 ? 0xff : 0xffff);
  else
    ins_rr(c, (ty == T_U32 ? 0 : W) | 0xf7, NOT, rd);
  out(c, d, rd);
}

static void match(Cg *c, const Ins *in) {
  u32 d = dst(c, in), rd = dreg(c, d, S0);
  vex(c, TO_X, FS0, 0, rm_(c, in->a, S0));
  vex(c, TO_X, FS1, 0, rm_(c, in->b, S0));
  vex(c, P66 | M38 | 0x78, FS1, 0, R(FS1));   // vpbroadcastb
  vex(c, P66 | M0F | 0x74, FS0, FS0, R(FS1)); // vpcmpeqb
  vex(c, FROM_X, FS0, 0, R(rd));
  out(c, d, rd);
}

static void count_bits(Cg *c, const Ins *in) {
  u32 ty = in->ty, d = dst(c, in), rd = dreg(c, d, S0), bits = (u32)ty_size(ty) * 8, w = bits == 64 ? W : 0;
  Rm a = rm_(c, in->a, S0);
  if (in->op == IR_CTZ && bits < 32) { // a one just above the value stops the count
    load(c, in->a, S0);
    alu_imm(c, 0, OR, R(S0), 1 << bits);
    a = R(S0);
  } else if (in->op != IR_CTZ && bits < 32 && ty_is_signed(ty)) {
    extend(c, bits == 16 ? T_U16 : T_U8, S0, a);
    a = R(S0);
  }
  if (!is(a, rd)) ins_rr(c, ALU(XOR), rd, rd); // some processors wait for the old value of rd otherwise
  ins(c, w | (in->op == IR_CTZ ? TZCNT : in->op == IR_CLZ ? LZCNT : POPCNT), rd, a);
  if (in->op == IR_CLZ && bits < 32) alu_imm(c, 0, SUB, R(rd), 32 - (i32)bits);
  out(c, d, rd);
}

// ---------------------------------------------------------------- comparing and branching
static void compare_ints(Cg *c, const Ins *in, u32 w, bool con, i64 k) { // con: b is k, which fits an immediate
  if (con) {
    Rm a = rm_(c, in->a, S0);
    if (k == 0 && a.kind == REG)
      ins(c, w | TEST, a.base, a);
    else
      alu_imm(c, w, CMP, a, (i32)k);
    return;
  }
  Rm b = operand_b(c, in, S1);
  if (c->v[in->a].home == H_SPILL && b.kind == REG)
    ins(c, w | 0x39, b.base, slot(c, &c->v[in->a])); // cmp r/m, reg
  else
    ins(c, w | ALU(CMP), in_(c, in->a, S0), b);
}

// Set the flags for `a <x> b`; returns the condition that holds exactly when the comparison does.
static u32 set_flags(Cg *c, const Ins *in) {
  static const u8 SC[6] = {EQ, NE, LT, LE, GT, GE}, UC[6] = {EQ, NE, LO, LS, HI, HS},
                  FC[6] = {FEQ, FNE, HI, HS, HI, HS};
  if (ty_is_float(in->ty)) { // a NaN sets all three flags, so only "above" and "above or equal" are false for it
    bool turn = in->x == CC_LT || in->x == CC_LE;
    u32 ra = in_(c, turn ? in->b : in->a, FS0);
    vex(c, FCMP ^ single(in->ty), ra, 0, float_rm(c, turn ? in->a : in->b, FS1));
    return FC[in->x];
  }
  i64 k = 0;
  bool con = bconst(c, in, &k) && fits(in->ty, k);
  compare_ints(c, in, ty_size(in->ty) == 8 ? W : 0, con, k);
  return (ty_is_signed(in->ty) ? SC : UC)[in->x];
}

static u32 compare(Cg *c, const Ins *in) {
  if (ty_is_float(in->ty) && in[1].op == IR_SEL && in[1].ty == in->ty) return BLEND; // see select_
  return set_flags(c, in);
}

static void set_bool(Cg *c, const Ins *in) {
  u32 d = dst(c, in), cond = set_flags(c, in), rd = dreg(c, d, S0);
  if (cond >= FEQ) {
    ins_rr(c, M0F | BRM | 0x90 | (cond == FEQ ? OR_ : UN), 0, S1);
    cond = cond == FEQ ? EQ : NE;
    ins_rr(c, M0F | BRM | 0x90 | cond, 0, S0);
    ins_rr(c, ALU(cond == EQ ? AND : OR), S0, S1);
  } else {
    ins_rr(c, M0F | BRM | 0x90 | cond, 0, S0);
  }
  extend(c, T_U8, rd, R(S0));
  out(c, d, rd);
}

static void bound(Cg *c, const Ins *in) {
  i64 k = 0;
  bool con = bindex(c, in, &k) && k == (i32)k;
  compare_ints(c, in, W, con, k);
  trap_on(c, HS, TRAP_BOUNDS, in);
}

static void trap_if(Cg *c, const Ins *in) {
  u32 cond = c->cc;
  if (!fused(c, in->a)) {
    test_zero(c, in->a);
    cond = NE;
  }
  trap_on(c, cond, in->c, in);
}

// Flags for a & b of the AND instruction m; returns the condition that holds if it is not zero
static u32 test_bits(Cg *c, const Ins *m) {
  bool wide = ty_size(m->ty) == 8;
  i64 k;
  if (!bconst(c, m, &k)) {
    Rm b = rm_(c, m->b, S1); // may be a load, see reads_memory
    Rm a = b.kind == REG ? rm_(c, m->a, S0) : R(in_(c, m->a, S0));
    ins(c, (wide ? W : 0) | TEST, b.kind == REG ? b.base : a.base, b.kind == REG ? a : b);
    return NE;
  }
  if (!wide) k = (u32)k; // the bits above are copies of bit 31 or zero
  if (k != (i32)k && (u64)k >> 32) {
    if (pow2(k) || (u64)k == 1ull << 63) {
      ins(c, W | M0F | 0xba, 4, R(in_(c, m->a, S0))); // bt
      byte(c, (u32)__builtin_ctzll((u64)k));
      return LO;
    }
    movi(c, S1, (u64)k);
    ins(c, W | TEST, S1, rm_(c, m->a, S0));
    return NE;
  }
  Rm a = rm_(c, m->a, S0);
  if ((u64)k <= 0xff) {
    ins(c, BRM | 0xf6, 0, a);
    byte(c, (u32)k);
  } else {
    ins(c, (k < 0 ? W : 0) | 0xf7, 0, a);
    word(c, (u32)k);
  }
  return NE;
}

// A conditional jump. When it only hops over an unconditional one, the two become one: returns true
// if the next instruction has been taken care of.
static bool cond_jump(Cg *c, const Ins *in) {
  bool hop = c->f->code + c->f->ncode - in > 2 && in[1].op == IR_JMP && in[2].op == IR_LABEL && in[2].a == in->c;
  bool neg = hop != (in->op == IR_JZ || (in->op == IR_JCC && (in->fl & F_NOT)));
  u32 cond;
  if (fused(c, in->a) && !loads(in - 1)) {
    if (in[-1].op == IR_CMP)
      cond = c->cc;
    else
      cond = test_bits(c, in - 1) ^ (in->op == IR_JCC && in->x == CC_EQ);
  } else if (in->op == IR_JCC) {
    cond = set_flags(c, in);
  } else {
    test_zero(c, in->a);
    cond = NE;
  }
  br_if(c, in, cond ^ neg, hop ? in[1].a : in->c);
  return hop;
}

static void jump_table(Cg *c, const Ins *in) {
  const u32 *to = c->f->extra + in->b;
  u32 ra = in_(c, in->a, S0), n = in->c;
  if (n <= 4) {
    for (u32 k = 0; k + 1 < n; k++) {
      if (k)
        alu_imm(c, W, CMP, R(ra), (i32)k);
      else
        ins_rr(c, W | TEST, ra, ra);
      br_to(c, in, EQ, to[k]);
    }
    if (n) br_to(c, in, ALWAYS, to[n - 1]);
    return;
  }
  room(c, n * 4 + 64);
  byte(c, 0x48); // lea rdx, [rip + distance of the table]
  byte(c, LEA);
  byte(c, 5 | S1 << 3);
  u32 field = here(c);
  word(c, 0);
  ins(c, SXTW, S0, at_index(S1, ra, 2));
  ins_rr(c, W | ALU(ADD), S0, S1);
  ins_rr(c, 0xff, 4, S0); // jmp rax
  u32 base = here(c);
  patch(c, field, base);
  ENSURE(c->fix, c->fixcap, c->nfix + n);
  for (u32 k = 0; k < n; k++) {
    c->fix[c->nfix++] = (Fix){here(c), to[k], base};
    word(c, 0);
  }
}

static void float_to_reg(Cg *c, u32 v, u32 r) { // the bits of a float; the flags stay as they are
  const V *q = &c->v[v];
  if (q->home < 32)
    vex(c, FROM_X, q->home, 0, R(r));
  else if (q->home == H_SPILL)
    slot_load(c, 0, r, slot_off(c, q));
  else if (q->home == H_CONST)
    movi(c, r, float_bits(&c->f->code[q->def]));
}

static void select_(Cg *c, const Ins *in) {
  u32 d = dst(c, in), cond = NE, stay = in->c, move = in->b;
  bool fp = ty_is_float(in->ty);
  if (fused(c, in->a))
    cond = c->cc;
  else
    test_zero(c, in->a);
  if (cond == BLEND) { // without flags: a mask of the compare chooses
    static const u8 PRED[6] = {0x00, 0x04, 0x11, 0x12, 0x1e, 0x1d};
    const Ins *m = in - 1;
    u32 one = single(in->ty) ? 1 : 0, a = in_(c, m->a, FS0), b = in_(c, m->b, FS1), rd = dreg(c, d, FS0);
    vex(c, (FLOAD ^ single(in->ty)) - 0x10 + 0xc2, FS2, a, R(b));
    byte(c, PRED[m->x]);
    b = in_(c, move, FS0);
    vex(c, P66 | M3A | (0x4b - one), rd, in_(c, stay, FS1), R(b));
    byte(c, FS2 << 4);
    out(c, d, rd);
    return;
  }
  u32 rd = fp ? S0 : dreg(c, d, S0), hs = c->v[stay].home, hm = c->v[move].home;
  bool turn = cond == FEQ; // not (EQ and not UN) is NE or UN, which two moves can do
  if (cond < FEQ && !fp) turn = hm == rd || (hs != rd && hm == H_CONST && hs != H_CONST);
  if (turn) {
    stay = in->b;
    move = in->c;
    cond ^= 1;
  }
  Rm m;
  if (fp) {
    float_to_reg(c, stay, S0);
    float_to_reg(c, move, S1);
    m = R(S1);
  } else {
    m = rm_(c, move, S1);
    if (is(m, rd) && stay != move) {
      mov(c, S1, rd);
      m = R(S1);
    }
    load(c, stay, rd);
  }
  if (cond == FNE) ins(c, W | M0F | 0x40 | UN, rd, m);
  ins(c, W | M0F | 0x40 | (cond == FNE ? NE : cond), rd, m);
  if (!fp)
    out(c, d, rd);
  else if (c->v[d].home < 32)
    vex(c, TO_X, c->v[d].home, 0, R(S0));
  else if (c->v[d].home == H_SPILL)
    slot_store(c, 0, S0, slot_off(c, &c->v[d]));
}

// ---------------------------------------------------------------- floats and conversions
enum { MADD, MSUB, NMADD }; // x * y + z, x * y - z, z - x * y

static void fma3(Cg *c, u32 what, u32 ty, u32 d, u32 x, u32 y, u32 z) {
  u32 rd = dreg(c, d, FS0), op = P66 | M38 | (ty == T_F32 ? 0 : W) | (0xa9 + 2 * what); // 213: d = d * v + m
  if (c->v[z].home == rd) {
    u32 rx = in_(c, x, FS0);
    vex(c, op + 0x10, rd, rx, float_rm(c, y, FS1)); // 231: d = v * m + d
  } else if (c->v[y].home == rd) {
    u32 rx = in_(c, x, FS1);
    vex(c, op, rd, rx, float_rm(c, z, FS2));
  } else {
    u32 ry = in_(c, y, FS1);
    load(c, x, rd);
    vex(c, op, rd, ry, float_rm(c, z, FS2));
  }
  out(c, d, rd);
}

static void float_op(Cg *c, const Ins *in) {
  static const u8 OP[IR_OP_COUNT] = {[IR_FADD] = 0x58,   [IR_FSUB] = 0x5c,  [IR_FMUL] = 0x59,  [IR_FDIV] = 0x5e,
                                     [IR_FFLOOR] = 0x09, [IR_FCEIL] = 0x0a, [IR_FTRUNC] = 0x0b};
  u32 ty = in->ty, d = dst(c, in), rd = dreg(c, d, FS0), s = single(ty);
  if (OPK[in->op] & B) {
    if ((fused(c, in->a) || fused(c, in->b)) && !loads(in - 1)) { // relaxed a * b + c
      bool first = fused(c, in->a);
      u32 what = in->op == IR_FADD ? MADD : first ? MSUB : NMADD;
      fma3(c, what, ty, d, in[-1].a, in[-1].b, first ? in->b : in->a);
      return;
    }
    u32 ra = in_(c, in->a, FS0);
    vex(c, (PF2 | M0F | OP[in->op]) ^ s, rd, ra, float_rm(c, in->b, FS1));
  } else {
    u32 ra = in_(c, in->a, FS0);
    if (in->op == IR_FSQRT) {
      vex(c, (PF2 | M0F | 0x51) ^ s, rd, ra, R(ra));
    } else if (in->op == IR_FNEG || in->op == IR_FABS) {
      u64 sign = s ? 0x80000000u : 1ull << 63;
      float_const(c, FS1, ty, in->op == IR_FNEG ? sign : sign - 1);
      vex(c, in->op == IR_FNEG ? FXOR : FAND, rd, ra, R(FS1));
    } else {
      vex(c, P66 | M3A | (s ? 0x0a : 0x0b), rd, ra, R(ra)); // round
      byte(c, OP[in->op]);
    }
  }
  out(c, d, rd);
}

static void mul_add(Cg *c, const Ins *in) {
  fma3(c, in->op == IR_FMA ? MADD : NMADD, in->ty, dst(c, in), in->a, in->b, in->c);
}

static void bits(Cg *c, const Ins *in) {
  u32 d = dst(c, in), to = c->v[d].cls, from = c->v[in->a].cls, rd = dreg(c, d, to ? FS0 : S0);
  if (from == to)
    load(c, in->a, rd);
  else if (to)
    vex(c, TO_X, rd, 0, rm_(c, in->a, S0));
  else
    float_to_reg(c, in->a, rd);
  out(c, d, rd);
}

static void cast(Cg *c, const Ins *in, u32 i) {
  u32 from = in->x, to = in->ty, d = dst(c, in);
  bool ff = ty_is_float(from), wide = ty_size(to) == 8, sg = ty_is_signed(to), check = !(in->fl & (F_SAFE | F_WRAP));
  if (ty_is_float(to)) {
    u32 rd = dreg(c, d, FS0);
    if (ff && from == to) {
      load(c, in->a, rd);
    } else if (ff) {
      u32 ra = in_(c, in->a, FS0);
      vex(c, (PF2 | M0F | 0x5a) ^ single(from), rd, ra, R(ra));
    } else {
      u32 op = (FROMINT ^ single(to)) | (ty_size(from) == 8 || from == T_U32 ? W : 0);
      Rm a = rm_(c, in->a, S0);
      vex(c, FXOR, rd, rd, R(rd)); // the instruction keeps the upper half, and would wait for it
      if (ty_size(from) == 8 && !ty_is_signed(from)) {
        a = R(in_(c, in->a, S0));
        ins(c, W | TEST, a.base, a);
        ool(c, MI, O_FROM_U64, i);
      }
      vex(c, op, rd, rd, a);
      if (ty_size(from) == 8 && !ty_is_signed(from)) c->ool[c->nool - 1].back = here(c);
    }
    out(c, d, rd);
    return;
  }
  u32 rd = dreg(c, d, S0);
  if (!ff) {
    if (always_fits(from, to) || (in->fl & F_SAFE)) {
      load(c, in->a, rd);
    } else if (in->fl & F_WRAP) {
      if (wide || to == T_BOOL)
        canon(c, to, rd, in_(c, in->a, S0));
      else
        extend(c, to, rd, rm_(c, in->a, S0));
    } else {
      u32 ra = in_(c, in->a, S0);
      if (wide) { // only the top bit can be wrong
        ins_rr(c, W | TEST, ra, ra);
        trap_on(c, MI, TRAP_CAST, in);
      } else if (sg && !ty_is_signed(from) && ty_size(from) == 8) {
        mov(c, S1, ra);
        shift_imm(c, W, SHR, S1, (u32)ty_size(to) * 8 - 1);
        trap_on(c, NE, TRAP_CAST, in);
      } else if (to == T_BOOL) {
        alu_imm(c, W, CMP, R(ra), 1);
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
  // Out of range, and NaN, become -2^63. Then the code behind the function finds out what it was.
  vex(c, (FTOINT ^ single(from)) | W, rd, 0, R(in_(c, in->a, FS0)));
  if (!wide && check) {
    cmp_fits(c, to, rd);
    trap_on(c, NE, TRAP_CAST, in);
  } else if (!(in->fl & F_SAFE) || (wide && !sg)) {
    if (!wide)
      cmp_fits(c, to, rd);
    else if (sg)
      alu_imm(c, W, CMP, R(rd), 1); // overflows for -2^63 only
    else
      ins_rr(c, W | TEST, rd, rd);
    ool(c, !wide ? NE : sg ? O_ : MI, O_TO_INT, i);
    c->ool[c->nool - 1].back = here(c);
  }
  out(c, d, rd);
}

static void slow_from_u64(Cg *c, const Ins *in, u32 back) { // half of it, rounded to odd, and doubled
  u32 rd = dreg(c, dst(c, in), FS0), s = single(in->ty);
  mov(c, S0, dreg(c, in->a, S0));
  mov(c, S1, S0);
  shift_imm(c, W, SHR, S1, 1);
  alu_imm(c, 0, AND, R(S0), 1);
  ins_rr(c, W | ALU(OR), S1, S0);
  vex(c, (FROMINT ^ s) | W, rd, rd, R(S1));
  vex(c, (PF2 | M0F | 0x58) ^ s, rd, rd, R(rd));
  jump_back(c, back);
}

static void slow_to_int(Cg *c, const Ins *in, u32 back) {
  u32 rd = dreg(c, dst(c, in), S0), fa = dreg(c, in->a, FS0), ty = in->x, s = single(ty), to = in->ty, size = s ? 4 : 8;
  bool wrap = in->fl & F_WRAP;
  if (ty_size(to) == 8 && !ty_is_signed(to)) {
    u64 big = s ? 0x5f000000u : 0x43e0000000000000ull; // 2^63
    float_const(c, FS1, ty, big);
    vex(c, FCMP ^ s, fa, 0, R(FS1));
    if (wrap) { // -1 and less, and NaN
      movi(c, rd, 0);
      back_if(c, LO, back);
    } else {
      trap_on(c, LO, TRAP_CAST, in);
    }
    vex(c, (PF2 | M0F | 0x5c) ^ s, FS1, fa, R(FS1));
    vex(c, (FTOINT ^ s) | W, S1, 0, R(FS1));
    ins_rr(c, W | TEST, S1, S1);
    if (wrap) { // 2^64 and more
      movi(c, rd, ~0ull);
      back_if(c, MI, back);
    } else {
      trap_on(c, MI, TRAP_CAST, in);
    }
    ins_rr(c, W | M0F | 0xba, 7, S1); // btc: add 2^63 again
    byte(c, 63);
    mov(c, rd, S1);
  } else if (wrap) {
    u32 bits = (u32)ty_size(to) * 8;
    bool sg = ty_is_signed(to);
    vex(c, FXOR, FS1, FS1, R(FS1));
    vex(c, FCMP ^ s, fa, 0, R(FS1));
    movi(c, rd, 0);
    back_if(c, UN, back);
    movi(c, rd, sg ? (1ull << (bits - 1)) - 1 : (1ull << bits) - 1);
    back_if(c, HI, back);
    movi(c, rd, sg ? 0 - (1ull << (bits - 1)) : 0);
  } else { // -2^63 itself is fine
    vex(c, FCMP ^ s, fa, 0, lit(c, s ? 0xdf000000u : 0xc3e0000000000000ull, size));
    trap_on(c, FNE, TRAP_CAST, in);
  }
  jump_back(c, back);
}

// ---------------------------------------------------------------- memory
static void store_const(Cg *c, u32 ty, Rm m, i64 k) {
  u32 size = (u32)ty_size(ty);
  ins(c, size == 8 ? W | 0xc7 : size == 4 ? 0xc7 : size == 2 ? P66 | 0xc7 : 0xc6, 0, m);
  if (size >= 4) {
    word(c, (u32)k);
    return;
  }
  byte(c, (u32)k);
  if (size == 2) byte(c, (u32)k >> 8);
}

static void access_(Cg *c, const Ins *in) { // LD ST LDX STX
  u32 ty = in->ty, size = (u32)ty_size(ty);
  bool stores = in->op == IR_ST || in->op == IR_STX, fp = ty_is_float(ty);
  Rm m = place(c, in);
  if (!stores) {
    u32 d = dst(c, in), rd = dreg(c, d, fp ? FS0 : S0);
    if (fp)
      vex(c, FLOAD ^ single(ty), rd, 0, m);
    else
      extend(c, ty, rd, m);
    out(c, d, rd);
    return;
  }
  u32 v = in->op == IR_ST ? in->b : in->c;
  const V *q = &c->v[v];
  if (q->home == H_CONST && (q->flags & (VF_INT | VF_FLT))) {
    i64 x = q->flags & VF_INT ? cval(c, q) : (i64)float_bits(&c->f->code[q->def]);
    if (size < 8 || x == (i32)x) {
      store_const(c, ty, m, x);
      return;
    }
  }
  if (fp) {
    vex(c, FSTORE ^ single(ty), in_(c, v, FS0), 0, m);
    return;
  }
  if (q->home >= 32 && m.index == S1 && m.base == S0) { // three values without a register
    ins(c, W | LEA, S0, m);
    m = at(S0, 0);
  }
  u32 r = in_(c, v, m.index == S1 ? S0 : S1);
  ins(c, size == 8 ? W | MOV_TO : size == 4 ? MOV_TO : size == 2 ? P66 | MOV_TO : BREG | 0x88, r, m);
}

static void lea(Cg *c, const Ins *in) {
  u32 d = dst(c, in), rd = dreg(c, d, S0), ra = in_(c, in->a, S0);
  i64 k, size = (i32)in->c;
  if (bindex(c, in, &k)) {
    k = (i64)((u64)k * (u64)size);
    if (k != (i32)k) {
      movi(c, S1, (u64)k);
      ins(c, W | LEA, rd, at_index(ra, S1, 0));
    } else if (rd == ra) {
      if (k) alu_imm(c, W, ADD, R(rd), (i32)k);
    } else if (k) {
      ins(c, W | LEA, rd, at(ra, (i32)k));
    } else {
      mov(c, rd, ra);
    }
    out(c, d, rd);
    return;
  }
  u32 rb = in_(c, in->b, S1), s = size > 0 ? (u32)__builtin_ctzll((u64)size) : 0;
  i64 odd = size >> s;
  if (size > 0 && odd == 1) {
    u32 before = s > 3 ? s - 3 : 0;
    if (before) {
      mov(c, S1, rb);
      shift_imm(c, W, SHL, S1, before);
      rb = S1;
    }
    ins(c, W | LEA, rd, at_index(ra, rb, s - before));
  } else if (size > 0 && s <= 3 && (odd == 3 || odd == 5 || odd == 9)) {
    ins(c, W | LEA, S1, at_index(rb, rb, odd == 3 ? 1 : odd == 5 ? 2 : 3));
    ins(c, W | LEA, rd, at_index(ra, S1, s));
  } else {
    ins_rr(c, W | 0x69, S1, rb);
    word(c, (u32)size);
    ins(c, W | LEA, rd, at_index(ra, S1, 0));
  }
  out(c, d, rd);
}

static void prefetch(Cg *c, const Ins *in) { ins(c, M0F | 0x18, 1, at(in_(c, in->a, S0), (i32)in->c)); }

static void grow(Cg *c, const Ins *in, u32 i) {
  Rm cap = rm_(c, in->b, S1);
  ins(c, W | ALU(CMP), in_(c, in->c, S0), cap);
  ool(c, GE, O_GROW, i);
  c->ool[c->nool - 1].back = here(c);
}

static inline Rm free_list(const Ins *in) { return at(CTX, (i32)(HUZ_OFF_FREE + (in->c + 15) / 16 * 8)); }

static void new_(Cg *c, const Ins *in, u32 i) {
  u32 d = dst(c, in), rd = dreg(c, d, S0);
  ins(c, W | MOV, rd, free_list(in));
  ins_rr(c, W | TEST, rd, rd);
  ool(c, EQ, O_NEW, i);
  ins(c, W | MOV, S1, at(rd, 0));
  ins(c, W | MOV_TO, S1, free_list(in));
  c->ool[c->nool - 1].back = here(c);
  out(c, d, rd);
}

static void del(Cg *c, const Ins *in) {
  u32 ra = in_(c, in->a, S0);
  ins(c, W | MOV, S1, free_list(in));
  ins(c, W | MOV_TO, S1, at(ra, 0));
  ins(c, W | MOV_TO, ra, free_list(in));
}

static void slow_grow(Cg *c, const Ins *in, u32 back) {
  u32 v[3] = {in->c, in->b, in->a};
  byte(c, 0x68); // push element size
  word(c, in->dst);
  for (u32 k = 0; k < 3; k++) {
    const V *q = &c->v[v[k]];
    if (q->home == H_SPILL) {
      ins(c, 0xff, 6, at(RSP, (i32)(slot_off(c, q) + 8 + k * 8)));
    } else {
      push(c, in_(c, v[k], S0));
    }
  }
  call_image(c, CALL_GROW);
  u32 a = dreg(c, in->a, S0), b = dreg(c, in->b, S1);
  pop(c, a);
  pop(c, b);
  alu_imm(c, W, ADD, R(RSP), 16);
  out(c, in->a, a);
  out(c, in->b, b);
  jump_back(c, back);
}

static void slow_path(Cg *c, const Ool *o) {
  const Ins *in = &c->f->code[o->arg];
  switch (o->kind) {
  case O_NEW:
    movi(c, S0, (in->c + 15) / 16 * 16);
    call_image(c, CALL_NEW);
    mov(c, dreg(c, dst(c, in), S0), S0);
    jump_back(c, o->back);
    break;
  case O_GROW: slow_grow(c, in, o->back); break;
  case O_DIV: slow_divide(c, in, o->back); break;
  case O_FROM_U64: slow_from_u64(c, in, o->back); break;
  case O_TO_INT: slow_to_int(c, in, o->back); break;
  }
}

// 0: short branches to labels that look near, 1: short ones only backwards, 2: none
static int first_mode(const IrFunc *f) {
  (void)f;
  return 0;
}
