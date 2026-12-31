// fuzz.c - random functions with loops, calls, traps, lists and switches, compared with the reference
// evaluator: results, memory, and for traps the kind and the line.
//   fuzz [first seed] [number of seeds]
#include "ir_test.h"

extern u32 native_test_inline; // size limit for inlining
static IrFunc **funcs_;

static const IrFunc *callee(uint32_t buf, uint32_t fn) {
  (void)buf;
  return chance(80) ? funcs_[fn] : NULL;
}

#define NVAR 90
#define MEM 3072 // the first half is alias class 1, the second class 2
static u8 mem[MEM + 64], start_mem[MEM + 64], ref_mem[MEM + 64];

typedef struct {
  B *b;
  u32 var[16 * 8], nvar;               // variables: assigned before any use, so reading them is always fine
  u32 tmp[T_COUNT][64], ntmp[T_COUNT]; // values of the current straight piece of code
  u32 vars[T_COUNT][64], nvars[T_COUNT];
  u32 counters[8], ncounter; // loop counters that only the loop may change
  u32 memp, sum;
  u32 depth, budget, index;
  IrFunc **done;   // functions this one may call
  Ins hot[8];      // expressions that come back again and again
  u32 nhot, focus; // how many of them, and how often in percent
  int rty[40];     // result types
  u32 nret;
} G;

static const int TY[] = {T_I64, T_I64, T_I64, T_U64,  T_I32, T_U32, T_I16,
                         T_U16, T_I8,  T_U8,  T_BOOL, T_F64, T_F64, T_F32};

static int any_ty(void) { return TY[below(sizeof TY / sizeof *TY)]; }

static int int_ty(void) { return TY[below(10)]; }

static u64 small_int(int ty) {
  u64 x = chance(70) ? below(40) - 20ull : chance(50) ? rnd() >> below(64) : (1ull << below(64)) - below(2);
  return canon_(ty, x);
}

static void keep(G *g, int ty, u32 v) { // remember a temporary
  if (g->ntmp[ty] < 64)
    g->tmp[ty][g->ntmp[ty]++] = v;
  else
    g->tmp[ty][below(64)] = v;
}

static void forget(G *g) { memset(g->ntmp, 0, sizeof g->ntmp); }

static u32 get(G *g, int ty) { // any value of this type
  if (g->ntmp[ty] && chance(55)) return chance(60) ? g->tmp[ty][g->ntmp[ty] - 1] : g->tmp[ty][below(g->ntmp[ty])];
  if (g->nvars[ty] && chance(80)) return g->vars[ty][below(g->nvars[ty])];
  u32 v = ty_is_float(ty) ? flt(g->b, ty, chance(50) ? (double)below(9) - 4 : (double)(i64)rnd() * 1e-15)
                          : int_(g->b, ty, small_int(ty));
  keep(g, ty, v);
  return v;
}

// Where a result goes: a fresh temporary, or one of the variables
static u32 target(G *g, int ty) {
  if (g->nvars[ty] && chance(35)) return g->vars[ty][below(g->nvars[ty])];
  u32 v = reg(g->b, ty);
  return v;
}

static void result(G *g, int ty, u32 v) {
  bool var = false;
  for (u32 i = 0; i < g->nvars[ty]; i++) var |= g->vars[ty][i] == v;
  if (!var) keep(g, ty, v);
}

static void stmts(G *g, u32 n);
static u32 branch(G *g, u32 l);
static void return_now(G *g);

static void arith(G *g) {
  static const int OPS[] = {IR_ADDW, IR_SUBW, IR_MULW, IR_ADDW, IR_SUBW, IR_ADD, IR_SUB,  IR_MUL,  IR_AND,
                            IR_OR,   IR_XOR,  IR_SHL,  IR_SHR,  IR_DIV,  IR_REM, IR_ADDF, IR_SUBF, IR_MULF};
  int ty = int_ty(), op = OPS[below(sizeof OPS / sizeof *OPS)];
  u32 x = get(g, ty), d;
  if (op == IR_ADD || op == IR_SUB || op == IR_MUL) { // seldom in reach of an overflow
    if (chance(90)) {
      x = op2i(g->b, IR_SHR, ty, x, ty_size(ty) * 4 + 1);
      keep(g, ty, x);
    }
  }
  bool imm = chance(40);
  i32 k = (i32)below(30) - 9;
  if (op == IR_SHL || op == IR_SHR) {
    imm = chance(97);
    k = (i32)below((u32)ty_size(ty) * 8);
  }
  if (op == IR_DIV || op == IR_REM) {
    imm = chance(96);
    if (k == 0 || k == -1) k = 7;
  }
  if (!ty_is_signed(ty) && k < 0) k = -k;
  u32 y = imm ? (u32)k : get(g, ty);
  if (imm && chance(30)) {
    y = int_(g->b, ty, (u64)(i64)k);
    imm = false;
  }
  if (op >= IR_ADDF && op <= IR_MULF) {
    u32 fl = g->vars[T_BOOL][below(g->nvars[T_BOOL])];
    d = target(g, ty);
    put(g->b, op, ty, d, x, y, fl)->fl = imm ? F_IMM : 0;
  } else {
    d = target(g, ty);
    put(g->b, op, ty, d, x, y, 0)->fl = imm ? F_IMM : 0;
  }
  result(g, ty, d);
}

