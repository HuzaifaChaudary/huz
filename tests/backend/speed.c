// speed.c - how long native_compile takes per IR instruction, and how much code it makes.
//   speed            on built-in functions shaped like the output of the front end
//   speed FILE       on functions captured from the front end (6 counts, then the arrays, per function)
#include "ir_test.h"
#include <time.h>

static u64 now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

// One loop over a list with a fast copy and a checked copy, the way `for i in a..b` arrives
static void typical(B *b, u32 seed) {
  b_init(b, "typical");
  u32 p = param(b, T_PTR), len = param(b, T_I64), cap = param(b, T_I64), lo = param(b, T_I64), hi = param(b, T_I64);
  u32 sum = int_(b, T_I64, 0), hash = int_(b, T_U64, 0xcbf29ce484222325ull), bad = int_(b, T_BOOL, 0),
      fx = flt(b, T_F64, 1.5);
  u32 slow = label(b), done = label(b), out = label(b);
  u32 last = op2i(b, IR_SUBF, T_I64, hi, 1);
  b->f.code[b->f.ncode - 1].c = bad;
  u32 c1 = reg(b, T_BOOL);
  put(b, IR_CMP, T_U64, c1, last, len, 0)->x = CC_GE;
  put(b, IR_OR, T_BOOL, bad, bad, c1, 0);
  put(b, IR_JNZ, T_BOOL, 0, bad, 0, slow)->fl = F_UNLIKELY;
  for (u32 copy = 0; copy < 2; copy++) {
    u32 i = reg(b, T_I64), top = label(b), skip = label(b), join = label(b), fl = copy ? 0 : F_SAFE;
    if (copy) here_(b, slow);
    put(b, IR_MOV, T_I64, i, lo, 0, 0);
    put(b, IR_LOOP, 0, 0, copy, 0, 0);
    here_(b, top);
    if (copy) put(b, IR_BOUND, T_I64, 0, i, len, 0);
    u32 x = reg(b, T_I64), y = reg(b, T_I64);
    put(b, IR_LDX, T_I64, x, p, i, 0);
    u32 j = op2i(b, IR_ADD, T_I64, i, 1);
    b->f.code[b->f.ncode - 1].fl |= fl;
    if (copy) put(b, IR_BOUND, T_I64, 0, j, len, 0);
    put(b, IR_LDX, T_I64, y, p, j, 0);
    jcc(b, CC_GT, T_I64, x, y, skip)->fl = F_NOT;
    put(b, IR_ADD, T_I64, sum, sum, x, 0);
    u32 u = reg(b, T_U64), q = reg(b, T_F64), g = reg(b, T_F64), k = int_(b, T_U64, 1099511628211ull);
    put(b, IR_CAST, T_U64, u, y, 0, 0)->fl = F_WRAP;
    put(b, IR_XOR, T_U64, hash, hash, u, 0);
    put(b, IR_MULW, T_U64, hash, hash, k, 0);
    put(b, IR_CAST, T_F64, q, x, 0, 0)->x = T_I64;
    put(b, IR_FMUL, T_F64, g, q, fx, 0);
    put(b, IR_FADD, T_F64, fx, g, flt(b, T_F64, 0.25 + seed), 0);
    put(b, IR_STX, T_I64, 0, p, i, op2i(b, IR_REM, T_I64, sum, 1000 + (i32)seed));
    jmp(b, join);
    here_(b, skip);
    u32 t1 = op2i(b, IR_MULW, T_I64, x, 3), t2 = op2(b, IR_SUB, T_I64, t1, y);
    put(b, IR_ADD, T_I64, sum, sum, t2, 0);
    here_(b, join);
    put(b, IR_ADD, T_I64, i, i, 1, 0)->fl = (u8)(F_IMM | fl);
    jcc(b, CC_LT, T_I64, i, hi, top)->fl |= F_LIKELY;
    put(b, IR_ENDLOOP, 0, 0, 0, 0, 0);
    if (!copy) jmp(b, done);
  }
  here_(b, done);
  u32 s = ptr(b, NO_DATA), n = int_(b, T_I64, 10);
  call(b, IR_RT, RT_out_str, (u32[]){s, n}, 2, NULL, 0);
  call(b, IR_RT, RT_out_int, &sum, 1, NULL, 0);
  u32 args[5] = {p, len, cap, lo, sum}, res[3] = {p, len, cap}, one = reg(b, T_I64);
  jcci(b, CC_LT, T_I64, sum, 2, out);
  call(b, IR_CALL, 0, args, 5, res, 3);
  put(b, IR_NEW, 0, one, 0, 0, 48);
  put(b, IR_ST, T_I64, 0, one, sum, 0);
  put(b, IR_ST, T_F64, 0, one, fx, 8);
  put(b, IR_ST, T_U64, 0, one, hash, 16);
  put(b, IR_DEL, 0, 0, one, 0, 48);
  here_(b, out);
  put(b, IR_TRAPIF, 0, 0, op2i(b, IR_AND, T_BOOL, bad, 0), 0, TRAP_UNREACHABLE);
  ret(b, res, 3);
}

