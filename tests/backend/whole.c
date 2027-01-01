// whole.c - whole modules: register pressure, many arguments and results, big frames, functions longer
// than a branch reaches, traps out of deep calls, and executables that are written, signed and run.
//   whole FOLDER     executables go into FOLDER
#include "ir_test.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
static u64 in_buf[64], nat_out[64];
extern u32 native_test_inline;

// Run the last function of the module on both sides with these arguments
static void both(const char *what, IrFunc **fs, u32 nf, const u64 *args) {
  const IrFunc *f = fs[nf - 1];
  B w;
  wrap(&w, f, nf - 1, in_buf, nat_out);
  IrFunc *all[64];
  memcpy(all, fs, nf * sizeof *fs);
  all[nf] = &w.f;
  for (int mode = 0; mode < 3; mode++)
    for (int few = 0; few < 2; few++) {
      native_test_mode = mode;
      static const u32 REGS[2][2] = {{~0u, ~0u}, FEW_REGS};
      memcpy(native_test_regs, REGS[few], sizeof native_test_regs);
      Nat nat;
      nat_make(&nat, all, nf + 1, 1 + (u32)few, NULL, 0);
      nat_load(&nat);
      u64 want[64];
      Ev e = {.funcs = all, .nfuncs = nf + 1, .data = NO_DATA, .fuel = 1ll << 40};
      memcpy(in_buf, args, f->nparams * 8);
      bool ok = eval(&e, nf - 1, args, want), got = nat_call(&nat, nf), good = ok == got;
      char text[128] = "";
      if (ok)
        for (u32 i = 0; i < f->nrets; i++) good = good && same(f->rets[i], want[i], nat_out[i]);
      else {
        trap_text(text, sizeof text, e.trap, e.line);
        good = good && !strcmp(text, huz_test_message);
      }
      CHECK(good, "%s mode %d few %d: want %s %llx, got %s %llx", what, mode, few, ok ? "" : text, want[0],
            huz_test_message, nat_out[0]);
      nat_free(&nat);
    }
  native_test_mode = 0;
  native_test_regs[0] = native_test_regs[1] = ~0u;
  b_free(&w);
}

// ---------------------------------------------------------------- register pressure
static void leaf(B *b) { // changes every caller-saved register it can
  b_init(b, "leaf");
  u32 a = param(b, T_I64), x = param(b, T_F64), v[40], f[40];
  for (u32 i = 0; i < 24; i++) v[i] = op2i(b, IR_MULW, T_I64, a, (i32)(i * 7 + 3));
  for (u32 i = 0; i < 30; i++) f[i] = op2(b, IR_FADD, T_F64, x, flt(b, T_F64, i * 1.37));
  u32 s = int_(b, T_I64, 0), t = flt(b, T_F64, 0);
  for (u32 i = 0; i < 24; i++) put(b, IR_XOR, T_I64, s, s, v[i], 0);
  for (u32 i = 0; i < 30; i++) put(b, IR_FADD, T_F64, t, t, f[i], 0);
  u32 r[2] = {s, t};
  ret(b, r, 2);
}

static void pressure(u32 ni, u32 nf, bool calls, u32 depth) {
  B b[2];
  leaf(&b[0]);
  b_init(&b[1], "pressure");
  B *p = &b[1];
  u32 a = param(p, T_I64), x = param(p, T_F64), v[256], f[256], cnt[4], top[4];
  for (u32 i = 0; i < ni; i++) v[i] = op2i(p, IR_ADDW, T_I64, a, (i32)(i * i));
  for (u32 i = 0; i < nf; i++) {
    f[i] = reg(p, T_F64);
    put(p, IR_FMUL, T_F64, f[i], x, flt(p, T_F64, 1 + i * 0.25), 0);
  }
  for (u32 d = 0; d < depth; d++) {
    cnt[d] = int_(p, T_I64, 0);
    top[d] = label(p);
    put(p, IR_LOOP, 0, 0, 0, 0, 0);
    here_(p, top[d]);
  }
  for (u32 i = 0; i < ni; i++) put(p, i % 3 ? IR_ADDW : IR_XOR, T_I64, v[i], v[i], v[(i * 5 + 1) % ni], 0);
  if (calls) {
    u32 args[2] = {v[3], f[2]}, res[2] = {v[4], f[5]};
    call(p, IR_CALL, 0, args, 2, res, 2);
    put(p, IR_MOV, T_F64, f[7], text_len(p, f[7]), 0, 0);
  }
  for (u32 i = 0; i < nf; i++) put(p, i % 2 ? IR_FADD : IR_FSUB, T_F64, f[i], f[i], f[(i * 3 + 1) % nf], 0);
  for (u32 i = 0; i < nf; i++) {
    u32 q = op2(p, IR_FMUL, T_F64, f[i], flt(p, T_F64, 0.125));
    put(p, IR_MOV, T_F64, f[i], q, 0, 0);
  }
  for (u32 d = depth; d-- > 0;) {
    put(p, IR_ADDW, T_I64, cnt[d], cnt[d], 1, 0)->fl = F_IMM;
    jcci(p, CC_LT, T_I64, cnt[d], 5 + (i32)d, top[d]);
    put(p, IR_ENDLOOP, 0, 0, 0, 0, 0);
  }
  u32 r[32], n = 0;
  u32 s = int_(p, T_I64, 0), t = flt(p, T_F64, 0);
  for (u32 i = 0; i < ni; i++) {
    put(p, IR_MULW, T_I64, s, s, 31, 0)->fl = F_IMM;
    put(p, IR_ADDW, T_I64, s, s, v[i], 0);
  }
  for (u32 i = 0; i < nf; i++) put(p, IR_FADD, T_F64, t, t, f[i], 0);
  r[n++] = s;
  r[n++] = t;
  for (u32 i = 0; i < 12; i++) {
    r[n++] = v[i * (ni / 12)];
    r[n++] = f[i * (nf / 12)];
  }
  ret(p, r, n);
  IrFunc *fs[2] = {&b[0].f, &b[1].f};
  char name[64];
  snprintf(name, sizeof name, "pressure %u ints %u floats calls %d depth %u", ni, nf, calls, depth);
  both(name, fs, 2, (u64[]){12345, of_d(1.75)});
  b_free(&b[0]);
  b_free(&b[1]);
}

