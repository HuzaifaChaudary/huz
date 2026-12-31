// ops.c - every instruction with every type, compiled code against the interpreter in ref.h.
//
// The file is compiled twice. With -DGEN it builds the test module and writes the object files that
// the back end makes of it. Without, it is linked with those objects, builds the same module again
// and runs each case both ways on edge values and random operands.
#include "build.h"

typedef struct {
  uint32_t fi;
  uint8_t nin, inty[4], small[4]; // operand types; small: only values -4..7 (an index or a count)
  uint64_t fout;                  // which results are floats, where every NaN is as good as another
  uint64_t fout32;
} Case;

static Case *cases;
static uint32_t ncases, ccases;
static Mb *mb;
static Fn *F;
static uint32_t P, nout;
static Case cur;

// Block layout in words: 0 case number, 1..4 operands, 8..39 results, 40..199 memory to play with.
enum { OUT = 8, MEM = 40, WORDS = 200 };

static const uint8_t INTS[8] = {T_I64, T_U64, T_I32, T_U32, T_I16, T_U16, T_I8, T_U8};

static void begin(const char *what, int op, int ty, int k) {
  char name[64];
  snprintf(name, sizeof name, "%s.%s.%s.%d", what, ir_op_name(op), ir_ty_name(ty), k);
  F = fn_new(mb, name, -1);
  F->f.flags = FN_NOINLINE;
  F->line = 1 + ncases % 5000 + (ncases % 3 == 0 ? 1u << 22 : 0); // some in the second file
  P = param(F, T_PTR);
  nout = 0;
  cur = (Case){.fi = mb->m.nfuncs - 1};
}

static uint32_t in(int ty) {
  cur.inty[cur.nin++] = (uint8_t)ty;
  return load_at(F, ty, P, cur.nin * 8);
}

static uint32_t in_small(int ty) {
  cur.small[cur.nin] = 1;
  return in(ty);
}

static void out(uint32_t v) {
  int ty = F->f.vty[v];
  if (ty == T_F64) cur.fout |= 1ull << nout;
  if (ty == T_F32) cur.fout32 |= 1ull << nout;
  store_at(F, T_U64, P, (int32_t)(OUT + nout++) * 8, bits(F, T_U64, ty, v));
}

static void end(void) {
  done(F, NOARGS);
  PUSH(cases, ncases, ccases, cur);
}

static uint64_t rstate = 0x1234567;

static uint32_t rnd32(void) {
  rstate = rstate * 6364136223846793005ull + 1442695040888963407ull;
  return (uint32_t)(rstate >> 33);
}

// Every random program has its own seed: streams that only start at different places run together.
static unsigned rseed, ronly = ~0u; // ronly: build only this one

static void reseed(uint32_t program) {
  uint64_t s = ((uint64_t)rseed << 32 | program) + 0x9e3779b97f4a7c15ull;
  s = (s ^ s >> 30) * 0xbf58476d1ce4e5b9ull, s = (s ^ s >> 27) * 0x94d049bb133111ebull;
  rstate = s ^ s >> 31;
}

static const int32_t IMMS[] = {0,   1,    -1,   2,     3,     5,      7,     8,     10,        15,        16,
                               31,  32,   33,   63,    64,    100,    127,   128,   -128,      200,       255,
                               256, -129, 1000, 32767, 32768, -32768, 65535, 65536, INT32_MAX, INT32_MIN, -7};

static int32_t some_imm(void) { return IMMS[rnd32() % (sizeof IMMS / sizeof *IMMS)]; }

// Emit one instruction. shape: 0 plain; 1 into a variable that another path set before (a stack slot);
// 2 the first operand is a constant; 3 the second one is.
static uint32_t shaped(int shape, int op, int ty, int dty, uint32_t a, uint32_t b, uint32_t c, int x, int fl) {
  uint32_t d = vreg(F, dty), skip = 0, var = 0;
  if (shape == 1) {
    if (ty_is_float(dty))
      ins(F, IR_FCONST, dty, d, 0, 0, 0);
    else
      ins(F, IR_ICONST, dty, d, 0, 1, 0);
    var = in(T_BOOL), skip = label(F);
    ins(F, IR_JNZ, T_BOOL, 0, var, 0, skip);
  }
  flag(with_x(ins(F, op, ty, d, a, b, c), x), fl);
  if (shape == 1) place(F, skip);
  return d;
}

