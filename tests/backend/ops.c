// ops.c - every opcode with every type it takes, on edge values and random operands, compared with the
// reference evaluator. Each function is compiled several times: with all registers, with very few and
// with none, so that every spill path runs, and with every branch mode.
#include "ir_test.h"
#include <sys/mman.h>

static const int INTS[9] = {T_I64, T_U64, T_I32, T_U32, T_I16, T_U16, T_I8, T_U8, T_PTR};
static u64 in_buf[64], nat_out[64];

// Run f on `n` rows of arguments
static void run_mem(B *f, const u64 *rows, u32 n, void *mem, size_t memsize) {
  static const struct {
    u32 regs[2];
    int mode;
  } CONF[] = {{{~0u, ~0u}, 0}, {FEW_REGS, 1}, {{0, 0}, 0}, {{~0u, ~0u}, 2}, {ONE_REG, 2}};

  B w;
  wrap(&w, &f->f, 0, in_buf, nat_out);
  IrFunc *fs[2] = {&f->f, &w.f};
  u32 np = f->f.nparams, nr = f->f.nrets;
  u8 *before = mem ? malloc(memsize) : NULL, *after = mem ? malloc(memsize) : NULL;
  if (mem) memcpy(before, mem, memsize);
  for (u32 k = 0; k < sizeof CONF / sizeof *CONF; k++) {
    native_test_regs[0] = CONF[k].regs[0];
    native_test_regs[1] = CONF[k].regs[1];
    native_test_mode = CONF[k].mode;
    Nat nat;
    nat_make(&nat, fs, 2, 1, NULL, 0);
    nat_load(&nat);
    for (u32 r = 0; r < n; r++) {
      const u64 *row = rows + r * np;
      u64 want[64] = {0};
      if (mem) memcpy(mem, before, memsize);
      Ev e = {.funcs = fs, .nfuncs = 2, .data = NO_DATA, .fuel = 1000000};
      bool ok = eval(&e, 0, row, want);
      if (mem) {
        memcpy(after, mem, memsize);
        memcpy(mem, before, memsize);
      }
      memcpy(in_buf, row, np * 8);
      memset(nat_out, 0, sizeof nat_out);
      bool got = nat_call(&nat, 1);
      bool good = ok == got;
      char text[128] = "";
      if (ok)
        for (u32 i = 0; i < nr; i++) good = good && same(f->f.rets[i], want[i], nat_out[i]);
      else {
        trap_text(text, sizeof text, e.trap, e.line);
        good = good && !strcmp(text, huz_test_message);
      }
      if (mem && ok) good = good && !memcmp(mem, after, memsize);
      CHECK(good, "%s conf %u (%llx, %llx, %llx): want %s %llx %llx, got %s %llx %llx", f->f.name, k,
            np > 0 ? row[0] : 0, np > 1 ? row[1] : 0, np > 2 ? row[2] : 0, ok ? "value" : text, want[0], want[1],
            got ? "value" : huz_test_message, nat_out[0], nat_out[1]);
      if (!good && failures == 1) ir_dump_func(&f->f, stdout);
    }
    nat_free(&nat);
  }
  if (mem) memcpy(mem, before, memsize);
  native_test_regs[0] = native_test_regs[1] = ~0u;
  native_test_mode = 0;
  free(before);
  free(after);
  b_free(&w);
  b_free(f);
}

static void run(B *f, const u64 *rows, u32 n) { run_mem(f, rows, n, NULL, 0); }

// ---------------------------------------------------------------- operand lists
static u32 int_edges(int ty, u64 *v) { // canonical
  static const u64 E[] = {0,
                          1,
                          2,
                          3,
                          7,
                          8,
                          10,
                          31,
                          32,
                          63,
                          64,
                          100,
                          127,
                          128,
                          255,
                          256,
                          32767,
                          32768,
                          65535,
                          65536,
                          0x7fffffff,
                          0x80000000,
                          0xffffffff,
                          0x100000000,
                          0x7fffffffffffffff,
                          0x8000000000000000,
                          0x5555555555555555,
                          0xccccccccccccccccull};
  u32 n = 0;
  for (u32 i = 0; i < sizeof E / 8; i++)
    for (int s = 0; s < 3; s++) {
      u64 x = canon_(ty, s == 0 ? E[i] : s == 1 ? 0 - E[i] : E[i] + 1);
      bool dup = false;
      for (u32 j = 0; j < n; j++) dup |= v[j] == x;
      if (!dup) v[n++] = x;
    }
  return n;
}

static u64 rand_int(int ty) { // small, big and close to a power of two in equal parts
  u64 x = rnd();
  switch (below(3)) {
  case 0: x = below(200) - 100ull; break;
  case 1: x >>= below(64); break;
  default:
    x = (1ull << below(64)) + below(5) - 2;
    if (chance(50)) x = 0 - x;
  }
  return canon_(ty, x);
}

static const double FLTS[] = {0.0,
                              -0.0,
                              0.5,
                              -0.5,
                              0.99,
                              -0.99,
                              1,
                              -1,
                              1.5,
                              -1.5,
                              2,
                              2.5,
                              3.14159,
                              1e-310,
                              127,
                              127.5,
                              128,
                              128.5,
                              -128,
                              -128.9,
                              -129,
                              255,
                              255.9,
                              256,
                              32767.5,
                              32768,
                              -32768.5,
                              -32769,
                              65535.9,
                              65536,
                              2147483647.0,
                              2147483647.5,
                              2147483648.0,
                              -2147483648.0,
                              -2147483648.5,
                              -2147483649.0,
                              4294967295.0,
                              4294967295.5,
                              4294967296.0,
                              9007199254740993.0,
                              9223372036854774784.0,
                              9223372036854775808.0,
                              -9223372036854775808.0,
                              -9223372036854777856.0,
                              18446744073709549568.0,
                              18446744073709551616.0,
                              1e300,
                              -1e300,
                              1e-300,
                              INFINITY,
                              -INFINITY,
                              NAN,
                              100.25,
                              -7.75};