static void constant_op(G *g) { // a variable or parameter gets a constant
  int ty = any_ty();
  if (!g->nvars[ty]) return;
  u32 v = g->vars[ty][below(g->nvars[ty])];
  if (!ty_is_float(ty)) {
    int_to(g->b, ty, v, small_int(ty));
    return;
  }
  u64 u = of_d((double)below(9) - 4);
  put(g->b, IR_FCONST, ty, v, 0, (u32)u, (u32)(u >> 32));
}

static void unary(G *g) {
  static const int OPS[] = {IR_NOT, IR_MOV, IR_MOV, IR_CLZ, IR_CTZ, IR_POPCNT};
  int op = OPS[below(6)], ty = op == IR_MOV ? any_ty() : int_ty(), to = op >= IR_CLZ && op <= IR_POPCNT ? T_I64 : ty;
  u32 x = get(g, ty), d = target(g, to);
  put(g->b, op, ty, d, x, 0, 0);
  result(g, to, d);
}

static void float_(G *g) {
  int ty = chance(70) ? T_F64 : T_F32, op = IR_FADD + (int)below(IR_FTRUNC - IR_FADD + 1);
  u32 x = get(g, ty), y = get(g, ty), z = get(g, ty), d = target(g, ty);
  put(g->b, op, ty, d, x, y, z);
  result(g, ty, d);
}

static u32 compare_op(G *g) {
  int ty = any_ty();
  if (ty == T_BOOL) ty = T_I64;
  u32 x = get(g, ty), d = target(g, T_BOOL);
  bool imm = !ty_is_float(ty) && chance(50);
  Ins *i = put(g->b, IR_CMP, ty, d, x, 0, 0);
  i->x = (u8)below(6);
  if (imm) {
    i->fl = F_IMM;
    i->b = ty_is_signed(ty) ? below(9) - 4 : below(9);
    return d;
  }
  u32 at = g->b->f.ncode - 1, y = get(g, ty); // get may add a constant: move the compare behind it
  Ins c = g->b->f.code[at];
  memmove(&g->b->f.code[at], &g->b->f.code[at + 1], (g->b->f.ncode - 1 - at) * sizeof(Ins));
  c.b = y;
  g->b->f.code[g->b->f.ncode - 1] = c;
  return d;
}

static void cast_op(G *g) {
  int from = any_ty(), to = any_ty();
  if (to == T_BOOL) to = T_I32;
  u32 x = get(g, from), d = target(g, to);
  Ins *i = put(g->b, IR_CAST, to, d, x, 0, 0);
  i->x = (u8)from;
  i->fl = chance(95) || ty_is_float(from) ? F_WRAP : 0;
  result(g, to, d);
}

static void select_op(G *g) {
  int ty = any_ty();
  u32 y = get(g, ty), z = get(g, ty), c = chance(70) ? compare_op(g) : get(g, T_BOOL), d = target(g, ty);
  put(g->b, IR_SEL, ty, d, c, y, z);
  result(g, ty, d);
}

static void bool_op(G *g) { // a compare folded into and/or, perhaps folded again into a jump
  u32 w = get(g, T_BOOL), c = compare_op(g), d = target(g, T_BOOL);
  put(g->b, chance(50) ? IR_AND : IR_OR, T_BOOL, d, chance(50) ? c : w, chance(50) ? c : w, 0);
  if (chance(50)) {
    u32 l = label(g->b);
    put(g->b, chance(50) ? IR_JNZ : IR_JZ, T_BOOL, 0, d, 0, l);
    put(g->b, IR_ADDW, T_I64, g->sum, g->sum, 3, 0)->fl = F_IMM;
    here_(g->b, l);
    forget(g);
  } else {
    result(g, T_BOOL, d);
  }
}

static void combine(G *g) { // shifts, products and loads that become part of the next instruction
  static const int SECOND[] = {IR_ADDW, IR_SUBW, IR_AND, IR_OR, IR_XOR};
  B *b = g->b;
  int ty = chance(70) ? T_I64 : T_U64;
  u32 x = get(g, ty), y = get(g, ty), z = get(g, ty), m = reg(b, ty), d;
  int first = (int)below(6);
  if (first == 0)
    put(b, IR_SHL, ty, m, x, below(64), 0)->fl = F_IMM;
  else if (first == 1)
    put(b, IR_SHR, ty, m, x, below(64), 0)->fl = F_IMM;
  else if (first == 2)
    put(b, IR_MULW, ty, m, x, y, 0);
  else if (first == 3)
    put(b, IR_MULW, ty, m, x, 1u << below(20), 0)->fl = F_IMM;
  else if (first == 4)
    put(b, IR_LD, ty, m, g->memp, 0, below(MEM / 8) * 8);
  else
    put(b, IR_LDX, ty, m, g->memp, below(MEM / 8), 0)->fl = F_IMM;
  int op = SECOND[below(5)];
  bool swap = chance(50);
  d = target(g, ty);
  put(b, op, ty, d, swap ? z : m, swap ? m : z, 0);
  if (op == IR_AND && chance(60)) {
    u32 l = label(b), how = below(4);
    if (how == 0)
      put(b, IR_JNZ, ty, 0, d, 0, l);
    else if (how == 1)
      put(b, IR_JZ, ty, 0, d, 0, l);
    else
      jcci(b, how == 2 ? CC_EQ : CC_NE, ty, d, 0, l);
    put(b, IR_ADDW, T_I64, g->sum, g->sum, 5, 0)->fl = F_IMM;
    here_(b, l);
    forget(g);
  } else {
    result(g, ty, d);
  }
}

static u32 last_ins(G *g) { return g->b->f.ncode - 1; }