static void int_cases(void) {
  static const uint8_t TRAPPING[] = {IR_ADD, IR_SUB, IR_MUL, IR_DIV, IR_REM};
  for (int t = 0; t < 8; t++) {
    int ty = INTS[t];
    for (int o = 0; o < 5; o++) {
      int op = TRAPPING[o];
      for (int fl = 0; fl <= F_SAFE; fl += F_SAFE) {
        for (int shape = 0; shape < 4; shape++) {
          begin("bin", op, ty, fl * 10 + shape);
          uint32_t a = shape == 2 ? iconst(F, ty, some_imm() & 127) : in(ty);
          uint32_t b = shape == 3 ? iconst(F, ty, some_imm() & 127) : in(ty);
          out(shaped(shape, op, ty, ty, a, b, 0, 0, fl));
          end();
        }
        for (int k = 0; k < (fl ? 3 : 8); k++) {
          begin("imm", op, ty, fl * 10 + k);
          uint32_t a = in(ty);
          out(shaped(k == 1, op, ty, ty, a, (uint32_t)some_imm(), 0, 0, fl | F_IMM));
          end();
        }
      }
    }
    begin("wrap", IR_ADDW, ty, 0);
    uint32_t a = in(ty), b = in(ty);
    for (int op = IR_ADDW; op <= IR_MULW; op++) {
      out(op2(F, op, ty, a, b));
      for (int k = 0; k < 4; k++) out(op2i(F, op, ty, a, some_imm()));
    }
    end();
    for (int op = IR_ADDF; op <= IR_MULF; op++) {
      begin("flag", op, ty, 0);
      a = in(ty), b = in(ty);
      uint32_t over = vreg(F, T_BOOL), given = in(T_BOOL);
      ins(F, IR_MOV, T_BOOL, over, given, 0, 0);
      for (int k = 0; k < 6; k++) {
        uint32_t d = vreg(F, ty);
        if (k == 0)
          ins(F, op, ty, d, a, b, over);
        else
          flag(ins(F, op, ty, d, a, (uint32_t)some_imm(), over), F_IMM);
        out(d), out(over);
        ins(F, IR_ICONST, T_BOOL, over, 0, 0, 0);
      }
      end();
    }
    for (int fl = 0; fl <= F_SAFE; fl += F_SAFE)
      for (int shape = 0; shape < 2; shape++) {
        begin("neg", IR_NEG, ty, fl + shape);
        a = in(ty);
        out(shaped(shape, IR_NEG, ty, ty, a, 0, 0, 0, fl));
        end();
      }
    // Shifts, with counts of several types.
    static const uint8_t COUNT[] = {T_I64, T_U8, T_I32, T_U16, T_I8};
    for (int op = IR_SHL; op <= IR_SHR; op++)
      for (int fl = 0; fl <= F_SAFE; fl += F_SAFE) {
        for (int k = 0; k < 6; k++) {
          int cty = k == 5 ? ty : COUNT[k];
          begin("shift", op, ty, fl * 10 + k);
          a = in(ty), b = in_small(cty);
          if (k & 1) b = in(cty);
          out(shaped(k == 2, op, ty, ty, a, b, 0, 0, fl));
          end();
        }
        for (int k = 0; k < 5; k++) {
          begin("shiftimm", op, ty, fl * 10 + k);
          a = in(ty);
          out(shaped(0, op, ty, ty, a, (uint32_t)(k == 4 ? ty_size(ty) * 8 - 1 : some_imm() & 63), 0, 0, fl | F_IMM));
          end();
        }
      }
  }
  for (int t = 0; t < 9; t++) {
    int ty = t < 8 ? INTS[t] : T_BOOL;
    begin("bits", IR_AND, ty, 0);
    uint32_t a = in(ty), b = in(ty);
    for (int op = IR_AND; op <= IR_XOR; op++) {
      out(op2(F, op, ty, a, b));
      for (int k = 0; k < 3; k++) out(op2i(F, op, ty, a, some_imm()));
    }
    out(op2(F, IR_NOT, ty, a, 0));
    static const uint8_t COUNTING[] = {IR_CLZ, IR_CTZ, IR_POPCNT};
    for (int k = 0; k < 3; k++) {
      uint32_t d = vreg(F, T_I64);
      ins(F, COUNTING[k], ty, d, a, 0, 0);
      out(d);
    }
    end();
  }
  begin("mulhi", IR_MULHI, T_U64, 0);
  uint32_t a = in(T_U64), b = in(T_U64);
  out(op2(F, IR_MULHI, T_U64, a, b));
  end();
}