#define NFLT (sizeof FLTS / sizeof *FLTS)

static char name_[64];

static const char *nm(const char *a, const char *b, const char *c) {
  snprintf(name_, sizeof name_, "%s.%s.%s", a, b, c);
  return name_;
}

static u64 pairs[80 * 80 * 3 + 3000];

static u32 make_pairs(int ta, int tb) { // the extremes with each other, edges with edges, then random
  u64 a[96], b[96];
  u32 na = int_edges(ta, a), nb = int_edges(tb, b), n = 0;
  u32 sa = na > 40 ? 2 : 1, sb = nb > 40 ? 2 : 1, off = below(2);
  i128 lo[2], hi[2];
  range_(ta, &lo[0], &hi[0]);
  range_(tb, &lo[1], &hi[1]);
  for (u32 i = 0; i < 10; i++) { // MIN / -1 is among them
    pairs[2 * n] = canon_(ta, (u64)(i & 1 ? hi[0] : lo[0]));
    pairs[2 * n + 1] = canon_(tb, (u64[]){~0ull, 0, 1, (u64)lo[1], (u64)hi[1]}[i / 2]);
    n++;
  }
  for (u32 i = off % sa; i < na; i += sa)
    for (u32 j = off % sb; j < nb; j += sb) {
      pairs[2 * n] = a[i];
      pairs[2 * n + 1] = b[j];
      n++;
    }
  for (u32 i = 0; i < 150; i++) {
    pairs[2 * n] = rand_int(ta);
    pairs[2 * n + 1] = rand_int(tb);
    n++;
  }
  return n;
}

// ---------------------------------------------------------------- arithmetic
static void arithmetic(void) {
  static const int OPS[] = {IR_ADD,  IR_SUB, IR_MUL, IR_DIV, IR_REM, IR_ADDW, IR_SUBW,
                            IR_MULW, IR_AND, IR_OR,  IR_XOR, IR_SHL, IR_SHR};
  for (u32 t = 0; t < 9; t++) {
    int ty = INTS[t];
    for (u32 o = 0; o < sizeof OPS / sizeof *OPS; o++) {
      int op = OPS[o];
      B b;
      u32 n = make_pairs(ty, ty);
      const char *on = ir_op_name(op), *tn = ir_ty_name(ty);
      b_init(&b, nm(on, tn, "ab")); // d = a op b
      u32 x = param(&b, ty), y = param(&b, ty);
      ret1(&b, op2(&b, op, ty, x, y));
      run(&b, pairs, n);
      b_init(&b, nm(on, tn, "aa")); // a = a op a, a = b op a, and a is used again
      x = param(&b, ty), y = param(&b, ty);
      u32 z = op2(&b, op, ty, x, y);
      put(&b, op, ty, x, y, x, 0);
      u32 r3[3] = {z, x, y};
      ret(&b, r3, 3);
      run(&b, pairs, n);
      u64 e[96], as[96 + 40];
      u32 ne = int_edges(ty, e), na = ne;
      memcpy(as, e, ne * 8);
      for (u32 i = 0; i < 40; i++) as[na++] = rand_int(ty);
      for (u32 i = 0; i < ne + 8; i++) { // constants, as an immediate and as a vreg
        u64 k = i < ne ? e[i] : rand_int(ty);
        if (k == canon_(ty, (u64)(i64)(i32)k)) {
          b_init(&b, nm(on, tn, "imm"));
          x = param(&b, ty);
          ret1(&b, op2i(&b, op, ty, x, (i32)k));
          run(&b, as, na);
        }
        b_init(&b, nm(on, tn, "const"));
        x = param(&b, ty);
        u32 kv = int_(&b, ty, k);
        z = op2(&b, op, ty, x, kv);
        u32 v = reg(&b, ty);
        put(&b, IR_MOV, ty, v, z, 0, 0); // written straight into v
        put(&b, IR_XOR, ty, v, v, x, 0);
        ret1(&b, v);
        run(&b, as, na);
      }
    }
    // Flagging forms, with the flag set or clear before
    for (int op = IR_ADDF; op <= IR_MULF; op++) {
      B b;
      u32 n = make_pairs(ty, ty);
      static u64 rows[80 * 80 * 3];
      for (u32 i = 0; i < n; i++) {
        rows[3 * i] = pairs[2 * i];
        rows[3 * i + 1] = pairs[2 * i + 1];
        rows[3 * i + 2] = chance(20);
      }
      b_init(&b, nm(ir_op_name(op), ir_ty_name(ty), "flag"));
      u32 x = param(&b, ty), y = param(&b, ty), fl = param(&b, T_BOOL), d = reg(&b, ty);
      put(&b, op, ty, d, x, y, fl);
      u32 r2[2] = {d, fl};
      ret(&b, r2, 2);
      run(&b, rows, n);
      static const i32 K[] = {0, 1, -1, 2, 3, 100, 4095, 4096, 5000, 1 << 20, INT32_MAX, INT32_MIN};
      for (u32 i = 0; i < sizeof K / 4; i++) {
        b_init(&b, nm(ir_op_name(op), ir_ty_name(ty), "flag imm"));
        x = param(&b, ty), y = param(&b, ty), fl = param(&b, T_BOOL), d = reg(&b, ty);
        put(&b, op, ty, d, x, (u32)K[i], fl)->fl = F_IMM;
        u32 q[3] = {d, fl, y};
        ret(&b, q, 3);
        run(&b, rows, n < 400 ? n : 400);
      }
    }
    // One operand
    static const int ONE[] = {IR_NEG, IR_NOT, IR_CLZ, IR_CTZ, IR_POPCNT, IR_MOV};
    for (u32 o = 0; o < sizeof ONE / sizeof *ONE; o++) {
      u64 as[200];
      u32 na = int_edges(ty, as);
      while (na < 200) as[na++] = rand_int(ty);
      B b;
      b_init(&b, nm(ir_op_name(ONE[o]), ir_ty_name(ty), "a"));
      u32 x = param(&b, ty), d = reg(&b, ONE[o] >= IR_CLZ && ONE[o] <= IR_POPCNT ? T_I64 : ty);
      put(&b, ONE[o], ty, d, x, 0, 0);
      ret1(&b, d);
      run(&b, as, na);
    }
  }
  B b;
  u32 n = make_pairs(T_U64, T_U64);
  b_init(&b, "mulhi");
  u32 x = param(&b, T_U64), y = param(&b, T_U64);
  ret1(&b, op2(&b, IR_MULHI, T_U64, x, y));
  run(&b, pairs, n);
  static const u64 BOOLS[8] = {0, 0, 0, 1, 1, 0, 1, 1};
  for (int op = IR_AND; op <= IR_XOR; op++) {
    b_init(&b, "bool logic");
    x = param(&b, T_BOOL), y = param(&b, T_BOOL);
    u32 d = op2(&b, op, T_BOOL, x, y), e = reg(&b, T_BOOL);
    put(&b, IR_NOT, T_BOOL, e, d, 0, 0);
    u32 r[3] = {d, e, op2i(&b, op, T_BOOL, x, 1)};
    ret(&b, r, 3);
    run(&b, BOOLS, 4);
  }
}