static void observe(G *g, int ty, u32 v) { // make the result depend on this value
  B *b = g->b;
  u32 x = v;
  if (ty != T_I64) {
    x = reg(b, T_I64);
    put(b, IR_CAST, T_I64, x, v, 0, 0)->x = (u8)ty;
    b->f.code[last_ins(g)].fl = F_WRAP;
  }
  put(b, IR_MULW, T_I64, g->sum, g->sum, 31, 0)->fl = F_IMM;
  put(b, IR_ADDW, T_I64, g->sum, g->sum, x, 0);
}

static u8 class_at(const G *g, u32 at) { // alias class of an access at this offset: every function has its own numbers
  return chance(25) ? 0 : (at < MEM / 2) ^ (g->index & 1) ? 1 : 2;
}

static void class_of(G *g, u32 at) { g->b->f.code[last_ins(g)].x = class_at(g, at); } // for the access just made

static void hot_op(G *g) { // the same expression again, on what its variables hold now
  B *b = g->b;
  Ins x = g->hot[below(g->nhot)];
  if (!x.op) return;
  if (x.op == IR_BOUND) {
    put(b, x.op, x.ty, 0, x.a, x.b, 0)->fl = x.fl;
    return;
  }
  if (x.op == IR_MOV) {
    put(b, x.op, x.ty, x.dst, x.a, 0, 0);
    return;
  }
  if (x.op == IR_ST) {
    u32 v = get(g, chance(80) ? x.ty : T_I64);
    put(b, x.op, x.ty, 0, x.a, v, x.c)->x = x.x;
    return;
  }
  u32 d = x.op == IR_CMP ? reg(b, T_BOOL) : chance(30) ? target(g, x.ty) : reg(b, x.ty);
  Ins *i = put(b, x.op, x.ty, d, x.a, x.b, x.c);
  i->x = x.x;
  i->fl = x.fl;
  int ty = x.op == IR_CMP ? T_BOOL : x.ty;
  result(g, ty, d);
  if (chance(60)) observe(g, ty, d);
}

static void make_hot(G *g) {
  bool memory = chance(25); // little but loads and stores of the same few places
  g->nhot = memory ? 2 + below(4) : chance(60) ? 8 : 1 + below(4);
  g->focus = g->nhot == 8 ? 15 : 50;
  u32 cells = memory ? 1 + below(2) : 1 + below(6);
  for (u32 k = 0; k < g->nhot; k++) {
    static const int OPS[] = {IR_ADDW, IR_MULW, IR_XOR,  IR_ADD,  IR_SUBW, IR_CMP,   IR_LD,
                              IR_LD,   IR_ST,   IR_FMUL, IR_FADD, IR_REM,  IR_BOUND, IR_CAST};
    Ins x = {.op = (uint8_t)OPS[memory ? 6 + below(3) : below(14)]};
    int ty = x.op == IR_FMUL || x.op == IR_FADD ? T_F64 : (int[]){T_I64, T_U64, T_I32, T_U8, T_I16}[below(5)];
    if (x.op == IR_BOUND) ty = T_U8;
    if (!g->nvars[ty]) continue;
    x.ty = (uint8_t)ty;
    x.a = g->vars[ty][below(g->nvars[ty])];
    x.b = g->vars[ty][below(g->nvars[ty])];
    if (x.op == IR_REM) {
      x.b = 3 + below(20);
      x.fl = F_IMM;
    }
    if (x.op == IR_BOUND) {
      x.b = 254 + below(3);
      x.fl = F_IMM;
    }
    if (x.op == IR_ADD) {
      x.b = 1 + below(3);
      x.fl = F_IMM;
    }
    if (x.op == IR_CMP) x.x = (uint8_t)below(6);
    if (x.op == IR_CAST) {
      x.x = (uint8_t)ty;
      x.ty = (int[]){T_I64, T_U64, T_U8, T_F64}[below(4)];
      x.fl = F_WRAP;
      x.b = 0;
    }
    if (x.op == IR_LD || x.op == IR_ST) {
      x.a = g->memp;
      x.b = 0;
      x.c = below(cells) * 8 + (chance(50) ? MEM / 2 : 0);
      x.x = class_at(g, x.c);
    }
    g->hot[k] = x;
    bool plain = x.op != IR_LD && x.op != IR_ST && x.op != IR_BOUND && x.op != IR_CAST;
    if (plain && k + 2 < g->nhot && chance(40)) { // the same of another variable, and a copy between the two
      Ins m = {.op = IR_MOV, .ty = (uint8_t)ty, .dst = x.a, .a = g->vars[ty][below(g->nvars[ty])]};
      if (m.a == m.dst) continue;
      g->hot[++k] = m;
      x.a = m.a;
      g->hot[++k] = x;
    }
  }
}

static u32 add_safe(G *g, u32 x, u32 y) { // x + y in either order, checked, proven or wrapping
  B *b = g->b;
  u32 d = reg(b, T_I64);
  bool swap = chance(50);
  Ins *i = put(b, chance(70) ? IR_ADD : IR_ADDW, T_I64, d, swap ? y : x, swap ? x : y, 0);
  if (i->op == IR_ADD && chance(85)) i->fl = F_SAFE;
  return d;
}

static void access_op(G *g, int ty, u32 index) { // mem[index]
  B *b = g->b;
  if (chance(60)) {
    u32 d = chance(50) ? target(g, ty) : reg(b, ty);
    put(b, IR_LDX, ty, d, g->memp, index, 0);
    result(g, ty, d);
    if (chance(60)) observe(g, ty, d);
  } else {
    u32 v = get(g, ty);
    put(b, IR_STX, ty, 0, g->memp, index, v);
  }
}