static void compare_cases(void) {
  for (int ty = 0; ty < T_COUNT; ty++) {
    bool fp = ty_is_float(ty);
    begin("cmp", IR_CMP, ty, 0);
    uint32_t a = in(ty), b = in(ty);
    for (int cc = 0; cc < 6; cc++) {
      uint32_t d = vreg(F, T_BOOL);
      with_x(ins(F, IR_CMP, ty, d, a, b, 0), cc);
      out(d);
    }
    for (int k = 0; k < 12 && !fp && ty != T_PTR; k++) {
      uint32_t d = vreg(F, T_BOOL);
      flag(with_x(ins(F, IR_CMP, ty, d, a, (uint32_t)some_imm(), 0), k % 6), F_IMM);
      out(d);
    }
    end();
    for (int fl = 0; fl <= F_NOT; fl += F_NOT) { // branches, with and without hints
      begin("jcc", IR_JCC, ty, fl);
      a = in(ty), b = in(ty);
      for (int k = 0; k < 18; k++) {
        if (k >= 6 && (fp || ty == T_PTR)) break;
        uint32_t d = vreg(F, T_I64), l = label(F);
        ins(F, IR_ICONST, T_I64, d, 0, 100 + (uint32_t)k, 0);
        int hint = k % 3 == 1 ? F_LIKELY : k % 3 == 2 ? F_UNLIKELY : 0;
        if (k < 6)
          flag(jcc(F, ty, a, k, b, l), fl | hint);
        else
          flag(jcci(F, ty, a, k % 6, some_imm(), l), fl | hint);
        ins(F, IR_ICONST, T_I64, d, 0, 7, 0);
        place(F, l);
        out(d);
      }
      end();
    }
    if (!fp) {
      begin("jnz", IR_JNZ, ty, 0);
      a = in(ty);
      for (int k = 0; k < 2; k++) {
        uint32_t d = vreg(F, T_I64), l = label(F);
        ins(F, IR_ICONST, T_I64, d, 0, 100, 0);
        ins(F, k ? IR_JNZ : IR_JZ, ty, 0, a, 0, l);
        ins(F, IR_ICONST, T_I64, d, 0, 7, 0);
        place(F, l);
        out(d);
      }
      end();
    }
    begin("sel", IR_SEL, ty, 0);
    a = in(T_BOOL), b = in(ty);
    uint32_t c = in(ty), d = vreg(F, ty), m = vreg(F, ty);
    ins(F, IR_SEL, ty, d, a, b, c);
    ins(F, IR_MOV, ty, m, d, 0, 0);
    out(d), out(m);
    end();
  }
}

static void cast_cases(void) {
  for (int from = 0; from < T_COUNT; from++)
    for (int to = 0; to < T_COUNT; to++) {
      if (from == T_PTR || to == T_PTR) continue;
      static const uint8_t FL[] = {0, F_SAFE, F_WRAP};
      for (int k = 0; k < 4; k++) {
        begin("cast", IR_CAST, from, to * 10 + k);
        uint32_t a = in(from);
        out(shaped(k == 3, IR_CAST, to, to, a, 0, 0, from, FL[k % 3]));
        end();
      }
      if (from >= T_BOOL && to >= T_BOOL && from != T_F64 && to != T_F64) continue;
      begin("as", IR_BITS, from, to); // the same 64 bits under another type
      uint32_t a = in(from), d = vreg(F, to);
      with_x(ins(F, IR_BITS, to, d, a, 0, 0), from);
      out(d);
      end();
    }
}

static void float_cases(void) {
  for (int ty = T_F64; ty <= T_F32; ty++)
    for (int fl = 0; fl <= F_RELAX; fl += F_RELAX) {
      begin("float", IR_FADD, ty, fl);
      uint32_t a = in(ty), b = in(ty), c = in(ty);
      for (int op = IR_FADD; op <= IR_FTRUNC; op++) {
        uint32_t d = vreg(F, ty);
        flag(ins(F, op, ty, d, a, b, c), fl);
        out(d);
      }
      out(op2(F, IR_FADD, ty, a, fconst(F, ty, 0.1)));
      out(op2(F, IR_FMUL, ty, fconst(F, ty, -2.5), b));
      end();
    }
}