// ---------------------------------------------------------------- arguments and results
static void many_arguments(u32 np, u32 nr) {
  static const int T[] = {T_I64, T_F64, T_U8, T_F32, T_I32, T_F64, T_BOOL, T_I16, T_PTR, T_F64, T_U32};
  B b[2];
  b_init(&b[0], "callee");
  u32 p[64], r[64];
  for (u32 i = 0; i < np; i++) p[i] = param(&b[0], T[i % 11]);
  for (u32 i = 0; i < nr; i++) r[i] = i < np ? p[np - 1 - i] : int_(&b[0], T_I64, i * 1000003ull); // mirrored
  ret(&b[0], r, nr);
  b_init(&b[1], "caller");
  u32 q[64], s[64];
  for (u32 i = 0; i < np; i++) q[i] = param(&b[1], T[i % 11]);
  for (u32 i = 0; i < nr; i++) s[i] = reg(&b[1], b[0].f.rets[i]);
  call(&b[1], IR_CALL, 0, q, np, s, nr);
  // twice: the second call takes what fits of the first result, and its own arguments as results
  u32 q2[64];
  for (u32 i = 0; i < np; i++) {
    q2[i] = q[i];
    for (u32 j = 0; j < nr; j++)
      if (b[0].f.rets[j] == T[i % 11] && j % 3 == i % 3) q2[i] = s[j];
  }
  call(&b[1], IR_CALL, 0, q2, np, s, nr);
  u32 out[40], n = 0;
  for (u32 i = 0; i < nr && n < 40; i++) out[n++] = s[i];
  for (u32 i = 0; i < np && n < 40; i++) out[n++] = q[i];
  ret(&b[1], out, n);
  u64 args[64];
  for (u32 i = 0; i < np; i++) {
    int ty = T[i % 11];
    args[i] = ty_is_float(ty) ? of_f(ty, i * 1.5 - 7) : canon_(ty, i * 0x9e3779b97f4a7c15ull);
  }
  char name[64];
  snprintf(name, sizeof name, "%u arguments %u results", np, nr);
  both(name, (IrFunc *[]){&b[0].f, &b[1].f}, 2, args);
  b_free(&b[0]);
  b_free(&b[1]);
}

// ---------------------------------------------------------------- sizes
static void big_frame(u32 n) { // n values alive at once
  B b;
  b_init(&b, "big frame");
  u32 a = param(&b, T_I64), *v = malloc(n * 4), s = int_(&b, T_I64, 1), t = flt(&b, T_F64, 0);
  for (u32 i = 0; i < n; i++) {
    if (i % 5 == 4) {
      v[i] = reg(&b, T_F64);
      put(&b, IR_CAST, T_F64, v[i], v[i - 1], 0, 0)->x = T_I64;
    } else
      v[i] = op2i(&b, IR_ADDW, T_I64, a, (i32)(i * 3));
  }
  u32 x[2];
  put(&b, IR_MOV, T_F64, v[4], text_len(&b, v[4]), 0, 0);
  for (u32 i = 0; i < n; i++) {
    if (i % 5 == 4)
      put(&b, IR_FADD, T_F64, t, t, v[i], 0);
    else {
      put(&b, IR_MULW, T_I64, s, s, 7, 0)->fl = F_IMM;
      put(&b, IR_XOR, T_I64, s, s, v[i], 0);
    }
  }
  x[0] = s, x[1] = t;
  ret(&b, x, 2);
  char name[40];
  snprintf(name, sizeof name, "frame of %u values", n);
  both(name, (IrFunc *[]){&b.f}, 1, (u64[]){77});
  free(v);
  b_free(&b);
}

// A loop around `n` pieces of code with branches from the top to the end and back, bit tests included
static void long_body(u32 n, u32 kind) {
  B b;
  b_init(&b, "long body");
  u32 a = param(&b, T_I64), i = int_(&b, T_I64, 0), s = int_(&b, T_I64, 5), top = label(&b), end = label(&b),
      next = label(&b);
  u32 f = flt(&b, T_F64, 0.5);
  put(&b, IR_LOOP, 0, 0, 0, 0, 0);
  here_(&b, top);
  jcci(&b, CC_EQ, T_I64, i, 3, end);
  u32 m = op2i(&b, IR_AND, T_I64, i, 1);
  put(&b, IR_JNZ, T_I64, 0, m, 0, next); // tbnz if it reaches
  u32 z = reg(&b, T_BOOL);
  put(&b, IR_CMP, T_I64, z, a, 0, 0)->fl = F_IMM;
  put(&b, IR_TRAPIF, 0, 0, z, 0, TRAP_NONE);
  for (u32 k = 0; k < n; k++) {
    if (kind == 0) {
      put(&b, IR_ADD, T_I64, s, s, a, 0);
      put(&b, IR_XOR, T_I64, s, s, i, 0);
    } else if (kind == 1) {
      u32 l = label(&b);
      jcc(&b, CC_LT, T_I64, s, a, l);
      put(&b, IR_ADDW, T_I64, s, s, (u32)k * 7919, 0)->fl = F_IMM;
      here_(&b, l);
    } else {
      u32 args[8] = {s, a, i, s, a, i, s, a}; // each call is a lot of code
      (void)args;
      put(&b, IR_FADD, T_F64, f, text_len(&b, f), flt(&b, T_F64, 1.0 / (k + 3)), 0);
    }
  }
  here_(&b, next);
  put(&b, IR_ADDW, T_I64, i, i, 1, 0)->fl = F_IMM;
  jcci(&b, CC_LT, T_I64, i, 10, top)->fl |= F_LIKELY;
  here_(&b, end);
  put(&b, IR_ENDLOOP, 0, 0, 0, 0, 0);
  u32 r[3] = {s, i, f};
  ret(&b, r, 3);
  char name[40];
  snprintf(name, sizeof name, "long body %u kind %u", n, kind);
  both(name, (IrFunc *[]){&b.f}, 1, (u64[]){3});
  both(name, (IrFunc *[]){&b.f}, 1, (u64[]){0});
  b_free(&b);
}