static void matrix_op(G *g) { // mem[row * 16 + column] with loop counters (all below 15), read and written
  B *b = g->b;
  if (!g->ncounter) return;
  int ty = any_ty(), it = T_I64;
  if (ty == T_BOOL) ty = T_F64;
  u32 row = g->counters[below(g->ncounter)], col = g->counters[g->ncounter - 1], t = reg(b, it), n = 1 + below(3),
      how = below(8);
  put(b, IR_MUL, it, t, row, 16, 0)->fl = F_IMM | F_SAFE;
  if (how == 0) { // a column that changes while the sum is in use
    u32 v = reg(b, it), x = get(g, it), y = get(g, it);
    put(b, IR_AND, it, v, x, 15, 0)->fl = F_IMM;
    u32 u = add_safe(g, t, v);
    if (chance(40)) access_op(g, ty, u);
    put(b, IR_AND, it, v, y, 15, 0)->fl = F_IMM;
    access_op(g, ty, u);
    access_op(g, ty, v);
    return;
  }
  if (how <= 2) { // a sum of three: outer row, middle row, column
    u32 mid = g->counters[below(g->ncounter)], m = reg(b, it);
    if (g->ncounter >= 3 && chance(60)) {
      b->f.code[last_ins(g)].a = g->counters[0];
      mid = g->counters[1];
    }
    put(b, IR_MUL, it, m, mid, 8, 0)->fl = F_IMM | F_SAFE;
    col = add_safe(g, m, col);
  }
  if (how == 3 && chance(10)) { // the sum overflows
    t = int_(b, it, INT64_MAX);
    col = op2i(b, IR_OR, it, col, 1);
    u32 u = reg(b, it);
    put(b, IR_ADD, it, u, t, col, 0);
    access_op(g, ty, u);
    return;
  }
  u32 u = add_safe(g, t, col);
  for (u32 k = 0; k < n; k++) {
    access_op(g, ty, u);
    if (chance(15)) hot_op(g);
  }
  if (how == 4) { // used again, much later
    if (chance(50))
      stmts(g, 1 + below(6));
    else
      for (u32 k = 30 + below(20); k--;) put(b, IR_ADDW, T_I64, g->sum, g->sum, 3, 0)->fl = F_IMM;
    access_op(g, ty, u);
  }
  if (chance(10)) keep(g, it, u);
}

static void guarded_op(G *g) { // a sum that is only proven safe behind the test, and the same with a check
  B *b = g->b;
  int ty = int_ty();
  if (!g->nvars[ty]) return;
  u32 x = g->vars[ty][below(g->nvars[ty])], l = label(b), k = 1 + below(4);
  int bits = ty_size(ty) * 8;
  u64 max = ty_is_signed(ty) ? (1ull << (bits - 1)) - 1 : bits == 64 ? ~0ull : (1ull << bits) - 1;
  u32 lim = int_(b, ty, max - k);
  jcc(b, CC_GT, ty, x, lim, l);
  u32 d = reg(b, ty);
  put(b, IR_ADD, ty, d, x, k, 0)->fl = F_IMM | F_SAFE;
  observe(g, ty, d);
  here_(b, l);
  forget(g);
  if (chance(30)) {
    u32 e = reg(b, ty);
    put(b, IR_ADD, ty, e, x, k, 0)->fl = F_IMM;
    observe(g, ty, e);
  }
}

static void memory_op(G *g) {
  B *b = g->b;
  int ty = any_ty();
  u32 size = (u32)ty_size(ty), at = chance(50) ? below(4) * 8 + (chance(50) ? MEM / 2 : 0) : below(MEM / size) * size;
  int how = (int)below(4);
  if (how == 0) {
    u32 d = target(g, ty);
    put(b, IR_LD, ty, d, g->memp, 0, at);
    class_of(g, at);
    if (ty != T_BOOL)
      result(g, ty, d);
    else
      put(b, IR_AND, ty, d, d, 1, 0)->fl = F_IMM;
    return;
  }
  if (how == 1) {
    u32 v = get(g, ty);
    put(b, IR_ST, ty, 0, g->memp, v, at);
    class_of(g, at);
    return;
  }
  // an index that is always in range
  u32 i = get(g, T_I64), j = reg(b, T_I64);
  put(b, IR_AND, T_I64, j, i, MEM / size - 1, 0)->fl = F_IMM;
  put(b, IR_BOUND, T_I64, 0, j, MEM / size, 0)->fl = F_IMM;
  if (chance(30)) {
    u32 p = reg(b, T_PTR);
    put(b, IR_LEA, 0, p, g->memp, j, size);
    if (how == 2) {
      u32 d = reg(b, ty);
      put(b, IR_LD, ty, d, p, 0, 0);
      if (ty != T_BOOL) result(g, ty, d);
    } else {
      u32 v = get(g, ty);
      put(b, IR_ST, ty, 0, p, v, 0);
    }
    return;
  }
  if (how == 2) {
    u32 d = reg(b, ty);
    put(b, IR_LDX, ty, d, g->memp, j, 0);
    if (ty != T_BOOL) result(g, ty, d);
  } else {
    u32 v = get(g, ty);
    put(b, IR_STX, ty, 0, g->memp, j, v);
  }
}