static void memory_cases(void) {
  for (int ty = 0; ty < T_COUNT; ty++) {
    begin("mem", IR_LD, ty, 0);
    uint32_t a = in(ty), i = in_small(T_I64), j = in_small(T_I32), k = in_small(T_I8);
    uint32_t base = vreg(F, T_PTR);
    flag(ins(F, IR_LEA, T_PTR, base, P, 1, (MEM + 6) * 8), F_IMM);
    store_at(F, ty, base, -8, a);
    out(load_at(F, ty, base, -8));
    ins(F, IR_STX, ty, 0, base, i, a);
    out(op2(F, IR_LDX, ty, base, i));
    out(op2(F, IR_LDX, ty, base, j));
    out(op2(F, IR_LDX, ty, base, k));
    out(op2i(F, IR_LDX, ty, base, -2));
    flag(ins(F, IR_STX, ty, 0, base, 5, a), F_IMM);
    static const int32_t SCALE[] = {1, 8, 3, -4, 0};
    for (int s = 0; s < 5; s++) {
      uint32_t p = vreg(F, T_PTR);
      ins(F, IR_LEA, T_PTR, p, base, s & 1 ? j : i, (uint32_t)SCALE[s]);
      with_x(ins(F, IR_ST, ty, 0, p, a, 16), 1 + s % 2 * 0); // one class throughout: these do overlap
      out(load_at(F, T_U16, p, 16));
    }
    end();
  }
  begin("prefetch", IR_PREFETCH, T_PTR, 0); // of anything: it must not fault
  uint32_t wild = in(T_PTR);
  ins(F, IR_PREFETCH, 0, 0, P, 0, 256), ins(F, IR_PREFETCH, 0, 0, wild, 0, 0),
      ins(F, IR_PREFETCH, 0, 0, wild, 0, (uint32_t)-64);
  out(wild);
  end();
  for (int t = 0; t < 8; t++) {
    begin("bound", IR_BOUND, INTS[t], 0);
    uint32_t a = in(INTS[t]), b = in(INTS[t]);
    ins(F, IR_BOUND, 0, 0, a, b, 0);
    out(a);
    end();
    begin("boundimm", IR_BOUND, INTS[t], 0);
    a = in(INTS[t]);
    flag(ins(F, IR_BOUND, 0, 0, a, 100, 0), F_IMM);
    out(a);
    end();
  }
  for (int kind = 1; kind < TRAP_COUNT; kind++) {
    begin("trapif", IR_TRAPIF, T_BOOL, kind);
    uint32_t a = in(T_BOOL), l = label(F);
    ins(F, IR_TRAPIF, 0, 0, a, 0, (uint32_t)kind);
    a = in(T_BOOL);
    ins(F, IR_JZ, T_BOOL, 0, a, 0, l);
    F->line++;
    ins(F, IR_TRAP, 0, 0, 0, 0, (uint32_t)kind);
    place(F, l);
    out(a);
    end();
  }
}

