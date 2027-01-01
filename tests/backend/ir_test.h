// ir_test.h - build IR by hand, run it on a plain reference evaluator and as machine code.
//
// The evaluator follows the text of ir.h, not the back end. Both sides use the same real memory, so loads,
// stores and runtime calls need no simulation.
#pragma once
#include "../../src/backend.h"
#include "../../src/rt.h"
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t i32;
typedef int64_t i64;
typedef __int128 i128;

extern u32 native_test_regs[2]; // registers the back end may hand out, by class
extern int native_test_mode;

// Sets of registers, by class: a few of both kinds, one, two, all that calls keep, all that they change
#ifdef __x86_64__
#define FEW_REGS {0x10cau, 0x307u}
#define ONE_REG {0x80u, 1}
#define TWO_REGS {0xc0u, 3}
#define KEPT_REGS {0x7028u, 0x1f00u} // no float register is kept: here some of the others
#define CHANGED_REGS {0x0fc2u, 0x1fffu}
#else
#define FEW_REGS {0x180007u, 0x307u}
#define ONE_REG {1, 1}
#define TWO_REGS {3, 3}
#define KEPT_REGS {0x0ff80000u, 0xff00u}
#define CHANGED_REGS {0xffffu, 0x1fff00ffu}
#endif

uint8_t g_build_id[16]; // the driver's hash of the inputs; 0 = none
uint32_t g_off;         // see FRONT_SWITCHES in backend.h

static u32 checks, failures;
#define CHECK(cond, ...)                                 \
  do {                                                   \
    checks++;                                            \
    if (!(cond)) {                                       \
      if (failures++ < 20) {                             \
        printf("FAIL %s:%d: ", __FILE_NAME__, __LINE__); \
        printf(__VA_ARGS__);                             \
        printf("\n");                                    \
      }                                                  \
    }                                                    \
  } while (0)

static int report(const char *name) {
  printf("%-8s %u checks, %u failed\n", name, checks, failures);
  return failures != 0;
}

// ---------------------------------------------------------------- random numbers
static u64 rng_state = 1;

static u64 rnd(void) { // splitmix64
  u64 z = (rng_state += 0x9e3779b97f4a7c15ull);
  z = (z ^ z >> 30) * 0xbf58476d1ce4e5b9ull;
  z = (z ^ z >> 27) * 0x94d049bb133111ebull;
  return z ^ z >> 31;
}

static u32 below(u32 n) { return (u32)(rnd() % n); }

static bool chance(u32 percent) { return below(100) < percent; }

// ---------------------------------------------------------------- builder
typedef struct {
  IrFunc f;
  u32 ccode, cextra, cvreg, line;
} B;

#define PUSH(p, n, cap, x)                     \
  do {                                         \
    if ((n) >= (cap)) {                        \
      (cap) = (cap) ? (cap) * 2 : 64;          \
      (p) = realloc((p), (cap) * sizeof *(p)); \
    }                                          \
    (p)[(n)++] = (x);                          \
  } while (0)

static void b_init(B *b, const char *name) {
  *b = (B){0};
  b->f.name = name;
  b->line = 1;
  PUSH(b->f.vty, b->f.nvreg, b->cvreg, 0);
}

static void b_free(B *b) {
  free(b->f.code);
  free(b->f.extra);
  free(b->f.vty);
  free(b->f.params);
  free(b->f.rets);
}

static u32 reg(B *b, int ty) {
  PUSH(b->f.vty, b->f.nvreg, b->cvreg, (u8)ty);
  return b->f.nvreg - 1;
}

static Ins *put(B *b, int op, int ty, u32 dst, u32 a, u32 bb, u32 c) {
  Ins in = {.op = (u8)op, .ty = (u8)ty, .dst = dst, .a = a, .b = bb, .c = c, .line = b->line++};
  PUSH(b->f.code, b->f.ncode, b->ccode, in);
  return &b->f.code[b->f.ncode - 1];
}

static u32 op2(B *b, int op, int ty, u32 x, u32 y) {
  u32 d = reg(b, ty);
  put(b, op, ty, d, x, y, 0);
  return d;
}

static u32 op2i(B *b, int op, int ty, u32 x, i32 k) {
  u32 d = reg(b, ty);
  put(b, op, ty, d, x, (u32)k, 0)->fl = F_IMM;
  return d;
}

static void int_to(B *b, int ty, u32 d, u64 v) { put(b, IR_ICONST, ty, d, 0, (u32)v, (u32)(v >> 32)); }

static u32 int_(B *b, int ty, u64 v) {
  u32 d = reg(b, ty);
  int_to(b, ty, d, v);
  return d;
}