static void block_op(G *g) { // NEW, use, DEL
  B *b = g->b;
  u32 size = 8 * (1 + below(64)), p = reg(b, T_PTR), v = get(g, T_I64), w = target(g, T_I64);
  put(b, IR_NEW, 0, p, 0, 0, size);
  put(b, IR_ST, T_I64, 0, p, v, size - 8);
  if (chance(50)) stmts(g, 2);
  put(b, IR_LD, T_I64, w, p, 0, size - 8);
  put(b, IR_DEL, 0, 0, p, 0, size);
  result(g, T_I64, w);
}

static void loop_op(G *g);

static void list_op(G *g) { // push into a list in a loop, read it back
  B *b = g->b;
  int ty = chance(50) ? T_I64 : T_F64;
  u32 p = int_(b, T_PTR, 0), cap = int_(b, T_I64, 0), len = int_(b, T_I64, 0), l = label(b), n = 1 + below(20);
  put(b, IR_LOOP, 0, 0, 0, 0, 0);
  here_(b, l);
  forget(g);
  put(b, IR_GROW, 0, 8, p, cap, len);
  u32 v = get(g, ty);
  put(b, IR_STX, ty, 0, p, len, v);
  if (chance(40)) stmts(g, 2);
  put(b, IR_ADDW, T_I64, len, len, 1, 0)->fl = F_IMM;
  jcci(b, CC_LT, T_I64, len, (i32)n, l);
  put(b, IR_ENDLOOP, 0, 0, 0, 0, 0);
  forget(g);
  put(b, IR_BOUND, T_I64, 0, len, n + 1, 0)->fl = F_IMM;
  u32 d = target(g, ty);
  put(b, IR_LDX, ty, d, p, below(n), 0)->fl = F_IMM;
  result(g, ty, d);
  u32 eight = int_(b, T_I64, 8), bytes = op2(b, IR_MULW, T_I64, cap, eight), a[2] = {p, bytes};
  call(b, IR_RT, RT_free, a, 2, NULL, 0);
}

static void call_op(G *g) {
  B *b = g->b;
  u32 a[64], r[64];
  if (g->index && chance(65)) {
    u32 fn = below(g->index);
    const IrFunc *f = g->done[fn];
    a[0] = g->memp;
    for (u32 i = 1; i < f->nparams; i++) a[i] = get(g, f->vty[f->params[i]]);
    for (u32 i = 0; i < f->nrets; i++) {
      int ty = f->rets[i];
      r[i] = target(g, ty);
      for (u32 j = 0; j < i; j++)
        if (r[j] == r[i]) r[i] = reg(b, ty); // results go to different vregs
    }
    call(b, IR_CALL, fn, a, f->nparams, r, f->nrets);
    for (u32 i = 0; i < f->nrets; i++) result(g, f->rets[i], r[i]);
    observe(g, T_I64, r[0]);
  } else {
    int which = (int)below(3);
    if (which == 0) {
      a[0] = get(g, T_F64);
      r[0] = target(g, T_F64);
      call(b, IR_RT, RT_sin, a, 1, r, 1);
      result(g, T_F64, r[0]);
    } else if (which == 1) {
      a[0] = get(g, T_F64);
      a[1] = get(g, T_F64);
      r[0] = target(g, T_F64);
      call(b, IR_RT, RT_fmod, a, 2, r, 1);
      result(g, T_F64, r[0]);
    } else {
      a[0] = a[2] = g->memp;
      a[1] = int_(b, T_I64, 16 + below(100));
      a[3] = chance(50) ? a[1] : int_(b, T_I64, 16 + below(100));
      r[0] = target(g, T_BOOL);
      call(b, IR_RT, RT_str_eq, a, 4, r, 1);
      result(g, T_BOOL, r[0]);
    }
  }
}

static u32 branch(G *g, u32 l) { // some conditional jump to l
  B *b = g->b;
  u32 v;
  switch (below(4)) {
  case 0:
    v = compare_op(g);
    put(b, chance(50) ? IR_JNZ : IR_JZ, T_BOOL, 0, v, 0, l);
    break;
  case 1:
    v = get(g, T_BOOL);
    put(b, chance(50) ? IR_JNZ : IR_JZ, T_BOOL, 0, v, 0, l);
    break;
  default: {
    int ty = any_ty();
    if (ty == T_BOOL) ty = T_I64;
    u32 x = get(g, ty);
    if (!ty_is_float(ty) && chance(50))
      jcci(b, (int)below(6), ty, x, (i32)below(5) - (ty_is_signed(ty) ? 2 : 0), l);
    else {
      u32 y = get(g, ty);
      jcc(b, (int)below(6), ty, x, y, l)->fl = chance(30) ? F_NOT : 0;
    }
  }
  }
  b->f.code[b->f.ncode - 1].fl |= chance(20) ? F_UNLIKELY : 0;
  return l;
}

static void if_op(G *g) {
  B *b = g->b;
  u32 no = label(b), end = label(b);
  branch(g, no);
  forget(g); // a value made in one branch is not known in the other
  stmts(g, 1 + below(4));
  if (chance(60)) {
    jmp(b, end);
    here_(b, no);
    forget(g);
    if (chance(80)) stmts(g, 1 + below(4));
  } else {
    here_(b, no);
  }
  here_(b, end);
  forget(g);
}