static void runtime_cases(void) {
  begin("text", IR_RT, T_PTR, 0);
  uint32_t a = in(T_I64), b = in(T_U64), c = in(T_F64), base = vreg(F, T_PTR), q = vreg(F, T_PTR);
  flag(ins(F, IR_LEA, T_PTR, base, P, 1, MEM * 8), F_IMM);
  flag(ins(F, IR_LEA, T_PTR, q, P, 1, (MEM + 12) * 8), F_IMM);
  rt0(F, RT_fill, ARGS(base, iconst(F, T_U8, 'x'), iconst(F, T_I64, 96)));
  uint32_t n = rt1(F, RT_fmt_int, T_I64, ARGS(base, a)), m = rt1(F, RT_fmt_uint, T_I64, ARGS(q, b));
  out(n), out(m);
  out(rt1(F, RT_str_eq, T_BOOL, ARGS(base, n, q, m)));
  out(rt1(F, RT_str_cmp, T_I64, ARGS(base, n, q, m)));
  out(rt1(F, RT_str_hash, T_U64, ARGS(base, n)));
  out(rt1(F, RT_str_find, T_I64, ARGS(base, n, q, iconst(F, T_I64, 1))));
  uint32_t two[2] = {vreg(F, T_I64), vreg(F, T_BOOL)};
  calls(F, IR_RT, RT_parse_int, ARGS(base, n), two, 2);
  out(two[0]), out(two[1]);
  rt0(F, RT_copy, ARGS(q, base, iconst(F, T_I64, 24)));
  uint32_t q3 = vreg(F, T_PTR);
  flag(ins(F, IR_LEA, T_PTR, q3, q, 3, 1), F_IMM);
  rt0(F, RT_move, ARGS(q3, q, iconst(F, T_I64, 24)));
  n = rt1(F, RT_fmt_f64, T_I64, ARGS(base, c));
  out(n);
  uint32_t fl[2] = {vreg(F, T_U64), vreg(F, T_BOOL)};
  calls(F, IR_RT, RT_parse_f64, ARGS(base, n), fl, 2);
  out(fl[1]);
  end();
}

#include "random.h"
#include "nests.h"
#include "jams.h"
#include "signs.h"
#include "vectors.h"

// To shrink a failing program: HUZ_TEST_CUT="i j ..." makes these instructions of the last case harmless.
// A result becomes 0; what has none goes, unless it is part of the structure.
static bool cuttable(const Ins *n, const Ins *next) {
  switch (n->op) {
  case IR_NOP:
  case IR_LABEL:
  case IR_LOOP:
  case IR_ENDLOOP:
  case IR_JMP:
  case IR_RET:
  case IR_SWITCH:
  case IR_TRAP:
  case IR_CALL: return false;
  case IR_JCC:
  case IR_JNZ:
  case IR_JZ: return next->op != IR_ENDLOOP;
  case IR_RT: return n->c >> 16 == 0;
  case IR_ICONST:
  case IR_FCONST: return n->b | n->c;
  default: return true;
  }
}

static void cut_instructions(void) {
  const char *s = getenv("HUZ_TEST_CUT");
  Ins *code = ncases ? mb->m.funcs[cases[ncases - 1].fi]->code : NULL;
  for (char *end; s && code; s = end) {
    unsigned long i = strtoul(s, &end, 10);
    if (end == s) return;
    Ins *n = &code[i];
    if (!cuttable(n, n + 1)) continue;
    int ty = n->ty;
    switch (n->op) {
    case IR_ST:
    case IR_STX:
    case IR_BOUND:
    case IR_TRAPIF:
    case IR_JCC:
    case IR_JNZ:
    case IR_JZ:
    case IR_RT:
    case IR_GROW:
    case IR_DEL:
    case IR_PREFETCH: *n = (Ins){.op = IR_NOP}; continue;
    case IR_CMP: ty = T_BOOL; break;
    case IR_CLZ:
    case IR_CTZ:
    case IR_POPCNT: ty = T_I64; break;
    default: break;
    }
    *n = (Ins){.op = ty_is_float(ty) ? IR_FCONST : IR_ICONST, .ty = (uint8_t)ty, .dst = n->dst, .line = n->line};
  }
}