static u32 flt(B *b, int ty, double v) {
  u64 u;
  memcpy(&u, &v, 8);
  u32 d = reg(b, ty);
  put(b, IR_FCONST, ty, d, 0, (u32)u, (u32)(u >> 32));
  return d;
}

static u32 ptr(B *b, const void *p) { return int_(b, T_PTR, (u64)(uintptr_t)p); }

static u32 label(B *b) { return b->f.nlabels++; }

static void here_(B *b, u32 l) { put(b, IR_LABEL, 0, 0, l, 0, 0); }

static void jmp(B *b, u32 l) { put(b, IR_JMP, 0, 0, l, 0, 0); }

static Ins *jcc(B *b, int cc, int ty, u32 x, u32 y, u32 l) {
  Ins *i = put(b, IR_JCC, ty, 0, x, y, l);
  i->x = (u8)cc;
  return i;
}

static Ins *jcci(B *b, int cc, int ty, u32 x, i32 k, u32 l) {
  Ins *i = jcc(b, cc, ty, x, (u32)k, l);
  i->fl = F_IMM;
  return i;
}

static u32 param(B *b, int ty) {
  u32 v = reg(b, ty);
  b->f.params = realloc(b->f.params, (b->f.nparams + 1) * sizeof(u32));
  b->f.params[b->f.nparams++] = v;
  return v;
}

static u32 extra(B *b, const u32 *v, u32 n) {
  u32 at = b->f.nextra;
  for (u32 i = 0; i < n; i++) PUSH(b->f.extra, b->f.nextra, b->cextra, v[i]);
  return at;
}

static void ret(B *b, const u32 *v, u32 n) {
  if (!b->f.rets && n) {
    b->f.rets = malloc(n);
    for (u32 i = 0; i < n; i++) b->f.rets[i] = b->f.vty[v[i]];
    b->f.nrets = n;
  }
  u32 at = extra(b, v, n);
  put(b, IR_RET, 0, 0, 0, at, n);
}

static void ret1(B *b, u32 v) { ret(b, &v, 1); }

static void call(B *b, int op, u32 fn, const u32 *args, u32 na, const u32 *res, u32 nr) {
  u32 at = extra(b, args, na);
  extra(b, res, nr);
  put(b, op, 0, 0, fn, at, na | nr << 16);
}

static u32 text_len(B *b, u32 d) { // a call of C with an f64: how long its text is, again as an f64
  static char room[64];
  u32 n = reg(b, T_I64), r = reg(b, T_F64);
  call(b, IR_RT, RT_fmt_f64, (u32[]){ptr(b, room), d}, 2, &n, 1);
  put(b, IR_CAST, T_F64, r, n, 0, 0)->x = T_I64;
  return r;
}

// ---------------------------------------------------------------- reference evaluator
typedef struct {
  IrFunc **funcs;
  u32 nfuncs;
  const u8 *data;
  i64 fuel;
  int trap; // TrapKind, 0 = none, -1 = out of fuel
  u32 line, depth;
} Ev;

static u64 canon_(int ty, u64 x) {
  switch (ty) {
  case T_I32: return (u64)(i64)(i32)(u32)x;
  case T_U32: return (u32)x;
  case T_I16: return (u64)(i64)(int16_t)(uint16_t)x;
  case T_U16: return (uint16_t)x;
  case T_I8: return (u64)(i64)(int8_t)(u8)x;
  case T_U8: return (u8)x;
  case T_BOOL: return x & 1;
  default: return x;
  }
}

static i128 value_(int ty, u64 x) { return ty_is_signed(ty) ? (i128)(i64)x : (i128)x; }

static double as_f(int ty, u64 x) {
  if (ty == T_F64) {
    double d;
    memcpy(&d, &x, 8);
    return d;
  }
  u32 w = (u32)x;
  float f;
  memcpy(&f, &w, 4);
  return f;
}

static float as_s(u64 x) {
  u32 w = (u32)x;
  float f;
  memcpy(&f, &w, 4);
  return f;
}

static u64 of_d(double d) {
  u64 u;
  memcpy(&u, &d, 8);
  return u;
}

static u64 of_s(float f) {
  u32 u;
  memcpy(&u, &f, 4);
  return u;
}

static u64 of_f(int ty, double d) { return ty == T_F64 ? of_d(d) : of_s((float)d); }