// Checked operations whose check is proven unnecessary: only operands for which that is true
static void safe_forms(void) {
  static const int OPS[] = {IR_ADD, IR_SUB, IR_MUL, IR_DIV, IR_REM, IR_SHL, IR_SHR};
  for (u32 t = 0; t < 8; t++)
    for (u32 o = 0; o < 7; o++) {
      int ty = INTS[t], op = OPS[o];
      for (int form = 0; form < 3; form++) {
        i32 k = form == 2 ? (i32[]){3, 5, 8, 10, 1, 6, 7}[below(7)] : 0;
        static u64 rows[4000];
        u32 all = make_pairs(ty, ty), n = 0;
        for (u32 i = 0; i < all && n < 1900; i++) {
          u64 a = pairs[2 * i], b = form == 2 ? (u64)k : pairs[2 * i + 1];
          bool over = false;
          if (op == IR_ADD || op == IR_SUB || op == IR_MUL)
            arith_(op == IR_ADD ? '+' : op == IR_SUB ? '-' : '*', ty, a, b, &over);
          else if (op == IR_SHL || op == IR_SHR)
            over = b >= (u64)ty_size(ty) * 8;
          else {
            i128 lo, hi;
            range_(ty, &lo, &hi);
            over = b == 0 || (ty_is_signed(ty) && value_(ty, a) == lo && value_(ty, b) == -1);
          }
          if (over) continue;
          rows[2 * n] = a;
          rows[2 * n + 1] = b;
          n++;
        }
        B b;
        b_init(&b, nm(ir_op_name(op), ir_ty_name(ty), form == 2 ? "safe imm" : "safe"));
        u32 x = param(&b, ty), y = param(&b, ty), d = reg(&b, ty);
        if (form == 2)
          put(&b, op, ty, d, x, (u32)k, 0)->fl = F_SAFE | F_IMM;
        else
          put(&b, op, ty, d, x, y, 0)->fl = F_SAFE;
        ret1(&b, d);
        run(&b, rows, n);
      }
    }
}

// Division by constants is a multiplication by a rounded reciprocal: only operands right next to a
// multiple of the divisor, and large ones, show a wrong last bit. 16 divisors in one function.
static void dividing(void) {
  enum { K = 16 };

  static u64 rows[K * 10 + 40], out_[2 * K];
  for (u32 t = 0; t < 8; t++) {
    int ty = INTS[t];
    i128 lo, hi;
    range_(ty, &lo, &hi);
    for (u32 round = 0; round < 260; round++) {
      u64 ks[K];
      for (u32 i = 0; i < K; i++) {
        u64 k = round < 80 ? round * K + i + 1 : chance(30) ? (1ull << below(64)) + below(9) - 4 : rnd() >> below(63);
        if (chance(20)) k = 0 - k;
        k = canon_(ty, k);
        ks[i] = k ? k : 3;
      }
      B b;
      b_init(&b, nm("divide", ir_ty_name(ty), "const"));
      u32 x = param(&b, ty), p = ptr(&b, out_);
      for (u32 i = 0; i < K; i++) {
        u32 k = int_(&b, ty, ks[i]);
        bool wide = value_(ty, ks[i]) == -1;
        put(&b, IR_ST, ty, 0, p, wide ? x : op2(&b, IR_DIV, ty, x, k), i * 16);
        put(&b, IR_ST, ty, 0, p, wide ? x : op2(&b, IR_REM, ty, x, k), i * 16 + 8);
      }
      ret(&b, NULL, 0);
      u32 n = int_edges(ty, rows);
      if (n > 40) n = 40;
      for (u32 i = 0; i < K; i++) {
        i128 k = value_(ty, ks[i]), top = hi / k, bottom = lo / k;
        i128 q[3] = {top, bottom, k ? value_(ty, rand_int(ty)) / k : 0};
        for (u32 j = 0; j < 3; j++)
          for (int e = -1; e <= 1; e++) {
            i128 v = q[j] * k + e;
            if (v >= lo && v <= hi) rows[n++] = (u64)v;
          }
      }
      memset(out_, 0, sizeof out_);
      run_mem(&b, rows, n, out_, sizeof out_);
    }
  }
}