// HUZ_TEST_RANDOM="<seed> <count>" replaces everything by that many random programs, HUZ_TEST_NESTS and
// HUZ_TEST_JAMS by random nests of loops, HUZ_TEST_SIGNS by programs with many zeros, HUZ_TEST_VECTORS by
// loops over lists. With a third number, only that one is built.
static IrModule *make_module(void) {
  mb = mb_new();
  Fn *main = fn_new(mb, "main", -1);
  const char *random = getenv("HUZ_TEST_RANDOM"), *nests = getenv("HUZ_TEST_NESTS"), *jams = getenv("HUZ_TEST_JAMS"),
             *signs = getenv("HUZ_TEST_SIGNS"), *vectors = getenv("HUZ_TEST_VECTORS");
  if (random || nests || jams || signs || vectors) {
    unsigned count = 100;
    sscanf(random ? random : nests ? nests : jams ? jams : signs ? signs : vectors, "%u %u %u", &rseed, &count, &ronly);
    if (random)
      random_cases(count);
    else if (nests)
      nest_cases(count);
    else if (jams)
      jam_cases(count);
    else if (signs)
      sign_cases(count);
    else
      vector_cases(count);
  } else {
    int_cases();
    compare_cases();
    cast_cases();
    float_cases();
    memory_cases();
    runtime_cases();
    random_cases(60);
    nest_cases(60);
    jam_cases(60);
    sign_cases(200);
    vector_cases(60);
  }
  // main: p = the block, a number in word 0 selects the case
  uint32_t two[2] = {vreg(main, T_PTR), vreg(main, T_I64)};
  uint32_t zero = iconst(main, T_I64, 0);
  calls(main, IR_RT, RT_arg, &zero, 1, two, 2);
  uint32_t which = load_at(main, T_I64, two[0], 0), *lab = malloc(ncases * 4);
  for (uint32_t i = 0; i < ncases; i++) lab[i] = label(main);
  ins(main, IR_SWITCH, T_I64, 0, which, list(main, lab, ncases), ncases);
  for (uint32_t i = 0; i < ncases; i++) {
    place(main, lab[i]);
    calls(main, IR_CALL, cases[i].fi, &two[0], 1, NULL, 0);
    done(main, NOARGS);
  }
  cut_instructions();
  return &mb->m;
}

#ifdef GEN
#include "../../src/llvm.c"
uint8_t g_build_id[16];

int main(int argc, char **argv) { // argv[1]: prefix of the object files, or nothing to see the last case
  char err[1000] = "";
  if (argc == 1) {
    make_module();
    const IrFunc *f = mb->m.funcs[cases[ncases - 1].fi];
    for (uint32_t i = 0; i < f->ncode; i++)
      if (cuttable(&f->code[i], &f->code[i + 1])) printf("%u ", i);
    puts("");
    ir_dump_func(f, stdout);
    return 0;
  }
  LlvmOptions opt = {.opt = 3};
  Pool *p = xzalloc(sizeof *p);
  double t0 = now_ms();
  bool ok = pool_run(p, make_module(), &opt, err, sizeof err);
  size_t text = 0, nests = 0, jams = 0, words = 0, vectors = 0;
  char name[1000], why[100];
  for (uint32_t k = 0; !ok && p->job && k < p->mod.nparts; k++) // to look at what clang does not like
    snprintf(name, sizeof name, "%s.%u.ll", argv[1], k), write_text(name, 0, &p->job[k].em.t, why, sizeof why);
  if (!ok) return puts(err), 1;
  Bytes tables = {0};
  snprintf(name, sizeof name, "%s.%u.o", argv[1], p->mod.nparts);
  if (!compile_tables(p, &tables, err, sizeof err) || !write_exe(name, &tables, err, sizeof err)) return puts(err), 1;
  for (uint32_t k = 0; k < p->mod.nparts; k++) {
    snprintf(name, sizeof name, "%s.%u.ll", argv[1], k);
    write_text(name, 0, &p->job[k].em.t, err, sizeof err);
    text += (size_t)(p->job[k].em.t.p - p->job[k].em.t.base);
    room(&p->job[k].em.t, 1), *p->job[k].em.t.p = 0;
    for (const char *s = p->job[k].em.t.base; (s = strstr(s, ".active = alloca <")); s++) nests++;
    for (const char *s = p->job[k].em.t.base; (s = strstr(s, ".active = alloca i")); s++) words++;
    for (const char *s = p->job[k].em.t.base; (s = strstr(s, "; four rounds")); s++) jams++;
    for (const char *s = p->job[k].em.t.base; (s = strstr(s, " rounds of a loop at once\n  %")); s++) vectors++;
    snprintf(name, sizeof name, "%s.%u.o", argv[1], k);
    if (!write_exe(name, &p->job[k].obj, err, sizeof err)) return puts(err), 1;
  }
  printf("%u cases, %u parts, %zu nests in step (%zu with masks in one number), %zu four rounds at once, %zu loops on "
         "vectors, %zu KB of LLVM IR, %.0f ms\n",
         ncases, p->mod.nparts, nests, words, jams, vectors, text >> 10, now_ms() - t0);
  return 0;
}
#else
#include "../../src/rt.c"
#include "ref.h"
extern void huz_main(void);
extern const char huz_files[];

static uint64_t rnd64(void) { return (uint64_t)rnd32() << 40 ^ (uint64_t)rnd32() << 20 ^ rnd32(); }