static void big_switch(u32 n) {
  B b;
  b_init(&b, "switch");
  u32 a = param(&b, T_I64), s = int_(&b, T_I64, 0), end = label(&b), *l = malloc(n * 4);
  put(&b, IR_BOUND, T_I64, 0, a, n, 0)->fl = F_IMM;
  for (u32 k = 0; k < n; k++) l[k] = k % 7 == 6 ? l[k - 3] : label(&b);
  put(&b, IR_SWITCH, 0, 0, a, extra(&b, l, n), n);
  for (u32 k = 0; k < n; k++) {
    if (k % 7 == 6) continue;
    here_(&b, l[k]);
    int_to(&b, T_I64, s, k * 1000003ull);
    jmp(&b, end);
  }
  here_(&b, end);
  ret1(&b, s);
  for (u64 k = 0; k <= n; k += n > 50 ? n / 50 : 1) both("switch", (IrFunc *[]){&b.f}, 1, &k);
  free(l);
  b_free(&b);
}

// ---------------------------------------------------------------- values that must not be used again
static void copy_before_top(void) { // v starts as a copy of w in front of the first label, then changes
  B b;
  b_init(&b, "copy_before_top");
  u32 w = param(&b, T_I64), v = int_(&b, T_I64, 0), i = int_(&b, T_I64, 0), sum = op2i(&b, IR_MULW, T_I64, w, 7),
      top = label(&b);
  u32 all = int_(&b, T_I64, 0);
  put(&b, IR_LOOP, 0, 0, 0, 0, 0);
  put(&b, IR_MOV, T_I64, v, w, 0, 0);
  here_(&b, top);
  put(&b, IR_ADDW, T_I64, all, all, op2i(&b, IR_MULW, T_I64, v, 7), 0);
  put(&b, IR_ADDW, T_I64, v, v, 5, 0)->fl = F_IMM;
  put(&b, IR_ADDW, T_I64, i, i, 1, 0)->fl = F_IMM;
  jcci(&b, CC_LT, T_I64, i, 10, top);
  put(&b, IR_ENDLOOP, 0, 0, 0, 0, 0);
  ret(&b, (u32[]){sum, all}, 2);
  IrFunc *fs[] = {&b.f};
  both("copy before top", fs, 1, (u64[]){1000});
  b_free(&b);
}

static i64 cell_[4];

static void late_store(u32 kind) { // a loop reads a cell first and changes it last
  B b[2];
  b_init(&b[0], "bump");
  u32 p = param(&b[0], T_PTR), x = reg(&b[0], T_I64);
  put(&b[0], IR_LD, T_I64, x, p, 0, 8);
  put(&b[0], IR_ST, T_I64, 0, p, op2i(&b[0], IR_ADDW, T_I64, x, 3), 8);
  ret(&b[0], NULL, 0);
  B *f = &b[1];
  b_init(f, "late_store");
  p = param(f, T_PTR);
  u32 i = int_(f, T_I64, 0), before = reg(f, T_I64), all = int_(f, T_I64, 0), top = label(f), in = reg(f, T_I64);
  put(f, IR_ST, T_I64, 0, p, i, 8)->x = 1;
  put(f, IR_LD, T_I64, before, p, 0, 8)->x = kind == 1 ? 0 : 1;
  put(f, IR_LOOP, 0, 0, kind >= 4, 0, 0);
  here_(f, top);
  put(f, IR_LD, T_I64, in, p, 0, 8)->x = kind == 1 ? 0 : 1;
  put(f, IR_ADDW, T_I64, all, all, in, 0);
  put(f, IR_ADDW, T_I64, i, i, 1, 0)->fl = F_IMM;
  if (kind == 2)
    put(f, IR_ST, T_I64, 0, p, i, 8);
  else if (kind == 3)
    put(f, IR_STX, T_I64, 0, p, int_(f, T_I64, 1), i)->x = 0;
  else if (kind == 5)
    call(f, IR_CALL, 0, &p, 1, NULL, 0);
  else
    put(f, IR_ST, T_I64, 0, p, i, 8)->x = 1;
  jcci(f, CC_LT, T_I64, i, 10, top);
  put(f, IR_ENDLOOP, 0, 0, 0, 0, 0);
  ret(f, (u32[]){before, all}, 2);
  IrFunc *fs[] = {&b[0].f, &f->f};
  char what[32];
  snprintf(what, sizeof what, "late store %u", kind);
  both(what, fs, 2, (u64[]){(u64)(uintptr_t)cell_});
  b_free(&b[0]);
  b_free(f);
}

static void guarded_sum(int ty, u64 x) { // x + 1 is proven behind a test, and checked behind the loop
  B b;
  b_init(&b, "guarded_sum");
  u32 v = param(&b, ty), i = int_(&b, T_I64, 0), all = int_(&b, ty, 0), top = label(&b), no = label(&b),
      d = reg(&b, ty), e = reg(&b, ty);
  u32 max = int_(&b, ty, ty == T_I64 ? INT64_MAX : ty == T_U64 ? UINT64_MAX : INT32_MAX);
  put(&b, IR_LOOP, 0, 0, 0, 0, 0);
  here_(&b, top);
  jcc(&b, CC_EQ, ty, v, max, no);
  put(&b, IR_ADD, ty, d, v, 1, 0)->fl = F_IMM | F_SAFE;
  put(&b, IR_ADDW, ty, all, all, d, 0);
  here_(&b, no);
  put(&b, IR_ADDW, T_I64, i, i, 1, 0)->fl = F_IMM;
  jcci(&b, CC_LT, T_I64, i, 10, top);
  put(&b, IR_ENDLOOP, 0, 0, 0, 0, 0);
  b.line = 77;
  put(&b, IR_ADD, ty, e, v, 1, 0)->fl = F_IMM;
  ret(&b, (u32[]){all, e}, 2);
  IrFunc *fs[] = {&b.f};
  both("guarded sum", fs, 1, &x);
  b_free(&b);
}

