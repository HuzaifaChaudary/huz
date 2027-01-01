// ref.h - a slow, plain interpreter for huz IR, written from ir.h alone. Back ends must agree with it.
// Registers hold what ir.h calls the canonical form; an f32 is its bit pattern, zero-extended.
#pragma once
#include "../../src/ir.h"
#include "../../src/rt.h"
#include <math.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

typedef __int128 Int128;
typedef unsigned __int128 UInt128;

typedef struct {
  jmp_buf stop;
  int trap; // TrapKind, or REF_UNDEFINED when an F_SAFE promise was broken
  uint32_t line;
  uint64_t fuel; // instructions left
} Ref;

enum { REF_UNDEFINED = -1, REF_FUEL = -2 };

static Ref ref;

static _Noreturn void ref_stop(int trap, uint32_t line) {
  ref.trap = trap, ref.line = line;
  longjmp(ref.stop, 1);
}

static int ref_bits(int ty) { return ty == T_BOOL ? 1 : ty_size(ty) * 8; }

static Int128 ref_min(int ty) { return ty_is_signed(ty) ? -((Int128)1 << (ref_bits(ty) - 1)) : 0; }

static Int128 ref_max(int ty) { return ((Int128)1 << (ref_bits(ty) - ty_is_signed(ty))) - 1; }

static Int128 ref_val(uint64_t r, int ty) { return ty_is_signed(ty) ? (Int128)(int64_t)r : (Int128)r; }

static uint64_t ref_wrap(Int128 v, int ty) { // keep the low bits, canonical
  UInt128 m = ((UInt128)1 << ref_bits(ty)) - 1, u = (UInt128)v & m;
  if (ty_is_signed(ty) && u >> (ref_bits(ty) - 1)) u |= ~m;
  return (uint64_t)u;
}

static double ref_f(uint64_t r, int ty) {
  if (ty == T_F64) {
    double d;
    memcpy(&d, &r, 8);
    return d;
  }
  float s;
  uint32_t u = (uint32_t)r;
  memcpy(&s, &u, 4);
  return (double)s;
}

static uint64_t ref_bits_of(double d) {
  uint64_t r;
  memcpy(&r, &d, 8);
  return r;
}

static uint64_t ref_bits_of_f(float s) {
  uint32_t u;
  memcpy(&u, &s, 4);
  return u;
}

static bool ref_compare(int cc, int ty, uint64_t a, uint64_t b, bool imm) {
#define BY(x, y)              \
  (cc == CC_EQ   ? (x) == (y) \
   : cc == CC_NE ? (x) != (y) \
   : cc == CC_LT ? (x) < (y)  \
   : cc == CC_LE ? (x) <= (y) \
   : cc == CC_GT ? (x) > (y)  \
                 : (x) >= (y))
  if (ty_is_float(ty)) {
    double x = ref_f(a, ty), y = ref_f(b, ty);
    return BY(x, y);
  }
  if (imm && !ty_is_signed(ty)) return BY(a, b); // canonical registers, compared in 64 bits
  Int128 x = ref_val(a, ty), y = ty_is_signed(ty) ? (Int128)(int64_t)b : (Int128)b;
  return BY(x, y);
#undef BY
}

static uint64_t ref_cast(const Ins *n, uint64_t a) {
  int to = n->ty, from = n->x;
  if (ty_is_float(to)) {
    if (ty_is_float(from)) return to == T_F64 ? ref_bits_of(ref_f(a, from)) : ref_bits_of_f((float)ref_f(a, from));
    if (to == T_F64) return ref_bits_of(ty_is_signed(from) ? (double)(int64_t)a : (double)a);
    return ref_bits_of_f(ty_is_signed(from) ? (float)(int64_t)a : (float)a);
  }
  bool wrap = n->fl & F_WRAP;
  if (ty_is_float(from)) {
    double d = trunc(ref_f(a, from)), lo = (double)ref_min(to), hi = ldexp(1, ref_bits(to) - ty_is_signed(to));
    bool fits = d >= lo && d < hi; // false for NaN
    if (fits) return ref_wrap(ty_is_signed(to) ? (Int128)(int64_t)d : (Int128)(uint64_t)d, to);
    if (wrap && !(n->fl & F_SAFE)) return d != d ? 0 : ref_wrap(d < lo ? ref_min(to) : ref_max(to), to);
  } else {
    Int128 v = ref_val(a, from);
    if (v >= ref_min(to) && v <= ref_max(to)) return ref_wrap(v, to);
    if (wrap && !(n->fl & F_SAFE)) return ref_wrap(v, to);
  }
  ref_stop(n->fl & F_SAFE ? REF_UNDEFINED : TRAP_CAST, n->line);
}

