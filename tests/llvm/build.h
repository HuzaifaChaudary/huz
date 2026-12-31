// build.h - write huz IR by hand, for tests of a back end.
#pragma once
#include "../../src/ir.h"
#include "../../src/rt.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  IrFunc f; // first, so that a Fn* is an IrFunc*
  uint32_t ccode, cextra, cvreg, cparams, crets, line;
} Fn;

typedef struct {
  IrModule m;
  uint32_t cfuncs;
} Mb;

#define PUSH(arr, n, cap, v)                                                                    \
  do {                                                                                          \
    if ((n) == (cap)) (arr) = realloc((arr), ((cap) = (cap) ? (cap) * 2 : 16) * sizeof *(arr)); \
    (arr)[(n)++] = (v);                                                                         \
  } while (0)

static inline Mb *mb_new(void) {
  Mb *mb = calloc(1, sizeof *mb);
  static uint8_t data[4096];
  memcpy(data, "test.huz\0lib.huz\0\0", 18);
  mb->m.data = data, mb->m.ndata = 18;
  return mb;
}

// Append bytes to the module data, aligned to 8; returns their offset.
static inline uint32_t mb_data(Mb *mb, const void *p, size_t n) {
  uint32_t at = (uint32_t)((mb->m.ndata + 7) & ~7ull);
  if (at + n > 4096) abort();
  memcpy(mb->m.data + at, p, n);
  mb->m.ndata = at + n;
  return at;
}

static inline uint32_t vreg(Fn *f, int ty) {
  PUSH(f->f.vty, f->f.nvreg, f->cvreg, (uint8_t)ty);
  return f->f.nvreg - 1;
}

// rets: one IrTy per result, ended by -1
static inline Fn *fn_new(Mb *mb, const char *name, ...) {
  Fn *f = calloc(1, sizeof *f);
  f->f.name = strdup(name);
  vreg(f, 0); // vreg 0 is never used
  va_list ap;
  va_start(ap, name);
  for (int t; (t = va_arg(ap, int)) >= 0;) PUSH(f->f.rets, f->f.nrets, f->crets, (uint8_t)t);
  va_end(ap);
  PUSH(mb->m.funcs, mb->m.nfuncs, mb->cfuncs, &f->f);
  return f;
}

static inline uint32_t fn_index(const Mb *mb, const Fn *f) {
  for (uint32_t i = 0; i < mb->m.nfuncs; i++)
    if (mb->m.funcs[i] == &f->f) return i;
  abort();
}

static inline uint32_t param(Fn *f, int ty) {
  uint32_t v = vreg(f, ty);
  PUSH(f->f.params, f->f.nparams, f->cparams, v);
  return v;
}

static inline Ins *ins(Fn *f, int op, int ty, uint32_t dst, uint32_t a, uint32_t b, uint32_t c) {
  Ins n = {.op = (uint8_t)op, .ty = (uint8_t)ty, .dst = dst, .a = a, .b = b, .c = c, .line = f->line};
  PUSH(f->f.code, f->f.ncode, f->ccode, n);
  return &f->f.code[f->f.ncode - 1];
}

static inline Ins *flag(Ins *n, int fl) { return n->fl |= (uint8_t)fl, n; }

static inline Ins *with_x(Ins *n, int x) { return n->x = (uint8_t)x, n; }

// Instructions that make a new vreg for their result.
static inline void set_const(Fn *f, int ty, uint32_t d, int64_t v) { // of a number that is too big for ty, the low bits
  const int unused = ty == T_BOOL ? 63 : 64 - 8 * ty_size(ty);
  v = ty_is_signed(ty) ? (int64_t)((uint64_t)v << unused) >> unused : (int64_t)((uint64_t)v << unused >> unused);
  ins(f, IR_ICONST, ty, d, 0, (uint32_t)v, (uint32_t)((uint64_t)v >> 32));
}

static inline uint32_t iconst(Fn *f, int ty, int64_t v) {
  uint32_t d = vreg(f, ty);
  set_const(f, ty, d, v);
  return d;
}

static inline uint32_t fconst(Fn *f, int ty, double v) {
  uint64_t u;
  memcpy(&u, &v, 8);
  uint32_t d = vreg(f, ty);
  ins(f, IR_FCONST, ty, d, 0, (uint32_t)u, (uint32_t)(u >> 32));
  return d;
}