static void arm_value(G *g, int ty, u32 d, const u32 *set, u32 nset) { // d = something, often the same in every arm
  B *b = g->b;
  if (nset && chance(25)) {
    put(b, IR_MOV, ty, d, set[below(nset)], 0, 0);
    return;
  } // assigned in this arm only
  if (chance(30)) {
    put(b, IR_MOV, ty, d, g->vars[ty][below(chance(50) ? 1 : g->nvars[ty])], 0, 0);
    return;
  }
  if (chance(30) && !ty_is_float(ty)) {
    int_to(b, ty, d, small_int(ty) & 3);
    return;
  }
  for (u32 k = 0; k < 3; k++) {
    Ins x = g->hot[below(g->nhot)];
    if (!x.op || x.ty != ty || x.op == IR_CMP || x.op == IR_ST || x.op == IR_BOUND) continue;
    Ins *i = put(b, x.op, x.ty, d, x.a, x.b, x.c);
    i->x = x.x;
    i->fl = x.fl;
    return;
  }
  u32 v = get(g, ty);
  put(b, IR_MOV, ty, d, v, 0, 0);
}

static void arm(G *g, int ty, const u32 *d, u32 n) { // assigns every d, in any order, and more
  B *b = g->b;
  u32 set[4], nset = 0;
  forget(g);
  if (chance(35)) stmts(g, 1 + below(2));
  for (u32 k = below(n), left = n; left--; k = (k + 1) % n) {
    arm_value(g, ty, d[k], set, nset);
    set[nset++] = d[k];
    if (chance(20)) hot_op(g);
    if (chance(20)) put(b, IR_MOV, ty, g->vars[ty][below(g->nvars[ty])], d[k], 0, 0);
    if (chance(15)) arm_value(g, ty, d[k], set, nset);
  }
  if (chance(20)) observe(g, ty, d[below(n)]);
}

static void choose_op(G *g) { // d = if ... then ... else if ... else ..., with d assigned nowhere before
  B *b = g->b;
  int ty = any_ty();
  if (!g->nvars[ty]) return;
  u32 end = label(b), n = 1 + below(4), arms = chance(70) ? 2 : 3 + below(3), d[4], l[5];
  for (u32 k = 0; k < n; k++) d[k] = reg(b, ty);
  bool cases = chance(25); // a switch instead of tests
  if (cases) {
    u32 i = get(g, T_I64), u = reg(b, T_U64), j = reg(b, T_U64);
    put(b, IR_CAST, T_U64, u, i, 0, 0)->x = T_I64;
    b->f.code[last_ins(g)].fl = F_WRAP;
    put(b, IR_REM, T_U64, j, u, arms, 0)->fl = F_IMM | F_SAFE;
    for (u32 k = 0; k < arms; k++) l[k] = label(b);
    put(b, IR_SWITCH, 0, 0, j, extra(b, l, arms), arms);
  }
  for (u32 k = 0; k < arms; k++) {
    u32 next = 0;
    if (cases)
      here_(b, l[k]);
    else if (k + 1 < arms) {
      next = label(b);
      forget(g);
      branch(g, next);
    }
    arm(g, ty, d, n);
    if (k + 1 < arms) {
      if (chance(15))
        return_now(g);
      else
        jmp(b, end);
    }
    if (next) here_(b, next);
  }
  here_(b, end);
  forget(g);
  for (u32 k = 0; k < n; k++) {
    result(g, ty, d[k]);
    if (chance(70)) observe(g, ty, d[k]);
  }
}

static void switch_op(G *g) {
  B *b = g->b;
  u32 n = 1 + below(9), l[10], end = label(b), i = get(g, T_I64), j = reg(b, T_I64);
  int ty = T_U64;
  u32 u = reg(b, ty);
  put(b, IR_CAST, ty, u, i, 0, 0)->x = T_I64;
  b->f.code[b->f.ncode - 1].fl = F_WRAP;
  put(b, IR_REM, ty, j, u, n, 0)->fl = F_IMM | F_SAFE;
  for (u32 k = 0; k < n; k++) l[k] = label(b);
  put(b, IR_SWITCH, 0, 0, j, extra(b, l, n), n);
  for (u32 k = 0; k < n; k++) {
    here_(b, l[k]);
    forget(g);
    stmts(g, 1);
    if (k + 1 < n) jmp(b, end);
  }
  here_(b, end);
  forget(g);
}

static void loop_op(G *g) {
  B *b = g->b;
  if (g->depth >= 3 || g->ncounter >= 8) return;
  u32 i = int_(b, T_I64, below(5)), top = label(b), out = label(b), next = label(b), test = label(b);
  g->counters[g->ncounter++] = i;
  g->depth++;
  put(b, IR_LOOP, 0, 0, chance(20), 0, 0);
  if (chance(20)) { // something that is only done once, like a copy of the test
    forget(g);
    stmts(g, 1 + below(3));
    if (chance(50)) branch(g, out);
  }
  bool first = chance(25); // the test comes first, by a jump down to it
  if (first) jmp(b, test);
  here_(b, top);
  forget(g);
  keep(g, T_I64, i);
  g->tmp[T_I64][0] = i;
  if (chance(35)) loop_op(g);
  stmts(g, 1 + below(4));
  if (chance(40)) {
    branch(g, out);
  }
  if (chance(30)) {
    branch(g, next);
  }
  stmts(g, 1 + below(3));
  here_(b, next);
  forget(g);
  i32 last = (i32)(5 + below(8));
  if (first) {
    put(b, IR_ADDW, T_I64, i, i, 1, 0)->fl = F_IMM;
    here_(b, test);
    forget(g);
    if (chance(30)) stmts(g, 1);
    jcci(b, CC_LE, T_I64, i, last, top);
  } else if (chance(50)) { // the inclusive form the front end makes
    u32 old = reg(b, T_I64);
    put(b, IR_MOV, T_I64, old, i, 0, 0);
    put(b, IR_ADDW, T_I64, i, i, 1, 0)->fl = F_IMM;
    jcci(b, CC_NE, T_I64, old, last, top)->fl |= F_LIKELY;
  } else {
    put(b, IR_ADDW, T_I64, i, i, 1, 0)->fl = F_IMM;
    jcci(b, CC_LE, T_I64, i, last, top)->fl |= F_LIKELY;
  }
  here_(b, out);
  put(b, IR_ENDLOOP, 0, 0, 0, 0, 0);
  g->depth--;
  g->ncounter--;
  forget(g);
}