// ---------------------------------------------------------------- comparing, selecting, jumping
static void comparing(void) {
  static u64 rows[16000];
  for (u32 t = 0; t < 11; t++) {
    int ty = t < 9 ? INTS[t] : t == 9 ? T_F64 : T_F32;
    bool fl = ty_is_float(ty);
    u32 n = 0;
    if (fl) {
      for (u32 i = 0; i < NFLT; i++)
        for (u32 j = i % 3; j < NFLT; j += 3) {
          rows[2 * n] = of_f(ty, FLTS[i]);
          rows[2 * n + 1] = of_f(ty, FLTS[chance(20) ? i : j]);
          n++;
        }
    } else {
      n = make_pairs(ty, ty);
      if (n > 700) n = 700;
      memcpy(rows, pairs, n * 16);
      for (u32 i = 0; i < n; i += 9) rows[2 * i + 1] = rows[2 * i];
    }
    for (int cc = 0; cc < 6; cc++)
      for (int form = 0; form < (fl ? 3 : 12); form++) {
        // 0: vreg b, 1: vreg b and F_NOT, 2 and up: constants
        static const i32 K[] = {0, 1, -1, 5, 4095, 4096, 100000, -5, -4096, -5000};
        B b;
        b_init(&b, nm("compare", ir_ty_name(ty), form < 2 ? "ab" : "const"));
        u32 x = param(&b, ty), y = param(&b, ty);
        bool imm = form >= 2 && !fl;
        u32 rhs = imm ? (u32)K[form - 2] : form == 2 ? flt(&b, ty, 0.0) : y;
        u32 r[8], nr = 0;
#define CMP_TO(d)                                \
  do {                                           \
    Ins *i_ = put(&b, IR_CMP, ty, d, x, rhs, 0); \
    i_->x = (u8)cc;                              \
    i_->fl = imm ? F_IMM : 0;                    \
  } while (0)
        CMP_TO(r[nr++] = reg(&b, T_BOOL));
        // compare and select, ints and floats
        u32 c1 = reg(&b, T_BOOL), s1 = reg(&b, T_I64), p1 = int_(&b, T_I64, 1234567), p2 = int_(&b, T_I64, 0);
        CMP_TO(c1);
        put(&b, IR_SEL, T_I64, s1, c1, p1, p2);
        r[nr++] = s1;
        u32 g1 = flt(&b, T_F64, 1.5), g2 = flt(&b, T_F64, 123.456), c2 = reg(&b, T_BOOL), s2 = reg(&b, T_F64);
        CMP_TO(c2);
        put(&b, IR_SEL, T_F64, s2, c2, g1, g2);
        r[nr++] = s2;
        put(&b, IR_SEL, T_F64, r[nr] = reg(&b, T_F64), r[0], g2, g1); // not fused: r[0] is used often
        nr++;
        // compare, then combine with another bool
        u32 c3 = reg(&b, T_BOOL), a1 = reg(&b, T_BOOL), c4 = reg(&b, T_BOOL), o1 = reg(&b, T_BOOL);
        CMP_TO(c3);
        put(&b, IR_AND, T_BOOL, a1, c3, r[0], 0);
        r[nr++] = a1;
        CMP_TO(c4);
        put(&b, IR_OR, T_BOOL, o1, a1, c4, 0);
        r[nr++] = o1;
        // the four ways to jump
        u32 acc = int_(&b, T_I64, 1);
        for (int way = 0; way < 5; way++) {
          u32 l = label(&b), m = label(&b);
          if (way == 0) {
            Ins *i = jcc(&b, cc, ty, x, rhs, l);
            i->fl = (u8)((imm ? F_IMM : 0) | (form == 1 ? F_NOT : 0));
          } else if (way == 1)
            put(&b, IR_JNZ, T_BOOL, 0, r[0], 0, l);
          else if (way == 2)
            put(&b, IR_JZ, T_BOOL, 0, r[0], 0, l);
          else {
            u32 c5 = reg(&b, T_BOOL);
            CMP_TO(c5);
            put(&b, way == 3 ? IR_JNZ : IR_JZ, T_BOOL, 0, c5, 0, l);
          }
          if (way & 1) {
            jmp(&b, m);
            here_(&b, l);
          } // the jump hops over a jump
          put(&b, IR_ADDW, T_I64, acc, acc, 1u << way, 0)->fl = F_IMM;
          if (!(way & 1))
            here_(&b, l);
          else
            here_(&b, m);
          put(&b, IR_MULW, T_I64, acc, acc, 3, 0)->fl = F_IMM;
        }
        r[nr++] = acc;
        ret(&b, r, nr);
        run(&b, rows, n);
        // Alone in a function, where no other compare gives the result: the select becomes one with it
        for (int way = 0; way < 6; way++) {
          int to = way < 2 ? ty : way < 4 ? T_F64 : way < 5 ? T_F32 : T_I64;
          bool own = way < 2, flt_ = ty_is_float(to);
          b_init(&b, nm("select", ir_ty_name(ty), ir_ty_name(to)));
          x = param(&b, ty), y = param(&b, ty), rhs = imm ? (u32)K[form - 2] : form == 2 ? flt(&b, ty, 0.0) : y;
          u32 one = own ? x : flt_ ? flt(&b, to, 1.5) : int_(&b, to, 15), d = way & 1 ? reg(&b, to) : 0;
          u32 two = own ? y : flt_ ? flt(&b, to, way == 2 ? 0.0 : -7.25) : int_(&b, to, 725), c = reg(&b, T_BOOL);
          if (!d) put(&b, IR_MOV, to, d = reg(&b, to), one, 0, 0); // the result has the register of an operand
          CMP_TO(c);
          put(&b, IR_SEL, to, d, c, way & 1 ? two : d, way & 1 ? one : two);
          ret(&b, (u32[]){d, x, y}, 3);
          run(&b, rows, n);
        }
      }
  }
  // Bit tests
  for (u32 t = 0; t < 8; t++)
    for (int form = 0; form < 20; form++) {
      int ty = INTS[t];
      u64 k = form < 8 ? canon_(ty, 1ull << below((u32)ty_size(ty) * 8)) : form < 14 ? rand_int(ty) : 0;
      u32 n = make_pairs(ty, ty);
      if (n > 500) n = 500;
      B b;
      b_init(&b, nm("bits", ir_ty_name(ty), form < 14 ? "const" : "ab"));
      u32 x = param(&b, ty), y = param(&b, ty), l = label(&b), acc = int_(&b, T_I64, 5);
      u32 v = op2(&b, IR_AND, ty, x, form < 14 ? int_(&b, ty, k) : y);
      if (form % 4 == 0)
        put(&b, IR_JNZ, ty, 0, v, 0, l);
      else if (form % 4 == 1)
        put(&b, IR_JZ, ty, 0, v, 0, l);
      else
        jcci(&b, form % 4 == 2 ? CC_EQ : CC_NE, ty, v, 0, l);
      put(&b, IR_ICONST, T_I64, acc, 0, 77, 0);
      here_(&b, l);
      ret1(&b, acc);
      run(&b, pairs, n);
    }
}