// Wrapped result of a op b, and whether the exact one does not fit
static u64 arith_(int op, int ty, u64 a, u64 b, bool *over) {
  u64 r = 0;
  if (ty_size(ty) == 8) {
    if (ty_is_signed(ty)) {
      i64 s = 0;
      *over = op == '+'   ? __builtin_add_overflow((i64)a, (i64)b, &s)
              : op == '-' ? __builtin_sub_overflow((i64)a, (i64)b, &s)
                          : __builtin_mul_overflow((i64)a, (i64)b, &s);
      return (u64)s;
    }
    *over = op == '+'   ? __builtin_add_overflow(a, b, &r)
            : op == '-' ? __builtin_sub_overflow(a, b, &r)
                        : __builtin_mul_overflow(a, b, &r);
    return r;
  }
  i128 x = value_(ty, a), y = value_(ty, b), z = op == '+' ? x + y : op == '-' ? x - y : x * y;
  r = canon_(ty, (u64)z);
  *over = value_(ty, r) != z;
  return r;
}

static bool compare_(int cc, int ty, u64 a, u64 b) {
  if (ty_is_float(ty)) {
    double x = as_f(ty, a), y = as_f(ty, b);
    return cc == CC_EQ   ? x == y
           : cc == CC_NE ? x != y
           : cc == CC_LT ? x < y
           : cc == CC_LE ? x <= y
           : cc == CC_GT ? x > y
                         : x >= y;
  }
  i128 x = value_(ty, a), y = value_(ty, b);
  return cc == CC_EQ   ? x == y
         : cc == CC_NE ? x != y
         : cc == CC_LT ? x < y
         : cc == CC_LE ? x <= y
         : cc == CC_GT ? x > y
                       : x >= y;
}

static void range_(int ty, i128 *lo, i128 *hi) {
  int bits = ty == T_BOOL ? 1 : ty_size(ty) * 8;
  *lo = ty_is_signed(ty) ? -((i128)1 << (bits - 1)) : 0;
  *hi = ty_is_signed(ty) ? ((i128)1 << (bits - 1)) - 1 : ((i128)1 << bits) - 1;
}

// Returns false if the value does not fit
static bool cast_(int from, int to, bool wrap, u64 a, u64 *r) {
  if (ty_is_float(to)) {
    if (ty_is_float(from))
      *r = from == to ? (from == T_F32 ? (u32)a : a) : of_f(to, as_f(from, a));
    else if (to == T_F64)
      *r = of_d(ty_is_signed(from) ? (double)(i64)a : (double)a);
    else
      *r = of_s(ty_is_signed(from) ? (float)(i64)a : (float)a);
    return true;
  }
  i128 lo, hi, v;
  range_(to, &lo, &hi);
  if (ty_is_float(from)) {
    double d = as_f(from, a);
    if (d != d) {
      *r = 0;
      return wrap;
    }
    if (d >= 0x1p100)
      v = (i128)1 << 100;
    else if (d <= -0x1p100)
      v = -((i128)1 << 100);
    else
      v = (i128)d;
    bool ok = v >= lo && v <= hi;
    if (!ok) v = v < lo ? lo : hi;
    *r = (u64)v;
    return ok || wrap;
  }
  v = value_(from, a);
  *r = canon_(to, a);
  return wrap || (v >= lo && v <= hi);
}

static u64 load_(int ty, const u8 *p) {
  u64 x = 0;
  memcpy(&x, p, (size_t)ty_size(ty));
  return ty_is_float(ty) ? x : canon_(ty, x);
}

static const char *const RT_SIG[RT_COUNT][2] = {
#define X(n, r, a) {r, a},
    HUZ_RT(X)
#undef X
};
typedef HuzII (*AnyInt)(u64, u64, u64, u64, u64, u64, u64, u64, double, double, double);
typedef double (*AnyFlt)(u64, u64, u64, u64, u64, u64, u64, u64, double, double, double);

__attribute__((no_sanitize("undefined"))) static void rt_call_(u32 id, const u64 *args, u32 na, u64 *res) {
  u64 x[8] = {0};
  double d[3] = {0};
  u32 ni = 0, nf = 0;
  for (u32 i = 0; i < na; i++)
    if (RT_SIG[id][1][i] == 'd')
      memcpy(&d[nf++], &args[i], 8);
    else
      x[ni++] = args[i];
  void *fn = ((void **)&huz_ctx)[HUZ_SLOT(id)];
  if (RT_SIG[id][0][0] == 'd') {
    res[0] = of_d(((AnyFlt)fn)(x[0], x[1], x[2], x[3], x[4], x[5], x[6], x[7], d[0], d[1], d[2]));
    return;
  }
  HuzII r = ((AnyInt)fn)(x[0], x[1], x[2], x[3], x[4], x[5], x[6], x[7], d[0], d[1], d[2]);
  if (RT_SIG[id][0][0]) res[0] = (u64)r.a;
  if (RT_SIG[id][0][0] && RT_SIG[id][0][1]) res[1] = (u64)r.b;
}