static void return_now(G *g) {
  u32 r[40];
  r[0] = g->sum;
  for (u32 i = 1; i < g->nret; i++) r[i] = get(g, g->rty[i]);
  ret(g->b, r, g->nret);
}

static void return_op(G *g) { // if (...) return ...
  u32 no = label(g->b);
  branch(g, no);
  forget(g);
  if (chance(50)) stmts(g, 1 + below(2));
  return_now(g);
  here_(g->b, no);
  forget(g);
}

static void tail_op(G *g) { // the arms of an if change some variables and meet at the return of those variables
  B *b = g->b;
  u32 r[40], end = label(b), arms = 2 + below(3);
  r[0] = g->sum;
  for (u32 i = 1; i < g->nret; i++) {
    int ty = g->rty[i];
    if (!g->nvars[ty]) {
      return_now(g);
      return;
    }
    r[i] = g->vars[ty][below(g->nvars[ty])];
  }
  for (u32 k = 0; k < arms; k++) {
    u32 next = label(b);
    if (k + 1 < arms) {
      forget(g);
      branch(g, next);
    }
    for (u32 j = below(4); j-- && g->nret > 1;) {
      u32 i = 1 + below(g->nret - 1);
      int ty = g->rty[i];
      if (chance(80))
        put(b, IR_MOV, ty, r[i], g->vars[ty][below(g->nvars[ty])], 0, 0);
      else {
        u32 v = get(g, ty);
        if (v != r[i]) put(b, IR_MOV, ty, r[i], v, 0, 0);
      }
    }
    if (k + 1 < arms) {
      jmp(b, end);
      here_(b, next);
    }
    forget(g);
  }
  here_(b, end);
  ret(b, r, g->nret);
}

static void trap_op(G *g) {
  B *b = g->b;
  u32 v = get(g, T_I64), c = reg(b, T_BOOL);
  if (chance(50)) {
    put(b, IR_BOUND, T_I64, 0, op2i(b, IR_AND, T_I64, v, 1023), 1000 + below(24), 0)->fl = F_IMM;
    return;
  }
  put(b, IR_CMP, T_I64, c, v, 0x5a5a, 0)->fl = F_IMM;
  put(b, IR_TRAPIF, 0, 0, c, 0, 1 + below(TRAP_COUNT - 1));
}

static void stmts(G *g, u32 n) {
  for (u32 i = 0; i < n && g->budget; i++) {
    g->budget--;
    u32 k = below(100);
    if (chance(g->focus)) {
      hot_op(g);
      continue;
    }
    if (chance(2)) {
      guarded_op(g);
      continue;
    }
    if (chance(5)) {
      choose_op(g);
      continue;
    }
    if (chance(3)) {
      constant_op(g);
      continue;
    }
    if (chance(g->ncounter ? 12 : 0)) {
      matrix_op(g);
      continue;
    }
    if (k < 28)
      arith(g);
    else if (k < 34)
      unary(g);
    else if (k < 43)
      float_(g);
    else if (k < 47)
      result(g, T_BOOL, compare_op(g));
    else if (k < 53)
      cast_op(g);
    else if (k < 58)
      select_op(g);
    else if (k < 62)
      bool_op(g);
    else if (k < 68)
      combine(g);
    else if (k < 78)
      memory_op(g);
    else if (k < 80)
      block_op(g);
    else if (k < 82)
      list_op(g);
    else if (k < 87)
      call_op(g);
    else if (k < 92)
      if_op(g);
    else if (k < 94)
      switch_op(g);
    else if (k < 97)
      loop_op(g);
    else if (k < 98)
      return_op(g);
    else
      trap_op(g);
  }
}

static void make(B *b, u32 index, IrFunc **done) {
  G g = {.b = b, .index = index, .done = done};
  char name[16];
  b_init(b, "random");
  (void)name;
  b->line = 1 + index * 100000;
  g.memp = param(b, T_PTR);
  u32 np = chance(25) ? 9 + below(16) : below(9), nv = chance(30) ? 40 + below(NVAR - 40) : 4 + below(20);
  for (u32 i = 0; i < np; i++) {
    int ty = any_ty();
    u32 v = param(b, ty);
    if (g.nvars[ty] < 60) g.vars[ty][g.nvars[ty]++] = v;
  }
  for (u32 i = 0; i < nv; i++) { // variables, some with the value of a parameter
    int ty = any_ty();
    if (g.nvars[ty] >= 60) continue;
    u32 v = reg(b, ty);
    if (g.nvars[ty] && chance(40))
      put(b, IR_MOV, ty, v, g.vars[ty][below(g.nvars[ty])], 0, 0);
    else if (ty_is_float(ty)) {
      u64 u = of_d((double)below(100) / 8);
      put(b, IR_FCONST, ty, v, 0, (u32)u, (u32)(u >> 32));
    } else
      int_to(b, ty, v, small_int(ty));
    g.vars[ty][g.nvars[ty]++] = v;
  }
  if (!g.nvars[T_BOOL]) g.vars[T_BOOL][g.nvars[T_BOOL]++] = int_(b, T_BOOL, 0);
  g.sum = int_(b, T_I64, 0);
  g.nret = 1 + (chance(20) ? 9 + below(20) : below(8));
  g.rty[0] = T_I64;
  for (u32 i = 1; i < g.nret; i++) g.rty[i] = any_ty();
  make_hot(&g);
  if (chance(40))
    for (u32 i = 0; i <= below(3); i++) return_op(&g); // tests at the entry
  g.budget = 8 + below(chance(20) ? 160 : 50);
  while (g.budget) stmts(&g, g.budget);
  if (chance(40))
    tail_op(&g);
  else
    return_now(&g);
}