static void changed_values(void) {
  copy_before_top();
  for (u32 kind = 0; kind < 6; kind++) late_store(kind);
  guarded_sum(T_I64, 5);
  guarded_sum(T_I64, INT64_MAX);
  guarded_sum(T_U64, UINT64_MAX);
  guarded_sum(T_I32, INT32_MAX);
}

// ---------------------------------------------------------------- functions that call themselves
static IrFunc **offered;

static const IrFunc *offer(uint32_t buf, uint32_t fn) {
  (void)buf;
  return offered[fn];
}

static u32 self_call(B *b, u32 fn, u32 x) {
  u32 r = reg(b, T_I64);
  call(b, IR_CALL, fn, &x, 1, &r, 1);
  return r;
}

static void fib_(B *b, u32 self) {
  b_init(b, "fib");
  u32 n = param(b, T_I64), go = label(b);
  jcci(b, CC_GE, T_I64, n, 2, go);
  ret1(b, n);
  here_(b, go);
  u32 x = self_call(b, self, op2i(b, IR_SUB, T_I64, n, 1)), y = self_call(b, self, op2i(b, IR_SUB, T_I64, n, 2));
  ret1(b, op2(b, IR_ADD, T_I64, x, y));
}

static void ackermann(B *b, u32 self) { // a call as the argument of a call; parameters are changed
  b_init(b, "ackermann");
  u32 m = param(b, T_I64), n = param(b, T_I64), l1 = label(b), l2 = label(b), r = reg(b, T_I64);
  put(b, IR_JNZ, T_I64, 0, m, 0, l1);
  put(b, IR_ADD, T_I64, n, n, 1, 0)->fl = F_IMM;
  ret1(b, n);
  here_(b, l1);
  put(b, IR_JNZ, T_I64, 0, n, 0, l2);
  put(b, IR_SUB, T_I64, m, m, 1, 0)->fl = F_IMM;
  put(b, IR_ICONST, T_I64, n, 0, 1, 0);
  call(b, IR_CALL, self, (u32[]){m, n}, 2, &n, 1);
  ret1(b, n);
  here_(b, l2);
  put(b, IR_SUB, T_I64, n, n, 1, 0)->fl = F_IMM;
  call(b, IR_CALL, self, (u32[]){m, n}, 2, &n, 1);
  put(b, IR_SUB, T_I64, m, m, 1, 0)->fl = F_IMM;
  call(b, IR_CALL, self, (u32[]){m, n}, 2, &r, 1);
  ret1(b, r);
}

static void tree(B *b, u32 self,
                 i32 trap_at) { // (count, value) of a tree, floats across both calls, may trap at a leaf
  b_init(b, "tree");
  u32 n = param(b, T_I64), x = param(b, T_F64), go = label(b), one = int_(b, T_I64, 1), c = reg(b, T_BOOL);
  jcci(b, CC_GT, T_I64, n, 0, go);
  b->line = 4711;
  put(b, IR_CMP, T_I64, c, n, (u32)trap_at, 0)->fl = F_IMM;
  put(b, IR_TRAPIF, 0, 0, c, 0, TRAP_CAST);
  ret(b, (u32[]){one, x}, 2);
  here_(b, go);
  u32 half = flt(b, T_F64, 0.5), y = op2(b, IR_FMUL, T_F64, x, half), z = op2(b, IR_FADD, T_F64, y, half),
      c1 = reg(b, T_I64), v1 = reg(b, T_F64);
  put(b, IR_SUB, T_I64, n, n, 1, 0)->fl = F_IMM;
  call(b, IR_CALL, self, (u32[]){n, y}, 2, (u32[]){c1, v1}, 2);
  put(b, IR_SUB, T_I64, n, n, 1, 0)->fl = F_IMM;
  u32 c2 = reg(b, T_I64), v2 = reg(b, T_F64);
  call(b, IR_CALL, self, (u32[]){n, z}, 2, (u32[]){c2, v2}, 2);
  u32 k = op2(b, IR_ADD, T_I64, op2(b, IR_ADD, T_I64, c1, c2), one),
      v = op2(b, IR_FADD, T_F64, op2(b, IR_FMUL, T_F64, v1, z), v2);
  ret(b, (u32[]){k, v}, 2);
}

static void parity(B *b, u32 other, u64 at_zero, u32 line) { // even and odd, each defined by the other
  b_init(b, at_zero ? "even" : "odd");
  b->line = line;
  u32 n = param(b, T_I64), go = label(b);
  put(b, IR_JNZ, T_I64, 0, n, 0, go);
  ret1(b, int_(b, T_I64, at_zero));
  here_(b, go);
  ret1(b, self_call(b, other, op2i(b, IR_SUB, T_I64, n, 1)));
}

static void unused(B *b) {
  b_init(b, "unused");
  ret(b, NULL, 0);
} // function 0 cannot be told from "unknown"

static void recursion(void) {
  for (int round = 0; round < 3; round++) {
    native_callee = round ? offer : NULL;
    native_test_inline = round == 2 ? 1000 : 0;
    B b[3];
    IrFunc *fs[3];
#define RUN(what, n, ...)                            \
  do {                                               \
    for (u32 k_ = 0; k_ < (n); k_++) {               \
      fs[k_] = &b[k_].f;                             \
      fs[k_]->index = k_;                            \
      const char *bad_ = broken_rule(fs[k_]);        \
      CHECK(!bad_, "%s", bad_);                      \
    }                                                \
    offered = fs;                                    \
    both(what, fs, n, (u64[]){__VA_ARGS__});         \
    for (u32 k_ = 0; k_ < (n); k_++) b_free(&b[k_]); \
  } while (0)
    unused(&b[0]);
    fib_(&b[1], 1);
    RUN("fib", 2, 19);
    unused(&b[0]);
    ackermann(&b[1], 1);
    RUN("ackermann", 2, 2, 7);
    for (i32 at = 1; at >= -1; at--) {
      unused(&b[0]);
      tree(&b[1], 1, at);
      RUN("tree", 2, 9, of_d(3.25));
    }
    unused(&b[0]);
    parity(&b[1], 2, 1, 10);
    parity(&b[2], 1, 0, 20);
    RUN("even and odd", 3, 100);
    unused(&b[0]);
    parity(&b[1], 2, 1, 10);
    parity(&b[2], 1, 0, 20);
    RUN("even and odd", 3, 101);
  }
  native_callee = NULL;
  native_test_inline = 0;
}