static const double DBL[] = {0.0,
                             -0.0,
                             1,
                             -1,
                             0.5,
                             -0.5,
                             1.5,
                             2.5,
                             -2.5,
                             0.1,
                             1e300,
                             -1e300,
                             1e-310,
                             5e-324,
                             3.7,
                             -3.7,
                             126.9,
                             127,
                             127.5,
                             128,
                             -127.5,
                             -128,
                             -128.5,
                             -129,
                             254.9,
                             255,
                             255.5,
                             256,
                             32767,
                             32767.9,
                             32768,
                             -32768,
                             -32768.9,
                             -32769,
                             65535,
                             65535.5,
                             65536,
                             2147483647,
                             2147483647.5,
                             2147483648,
                             -2147483648,
                             -2147483648.9,
                             -2147483649,
                             4294967295,
                             4294967295.5,
                             4294967296,
                             9223372036854774784,
                             9223372036854775808.0,
                             -9223372036854775808.0,
                             -9223372036854777856.0,
                             18446744073709549568.0,
                             18446744073709551616.0,
                             -0.99,
                             INFINITY,
                             -INFINITY,
                             NAN};

enum { NDBL = sizeof DBL / sizeof *DBL, NEDGE = 28 };

// Edge value number i of a type; past the edges, random values of random magnitude.
static uint64_t operand(int ty, bool small, uint32_t i) {
  if (small) return ref_wrap((Int128)(int64_t)(i % 12) - 4, ty);
  if (ty == T_BOOL) return i & 1;
  if (ty_is_float(ty)) {
    double d = i < NDBL ? DBL[i]
               : i & 1  ? (double)(int64_t)rnd64() * ldexp(1, (int)(rnd32() % 80) - 60)
                        : (double)(int)(rnd32() % 2000 - 1000) / 8;
    return ty == T_F64 ? ref_bits_of(d) : ref_bits_of_f((float)d);
  }
  int b = ref_bits(ty);
  if (i < NEDGE) {
    static const int8_t NEAR[] = {0, 1, 2, 3, 7, 10, -1, -2, -3, -10};
    if (i < 10) return ref_wrap(NEAR[i], ty);
    if (i < 13) return ref_wrap(ref_min(ty) + (i - 10), ty);
    if (i < 16) return ref_wrap(ref_max(ty) - (i - 13), ty);
    if (i < 20) return ref_wrap(((Int128)1 << (b / 2)) + (i - 18), ty); // around the square root
    if (i < 24) return ref_wrap(((Int128)1 << (b - 1)) + (i - 22), ty);
    if (i < 26) return ref_wrap(b - 1 + (i - 24), ty);
    return ref_wrap(i == 26 ? 3037000500ll : 46341, ty);
  }
  uint64_t r = rnd64();
  return ref_wrap((Int128)(int64_t)((r << 1) | (r >> 63)) >> rnd32() % 64, ty);
}

// Has somebody written into a free block? Its first word is the address of the next one.
static const char *free_lists(void) {
  for (int k = 0; k < HUZ_CLASSES; k++) {
    int left = 64;
    for (void **p = huz_ctx.free_small[k]; p && left-- > 0; p = *p)
      if ((uintptr_t)p & 15 || (uintptr_t)p >> 48 || (uintptr_t)p < 1ull << 32)
        return "a list of free blocks is broken";
  }
  return NULL;
}

static bool same_word(const Case *c, uint32_t w, uint64_t a, uint64_t b) {
  if (a == b) return true;
  if (w >= MEM) { // one f64 or two f32, perhaps
    bool low = (uint32_t)a == (uint32_t)b || (isnan(ref_f((uint32_t)a, T_F32)) && isnan(ref_f((uint32_t)b, T_F32)));
    bool high = a >> 32 == b >> 32 || (isnan(ref_f(a >> 32, T_F32)) && isnan(ref_f(b >> 32, T_F32)));
    return (low && high) || (isnan(ref_f(a, T_F64)) && isnan(ref_f(b, T_F64)));
  }
  if (w < OUT) return false;
  if (c->fout >> (w - OUT) & 1) return isnan(ref_f(a, T_F64)) && isnan(ref_f(b, T_F64));
  if (c->fout32 >> (w - OUT) & 1) return isnan(ref_f(a, T_F32)) && isnan(ref_f(b, T_F32));
  return false;
}