#define TRAP_(k)        \
  do {                  \
    e->trap = (k);      \
    e->line = in->line; \
    goto out;           \
  } while (0)

static bool eval(Ev *e, u32 fn, const u64 *args, u64 *res) {
  const IrFunc *f = e->funcs[fn];
  if (++e->depth > 200) {
    e->trap = -1;
    e->depth--;
    return false;
  }
  u64 *v = malloc((f->nvreg + 1) * 8);
  memset(v, 0xa5, (f->nvreg + 1) * 8); // so that a use before the assignment shows
  u32 *at = malloc((f->nlabels + 1) * 4);
  for (u32 i = 0; i < f->ncode; i++)
    if (f->code[i].op == IR_LABEL) at[f->code[i].a] = i;
  for (u32 i = 0; i < f->nparams; i++) v[f->params[i]] = args[i];
  for (u32 pc = 0;; pc++) {
    if (pc >= f->ncode || --e->fuel < 0) {
      e->trap = -1;
      goto out;
    }
    const Ins *in = &f->code[pc];
    int ty = in->ty;
    bool imm = in->fl & F_IMM, safe = in->fl & F_SAFE, over = false;
    u64 a = in->a < f->nvreg ? v[in->a] : 0;
    u64 k = (u64)(i64)(i32)in->b, b = imm ? canon_(ty, k) : in->b < f->nvreg ? v[in->b] : 0;
    u64 *d = in->dst < f->nvreg ? &v[in->dst] : NULL;
    u64 c = in->c < f->nvreg ? v[in->c] : 0;
    int bits = ty_size(ty) * 8;
    switch (in->op) {
    case IR_NOP:
    case IR_LABEL:
    case IR_LOOP:
    case IR_ENDLOOP:
    case IR_PREFETCH: break;
    case IR_ICONST: *d = canon_(ty, (u64)in->c << 32 | in->b); break;
    case IR_FCONST: *d = of_f(ty, as_f(T_F64, (u64)in->c << 32 | in->b)); break;
    case IR_DATA: *d = (u64)(uintptr_t)(e->data + in->b); break;
    case IR_FNADDR: *d = 0; break;
    case IR_MOV: *d = a; break;
    case IR_BITS: *d = a; break;
    case IR_ADD:
    case IR_ADDW:
    case IR_ADDF: *d = arith_('+', ty, a, b, &over); goto flow;
    case IR_SUB:
    case IR_SUBW:
    case IR_SUBF: *d = arith_('-', ty, a, b, &over); goto flow;
    case IR_MUL:
    case IR_MULW:
    case IR_MULF:
      *d = arith_('*', ty, a, b, &over);
    flow:
      if (over && (in->op == IR_ADD || in->op == IR_SUB || in->op == IR_MUL) && !safe) TRAP_(TRAP_OVERFLOW);
      if (in->op == IR_ADDF || in->op == IR_SUBF || in->op == IR_MULF) v[in->c] = c | over;
      break;
    case IR_MULHI: *d = (u64)((unsigned __int128)a * b >> 64); break;
    case IR_CLZ: {
      int n = 0;
      while (n < bits && !(a >> (bits - 1 - n) & 1)) n++;
      *d = (u64)n;
      break;
    }
    case IR_CTZ: {
      int n = 0;
      while (n < bits && !(a >> n & 1)) n++;
      *d = (u64)n;
      break;
    }
    case IR_POPCNT: {
      int n = 0;
      for (int j = 0; j < bits; j++) n += a >> j & 1;
      *d = (u64)n;
      break;
    }
    case IR_DIV:
    case IR_REM: {
      if (b == 0) TRAP_(TRAP_DIVZERO);
      i128 lo, hi, x = value_(ty, a), y = value_(ty, b);
      range_(ty, &lo, &hi);
      if (ty_is_signed(ty) && x == lo && y == -1) TRAP_(TRAP_OVERFLOW);
      *d = (u64)(in->op == IR_DIV ? x / y : x % y);
      break;
    }
    case IR_NEG:
      *d = arith_('-', ty, 0, a, &over);
      if (over && !safe) TRAP_(TRAP_OVERFLOW);
      break;
    case IR_AND: *d = a & b; break;
    case IR_OR: *d = a | b; break;
    case IR_XOR: *d = a ^ b; break;
    case IR_NOT: *d = canon_(ty, ~a); break;
    case IR_SHL:
    case IR_SHR:
      if (b >= (u64)bits) TRAP_(TRAP_SHIFT);
      *d = in->op == IR_SHL ? canon_(ty, a << b) : ty_is_signed(ty) ? (u64)((i64)a >> b) : a >> b;
      break;
    case IR_FADD: *d = ty == T_F32 ? of_s(as_s(a) + as_s(b)) : of_d(as_f(ty, a) + as_f(ty, b)); break;
    case IR_FSUB: *d = ty == T_F32 ? of_s(as_s(a) - as_s(b)) : of_d(as_f(ty, a) - as_f(ty, b)); break;
    case IR_FMUL: *d = ty == T_F32 ? of_s(as_s(a) * as_s(b)) : of_d(as_f(ty, a) * as_f(ty, b)); break;
    case IR_FDIV: *d = ty == T_F32 ? of_s(as_s(a) / as_s(b)) : of_d(as_f(ty, a) / as_f(ty, b)); break;
    case IR_FMA:
      *d = ty == T_F32 ? of_s(fmaf(as_s(a), as_s(b), as_s(c))) : of_d(fma(as_f(ty, a), as_f(ty, b), as_f(ty, c)));
      break;
    case IR_FMS:
      *d = ty == T_F32 ? of_s(fmaf(-as_s(a), as_s(b), as_s(c))) : of_d(fma(-as_f(ty, a), as_f(ty, b), as_f(ty, c)));
      break;
    case IR_FNEG: *d = a ^ (ty == T_F32 ? 1ull << 31 : 1ull << 63); break;
    case IR_FABS: *d = a & (ty == T_F32 ? 0x7fffffffull : ~(1ull << 63)); break;
    case IR_FSQRT: *d = ty == T_F32 ? of_s(sqrtf(as_s(a))) : of_d(sqrt(as_f(ty, a))); break;
    case IR_FFLOOR: *d = of_f(ty, floor(as_f(ty, a))); break;
    case IR_FCEIL: *d = of_f(ty, ceil(as_f(ty, a))); break;
    case IR_FTRUNC: *d = of_f(ty, trunc(as_f(ty, a))); break;
    case IR_CMP: *d = compare_(in->x, ty, a, b); break;
    case IR_SEL: *d = a ? b : c; break;
    case IR_CAST: {
      u64 r;
      if (!cast_(in->x, ty, in->fl & F_WRAP, a, &r)) TRAP_(TRAP_CAST);
      *d = r;
      break;
    }
    case IR_LD: *d = load_(ty, (const u8 *)(uintptr_t)(a + (u64)(i64)(i32)in->c)); break;
    case IR_ST: memcpy((void *)(uintptr_t)(a + (u64)(i64)(i32)in->c), &v[in->b], (size_t)ty_size(ty)); break;
    case IR_LDX: *d = load_(ty, (const u8 *)(uintptr_t)(a + (imm ? k : b) * (u64)ty_size(ty))); break;
    case IR_STX: memcpy((void *)(uintptr_t)(a + (imm ? k : b) * (u64)ty_size(ty)), &c, (size_t)ty_size(ty)); break;
    case IR_LEA: *d = a + (imm ? k : b) * (u64)(i64)(i32)in->c; break;
    case IR_BOUND:
      if (a >= (imm ? k : b)) TRAP_(TRAP_BOUNDS);
      break;
    case IR_TRAPIF:
      if (a) TRAP_((int)in->c);
      break;
    case IR_TRAP: TRAP_((int)in->c);
    case IR_GROW:
      if ((i64)c >= (i64)b) {
        HuzPN r = huz_grow((void *)(uintptr_t)a, (i64)b, (i64)c, in->dst);
        v[in->a] = (u64)(uintptr_t)r.p;
        v[in->b] = (u64)r.n;
      }
      break;
    case IR_NEW: *d = (u64)(uintptr_t)huz_alloc(in->c); break;
    case IR_DEL: huz_free((void *)(uintptr_t)a, in->c); break;
    case IR_CALL:
    case IR_RT: {
      u32 na = in->c & 0xffff, nr = in->c >> 16;
      const u32 *ex = f->extra + in->b;
      u64 *t = malloc((na + nr + 2) * 8);
      for (u32 i = 0; i < na; i++) t[i] = v[ex[i]];
      if (in->op == IR_RT)
        rt_call_(in->a, t, na, t + na);
      else if (!eval(e, in->a, t, t + na)) {
        free(t);
        goto out;
      }
      for (u32 i = 0; i < nr; i++) v[ex[na + i]] = t[na + i];
      free(t);
      break;
    }
    case IR_JMP: pc = at[in->a]; break;
    case IR_JCC:
      if (compare_(in->x, ty, a, b) != !!(in->fl & F_NOT)) pc = at[in->c];
      break;
    case IR_JNZ:
      if (a) pc = at[in->c];
      break;
    case IR_JZ:
      if (!a) pc = at[in->c];
      break;
    case IR_SWITCH: pc = at[f->extra[in->b + a]]; break;
    case IR_RET:
      for (u32 i = 0; i < in->c; i++) res[i] = v[f->extra[in->b + i]];
      goto out;
    default: printf("evaluator: unknown op %d\n", in->op); exit(2);
    }
  }
out:
  free(v);
  free(at);
  e->depth--;
  return e->trap == 0;
}