static inline uint32_t op2(Fn *f, int op, int ty, uint32_t a, uint32_t b) {
  uint32_t d = vreg(f, ty);
  ins(f, op, ty, d, a, b, 0);
  return d;
}

static inline uint32_t op2i(Fn *f, int op, int ty, uint32_t a, int32_t imm) {
  uint32_t d = vreg(f, ty);
  flag(ins(f, op, ty, d, a, (uint32_t)imm, 0), F_IMM);
  return d;
}

static inline uint32_t safe2(Fn *f, int op, int ty, uint32_t a, uint32_t b) {
  uint32_t d = op2(f, op, ty, a, b);
  f->f.code[f->f.ncode - 1].fl |= F_SAFE;
  return d;
}

static inline uint32_t safe2i(Fn *f, int op, int ty, uint32_t a, int32_t imm) {
  uint32_t d = op2i(f, op, ty, a, imm);
  f->f.code[f->f.ncode - 1].fl |= F_SAFE;
  return d;
}

static inline uint32_t load_at(Fn *f, int ty, uint32_t p, int32_t off) {
  uint32_t d = vreg(f, ty);
  ins(f, IR_LD, ty, d, p, 0, (uint32_t)off);
  return d;
}

static inline void store_at(Fn *f, int ty, uint32_t p, int32_t off, uint32_t v) {
  ins(f, IR_ST, ty, 0, p, v, (uint32_t)off);
}

static inline uint32_t bits(Fn *f, int to, int from, uint32_t a) { // the register of a, seen as another type
  if (from == T_F32 && ty_size(to) == 8) a = bits(f, T_U32, from, a), from = T_U32;
  uint32_t d = vreg(f, to);
  if (ty_size(to) == ty_size(from))
    with_x(ins(f, IR_BITS, to, d, a, 0, 0), from);
  else
    with_x(flag(ins(f, IR_CAST, to, d, a, 0, 0), F_WRAP), from);
  return d;
}

// Control flow.
static inline uint32_t label(Fn *f) { return f->f.nlabels++; }

static inline void place(Fn *f, uint32_t l) { ins(f, IR_LABEL, 0, 0, l, 0, 0); }

static inline void jmp(Fn *f, uint32_t l) { ins(f, IR_JMP, 0, 0, l, 0, 0); }

static inline Ins *jcc(Fn *f, int ty, uint32_t a, int cc, uint32_t b, uint32_t l) {
  return with_x(ins(f, IR_JCC, ty, 0, a, b, l), cc);
}

static inline Ins *jcci(Fn *f, int ty, uint32_t a, int cc, int32_t b, uint32_t l) {
  return flag(jcc(f, ty, a, cc, (uint32_t)b, l), F_IMM);
}

// Operand lists: calls take their arguments, then their results.
static inline uint32_t list(Fn *f, const uint32_t *v, uint32_t n) {
  uint32_t at = f->f.nextra;
  for (uint32_t i = 0; i < n; i++) PUSH(f->f.extra, f->f.nextra, f->cextra, v[i]);
  return at;
}

static inline void calls(Fn *f, int op, uint32_t what, const uint32_t *arg, uint32_t na, const uint32_t *res,
                         uint32_t nr) {
  uint32_t at = list(f, arg, na);
  list(f, res, nr);
  ins(f, op, 0, 0, what, at, na | nr << 16);
}

#define ARGS(...) (uint32_t[]){__VA_ARGS__}, sizeof((uint32_t[]){__VA_ARGS__}) / 4
#define NOARGS NULL, 0

static inline void done(Fn *f, const uint32_t *v, uint32_t n) { ins(f, IR_RET, 0, 0, 0, list(f, v, n), n); }

static inline void ret1(Fn *f, uint32_t v) { done(f, &v, 1); }

static inline uint32_t rt1(Fn *f, int id, int ty, const uint32_t *arg, uint32_t na) { // one result
  uint32_t d = vreg(f, ty);
  calls(f, IR_RT, (uint32_t)id, arg, na, &d, 1);
  return d;
}

static inline void rt0(Fn *f, int id, const uint32_t *arg, uint32_t na) {
  calls(f, IR_RT, (uint32_t)id, arg, na, NULL, 0);
}