static u64 in_buf[64], nat_out[64];

static void one(u64 seed, bool dump) {
  rng_state = seed * 0x9e3779b97f4a7c15ull + 12345;

  enum { NF = 4 };

  B b[NF + 1];
  IrFunc *fs[NF + 1];
  u32 nf = 1 + below(NF);
  for (u32 i = 0; i < nf; i++) {
    make(&b[i], i, fs);
    fs[i] = &b[i].f;
    const char *bad = broken_rule(fs[i]);
    CHECK(!bad, "seed %llu: the test itself is wrong: %s", seed, bad);
  }
  wrap(&b[nf], fs[nf - 1], nf - 1, in_buf, nat_out);
  fs[nf] = &b[nf].f;
  if (dump)
    for (u32 i = 0; i < nf; i++) ir_dump_func(fs[i], stdout);

  const IrFunc *top = fs[nf - 1];
  static u32 REGS[][2] = {{~0u, ~0u}, {~0u, ~0u}, {~0u, ~0u}, FEW_REGS, KEPT_REGS, CHANGED_REGS, {0, 0}, TWO_REGS};
  for (u32 conf = 0; conf < 4; conf++) {
    u32 *rg = conf == 0 ? REGS[0] : REGS[below(8)];
    if (conf == 2) {
      rg = (u32[]){(u32)rnd(), (u32)rnd()};
    }
    native_test_regs[0] = rg[0];
    native_test_regs[1] = rg[1];
    native_test_mode = conf == 0 ? 0 : (int)below(3);
    g_off = conf == 3 && chance(50) ? 1u << OFF_tidy_ : 0;
    native_test_inline = 100000;
    native_callee = conf == 1 || (conf > 1 && chance(50)) ? callee : NULL;
    funcs_ = fs;
    Nat nat;
    nat_make(&nat, fs, nf + 1, 1 + below(3), NULL, 0);
    nat_load(&nat);
    for (u32 round = 0; round < 3; round++) {
      u64 want[64];
      for (u32 i = 0; i < MEM; i += 8) {
        u64 x = chance(50) ? below(3) : rnd();
        memcpy(start_mem + i, &x, 8);
      }
      in_buf[0] = (u64)(uintptr_t)mem;
      for (u32 i = 1; i < top->nparams; i++) {
        int ty = top->vty[top->params[i]];
        in_buf[i] = ty_is_float(ty) ? of_f(ty, (double)below(1000) / 16 - 20) : small_int(ty);
      }
      memcpy(mem, start_mem, sizeof mem);
      Ev e = {.funcs = fs, .nfuncs = nf, .data = NO_DATA, .fuel = 3000000};
      bool ok = eval(&e, nf - 1, in_buf, want);
      if (e.trap == -1) break; // runs too long
      memcpy(ref_mem, mem, sizeof mem);
      memcpy(mem, start_mem, sizeof mem);
      bool got = nat_call(&nat, nf), good = ok == got;
      char text[128] = "";
      if (ok) {
        for (u32 i = 0; i < top->nrets; i++)
          if (!same(top->rets[i], want[i], nat_out[i])) {
            if (good) printf("seed %llu conf %u: result %u is %llx, want %llx\n", seed, conf, i, nat_out[i], want[i]);
            good = false;
          }
        // NaNs may differ in their bits, so memory is compared only without floats around
        if (good && memcmp(mem, ref_mem, MEM)) {
          for (u32 i = 0; i < MEM && good; i += 8) {
            u64 x, y;
            memcpy(&x, mem + i, 8);
            memcpy(&y, ref_mem + i, 8);
            bool nan = as_f(T_F64, x) != as_f(T_F64, x) || as_s(x) != as_s(x) || as_s(x >> 32) != as_s(x >> 32);
            if (x != y && !nan) {
              good = false;
              printf("seed %llu conf %u: memory at %u is %llx, want %llx\n", seed, conf, i, x, y);
            }
          }
        }
      } else {
        trap_text(text, sizeof text, e.trap, e.line);
        good = good && !strcmp(text, huz_test_message);
      }
      CHECK(good, "seed %llu conf %u regs %x %x mode %d off %x inline %d: want %s, got %s", seed, conf,
            native_test_regs[0], native_test_regs[1], native_test_mode, g_off, native_callee != NULL,
            ok ? "values" : text, got ? "values" : huz_test_message);
      if (!good) break;
    }
    nat_free(&nat);
  }
  for (u32 i = 0; i <= nf; i++) b_free(&b[i]);
}

int main(int argc, char **argv) {
  u64 first = argc > 1 ? strtoull(argv[1], NULL, 0) : 1, count = argc > 2 ? strtoull(argv[2], NULL, 0) : 20000;
  bool dump = argc > 3;
  for (u64 s = first; s < first + count && failures < 20; s++) one(s, dump);
  return report("fuzz");
}