// ---------------------------------------------------------------- traps out of deep calls
static void deep_trap(void) {
  // f(n, p): keeps values in callee-saved registers, traps when n reaches 0
  B b[2];
  b_init(&b[0], "deep");
  u32 n = param(&b[0], T_I64), x = param(&b[0], T_F64), r = reg(&b[0], T_I64), y = reg(&b[0], T_F64), go = label(&b[0]);
  jcci(&b[0], CC_NE, T_I64, n, 0, go);
  put(&b[0], IR_TRAP, 0, 0, 0, 0, TRAP_NONE)->line = 4242;
  here_(&b[0], go);
  u32 m = op2i(&b[0], IR_SUB, T_I64, n, 1), z = op2(&b[0], IR_FADD, T_F64, x, x);
  call(&b[0], IR_CALL, 0, (u32[]){m, z}, 2, (u32[]){r, y}, 2);
  put(&b[0], IR_ADD, T_I64, r, r, n, 0);
  put(&b[0], IR_FADD, T_F64, y, y, x, 0);
  ret(&b[0], (u32[]){r, y}, 2);
  wrap(&b[1], &b[0].f, 0, in_buf, nat_out);
  Nat nat;
  nat_make(&nat, (IrFunc *[]){&b[0].f, &b[1].f}, 2, 1, NULL, 0);
  nat_load(&nat);
  // The C side keeps its own values over the longjmp: here in a register that huz code uses, too
#ifdef __x86_64__
  register u64 keep __asm("rbx") = 0x1111;
#else
  register u64 keep __asm("x19") = 0x1111;
#endif
  volatile u64 before = 7;
  __asm volatile("" : "+r"(keep));
  for (u32 k = 0; k < 2000; k++) {
    in_buf[0] = 1 + k % 500;
    in_buf[1] = of_d(1.0);
    bool ok = nat_call(&nat, 1);
    CHECK(!ok && !strcmp(huz_test_message, "value is none at main.huz:4242"), "deep trap: %s", huz_test_message);
  }
  __asm volatile("" : "+r"(keep));
  CHECK(before == 7 && keep == 0x1111, "values of the caller survive");
  nat_free(&nat);
  b_free(&b[0]);
  b_free(&b[1]);
}

// ---------------------------------------------------------------- stack frames
static u32 crooked;

// These stand in for functions of the runtime
static void check_stack(double x) { crooked += (uintptr_t)__builtin_frame_address(0) % 16 != 0 || x != 4.0; }

static void (*real_trap)(i64, i64);

static void check_trap(i64 kind, i64 line) {
  crooked += (uintptr_t)__builtin_frame_address(0) % 16 != 0;
  real_trap(kind, line);
}

// f(n, x) = the sum of `live` products of n that are kept over a call, and x
static void frame_of(B *b, u32 live, bool deep) {
  b_init(b, "frame");
  u32 n = param(b, T_I64), x = param(b, T_F64), sum = reg(b, T_I64), *v = malloc(live * sizeof *v);
  for (u32 k = 0; k < live; k++) v[k] = op2i(b, IR_MULW, T_I64, n, (i32)(k + 2) * 7);
  if (deep) // never comes back
    call(b, IR_CALL, 0, (u32[]){op2i(b, IR_ADDW, T_I64, n, 1), x}, 2, (u32[]){sum, x}, 2);
  else
    call(b, IR_RT, RT_out_f64, &x, 1, NULL, 0);
  put(b, deep ? IR_MOV : IR_ICONST, T_I64, sum, deep ? sum : 0, 0, 0);
  for (u32 k = 0; k < live; k++) put(b, IR_ADDW, T_I64, sum, sum, v[k], 0);
  ret(b, (u32[]){sum, x}, 2);
  free(v);
}

static void aligned(void) { // C wants a multiple of 16
  void *out_f64 = huz_ctx.fn[RT_out_f64];
  huz_ctx.fn[RT_out_f64] = (void *)check_stack;
  for (u32 conf = 0; conf < 3; conf++)
    for (u32 live = 0; live < 30; live++) {
      B b, w;
      frame_of(&b, live, false);
      wrap(&w, &b.f, 0, in_buf, nat_out);
      const u32 regs[3][2] = {{~0u, ~0u}, FEW_REGS, {0, 0}};
      memcpy(native_test_regs, regs[conf], 8);
      Nat nat;
      nat_make(&nat, (IrFunc *[]){&b.f, &w.f}, 2, 1, NULL, 0);
      nat_load(&nat);
      in_buf[0] = 3;
      in_buf[1] = of_d(4.0);
      u64 want = 0;
      for (u32 k = 0; k < live; k++) want += 3 * (k + 2) * 7;
      crooked = 0;
      CHECK(nat_call(&nat, 1) && nat_out[0] == want && nat_out[1] == of_d(4.0), "frame with %u values", live);
      CHECK(!crooked, "stack of a call with %u values is not aligned", live);
      nat_free(&nat);
      b_free(&b);
      b_free(&w);
    }
  native_test_regs[0] = native_test_regs[1] = ~0u;
  huz_ctx.fn[RT_out_f64] = out_f64;
  real_trap = (void (*)(i64, i64))huz_ctx.fn[RT_trap];
  huz_ctx.fn[RT_trap] = (void *)check_trap;
  for (u32 live = 0; live < 20; live++) { // a function without calls, but it may trap
    B b, w;
    b_init(&b, "trap");
    u32 n = param(&b, T_I64), v[20], sum = int_(&b, T_I64, 0);
    for (u32 k = 0; k < live; k++) v[k] = op2i(&b, IR_MULW, T_I64, n, (i32)(k + 2) * 7);
    put(&b, IR_BOUND, T_I64, 0, n, 3, 0)->fl = F_IMM;
    for (u32 k = 0; k < live; k++) put(&b, IR_ADDW, T_I64, sum, sum, v[k], 0);
    ret1(&b, sum);
    wrap(&w, &b.f, 0, in_buf, nat_out);
    Nat nat;
    nat_make(&nat, (IrFunc *[]){&b.f, &w.f}, 2, 1, NULL, 0);
    nat_load(&nat);
    in_buf[0] = 3;
    crooked = 0;
    CHECK(!nat_call(&nat, 1) && !crooked, "stack of a trap with %u values is not aligned", live);
    nat_free(&nat);
    b_free(&b);
    b_free(&w);
  }
  huz_ctx.fn[RT_trap] = (void *)real_trap;
}