// ---------------------------------------------------------------- pairs of instructions that become one
static void combining(void) {
  static const int USERS[] = {IR_ADD, IR_SUB, IR_ADDW, IR_SUBW, IR_AND, IR_OR, IR_XOR};
  for (u32 t = 0; t < 3; t++)
    for (u32 u = 0; u < 7; u++)
      for (int first = 0; first < 5; first++)
        for (int swap = 0; swap < 2; swap++) {
          int ty = (int[]){T_I64, T_U64, T_I32}[t];
          u32 n = make_pairs(ty, ty);
          if (n > 600) n = 600;
          static u64 rows[2000];
          for (u32 i = 0; i < n; i++) {
            rows[3 * i] = pairs[2 * i];
            rows[3 * i + 1] = pairs[2 * i + 1];
            rows[3 * i + 2] = rand_int(ty);
          }
          B b;
          b_init(&b, nm(ir_op_name(USERS[u]), ir_ty_name(ty), "combined"));
          u32 x = param(&b, ty), y = param(&b, ty), z = param(&b, ty), v;
          if (first == 0)
            v = op2i(&b, IR_SHL, ty, x, (i32)below(32));
          else if (first == 1)
            v = op2i(&b, IR_SHR, ty, x, (i32)below(32));
          else if (first == 2)
            v = op2i(&b, IR_MULW, ty, x, 1 << below(12));
          else if (first == 3)
            v = op2i(&b, IR_MULW, ty, x, 1000003);
          else
            v = op2(&b, IR_MULW, ty, x, y);
          u32 d = swap ? op2(&b, USERS[u], ty, z, v) : op2(&b, USERS[u], ty, v, z);
          u32 r[3] = {d, x, z};
          ret(&b, r, 3);
          run(&b, rows, n);
          // the same with a constant on the other side
          b_init(&b, nm(ir_op_name(USERS[u]), ir_ty_name(ty), "combined const"));
          x = param(&b, ty), y = param(&b, ty), z = int_(&b, ty, (u64[]){1, 7, 255, 4096, 1000003}[below(5)]);
          v = first == 4 ? op2(&b, IR_MULW, ty, x, y) : op2i(&b, first & 1 ? IR_SHR : IR_SHL, ty, x, (i32)below(32));
          d = swap ? op2(&b, USERS[u], ty, z, v) : op2(&b, USERS[u], ty, v, z);
          ret1(&b, d);
          run(&b, pairs, n);
        }
  // relaxed a * b +- c, on numbers small enough to be exact either way
  for (int ty = T_F64; ty <= T_F32; ty++)
    for (int form = 0; form < 16; form++) {
      B b;
      b_init(&b, "relaxed");
      u32 x = param(&b, ty), y = param(&b, ty), z = param(&b, ty), m = reg(&b, ty);
      u32 d = form < 4 ? reg(&b, ty) : form < 8 ? x : form < 12 ? y : z; // or onto an operand
      put(&b, IR_FMUL, ty, m, x, y, 0)->fl = F_RELAX;
      put(&b, form % 4 < 2 ? IR_FADD : IR_FSUB, ty, d, form & 1 ? z : m, form & 1 ? m : z, 0)->fl = F_RELAX;
      ret1(&b, d);
      u64 rows[300];
      for (u32 i = 0; i < 300; i++) rows[i] = of_f(ty, (double)below(200) - 100);
      run(&b, rows, 100);
    }
}