// ---------------------------------------------------------------- the rules of ir.h
// Operands that are vregs, one letter each: a b c d(st), B = b unless F_IMM, l = list of a call, r = of a return
static const char *operands_(int op) {
  switch (op) {
  case IR_ICONST:
  case IR_FCONST:
  case IR_DATA:
  case IR_FNADDR:
  case IR_NEW: return "d";
  case IR_MOV:
  case IR_BITS:
  case IR_CLZ:
  case IR_CTZ:
  case IR_POPCNT:
  case IR_NEG:
  case IR_NOT:
  case IR_FNEG:
  case IR_FABS:
  case IR_FSQRT:
  case IR_FFLOOR:
  case IR_FCEIL:
  case IR_FTRUNC:
  case IR_CAST:
  case IR_LD: return "ad";
  case IR_ADDF:
  case IR_SUBF:
  case IR_MULF: return "aBcdo"; // o: c is assigned as well
  case IR_FMA:
  case IR_FMS:
  case IR_SEL: return "abcd";
  case IR_ST: return "ab";
  case IR_STX: return "aBc";
  case IR_BOUND:
  case IR_JCC: return "aB";
  case IR_TRAPIF:
  case IR_DEL:
  case IR_JNZ:
  case IR_JZ:
  case IR_SWITCH:
  case IR_PREFETCH: return "a";
  case IR_GROW: return "abcg"; // g: a and b are assigned as well
  case IR_CALL:
  case IR_RT: return "l";
  case IR_RET: return "r";
  case IR_NOP:
  case IR_TRAP:
  case IR_LABEL:
  case IR_JMP:
  case IR_LOOP:
  case IR_ENDLOOP: return "";
  default: return "aBd";
  }
}