// A stack overflow has to hit the guard page below the stack, however big the frames are, and not what is behind it
enum { GUARD = 16384, BEHIND = 1 << 20, STACK = 1 << 20 };

static sigjmp_buf overflow_jmp;
static u8 *volatile overflow_at;

static void on_overflow(int sig, siginfo_t *info, void *context) {
  (void)sig, (void)context;
  overflow_at = info->si_addr;
  siglongjmp(overflow_jmp, 1);
}

static void *overflow_thread(void *nat) {
  static u8 handler_stack[1 << 16];
  sigaltstack(&(stack_t){.ss_sp = handler_stack, .ss_size = sizeof handler_stack}, NULL);
  if (!sigsetjmp(overflow_jmp, 1)) nat_call(nat, 1);
  return NULL;
}

static void big_frames(void) {
  struct sigaction sa = {.sa_sigaction = on_overflow, .sa_flags = SA_SIGINFO | SA_ONSTACK}, old[2];
  sigaction(SIGSEGV, &sa, &old[0]);
  sigaction(SIGBUS, &sa, &old[1]);
  for (u32 live = 500; live < 9000; live += live >= 2000 && live < 2600 ? 7 : 300) { // many just above the guard's size

    u8 *mem = mmap(NULL, BEHIND + GUARD + STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    u8 *guard = mem + BEHIND;
    mprotect(guard, GUARD, PROT_NONE);
    B b, w;
    frame_of(&b, live, true);
    wrap(&w, &b.f, 0, in_buf, nat_out);
    Nat nat;
    nat_make(&nat, (IrFunc *[]){&b.f, &w.f}, 2, 1, NULL, 0);
    nat_load(&nat);
    in_buf[0] = 1;
    overflow_at = NULL;
    pthread_attr_t attr;
    pthread_t thread;
    pthread_attr_init(&attr);
    pthread_attr_setstack(&attr, guard + GUARD, STACK);
    pthread_create(&thread, &attr, overflow_thread, &nat);
    pthread_join(thread, NULL);
    pthread_attr_destroy(&attr);
    u32 dirty = 0;
    for (u32 k = 0; k < BEHIND; k++) dirty += mem[k] != 0;
    CHECK(overflow_at >= guard && overflow_at < guard + GUARD && !dirty,
          "overflow with %u values: at guard %+td, %u bytes behind it written", live, overflow_at - guard, dirty);
    nat_free(&nat);
    b_free(&b);
    b_free(&w);
    munmap(mem, BEHIND + GUARD + STACK);
  }
  sigaction(SIGSEGV, &old[0], NULL);
  sigaction(SIGBUS, &old[1], NULL);
}

// ---------------------------------------------------------------- executables
static int run_exe(const char *path, char *const argv[], char *out,
                   size_t cap) { // exit code, -1 = could not start or was killed
  int fd[2];
  if (pipe(fd)) return -2;
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, fd[1], 1);
  posix_spawn_file_actions_adddup2(&fa, fd[1], 2);
  posix_spawn_file_actions_addclose(&fa, fd[0]);
  posix_spawn_file_actions_addclose(&fa, fd[1]);
  pid_t pid;
  int rc = posix_spawn(&pid, path, &fa, NULL, argv, environ);
  posix_spawn_file_actions_destroy(&fa);
  close(fd[1]);
  size_t n = 0;
  if (!rc) {
    char sink[4096];
    for (;;) {
      ssize_t k = n + 1 < cap ? read(fd[0], out + n, cap - n - 1) : read(fd[0], sink, sizeof sink);
      if (k <= 0) break;
      if (n + 1 < cap) n += (size_t)k;
    }
  }
  out[n] = 0;
  close(fd[0]);
  if (rc) return -1;
  int st;
  waitpid(pid, &st, 0);
  return WIFEXITED(st) ? WEXITSTATUS(st) : -WTERMSIG(st);
}

static void check_signature(const char *path) { // macOS wants one on everything that runs
#ifdef __APPLE__
  char out[4096], *argv[] = {"/usr/bin/codesign", "--verify", "--strict", (char *)path, NULL};
  int rc = run_exe(argv[0], argv, out, sizeof out);
  CHECK(rc == 0, "codesign: code %d, %s", rc, out);
#else
  (void)path;
#endif
}

static bool write_exe(Nat *nat, const char *path) {
  char err[512] = "";
  bool ok = native_write_exe(&nat->im, path, err, sizeof err);
  if (!ok) printf("native_write_exe: %s\n", err);
  return ok;
}

