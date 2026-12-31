// math.c - sin, cos, tan, atan2, exp, log and pow, which are written in huz (math_*.huz).
//
// So every system computes the same digits, and programs can have them compiled into their loops. A program that
// names none of them does not see these files. For constants, the compiler runs the same functions itself.
#include "backend.h"
#include "lower.h"
#include "rt.h"
#include "simd.h"
#include <stdio.h>
#include <stdlib.h>

#define FILE_OF(name)                             \
  extern const unsigned char math_##name##_huz[]; \
  extern const unsigned int math_##name##_huz_len;
FILE_OF(trig)
FILE_OF(exp)
FILE_OF(atan)

static struct {
  const char *name;
  const unsigned char *text;
  const unsigned int *len;
  Module *m; // NULL until a file of the program mentions one of its functions
} FILES[] = {{"math_trig", math_trig_huz, &math_trig_huz_len, NULL},
             {"math_exp", math_exp_huz, &math_exp_huz_len, NULL},
             {"math_atan", math_atan_huz, &math_atan_huz_len, NULL}};

static const struct {
  u8 bi, file;
  const char name[7]; // in the language
  const char *fun;    // in the file
} FUNS[] = {{BI_SIN, 0, "sin", "sin_"},      {BI_COS, 0, "cos", "cos_"}, {BI_TAN, 0, "tan", "tan_"},
            {BI_EXP, 1, "exp", "exp_"},      {BI_LOG, 1, "log", "log_"}, {BI_POW, 1, "pow", "pow_"},
            {BI_ATAN2, 2, "atan2", "atan2_"}};

enum { NFUNS = sizeof FUNS / sizeof *FUNS };