static u8 *slurp(const char *path, size_t *n) {
  FILE *f = fopen(path, "rb");
  if (!f) {
    perror(path);
    exit(1);
  }
  fseek(f, 0, SEEK_END);
  *n = (size_t)ftell(f);
  rewind(f);
  u8 *p = malloc(*n + 1);
  *n = fread(p, 1, *n, f);
  fclose(f);
  return p;
}

int main(int argc, char **argv) {
  IrFunc *fs = NULL;
  u32 nf = 0, cap = 0;
  if (argc > 1) {
    size_t n, at = 0;
    u8 *d = slurp(argv[1], &n);
    while (at + 24 <= n) {
      u32 h[6];
      memcpy(h, d + at, 24);
      at += 24;
      IrFunc f = {.name = "captured",
                  .nvreg = h[0],
                  .nlabels = h[1],
                  .ncode = h[2],
                  .nextra = h[3],
                  .nparams = h[4],
                  .nrets = h[5]};
#define TAKE(p, n_, size) ((p) = memcpy(malloc((n_) * (size) + 1), d + at, (n_) * (size)), at += (n_) * (size))
      TAKE(f.code, f.ncode, sizeof(Ins));
      TAKE(f.extra, f.nextra, 4);
      TAKE(f.vty, f.nvreg, 1);
      TAKE(f.params, f.nparams, 4);
      TAKE(f.rets, f.nrets, 1);
      PUSH(fs, nf, cap, f);
    }
  } else {
    for (u32 i = 0; i < 16; i++) {
      B b;
      typical(&b, i);
      PUSH(fs, nf, cap, b.f);
    }
  }
  u64 ins = 0, code = 0;
  for (u32 i = 0; i < nf; i++) ins += fs[i].ncode;
  // Whole passes over all functions; the fastest one counts, the first warms the tables up
  CodeBuf buf = {0};
  CodeFn fn;
  double best = 1e30, sum = 0;
  u32 passes = argc > 2 ? (u32)atoi(argv[2]) : 2000, reps = (u32)(20000 / ins) + 1;
  for (u32 p = 0; p < passes; p++) {
    buf.len = buf.nrel = 0;
    u64 t = now();
    for (u32 r = 0; r < reps; r++)
      for (u32 i = 0; i < nf; i++) native_compile(&buf, &fs[i], 0, &fn);
    double ns = (double)(now() - t) / (double)(ins * reps);
    code = buf.len / reps;
    if (p) sum += ns;
    if (ns < best) best = ns;
  }
  printf("speed    %u functions, %llu IR instructions, %.2f machine instructions each: %.2f ns per IR instruction "
         "(mean %.2f)\n",
         nf, ins, (double)code / 4 / (double)ins, best, sum / (passes - 1));
  native_buf_free(&buf);
  return 0;
}