static void executables(const char *dir) {
  char path[1024], out[4096];
  static const char data[] = "main.huz\0other.huz\0hello from a data segment\n";

  enum { MSG = 19, NMSG = sizeof data - 1 - MSG };

  // Prints a text, its arguments, a sum over a list, then fails if there is an argument "fail"
  B b[3];
  leaf(&b[0]);
  b_init(&b[1], "sum");
  {
    B *f = &b[1];
    u32 n = param(f, T_I64), p = int_(f, T_PTR, 0), cap = int_(f, T_I64, 0), len = int_(f, T_I64, 0),
        s = int_(f, T_I64, 0), l = label(f), m = label(f), x = reg(f, T_I64), i = int_(f, T_I64, 0);
    put(f, IR_LOOP, 0, 0, 0, 0, 0);
    here_(f, l);
    put(f, IR_GROW, 0, 8, p, cap, len);
    put(f, IR_STX, T_I64, 0, p, len, len);
    put(f, IR_ADDW, T_I64, len, len, 1, 0)->fl = F_IMM;
    jcc(f, CC_LT, T_I64, len, n, l);
    put(f, IR_ENDLOOP, 0, 0, 0, 0, 0);
    put(f, IR_LOOP, 0, 0, 0, 0, 0);
    here_(f, m);
    put(f, IR_LDX, T_I64, x, p, i, 0);
    put(f, IR_ADD, T_I64, s, s, x, 0);
    put(f, IR_ADDW, T_I64, i, i, 1, 0)->fl = F_IMM;
    jcc(f, CC_LT, T_I64, i, n, m);
    put(f, IR_ENDLOOP, 0, 0, 0, 0, 0);
    ret1(f, s);
  }
  b_init(&b[2], "main");
  {
    B *f = &b[2];
    u32 t = reg(f, T_PTR), nl = int_(f, T_I64, 10), n = reg(f, T_I64), i = int_(f, T_I64, 0), l = label(f),
        end = label(f), s = reg(f, T_I64);
    put(f, IR_DATA, 0, t, 0, MSG, 0);
    call(f, IR_RT, RT_out_str, (u32[]){t, int_(f, T_I64, NMSG)}, 2, NULL, 0);
    call(f, IR_RT, RT_arg_count, NULL, 0, &n, 1);
    put(f, IR_LOOP, 0, 0, 0, 0, 0);
    here_(f, l);
    jcc(f, CC_GE, T_I64, i, n, end);
    u32 ap = reg(f, T_PTR), an = reg(f, T_I64);
    call(f, IR_RT, RT_arg, &i, 1, (u32[]){ap, an}, 2);
    call(f, IR_RT, RT_out_str, (u32[]){ap, an}, 2, NULL, 0);
    call(f, IR_RT, RT_out_byte, &nl, 1, NULL, 0);
    put(f, IR_ADDW, T_I64, i, i, 1, 0)->fl = F_IMM;
    jmp(f, l);
    here_(f, end);
    put(f, IR_ENDLOOP, 0, 0, 0, 0, 0);
    u32 k = int_(f, T_I64, 100000);
    call(f, IR_CALL, 1, &k, 1, &s, 1);
    call(f, IR_RT, RT_out_int, &s, 1, NULL, 0);
    call(f, IR_RT, RT_out_byte, &nl, 1, NULL, 0);
    u32 c = reg(f, T_BOOL);
    put(f, IR_CMP, T_I64, c, n, 3, 0)->fl = F_IMM;
    put(f, IR_TRAPIF, 0, 0, c, 0, TRAP_NONE)->line = 1u << 22 | 31;
    ret(f, NULL, 0);
  }
  IrFunc *fs[3] = {&b[0].f, &b[1].f, &b[2].f};
  Nat nat;
  nat_make(&nat, fs, 3, 2, (const u8 *)data, sizeof data);
  snprintf(path, sizeof path, "%s/huz_exe_small", dir);
  CHECK(write_exe(&nat, path), "write %s", path);
  char *a1[] = {path, "one", "two", NULL}, *a2[] = {path, "one", "two", "three", NULL};
  int rc = run_exe(path, a1, out, sizeof out);
  CHECK(rc == 0 && !strcmp(out, "hello from a data segment\none\ntwo\n4999950000\n"), "exe: code %d, output %s", rc,
        out);
  rc = run_exe(path, a2, out, sizeof out);
  CHECK(rc == 101 && strstr(out, "4999950000\n") && strstr(out, "value is none at other.huz:31"),
        "exe trap: code %d, output %s", rc, out);
  check_signature(path);
  struct stat st;
  CHECK(!stat(path, &st) && (st.st_mode & 0111), "mode %o", st.st_mode);

  // Written again and again, also while it runs: a new file each time, never a killed process
  for (u32 k = 0; k < 20; k++) {
    CHECK(write_exe(&nat, path), "write again");
    rc = run_exe(path, a1, out, sizeof out);
    CHECK(rc == 0, "run %u: code %d", k, rc);
  }
  // The same input gives the same bytes
  char other[1024];
  snprintf(other, sizeof other, "%s/again/huz_exe_small", dir);
  char sub[1024];
  snprintf(sub, sizeof sub, "%s/again", dir);
  mkdir(sub, 0777);
  CHECK(write_exe(&nat, other), "write %s", other);
  char *cmp[] = {"/usr/bin/cmp", path, other, NULL};
  CHECK(run_exe(cmp[0], cmp, out, sizeof out) == 0, "two builds differ: %s", out);
  unlink(other);
  rmdir(sub);
  // Places it cannot write to
  char err[512] = "";
  snprintf(other, sizeof other, "%s/missing/x", dir);
  CHECK(!native_write_exe(&nat.im, other, err, sizeof err) && strstr(err, "No such file"), "error: %s", err);
  err[0] = 0;
  CHECK(!native_write_exe(&nat.im, dir, err, sizeof err) && err[0], "a folder as the target: %s", err);
  unlink(path);
  nat_free(&nat);

  // Sizes around the page size and a big one, with data behind the code
  static const u32 FILL[] = {0, 1, 4000, 14000, 15000, 15800, 16000, 16384, 30000, 32768, 100000, 5000000};
  for (u32 k = 0; k < sizeof FILL / 4; k++) {
    u8 *big = malloc(FILL[k] + sizeof data);
    for (u32 j = 0; j < FILL[k] + sizeof data; j++) big[j] = (u8)(j * 131 >> 3);
    memcpy(big, data, sizeof data);
    nat_make(&nat, fs, 3, 1 + k % 3, big, FILL[k] + sizeof data);
    snprintf(path, sizeof path, "%s/huz_exe_%u", dir, FILL[k]);
    CHECK(write_exe(&nat, path), "write %s", path);
    rc = run_exe(path, a1, out, sizeof out);
    CHECK(rc == 0 && !strcmp(out, "hello from a data segment\none\ntwo\n4999950000\n"),
          "exe with %u bytes of data: code %d, output %s", FILL[k], rc, out);
    check_signature(path);
    unlink(path);
    nat_free(&nat);
    free(big);
  }
  for (u32 k = 0; k < 3; k++) b_free(&b[k]);
}