static uint64_t ref_load(uint64_t at, int ty) {
  uint64_t u = 0;
  memcpy(&u, (void *)at, (size_t)ty_size(ty));
  return ty_is_float(ty) || ty == T_BOOL ? u : ref_wrap((Int128)u, ty);
}

static void ref_store(uint64_t at, int ty, uint64_t v) { memcpy((void *)at, &v, (size_t)ty_size(ty)); }

// The runtime follows the C ABI, where integer and float arguments use separate registers, so one
// function type fits all of them.
static void ref_rt(uint32_t id, const uint64_t *arg, uint64_t *res) {
  static const char *const RES[] = {
#define X(n, r, a) r,
      HUZ_RT(X)};
#undef X
  static const char *const ARG[] = {
#define X(n, r, a) a,
      HUZ_RT(X)};
#undef X
  uint64_t i[8] = {0};
  double d[4] = {0};
  int ni = 0, nd = 0;
  for (const char *s = ARG[id]; *s; s++, arg++) {
    if (*s == 'd')
      memcpy(&d[nd++], arg, 8);
    else
      i[ni++] = *arg;
  }
  void *fn = ((void **)&huz_ctx)[HUZ_SLOT(id)];
  if (RES[id][0] == 'd') {
    double r = ((double (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, double, double))fn)(
        i[0], i[1], i[2], i[3], i[4], d[0], d[1]);
    memcpy(res, &r, 8);
    return;
  }
  HuzII r = ((HuzII (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, double, double))fn)(
      i[0], i[1], i[2], i[3], i[4], d[0], d[1]);
  res[0] = (uint64_t)r.a, res[1] = (uint64_t)r.b;
}