// NULL if every use is reached only by paths that assigned the vreg, loops nest, back edges stay in their
// loop, and nothing first assigned in a loop is read in its next round. Otherwise what is wrong.
static const char *broken_rule(const IrFunc *f) {
  static char msg[128];
  u32 words = f->nvreg / 64 + 1, n = f->ncode;
  u64 *in = malloc((f->nlabels + 1) * words * 8), *now = malloc(words * 8); // assigned for sure
  u32 *first = calloc(f->nvreg + 1, 4), *loop = calloc(n + 1, 4), *start = calloc(n + 2, 4),
      *at = malloc((f->nlabels + 1) * 4);
  u32 stack[256], depth = 0, nloops = 0;
  const char *bad = NULL;
  memset(in, 0xff, (f->nlabels + 1) * words * 8);
  memset(at, 0xff, (f->nlabels + 1) * 4);
#define FIRST(v)                     \
  do {                               \
    if (!first[v]) first[v] = i + 1; \
  } while (0)
  for (u32 k = 0; k < f->nparams; k++) first[f->params[k]] = 1; // at the start
  for (u32 i = 0; i < n; i++) {                                 // loops, labels and first assignments
    const Ins *x = &f->code[i];
    if (x->op == IR_LOOP) {
      stack[depth++ & 255] = ++nloops;
      start[nloops] = i + 1;
    }
    loop[i] = depth ? stack[(depth - 1) & 255] : 0;
    if (x->op == IR_ENDLOOP && !depth--) {
      bad = "ENDLOOP without LOOP";
      goto out;
    }
    if (x->op == IR_LABEL) at[x->a] = i;
    for (const char *o = operands_(x->op); *o; o++) {
      if (*o == 'd') FIRST(x->dst);
      if (*o == 'l')
        for (u32 j = 0; j < x->c >> 16; j++) FIRST(f->extra[x->b + (x->c & 0xffff) + j]);
    }
  }
  if (depth) {
    bad = "LOOP without ENDLOOP";
    goto out;
  }
#define NEED(v)                                                                                        \
  do {                                                                                                 \
    u32 v_ = (v);                                                                                      \
    if (!v_ || v_ >= f->nvreg || !(now[v_ / 64] >> (v_ % 64) & 1)) {                                   \
      snprintf(msg, sizeof msg, "%s: instruction %u (%s) reads v%u before it is assigned", f->name, i, \
               ir_op_name(x->op), v_);                                                                 \
      bad = msg;                                                                                       \
      goto out;                                                                                        \
    }                                                                                                  \
  } while (0)
#define GIVE(v) (now[(v) / 64] |= 1ull << ((v) % 64))
#define JUMP(lab)                                                                             \
  do {                                                                                        \
    u32 l_ = (lab), t_ = at[l_];                                                              \
    if (t_ == ~0u) {                                                                          \
      snprintf(msg, sizeof msg, "%s: label %u is nowhere", f->name, l_);                      \
      bad = msg;                                                                              \
      goto out;                                                                               \
    }                                                                                         \
    bool back_ = t_ <= i;                                                                     \
    if (back_ && (!loop[i] || loop[t_] != loop[i])) {                                         \
      snprintf(msg, sizeof msg, "%s: instruction %u jumps back out of its loop", f->name, i); \
      bad = msg;                                                                              \
      goto out;                                                                               \
    }                                                                                         \
    for (u32 w_ = 0; w_ < words; w_++) {                                                      \
      u64 m_ = now[w_];                                                                       \
      if (back_)                                                                              \
        for (u32 b_ = 0; b_ < 64 && w_ * 64 + b_ < f->nvreg; b_++)                            \
          if (first[w_ * 64 + b_] > start[loop[i]]) m_ &= ~(1ull << b_);                      \
      u64 *q_ = &in[l_ * words + w_];                                                         \
      if (*q_ & ~m_) {                                                                        \
        *q_ &= m_;                                                                            \
        changed = true;                                                                       \
      }                                                                                       \
    }                                                                                         \
  } while (0)
  for (bool changed = true; changed;) {
    changed = false;
    memset(now, 0, words * 8);
    for (u32 k = 0; k < f->nparams; k++) GIVE(f->params[k]);
    bool live = true;
    for (u32 i = 0; i < n; i++) {
      const Ins *x = &f->code[i];
      if (x->op == IR_LABEL) { // what is known on all the ways to it
        u64 *q = &in[x->a * words];
        for (u32 w = 0; w < words; w++) {
          if (live) {
            if (q[w] & ~now[w]) {
              q[w] &= now[w];
              changed = true;
            }
          }
          now[w] = q[w];
        }
        live = true;
        continue;
      }
      if (!live) continue;
      const char *ops = operands_(x->op);
      for (const char *o = ops; *o; o++) {
        if (*o == 'a') NEED(x->a);
        if (*o == 'b' || (*o == 'B' && !(x->fl & F_IMM))) NEED(x->b);
        if (*o == 'c') NEED(x->c);
        if (*o == 'l')
          for (u32 j = 0; j < (x->c & 0xffff); j++) NEED(f->extra[x->b + j]);
        if (*o == 'r')
          for (u32 j = 0; j < x->c; j++) NEED(f->extra[x->b + j]);
      }
      for (const char *o = ops; *o; o++) {
        if (*o == 'd') GIVE(x->dst);
        if (*o == 'l')
          for (u32 j = 0; j < x->c >> 16; j++) GIVE(f->extra[x->b + (x->c & 0xffff) + j]);
      }
      switch (x->op) {
      case IR_JMP:
        JUMP(x->a);
        live = false;
        break;
      case IR_JCC:
      case IR_JNZ:
      case IR_JZ: JUMP(x->c); break;
      case IR_SWITCH:
        for (u32 j = 0; j < x->c; j++) JUMP(f->extra[x->b + j]);
        live = false;
        break;
      case IR_RET:
      case IR_TRAP: live = false; break;
      case IR_RT:
        if (x->a == RT_trap || x->a == RT_check_fail || x->a == RT_exit) live = false;
        break;
      }
    }
    if (live && !changed) {
      snprintf(msg, sizeof msg, "%s: the end is reached", f->name);
      bad = msg;
      goto out;
    }
  }
out:
  free(in);
  free(now);
  free(first);
  free(loop);
  free(start);
  free(at);
  return bad;
}