// ---------------------------------------------------------------- floats and conversions
static void floats(void) {
  static u64 rows[NFLT * NFLT * 3];
  for (int ty = T_F64; ty <= T_F32; ty++) {
    for (int op3 = IR_FADD * 3; op3 < IR_FTRUNC * 3 + 3; op3++) {
      int op = op3 / 3, onto = op3 % 3; // which operand is the result of the second one, too
      B b;
      b_init(&b, nm(ir_op_name(op), ir_ty_name(ty), ""));
      u32 x = param(&b, ty), y = param(&b, ty), z = param(&b, ty), d = reg(&b, ty), n = 0;
      put(&b, op, ty, d, x, y, z);
      put(&b, op, ty, y, onto ? d : y, onto == 0 ? d : onto == 1 ? y : x, onto == 2 ? y : x);
      u32 r[3] = {d, y, x};
      ret(&b, r, 3);
      for (u32 i = 0; i < NFLT; i++)
        for (u32 j = i % 2; j < NFLT; j += 2) {
          rows[3 * n] = of_f(ty, FLTS[i]);
          rows[3 * n + 1] = of_f(ty, FLTS[j]);
          rows[3 * n + 2] = of_f(ty, FLTS[below(NFLT)]);
          n++;
        }
      run(&b, rows, n);
    }
    for (u32 i = 0; i < 600; i++) { // constants: encodable ones, zero, and the literal pool
      B b;
      b_init(&b, "fconst");
      u32 x = param(&b, ty), r[6];
      for (u32 k = 0; k < 6; k++) {
        double v = i < NFLT     ? FLTS[(i + k) % NFLT]
                   : chance(50) ? (double)(i32)(below(64) + 1) / (1 << below(6)) * (chance(50) ? 1 : -1)
                                : (double)(i64)rnd() * 1e-9;
        r[k] = op2(&b, IR_FADD, ty, x, flt(&b, ty, v));
      }
      ret(&b, r, 6);
      u64 row[2] = {0, of_f(ty, 0.1)};
      run(&b, row, 2);
    }
  }
}

static void casts(void) {
  static u64 rows[600];
  for (int from = 0; from < T_COUNT; from++)
    for (int to = 0; to < T_COUNT; to++)
      for (int wrapping = 0; wrapping < 2; wrapping++) {
        if (from == T_PTR || to == T_PTR || (to == T_BOOL && from != T_BOOL)) continue;
        u32 n = 0;
        if (ty_is_float(from)) {
          for (u32 i = 0; i < NFLT; i++) rows[n++] = of_f(from, FLTS[i]);
          for (u32 i = 0; i < 300; i++) rows[n++] = of_f(from, (double)(i64)rnd() / (double)(1ull << below(63)));
        } else {
          n = int_edges(from, rows);
          for (u32 i = 0; i < 48; i++) { // half way between two floats, and right beside that
            u32 top = 62 + i % 2, half = top - (i & 2 ? 24 : 53);
            rows[n++] = canon_(from, (1ull << top | (i & 4 ? 2ull : 0) << half | 1ull << half) + i / 8 % 3 - 1);
          }
          while (n < 300) rows[n++] = rand_int(from);
        }
        B b;
        b_init(&b, nm(ir_ty_name(from), wrapping ? "wraps to" : "to", ir_ty_name(to)));
        u32 x = param(&b, from), d = reg(&b, to);
        Ins *i = put(&b, IR_CAST, to, d, x, 0, 0);
        i->x = (u8)from;
        i->fl = wrapping ? F_WRAP : 0;
        u32 r[2] = {d, x};
        ret(&b, r, 2);
        run(&b, rows, n);
        // proven to fit
        u32 m = 0;
        for (u32 k = 0; k < n; k++) {
          u64 q;
          if (cast_(from, to, false, rows[k], &q)) rows[m++] = rows[k];
        }
        b_init(&b, nm(ir_ty_name(from), "safely to", ir_ty_name(to)));
        x = param(&b, from), d = reg(&b, to);
        i = put(&b, IR_CAST, to, d, x, 0, 0);
        i->x = (u8)from;
        i->fl = F_SAFE;
        ret1(&b, d);
        run(&b, rows, m);
      }
  B b;
  b_init(&b, "bits");
  u32 x = param(&b, T_F64), y = param(&b, T_I64), d = reg(&b, T_I64), e = reg(&b, T_F64), p = reg(&b, T_PTR),
      q = reg(&b, T_U64);
  put(&b, IR_BITS, T_I64, d, x, 0, 0)->x = T_F64;
  put(&b, IR_BITS, T_F64, e, y, 0, 0)->x = T_I64;
  put(&b, IR_BITS, T_PTR, p, y, 0, 0)->x = T_I64;
  put(&b, IR_BITS, T_U64, q, p, 0, 0)->x = T_PTR;
  u32 r[3] = {d, e, q};
  ret(&b, r, 3);
  for (u32 i = 0; i < 200; i++) rows[i] = i & 1 ? rnd() : of_d(FLTS[i % NFLT]);
  run(&b, rows, 100);
}