static bool part_of_name(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// Add the files whose functions m mentions, be it in a comment. The tables hold a bit for each of sin, cos, tan, exp,
// log and pow at their first, second and third letters, so where three bytes in a row share a bit, a word may stand.
// That takes 0.2 ms for a program of 4 MB.
void math_files(const Module *m) {
  static const u8 LETTERS[3][32] = {
      {['s' & 31] = 1, ['c' & 31] = 2, ['t' & 31] = 4, ['e' & 31] = 8, ['l' & 31] = 16, ['p' & 31] = 32},
      {['i' & 31] = 1, ['o' & 31] = 2 | 16 | 32, ['a' & 31] = 4, ['x' & 31] = 8},
      {['n' & 31] = 1 | 4, ['s' & 31] = 2, ['p' & 31] = 8, ['g' & 31] = 16, ['w' & 31] = 32}};
  uint8x16x2_t first = {{vld1q_u8(LETTERS[0]), vld1q_u8(LETTERS[0] + 16)}};
  uint8x16x2_t second = {{vld1q_u8(LETTERS[1]), vld1q_u8(LETTERS[1] + 16)}};
  uint8x16x2_t third = {{vld1q_u8(LETTERS[2]), vld1q_u8(LETTERS[2] + 16)}};
  const uint8x16_t low = vdupq_n_u8(31), zero = vdupq_n_u8(0);
  const char *end = m->src + m->len;
  for (const char *p = m->src; p < end; p += 16) {
    uint8x16_t a = vandq_u8(vld1q_u8((const u8 *)p), low), b = vandq_u8(vld1q_u8((const u8 *)p + 1), low);
    uint8x16_t c = vandq_u8(vld1q_u8((const u8 *)p + 2), low);
    a = vandq_u8(vandq_u8(vqtbl2q_u8(first, a), vqtbl2q_u8(second, b)), vqtbl2q_u8(third, c));
    for (u64 k = ~nibbles(vceqq_u8(a, zero)); k; k &= ~(15ull << (__builtin_ctzll(k) & 60))) {
      const char *from = p + (__builtin_ctzll(k) >> 2), *to = from + 3;
      while (from > m->src && part_of_name(from[-1])) from--;
      while (part_of_name(*to)) to++;
      for (u32 i = 0; i < NFUNS; i++) {
        u32 f = FUNS[i].file;
        if (!FILES[f].m && strlen(FUNS[i].name) == (size_t)(to - from) &&
            !memcmp(from, FUNS[i].name, (size_t)(to - from)))
          FILES[f].m = module_text(FILES[f].name, (const char *)FILES[f].text, *FILES[f].len);
      }
    }
  }
}

Decl *math_fun(int bi) {
  for (u32 i = 0; i < NFUNS; i++)
    if (FUNS[i].bi == bi) return find_decl(sym_c(FUNS[i].fun), FILES[FUNS[i].file].m);
  return NULL;
}

// ---------------------------------------------------------------- for constants
static double args[2], result;

// Machine code for all functions that are in use so far, and one more that calls fn with the numbers in args.
static NativeCode *load(Decl *d, u32 fn, u32 nargs) {
  static Diags dg;
  static Lower *L;
  static CodeBuf buf;
  if (!L) L = lower_new(&dg);
  Ins code[8];
  u32 extra[3], n = 0, v = 1;
  u8 ty[8] = {0};
#define PUT(o, t, ...) code[n++] = (Ins){.op = o, .ty = t, __VA_ARGS__}
#define ADDRESS(p) \
  PUT(IR_ICONST, T_PTR, .dst = v, .b = (u32)(uintptr_t)(p), .c = (u32)((u64)(uintptr_t)(p) >> 32)), ty[v++] = T_PTR
  ADDRESS(args);
  for (u32 i = 0; i < nargs; i++) {
    PUT(IR_LD, T_F64, .dst = v, .a = 1, .c = i * 8);
    extra[i] = v;
    ty[v++] = T_F64;
  }
  PUT(IR_CALL, 0, .a = fn, .c = nargs | 1 << 16);
  u32 r = extra[nargs] = v;
  ty[v++] = T_F64;
  ADDRESS(&result);
  PUT(IR_ST, T_F64, .a = v - 1, .b = r);
  PUT(IR_RET, 0);
#undef PUT
#undef ADDRESS
  IrFunc start = {
      .name = "(constant)", .code = code, .ncode = n, .extra = extra, .nextra = nargs + 1, .vty = ty, .nvreg = v};
  CodeFn *fns = calloc(2, sizeof *fns);
  buf.len = buf.nrel = 0;
  u32 at = 1;                               // function 0 is the program itself
  for (; at < atomic_load(&g_nfns); at++) { // compiling one can add others
    IrFunc *f = lower_fn(L, at, false);
    if (!f) {
      fprintf(stderr, "huz: %.*s does not compile\n", SV(d->name));
      exit(1);
    }
    fns = realloc(fns, (at + 2) * sizeof *fns);
    native_compile(&buf, f, 0, &fns[at]);
  }
  native_compile(&buf, &start, 0, &fns[at]);
  char why[256];
  NativeImage img = {.bufs = &buf,
                     .nbufs = 1,
                     .fns = fns,
                     .nfns = at + 1,
                     .entry = at,
                     .data = g_data,
                     .ndata = atomic_load(&g_ndata)};
  NativeCode *c = native_load(&img, why, sizeof why);
  if (!c) {
    fprintf(stderr, "huz: %s\n", why);
    exit(1);
  }
  free(fns);
  return c;
}

double math_now(Decl *d, u32 fn, const double *x, u32 n) { // on one thread, before the program is compiled

  static struct {
    u32 fn, start;
    NativeCode *code;
  } known[NFUNS];

  u32 i = 0;
  while (known[i].code && known[i].fn != fn) i++;
  if (!known[i].code) {
    known[i].code = load(d, fn, n);
    known[i].fn = fn;
    known[i].start = atomic_load(&g_nfns);
  }
  memcpy(args, x, n * sizeof *x);
  native_call(known[i].code, known[i].start);
  return result;
}