// ---------------------------------------------------------------- the same module as machine code
typedef struct {
  CodeBuf bufs[3];
  CodeFn *fns;
  NativeImage im;
  NativeCode *code;
} Nat;

static const u8 NO_DATA[] = "main.huz\0other.huz\0";

// A copy of f that nobody can write to: other threads may be reading the IR while it is compiled
static const IrFunc *frozen(const IrFunc *f, size_t *size) {
  size_t nc = f->ncode * sizeof(Ins), nx = f->nextra * 4, np = f->nparams * 4,
         total = sizeof *f + nc + nx + np + f->nvreg + f->nrets + 64;
  u8 *p = mmap(NULL, *size = total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0), *q = p + sizeof *f;
  IrFunc *g = (IrFunc *)p;
  *g = *f;
#define COPY(field, n)             \
  do {                             \
    if (n) memcpy(q, f->field, n); \
    g->field = (void *)q;          \
    q += ((n) + 7) & ~7ull;        \
  } while (0)
  COPY(code, nc);
  COPY(extra, nx);
  COPY(params, np);
  COPY(vty, f->nvreg);
  COPY(rets, f->nrets);
#undef COPY
  mprotect(p, total, PROT_READ);
  return g;
}

static void nat_make(Nat *n, IrFunc **funcs, u32 nf, u32 nbufs, const u8 *data, u64 ndata) { // compile only
  *n = (Nat){0};
  n->fns = calloc(nf + 1, sizeof *n->fns);
  for (u32 i = 0; i < nf; i++) {
    size_t size = 0;
    const IrFunc *f = i % 8 == 1 ? frozen(funcs[i], &size) : funcs[i];
    native_compile(&n->bufs[i % nbufs], f, i % nbufs, &n->fns[i]);
    if (size) munmap((void *)f, size);
  }
  n->im = (NativeImage){.bufs = n->bufs,
                        .nbufs = nbufs,
                        .fns = n->fns,
                        .nfns = nf,
                        .entry = nf - 1,
                        .data = data ? data : NO_DATA,
                        .ndata = data ? ndata : sizeof NO_DATA};
}