// ---------------------------------------------------------------- memory
static void memory(void) {
  size_t half = 80u << 20;
  u8 *big = mmap(NULL, half * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  static const i32 OFF[] = {0,
                            1,
                            2,
                            4,
                            8,
                            16,
                            -1,
                            -8,
                            -255,
                            -256,
                            -257,
                            255,
                            256,
                            257,
                            4094,
                            4095,
                            4096,
                            8190,
                            16380,
                            16384,
                            32760,
                            32761,
                            32768,
                            65536,
                            100001,
                            -100001,
                            1 << 24,
                            (1 << 24) + 4096,
                            (1 << 24) + 1,
                            -(1 << 24),
                            -(1 << 24) - 24,
                            1 << 26,
                            -(1 << 26) - 3};
  for (int ty = 0; ty < T_COUNT; ty++) {
    int size = ty_size(ty);
    for (u32 o = 0; o < sizeof OFF / 4; o++) {
      u8 *mid = big + half, *at = mid + OFF[o];
      u64 val = ty_is_float(ty) ? of_f(ty, 3.25) : rand_int(ty), other = rnd();
      memcpy(at, &other, (size_t)size);
      if (ty == T_BOOL) *at &= 1;
      B b;
      b_init(&b, nm("ld st", ir_ty_name(ty), "")); // swap a value with memory
      u32 p = param(&b, T_PTR), v = param(&b, ty), d = reg(&b, ty), e = reg(&b, ty);
      put(&b, IR_LD, ty, d, p, 0, (u32)OFF[o]);
      put(&b, IR_ST, ty, 0, p, v, (u32)OFF[o]);
      put(&b, IR_LD, ty, e, p, 0, (u32)OFF[o]);
      put(&b, IR_PREFETCH, 0, 0, p, 0, (u32)OFF[o]);
      put(&b, IR_PREFETCH, 0, 0, v, 0, (u32)OFF[o])->a = p;
      u32 r[2] = {d, e};
      ret(&b, r, 2);
      u64 row[2] = {(u64)(uintptr_t)mid, val};
      run_mem(&b, row, 1, at - 8, 24);
      // the same place through an index, in a register, as an immediate and as a constant
      if (OFF[o] % size) continue;
      i32 idx = OFF[o] / size;
      for (int form = 0; form < 4; form++) {
        b_init(&b, nm("ldx stx", ir_ty_name(ty), form == 0 ? "reg" : form == 1 ? "imm" : "const"));
        p = param(&b, T_PTR), v = param(&b, ty);
        u32 i = param(&b, T_I64), kind = form == 1 ? F_IMM : 0,
            x = form == 0   ? i
                : form == 1 ? (u32)idx
                            : int_(&b, form == 2 ? T_I64 : T_I32, (u64)(i64)idx);
        d = reg(&b, ty), e = reg(&b, ty);
        put(&b, IR_LDX, ty, d, p, x, 0)->fl = (u8)kind;
        if (form == 3 && !ty_is_float(ty)) v = int_(&b, ty, 0);
        put(&b, IR_STX, ty, 0, p, x, v)->fl = (u8)kind;
        put(&b, IR_LDX, ty, e, p, x, 0)->fl = (u8)kind;
        u32 r3[3] = {d, e, i};
        ret(&b, r3, 3);
        u64 row3[3] = {(u64)(uintptr_t)mid, val, (u64)(i64)idx};
        run_mem(&b, row3, 1, at - 8, 24);
      }
    }
  }
  for (u32 o = 0; o < sizeof OFF / 4; o++) { // stored zero
    B b;
    b_init(&b, "st zero");
    u32 p = param(&b, T_PTR);
    for (int ty = 0; ty < T_COUNT; ty++)
      put(&b, IR_ST, ty, 0, p, ty_is_float(ty) ? flt(&b, ty, 0) : int_(&b, ty, 0), (u32)(OFF[o] + ty * 8));
    ret1(&b, p);
    u8 *mid = big + half;
    memset(mid + OFF[o], 0x77, 112);
    u64 row = (u64)(uintptr_t)mid;
    run_mem(&b, &row, 1, mid + OFF[o], 112);
  }
  static const i32 SIZES[] = {1,  2,  3,  4,  5,  6,  7,   8,    9,    10,    12,     16, 18, 20,       24,
                              40, 48, 56, 64, 72, 80, 100, 4096, 5000, 65536, 100000, -8, 0,  INT32_MAX};
  for (u32 s = 0; s < sizeof SIZES / 4; s++)
    for (int form = 0; form < 3; form++) {
      B b;
      b_init(&b, "lea");
      u32 p = param(&b, T_PTR), i = param(&b, T_I64), d = reg(&b, T_PTR), e = reg(&b, T_PTR);
      i32 k = (i32[]){0, 1, -1, 1000, 123456, -99999}[below(6)];
      if (form == 0)
        put(&b, IR_LEA, 0, d, p, i, (u32)SIZES[s]);
      else if (form == 1)
        put(&b, IR_LEA, 0, d, p, (u32)k, (u32)SIZES[s])->fl = F_IMM;
      else
        put(&b, IR_LEA, 0, d, p, int_(&b, T_I64, (u64)(i64)k), (u32)SIZES[s]);
      put(&b, IR_LEA, 0, e, d, i, (u32)SIZES[s]);
      u32 r[3] = {d, e, p};
      ret(&b, r, 3);
      u64 rows[40];
      for (u32 n = 0; n < 20; n++) {
        rows[2 * n] = rnd() >> 16;
        rows[2 * n + 1] = rand_int(T_I32);
      }
      run(&b, rows, 20);
    }
  munmap(big, half * 2);
}

// A load whose value only the next instruction reads may become an operand of it, and that one may be part of a jump
static void loading(void) {
  static const int TYPES[] = {T_I64, T_U64, T_I32, T_U32, T_I16, T_U8, T_F64, T_F32};
  static const int USERS[] = {IR_ADD,  IR_SUB,  IR_MUL,  IR_ADDW, IR_SUBW, IR_MULW, IR_AND, IR_OR,    IR_XOR,
                              IR_DIV,  IR_REM,  IR_SHL,  IR_CMP,  IR_JCC,  IR_CMP,  IR_JCC, IR_BOUND, // 17 for integers
                              IR_FADD, IR_FSUB, IR_FMUL, IR_FDIV, IR_CMP,  IR_JCC};

  enum { ROWS = 60, IMM = 14 }; // users from IMM to IR_BOUND have a constant beside the load

  static u64 mem[ROWS + 8], rows[ROWS * 4];
  for (u32 t = 0; t < sizeof TYPES / 4; t++)
    for (u32 u = 0; u < sizeof USERS / 4; u++)
      for (int form = 0; form < 2 * 3 * 5; form++) { // on which side, where the value is, what comes after
        int ty = TYPES[t], op = USERS[u], where = form / 2 % 3, after = form / 6;
        bool fl = ty_is_float(ty), swap = form & 1, imm = u >= IMM && u < 17 && !swap;
        if (fl != (u >= 17) || (op == IR_BOUND && ty != T_I64)) continue;
        B b;
        b_init(&b, nm("load", ir_op_name(op), ir_ty_name(ty)));
        u32 p = param(&b, T_PTR), i = param(&b, T_I64), x = param(&b, ty), y = param(&b, ty), v = reg(&b, ty);
        u32 acc = int_(&b, T_I64, 5), l = label(&b), m = label(&b), dt = op == IR_CMP ? T_BOOL : ty, d = reg(&b, dt);
        u32 r[2] = {acc, y};
        if (where == 0)
          put(&b, IR_LD, ty, v, p, 0, (u32)ty_size(ty));
        else
          put(&b, IR_LDX, ty, v, p, where == 1 ? i : 3, 0)->fl = where == 1 ? 0 : F_IMM;
        bool jumps = op == IR_JCC, value = !jumps && op != IR_BOUND;
        Ins *in = put(&b, op, ty, value ? d : 0, swap ? x : v, swap ? v : imm ? 100 : x, jumps ? l : 0);
        in->fl = imm ? F_IMM : op == IR_FMUL ? F_RELAX : 0;
        if (op == IR_CMP || jumps) in->x = (u8)(form % 6);
        if (value && after == 0) {
          r[1] = d;
        } else if (value && after == 4) { // a second operation, which FMUL may be part of
          if (dt == T_BOOL)
            put(&b, IR_SEL, ty, r[1] = reg(&b, ty), d, x, y);
          else
            put(&b, fl ? IR_FADD : IR_ADDW, ty, r[1] = reg(&b, ty), d, y, 0)->fl = fl ? F_RELAX : 0;
        } else if (value && (!fl || dt == T_BOOL)) {
          if (after == 3 && dt != T_BOOL)
            jcci(&b, form & 2 ? CC_EQ : CC_NE, ty, d, 0, l);
          else
            put(&b, after == 1 ? IR_JNZ : IR_JZ, dt, 0, d, 0, l);
          jumps = true;
        }
        if (jumps) {
          if (after == 2) { // the jump hops over another one
            jmp(&b, m);
            here_(&b, l);
          }
          put(&b, IR_ICONST, T_I64, acc, 0, 77, 0);
          here_(&b, after == 2 ? m : l);
          if (after == 2) put(&b, IR_ADDW, T_I64, acc, acc, 1, 0)->fl = F_IMM;
        }
        ret(&b, r, 2);
        for (u32 k = 0; k < ROWS; k++) { // small floats, so that a fused a * b + c is exact
          u64 at = where == 0 ? 1 : where == 1 ? below(8) : 3, a[3];
          for (u32 j = 0; j < 3; j++) a[j] = fl ? of_f(ty, (double)below(200) - 100) : rand_int(ty);
          if (chance(20)) a[1] = a[0];
          if (chance(10)) a[chance(50)] = 0;
          u8 *place = (u8 *)mem + k * 8 % (sizeof mem - 64);
          memcpy(place + at * (u64)ty_size(ty), a, (size_t)ty_size(ty));
          memcpy(rows + k * 4, (u64[]){(u64)(uintptr_t)place, at, a[1], a[2]}, 32);
        }
        run_mem(&b, rows, ROWS, mem, sizeof mem);
      }
}

static void traps(void) {
  for (int form = 0; form < 3; form++) {
    u32 n = make_pairs(T_I64, T_I64);
    B b;
    b_init(&b, "bound");
    u32 x = param(&b, T_I64), y = param(&b, T_I64);
    if (form == 0)
      put(&b, IR_BOUND, T_I64, 0, x, y, 0);
    else if (form == 1)
      put(&b, IR_BOUND, T_I64, 0, x, 100, 0)->fl = F_IMM;
    else
      put(&b, IR_BOUND, T_I64, 0, x, int_(&b, T_I64, 5000), 0);
    ret1(&b, x);
    run(&b, pairs, n);
  }
  for (int kind = TRAP_OVERFLOW; kind < TRAP_COUNT; kind++)
    for (u32 l = 0; l < 6; l++) {
      static const u32 LINES[] = {1, 65535, 65536, 0x3fffff, 1u << 22 | 77, 0};
      B b;
      b_init(&b, "trapif");
      u32 x = param(&b, T_BOOL), y = param(&b, T_I64);
      b.line = LINES[l];
      put(&b, IR_TRAPIF, 0, 0, x, 0, (u32)kind);
      u32 c = reg(&b, T_BOOL);
      put(&b, IR_CMP, T_I64, c, y, 10, 0)->fl = F_IMM;
      put(&b, IR_TRAPIF, 0, 0, c, 0, (u32)kind)->line = LINES[l];
      u32 go = label(&b);
      jcci(&b, CC_NE, T_I64, y, 11, go);
      put(&b, IR_TRAP, 0, 0, 0, 0, (u32)kind)->line = LINES[l];
      here_(&b, go);
      ret1(&b, y);
      u64 rows[8] = {0, 9, 1, 9, 0, 10, 0, 11};
      run(&b, rows, 4);
    }
}

int main(void) {
  rng_state = 42;
  arithmetic();
  safe_forms();
  dividing();
  comparing();
  combining();
  floats();
  casts();
  memory();
  loading();
  traps();
  return report("ops");
}