static void ref_call(const IrModule *m, uint32_t fi, const uint64_t *args, uint64_t *rets) {
  const IrFunc *f = m->funcs[fi];
  uint64_t *r = calloc(f->nvreg + 1, 8); // leaked when a trap jumps out; tests are short
  uint32_t *at = malloc((f->nlabels + 1) * 4);
  for (uint32_t i = 0; i < f->ncode; i++)
    if (f->code[i].op == IR_LABEL) at[f->code[i].a] = i;
  for (uint32_t i = 0; i < f->nparams; i++) r[f->params[i]] = args[i];
  for (uint32_t pc = 0;; pc++) {
    if (pc >= f->ncode) abort(); // fell off the end
    if (ref.fuel-- == 0) ref_stop(REF_FUEL, 0);
    const Ins *n = &f->code[pc];
    int ty = n->ty;
    bool imm = n->fl & F_IMM, safe = n->fl & F_SAFE, sg = ty_is_signed(ty), single = ty == T_F32;
    uint64_t iv = (uint64_t)(int64_t)(int32_t)n->b;
#define A r[n->a]
#define B (imm ? iv : r[n->b])
#define C r[n->c]
#define FAIL(kind) ref_stop(safe ? REF_UNDEFINED : (int)(kind), n->line)
#define FP(expr64, expr32) (single ? ref_bits_of_f(expr32) : ref_bits_of(expr64))
#define FA ref_f(A, ty)
#define FB ref_f(r[n->b], ty)
#define FC ref_f(C, ty)
    switch (n->op) {
    case IR_NOP:
    case IR_LABEL:
    case IR_LOOP:
    case IR_ENDLOOP:
    case IR_PREFETCH: break;
    case IR_ICONST: r[n->dst] = ref_wrap((Int128)((uint64_t)n->c << 32 | n->b), ty); break;
    case IR_FCONST: {
      uint64_t u = (uint64_t)n->c << 32 | n->b;
      r[n->dst] = single ? ref_bits_of_f((float)ref_f(u, T_F64)) : u;
      break;
    }
    case IR_DATA: r[n->dst] = (uint64_t)m->data + n->b; break;
    case IR_FNADDR: r[n->dst] = 1; break; // some non-null pointer
    case IR_MOV: r[n->dst] = A; break;
    case IR_BITS: r[n->dst] = single ? (uint32_t)A : ty_is_float(ty) ? A : ref_wrap((Int128)A, ty); break;
    case IR_ADD:
    case IR_SUB:
    case IR_MUL:
    case IR_ADDW:
    case IR_SUBW:
    case IR_MULW:
    case IR_ADDF:
    case IR_SUBF:
    case IR_MULF: {
      Int128 x = ref_val(A, ty), y = imm && ref_bits(ty) < 64 ? (Int128)(int32_t)n->b : ref_val(B, ty), v;
      int k = n->op >= IR_ADDF && n->op <= IR_MULF   ? n->op - IR_ADDF
              : n->op >= IR_ADDW && n->op <= IR_MULW ? n->op - IR_ADDW
                                                     : n->op - IR_ADD;
      bool over = false;
      if (k == 2 && !sg && ref_bits(ty) == 64) {
        UInt128 u = (UInt128)x * (UInt128)y;
        over = u >> 64;
        v = (Int128)(uint64_t)u;
      } else
        v = k == 0 ? x + y : k == 1 ? x - y : x * y;
      over = over || v < ref_min(ty) || v > ref_max(ty);
      if (n->op >= IR_ADDF && n->op <= IR_MULF)
        C |= over;
      else if (over && n->op <= IR_MUL)
        FAIL(TRAP_OVERFLOW);
      r[n->dst] = ref_wrap(v, ty);
      break;
    }
    case IR_DIV:
    case IR_REM: {
      Int128 x = ref_val(A, ty), y = imm && ref_bits(ty) < 64 ? (Int128)(int32_t)n->b : ref_val(B, ty);
      if (!y) FAIL(TRAP_DIVZERO);
      if (x / y < ref_min(ty) || x / y > ref_max(ty)) FAIL(TRAP_OVERFLOW);
      Int128 v = n->op == IR_DIV ? x / y : x % y;
      if (v < ref_min(ty) || v > ref_max(ty)) FAIL(TRAP_OVERFLOW);
      r[n->dst] = ref_wrap(v, ty);
      break;
    }
    case IR_MULHI: r[n->dst] = (uint64_t)((UInt128)A * (UInt128)B >> 64); break;
    case IR_CLZ: {
      int c = 0;
      for (int i = ref_bits(ty) - 1; i >= 0 && !(A >> i & 1); i--) c++;
      r[n->dst] = (uint64_t)c;
      break;
    }
    case IR_CTZ: {
      int c = 0;
      for (int i = 0; i < ref_bits(ty) && !(A >> i & 1); i++) c++;
      r[n->dst] = (uint64_t)c;
      break;
    }
    case IR_POPCNT: {
      int c = 0;
      for (int i = 0; i < ref_bits(ty); i++) c += A >> i & 1;
      r[n->dst] = (uint64_t)c;
      break;
    }
    case IR_NEG: {
      Int128 v = -ref_val(A, ty);
      if (v < ref_min(ty) || v > ref_max(ty)) FAIL(TRAP_OVERFLOW);
      r[n->dst] = ref_wrap(v, ty);
      break;
    }
    case IR_AND: r[n->dst] = ref_wrap((Int128)(A & B), ty); break;
    case IR_OR: r[n->dst] = ref_wrap((Int128)(A | B), ty); break;
    case IR_XOR: r[n->dst] = ref_wrap((Int128)(A ^ B), ty); break;
    case IR_NOT: r[n->dst] = ref_wrap((Int128)~A, ty); break;
    case IR_SHL:
    case IR_SHR:
      if (B >= (uint64_t)ref_bits(ty)) FAIL(TRAP_SHIFT);
      r[n->dst] = ref_wrap(n->op == IR_SHL ? (Int128)((UInt128)A << B) : ref_val(A, ty) >> B, ty);
      break;
    case IR_FADD: r[n->dst] = FP(FA + FB, (float)FA + (float)FB); break;
    case IR_FSUB: r[n->dst] = FP(FA - FB, (float)FA - (float)FB); break;
    case IR_FMUL: r[n->dst] = FP(FA * FB, (float)FA * (float)FB); break;
    case IR_FDIV: r[n->dst] = FP(FA / FB, (float)FA / (float)FB); break;
    case IR_FMA: r[n->dst] = FP(fma(FA, FB, FC), fmaf((float)FA, (float)FB, (float)FC)); break;
    case IR_FMS: r[n->dst] = FP(fma(-FA, FB, FC), fmaf(-(float)FA, (float)FB, (float)FC)); break;
    case IR_FNEG: r[n->dst] = A ^ (single ? 1ull << 31 : 1ull << 63); break;
    case IR_FABS: r[n->dst] = A & (single ? 0x7fffffffull : ~(1ull << 63)); break;
    case IR_FSQRT: r[n->dst] = FP(sqrt(FA), sqrtf((float)FA)); break;
    case IR_FFLOOR: r[n->dst] = FP(floor(FA), floorf((float)FA)); break;
    case IR_FCEIL: r[n->dst] = FP(ceil(FA), ceilf((float)FA)); break;
    case IR_FTRUNC: r[n->dst] = FP(trunc(FA), truncf((float)FA)); break;
    case IR_CMP: r[n->dst] = ref_compare(n->x, ty, A, B, imm); break;
    case IR_SEL: r[n->dst] = A ? r[n->b] : C; break;
    case IR_CAST: r[n->dst] = ref_cast(n, A); break;
    case IR_LD: r[n->dst] = ref_load(A + (uint64_t)(int64_t)(int32_t)n->c, ty); break;
    case IR_ST: ref_store(A + (uint64_t)(int64_t)(int32_t)n->c, ty, r[n->b]); break;
    case IR_LDX: r[n->dst] = ref_load(A + B * (uint64_t)ty_size(ty), ty); break;
    case IR_STX: ref_store(A + B * (uint64_t)ty_size(ty), ty, C); break;
    case IR_LEA: r[n->dst] = A + B * (uint64_t)(int64_t)(int32_t)n->c; break;
    case IR_BOUND:
      if (!(A < B)) ref_stop(TRAP_BOUNDS, n->line);
      break;
    case IR_TRAPIF:
      if (A) ref_stop((int)n->c, n->line);
      break;
    case IR_TRAP: ref_stop((int)n->c, n->line);
    case IR_GROW:
      if ((int64_t)C >= (int64_t)r[n->b]) {
        HuzPN g = huz_grow((void *)A, (int64_t)r[n->b], (int64_t)C, n->dst);
        A = (uint64_t)g.p, r[n->b] = (uint64_t)g.n;
      }
      break;
    case IR_NEW: r[n->dst] = (uint64_t)huz_alloc(n->c); break;
    case IR_DEL: huz_free((void *)A, n->c); break;
    case IR_CALL:
    case IR_RT: {
      uint32_t na = n->c & 0xffff, nr = n->c >> 16;
      const uint32_t *x = f->extra + n->b;
      uint64_t in[na + 1], out[nr + 2];
      for (uint32_t i = 0; i < na; i++) in[i] = r[x[i]];
      if (n->op == IR_CALL)
        ref_call(m, n->a, in, out);
      else
        ref_rt(n->a, in, out);
      for (uint32_t i = 0; i < nr; i++) r[x[na + i]] = f->vty[x[na + i]] == T_BOOL ? out[i] & 1 : out[i];
      break;
    }
    case IR_JMP: pc = at[n->a]; break;
    case IR_JCC:
      if (ref_compare(n->x, ty, A, B, imm) != !!(n->fl & F_NOT)) pc = at[n->c];
      break;
    case IR_JNZ:
      if (A) pc = at[n->c];
      break;
    case IR_JZ:
      if (!A) pc = at[n->c];
      break;
    case IR_SWITCH: pc = at[f->extra[n->b + A]]; break;
    case IR_RET:
      for (uint32_t i = 0; i < n->c; i++) rets[i] = r[f->extra[n->b + i]];
      free(r), free(at);
      return;
    default: abort();
    }
#undef A
#undef B
#undef C
  }
}