int main(int argc, char **argv) {
  // Random operands for each case; every how many of the edge values; the only case to run; talk about each run.
  uint32_t extra = argc > 1 ? (uint32_t)atoi(argv[1]) : 300, step = argc > 2 ? (uint32_t)atoi(argv[2]) : 1,
           just = argc > 3 ? (uint32_t)atoi(argv[3]) : ~0u;
  bool talk = argc > 4;
  IrModule *m = make_module();
  huz_rt_init(argc, argv, huz_files);
  static uint64_t mine[WORDS + 1], theirs[WORDS + 1];
  char *args[1] = {(char *)mine};
  g_argc = 1, g_argv = args;
  static jmp_buf jb;
  huz_test_jmp = &jb;
  static uint64_t runs, traps, undefined, bad;
  for (uint32_t ci = 0; ci < ncases; ci++) {
    const Case *c = &cases[ci];
    if (just != ~0u && ci != just) continue;
    bool fp0 = ty_is_float(c->inty[0]);
    uint32_t edge0 = fp0 ? NDBL : NEDGE, edge1 = ty_is_float(c->inty[1]) ? NDBL : NEDGE;
    uint32_t pairs = c->nin == 0 ? 1 : c->nin == 1 ? edge0 : edge0 * edge1, n = pairs + (c->nin ? extra : 0);
    volatile uint32_t endless = 0; // runs that the interpreter gave up: take fewer of them
    for (volatile uint32_t i = 0; i < n; i += endless > 6 ? 16 * step + 1 : step) {
      memset(theirs, 0, sizeof theirs);
      theirs[0] = ci;
      for (uint32_t k = 0; k < c->nin; k++) {
        uint32_t ix = i >= pairs ? 1000 + rnd32() % 1000 : k == 0 ? i % edge0 : k == 1 ? i / edge0 : rnd32() % edge0;
        theirs[1 + k] = operand(c->inty[k], c->small[k], ix);
      }
      for (uint32_t k = MEM; k < WORDS; k++) theirs[k] = 0x0101010101010101ull * (k & 1); // valid bools
      memcpy(mine, theirs, sizeof mine);
      ref.trap = 0, ref.fuel = 1 << 20;
      uint64_t block = (uint64_t)theirs;
      if (!setjmp(ref.stop)) ref_call(m, c->fi, &block, NULL);
      endless += ref.trap == REF_FUEL;
      if (ref.trap < 0) {
        undefined++;
        continue;
      } // or too long
      char want[200] = "", got[600] = "";
      if (ref.trap)
        snprintf(want, sizeof want, "%s at %s:%u", TRAP_TEXT[ref.trap], ref.line >> 22 ? "lib.huz" : "test.huz",
                 ref.line & 0x3fffff),
            traps++;
      if (talk)
        fprintf(stderr, "%s(%llx, %llx, %llx, %llx): %s\n", m->funcs[c->fi]->name, theirs[1], theirs[2], theirs[3],
                theirs[4], want);
      if (!setjmp(jb)) {
        huz_main();
        const char *broken = free_lists();
        if (broken) return printf("FAIL %s: %s\n", m->funcs[c->fi]->name, broken), 1;
      } else {
        memcpy(got, huz_test_message, sizeof huz_test_message);
        // A program that stops need not leave the lists of free blocks in order: nobody sees them again.
        memset(huz_ctx.free_small, 0, sizeof huz_ctx.free_small);
      }
      runs++;
      bool ok = !strcmp(want, got);
      uint32_t w = 0;
      if (ok && !ref.trap)
        for (; w < WORDS && (ok = same_word(c, w, mine[w], theirs[w])); w++) {
        }
      if (ok) continue;
      if (bad++ < 25)
        printf("FAIL %s(%llx, %llx, %llx, %llx): want %s%llx got %s%llx (word %u)\n", m->funcs[c->fi]->name, theirs[1],
               theirs[2], theirs[3], theirs[4], want, ref.trap ? 0 : theirs[w], got, ref.trap ? 0 : mine[w], w);
    }
  }
  printf("ops: %u cases, %llu runs (%llu traps, %llu skipped as undefined), %llu failures\n", ncases, runs, traps,
         undefined, bad);
  return bad != 0;
}
#endif