static void nat_load(Nat *n) {
  char err[256] = "";
  n->code = native_load(&n->im, err, sizeof err);
  if (!n->code) {
    printf("native_load: %s\n", err);
    exit(2);
  }
  huz_ctx.files = (const char *)n->im.data;
}

static void nat_free(Nat *n) {
  native_unload(n->code);
  for (u32 i = 0; i < 3; i++) native_buf_free(&n->bufs[i]);
  free(n->fns);
}

static bool nat_call(Nat *n, u32 fn) { // false if it trapped; huz_test_message says why
  jmp_buf jb;
  huz_test_message[0] = 0;
  huz_test_jmp = &jb;
  if (setjmp(jb)) {
    huz_test_jmp = NULL;
    return false;
  }
  native_call(n->code, fn);
  huz_test_jmp = NULL;
  return true;
}

static void trap_text(char *s, size_t cap, int kind, u32 line) {
  static const char *const T[] = {"",
                                  "integer overflow",
                                  "index out of range",
                                  "division by zero",
                                  "shift count out of range",
                                  "number does not fit the target type",
                                  "value is none",
                                  "unreachable code reached",
                                  "negative length",
                                  "out of memory",
                                  "stack overflow"};
  if (line)
    snprintf(s, cap, "%s at %s:%u", T[kind], line >> 22 ? "other.huz" : "main.huz", line & 0x3fffff);
  else
    snprintf(s, cap, "%s", T[kind]);
}

// A function without parameters that loads arguments from `in`, calls f and stores its results to `out`
static void wrap(B *w, const IrFunc *f, u32 index, u64 *in, u64 *res) {
  b_init(w, "wrap");
  u32 *a = malloc((f->nparams + 1) * 4), *r = malloc((f->nrets + 1) * 4);
  u32 p = ptr(w, in), q = ptr(w, res);
  for (u32 i = 0; i < f->nparams; i++)
    put(w, IR_LD, f->vty[f->params[i]], a[i] = reg(w, f->vty[f->params[i]]), p, 0, i * 8);
  for (u32 i = 0; i < f->nrets; i++) r[i] = reg(w, f->rets[i]);
  call(w, IR_CALL, index, a, f->nparams, r, f->nrets);
  for (u32 i = 0; i < f->nrets; i++) {
    // whole registers, so that a result that is not canonical shows
    int ty = f->rets[i];
    put(w, IR_ST, ty == T_F32 ? T_F32 : ty == T_F64 ? T_F64 : T_U64, 0, q, r[i], i * 8);
  }
  ret(w, NULL, 0);
  free(a);
  free(r);
}

// Equal results; any NaN equals any other
static bool same(int ty, u64 a, u64 b) {
  if (ty == T_F64) return a == b || (as_f(ty, a) != as_f(ty, a) && as_f(ty, b) != as_f(ty, b));
  if (ty == T_F32) return (u32)a == (u32)b || (as_s(a) != as_s(a) && as_s(b) != as_s(b));
  return a == b;
}