HUZ_ABI i64 huz_os_now(void);

// A program that needs HUZ_RT_MORE starts as the other start program
static void larger_runtime(const char *dir) {
  B b;
  b_init(&b, "main");
  u32 t = reg(&b, T_I64);
  call(&b, IR_RT, RT_os_now, NULL, 0, &t, 1);
  call(&b, IR_RT, RT_out_int, &t, 1, NULL, 0);
  ret(&b, NULL, 0);
  Nat nat;
  nat_make(&nat, (IrFunc *[]){&b.f}, 1, 1, NULL, 0);
  char path[1024], out[256];
  snprintf(path, sizeof path, "%s/huz_exe_more", dir);
  g_more = true;
  CHECK(write_exe(&nat, path), "write %s", path);
  g_more = false;
  const i64 before = huz_os_now();
  const int rc = run_exe(path, (char *[]){path, NULL}, out, sizeof out);
  const i64 then = strtoll(out, NULL, 10), after = huz_os_now();
  CHECK(rc == 0 && before <= then && then <= after, "larger runtime: code %d, %s", rc, out);
  check_signature(path);
  unlink(path);
  nat_free(&nat);
  b_free(&b);
}

static void large_module(const char *dir) { // several MB of code, calls across all of it

  enum { N = 6000 };

  B *b = malloc((N + 1) * sizeof *b);
  IrFunc **fs = malloc((N + 1) * sizeof *fs);
  for (u32 i = 0; i < N; i++) {
    b_init(&b[i], "link");
    u32 x = param(&b[i], T_I64), s = x, r = reg(&b[i], T_I64);
    for (u32 k = 0; k < 60; k++) s = op2i(&b[i], k & 1 ? IR_XOR : IR_MULW, T_I64, s, (i32)(k * 1000 + i));
    if (i) {
      call(&b[i], IR_CALL, i > N / 2 && i % 2 ? i - N / 2 : i - 1, &s, 1, &r, 1);
      s = op2(&b[i], IR_XOR, T_I64, r, s);
    }
    ret1(&b[i], s);
    fs[i] = &b[i].f;
  }
  b_init(&b[N], "main");
  u32 one = int_(&b[N], T_I64, 1), r = reg(&b[N], T_I64);
  call(&b[N], IR_CALL, N - 1, &one, 1, &r, 1);
  call(&b[N], IR_RT, RT_out_int, &r, 1, NULL, 0);
  ret(&b[N], NULL, 0);
  fs[N] = &b[N].f;
  // depth N in the evaluator is too deep, so the JIT is compared with the executable
  Nat nat;
  nat_make(&nat, fs, N + 1, 3, NULL, 0);
  u32 bytes = nat.bufs[0].len + nat.bufs[1].len + nat.bufs[2].len;
  char path[1024], out[256], want[64];
  snprintf(path, sizeof path, "%s/huz_exe_large", dir);
  u64 t0 = (u64)huz_clock_ns();
  CHECK(write_exe(&nat, path), "write %s", path);
  u64 t1 = (u64)huz_clock_ns();
  char *av[] = {path, NULL};
  int rc = run_exe(path, av, out, sizeof out);
  // the same by hand
  u64 *val = malloc((N + 1) * 8);
  i64 (*volatile dummy)(i64) = NULL;
  (void)dummy;
  u32 *chain = malloc((N + 1) * 4), n = 0;
  for (u32 i = N - 1;; i = i > N / 2 && i % 2 ? i - N / 2 : i - 1) {
    chain[n++] = i;
    if (!i) break;
  }
  u64 x = 1;
  for (u32 k = 0; k < n; k++) {
    for (u32 j = 0; j < 60; j++) x = j & 1 ? x ^ (u64)(j * 1000 + chain[k]) : x * (u64)(j * 1000 + chain[k]);
    val[k] = x;
  }
  u64 res = val[n - 1];
  for (u32 k = n - 1; k-- > 0;) res ^= val[k];
  snprintf(want, sizeof want, "%lld", (i64)res);
  CHECK(rc == 0 && !strcmp(out, want), "large module: code %d, %s, want %s", rc, out, want);
  check_signature(path);
  printf("large module: %.2f MB of code written in %.2f ms\n", bytes / 1e6, (double)(t1 - t0) / 1e6);
  unlink(path);
  nat_free(&nat);
  for (u32 i = 0; i <= N; i++) b_free(&b[i]);
  free(b);
  free(fs);
  free(val);
  free(chain);
}

int main(int argc, char **argv) {
  const char *dir = argc > 1 ? argv[1] : ".";
  static const u32 N[][2] = {{12, 12}, {24, 24}, {40, 30}, {66, 66}, {100, 90}, {200, 200}};
  for (u32 k = 0; k < 6; k++)
    for (u32 d = 0; d < 4; d++) {
      pressure(N[k][0], N[k][1], false, d);
      pressure(N[k][0], N[k][1], true, d);
    }
  for (u32 np = 0; np <= 40; np += 1 + np / 6)
    for (u32 nr = 0; nr <= 30; nr += 1 + nr / 5) many_arguments(np, nr);
  static const u32 F[] = {100, 1000, 2040, 2060, 4090, 4100, 8200, 20000, 40000};
  for (u32 k = 0; k < sizeof F / 4; k++) big_frame(F[k]);
  static const u32 L[] = {100, 1200, 8200, 60000, 140000, 300000};
  for (u32 k = 0; k < sizeof L / 4; k++)
    for (u32 kind = 0; kind < 3; kind++)
      if (kind < 2 || L[k] < 200000) long_body(L[k], kind);
  static const u32 S[] = {1, 2, 3, 4, 5, 6, 40, 3000};
  for (u32 k = 0; k < sizeof S / 4; k++) big_switch(S[k]);
  changed_values();
  recursion();
  deep_trap();
  aligned();
  big_frames();
  executables(dir);
  larger_runtime(dir);
  large_module(dir);
  return report("whole");
}
