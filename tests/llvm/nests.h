// nests.h - random loops around loops for ops.c, of the kind that src/llvm_lanes.h runs eight rounds at a
// time: a round computes with inner loops, and then stores and adds up. Most of them qualify, and the
// others test that the rule sees why they do not: the body moves the counter, an inner loop needs a sum of
// the rounds before, or reads what they store. Uses the helpers of random.h.
enum { NV = 3 };

static uint32_t nvar[T_COUNT][NV]; // set in every round and different in each
static uint32_t nuni[T_COUNT][NV]; // set in every round, mostly to the same
static uint32_t ngiven[T_COUNT][NV], nsum[T_COUNT][2], nread, nwrite, nhelper[8], nnhelper;
static uint32_t ncounter; // the counter of the nest
static bool ncommits;     // results may only go to the sums

// What the rule must refuse. A nest does at most one of these, and its results show it if the rule does not.
static enum {
  ODD_NONE,
  ODD_READ_SUM,
  ODD_WRITE_SUM,
  ODD_SAME_MEMORY,
  ODD_ANY_LOAD,
  ODD_ANY_STORE,
  ODD_COUNTER,
  ODD_LATE_COUNTER,
  ODD_COUNT
} nodd;

static uint8_t nty[7]; // the types this program uses: some integers, then f64, f32, bool
static int nbudget, ndepth;

static struct {
  uint32_t brk, cont;
} nloop[4];

static int nnloop;

static int nint(void) { return nty[rnd(4)]; }

static uint32_t npick(int ty, bool same) {
  if (nodd == ODD_READ_SUM && !ncommits && rnd(6) == 0) return nsum[ty][rnd(2)];
  return same || rnd(5) == 0 ? nuni[ty][rnd(NV)] : nvar[ty][rnd(NV)];
}

static uint32_t nto(int ty, bool same) {
  if (nodd == ODD_WRITE_SUM && !ncommits && rnd(6) == 0) return nsum[ty][rnd(2)];
  return same ? nuni[ty][rnd(NV)] : nvar[ty][rnd(NV)];
}

static uint32_t ncond(bool same) {
  int ty = rnd(3) ? nint() : nty[4 + rnd(2)];
  uint32_t d = ncommits || rnd(3) ? vreg(F, T_BOOL) : nto(T_BOOL, same);
  if (!ty_is_float(ty) && rnd(3))
    flag(with_x(ins(F, IR_CMP, ty, d, npick(ty, same), (uint32_t)(rnd(3) ? (int32_t)rnd(40) : some_imm()), 0),
                (int)rnd(6)),
         F_IMM);
  else
    with_x(ins(F, IR_CMP, ty, d, npick(ty, same), npick(ty, same), 0), (int)rnd(6));
  return d;
}

static void njump_if(uint32_t to, bool same) {
  static const uint8_t HINT[] = {0, 0, F_LIKELY, F_UNLIKELY};
  int ty = rnd(3) ? nint() : nty[4 + rnd(2)], fl = HINT[rnd(4)] | (rnd(3) ? 0 : F_NOT);
  if (rnd(3) == 0)
    flag(ins(F, rnd(2) ? IR_JNZ : IR_JZ, T_BOOL, 0, rnd(3) ? ncond(same) : npick(T_BOOL, same), 0, to), fl & ~F_NOT);
  else if (!ty_is_float(ty) && rnd(3))
    flag(jcci(F, ty, npick(ty, same), (int)rnd(6), rnd(4) ? (int32_t)rnd(30) : some_imm(), to), fl);
  else
    flag(jcc(F, ty, npick(ty, same), (int)rnd(6), npick(ty, same), to), fl);
}

static void nuniform(void) { // operations that the lanes cannot do each on its own
  int ty = nint(), k = (int)rnd(12);
  uint32_t a = npick(ty, true), b = npick(ty, true), d = nto(ty, true);
  if (k < 3)
    ins(F, k == 0 ? IR_CLZ : k == 1 ? IR_CTZ : IR_POPCNT, ty, nto(T_I64, true), a, 0, 0);
  else if (k == 3)
    ins(F, IR_NEG, ty, d, a, 0, 0);
  else if (k == 4)
    with_x(flag(ins(F, IR_CAST, ty, d, npick(T_F64, true), 0, 0), rnd(4) ? F_WRAP : 0), T_F64);
  else if (k == 5)
    ins(F, rnd(2) ? IR_DIV : IR_REM, ty, d, a, b, 0);
  else if (k == 6)
    ins(F, rnd(2) ? IR_SHL : IR_SHR, ty, d, a, op2i(F, IR_AND, ty, b, rnd(4) ? 7 : 15), 0);
  else if (k == 7)
    ins(F, IR_ADDF + (int)rnd(3), ty, d, a, b, nto(T_BOOL, true));
  else if (k == 8)
    with_x(ins(F, IR_BITS, T_F64, nto(T_F64, true), npick(T_I64, true), 0, 0), T_I64);
  else if (k == 9)
    with_x(ins(F, IR_BITS, T_I64, nto(T_I64, true), npick(T_F64, true), 0, 0), T_F64);
  else if (k == 10 && nread)
    with_x(ins(F, IR_LD, T_F64, nto(T_F64, true), nread, 0, rnd(8) * 8), 1);
  else
    flag(ins(F, rnd(2) ? IR_ADD : IR_SUB, ty, d, op2i(F, IR_AND, ty, a, 63), 1 + rnd(9), 0), F_IMM | F_SAFE);
}

static void narith(bool same) {
  if (same && rnd(3) == 0) return nuniform();
  static const uint8_t WRAPPING[] = {IR_ADDW, IR_SUBW, IR_MULW, IR_AND, IR_OR, IR_XOR};
  static const uint8_t FLOATS[] = {IR_FADD, IR_FSUB, IR_FMUL,  IR_FMA,    IR_FMS,   IR_FDIV,
                                   IR_FNEG, IR_FABS, IR_FSQRT, IR_FFLOOR, IR_FCEIL, IR_FTRUNC};
  int ty = nint(), k = (int)rnd(20);
  uint32_t a = npick(ty, same), b = npick(ty, same), d = nto(ty, same);
  if (k < 4) {
    int op = WRAPPING[rnd(6)];
    if (rnd(2))
      flag(ins(F, op, ty, d, a, (uint32_t)some_imm(), 0), F_IMM);
    else
      ins(F, op, ty, d, a, b, 0);
  } else if (k < 8) { // checked, on numbers that are mostly small
    static const uint8_t CHECKED[] = {IR_ADD, IR_SUB, IR_MUL, IR_ADD, IR_DIV, IR_REM};
    int op = CHECKED[rnd(6)];
    bool imm = rnd(3), wide = ty_size(ty) == 8 && op == IR_MUL; // whose result needs 128 bits
    if (rnd(4) || (wide && rnd(16))) a = op2i(F, IR_AND, ty, a, rnd(3) ? 127 : 100000);
    if (!imm && (op == IR_DIV || op == IR_REM)) op = IR_ADD;
    if (!imm && wide && rnd(16)) b = op2i(F, IR_AND, ty, b, rnd(3) ? 63 : INT32_MAX);
    if (imm)
      flag(ins(F, op, ty, d, a, 1 + rnd(9), 0), F_IMM | (rnd(4) ? 0 : F_SAFE));
    else
      ins(F, op, ty, d, a, b, 0);
  } else if (k == 8) {
    flag(ins(F, rnd(2) ? IR_SHL : IR_SHR, ty, d, a, rnd((uint32_t)ty_size(ty) * 8), 0), F_IMM);
  } else if (k == 9) {
    ins(F, IR_SEL, ty, d, rnd(2) ? ncond(same) : npick(T_BOOL, same), a, b);
  } else if (k == 10) {
    int to = nint();
    bool wrap = rnd(4);
    if (rnd(3) == 0 || (!wrap && rnd(8))) a = op2i(F, IR_AND, ty, a, 63);
    with_x(flag(ins(F, IR_CAST, to, nto(to, same), a, 0, 0), wrap ? F_WRAP : 0), ty);
  } else if (k == 11) {
    ins(F, IR_MOV, ty, d, a, 0, 0);
  } else if (k == 12) {
    if (rnd(3))
      ins(F, rnd(2) ? IR_AND : IR_XOR, T_BOOL, nto(T_BOOL, same), npick(T_BOOL, same), npick(T_BOOL, same), 0);
    else
      ins(F, IR_NOT, T_BOOL, nto(T_BOOL, same), npick(T_BOOL, same), 0, 0);
  } else if (k == 13 && rnd(3) == 0) { // may fail
    uint32_t t = op2i(F, IR_AND, ty, a, 63);
    if (rnd(2))
      flag(ins(F, IR_BOUND, 0, 0, t, 60 + rnd(5), 0), F_IMM);
    else {
      uint32_t c = vreg(F, T_BOOL);
      flag(with_x(ins(F, IR_CMP, ty, c, t, 63, 0), CC_EQ), F_IMM);
      ins(F, IR_TRAPIF, 0, 0, c, 0, TRAP_NONE);
    }
  } else {
    ty = nty[4 + rnd(2)];
    uint32_t f = nto(ty, same);
    if (rnd(5) == 0) {
      int from = rnd(5) ? nint() : nty[4 + rnd(2)];
      with_x(ins(F, IR_CAST, ty, f, npick(from, same), 0, 0), from);
    } else {
      ins(F, FLOATS[rnd(rnd(4) ? 6 : 12)], ty, f, npick(ty, same), npick(ty, same), npick(ty, same));
    }
  }
}

static void nendless(uint32_t x) { // a loop that never ends in one round; that round may not be reached
  uint32_t top = label(F), out = label(F);
  int32_t which = (int32_t)rnd(24);
  uint32_t k = iconst(F, T_I64, 0), j = iconst(F, T_I64, 0), form = rnd(3), cont = label(F);
  ins(F, IR_LOOP, 0, 0, 0, 0, 0);
  place(F, top);
  flag(ins(F, IR_ADDW, T_I64, k, k, 1, 0), F_IMM);
  if (form == 0) {
    jcci(F, T_I64, x, CC_NE, which, out), jmp(F, top);
  } else if (form == 1) {
    jcci(F, T_I64, x, CC_EQ, which, top);
  } else {
    jcci(F, T_I64, x, CC_EQ, which, cont);
    flag(ins(F, IR_ADD, T_I64, j, j, 1, 0), F_IMM | F_SAFE);
    place(F, cont);
    jcci(F, T_I64, j, CC_LT, 3, top);
  }
  ins(F, IR_ENDLOOP, 0, 0, 0, 0, 0);
  place(F, out);
  ins(F, IR_MOV, T_I64, nto(T_I64, false), k, 0, 0);
}

static void nstatement(void);

static void nbody(int n) {
  ndepth++;
  while (n-- > 0 && nbudget > 0) nstatement();
  ndepth--;
}

static void ninner(void) {
  uint32_t top = label(F), cont = label(F), test = label(F), out = label(F), slow = label(F), i = vreg(F, T_I64),
           end = 0;
  int form = (int)rnd(5), limit = 1 + (int)rnd(nnloop ? 5 : 12), copies = rnd(4) == 0 && form < 2 ? 2 : 1;
  bool same = rnd(3); // all lanes take the same number of steps, unless one breaks
  static const int64_t FAR[] = {0x7ffffffc, 0x7ffffffe, 0x80000000, -0x80000003ll, 0xfffffffe, 0x7ffffffffffffff0};
  int64_t from = form < 2 && rnd(6) == 0 ? FAR[rnd(6)] : 0; // the counter starts here
  if (form < 2 && rnd(2)) {
    int ty = nint();
    end = vreg(F, T_I64);
    uint32_t t = op2i(F, IR_AND, ty, npick(ty, same), 7);
    if (ty == T_I64)
      ins(F, IR_MOV, T_I64, end, t, 0, 0);
    else
      with_x(ins(F, IR_CAST, T_I64, end, t, 0, 0), ty);
  } else if (from) {
    end = iconst(F, T_I64, limit);
  }
  if (from) ins(F, IR_ADD, T_I64, end, end, iconst(F, T_I64, from), 0);
  if (copies == 2) njump_if(slow, rnd(4));
  for (int copy = 0; copy < copies; copy++) {
    if (copy) jmp(F, out), place(F, slow), top = label(F), cont = label(F), test = label(F);
    ins(F, IR_ICONST, T_I64, i, 0, (uint32_t)from, (uint32_t)((uint64_t)from >> 32));
    if (form == 0) { // the test comes first
      if (end) jcc(F, T_I64, i, CC_GE, end, out);
      ins(F, IR_LOOP, 0, 0, copy == 1, 0, 0);
    } else {
      ins(F, IR_LOOP, 0, 0, copy == 1, 0, 0);
      if (form == 1) jmp(F, test);
    }
    place(F, top);
    nloop[nnloop].brk = out, nloop[nnloop++].cont = cont;
    if (rnd(2)) with_x(flag(ins(F, IR_CAST, nty[1], nto(nty[1], true), i, 0, 0), F_WRAP), T_I64);
    if (rnd(from ? 1 : 4) == 0)
      flag(ins(F, rnd(2) ? IR_ADDW : IR_MULW, T_I64, nto(T_I64, rnd(2)), i, 1 + rnd(3), 0), F_IMM);
    if (rnd(2)) { // read something that is the same for all rounds
      int ty = rnd(2) ? T_F64 : nint();
      uint32_t ix = op2i(F, IR_AND, T_I64, i, 7);
      if (rnd(2)) flag(ins(F, IR_BOUND, 0, 0, ix, 8, 0), F_IMM);
      if (nodd == ODD_SAME_MEMORY || nodd == ODD_ANY_LOAD)
        with_x(ins(F, IR_LDX, ty, nto(ty, false), nwrite, ix, 0), nodd == ODD_ANY_LOAD ? 0 : 2);
      else
        with_x(ins(F, IR_LDX, ty, nto(ty, rnd(2)), nread, ix, 0), 1);
    }
    if (rnd(3)) njump_if(out, rnd(4) == 0);
    nbody(1 + (int)rnd(4));
    if (rnd(4) == 0) njump_if(rnd(2) ? cont : out, false);
    nbody(1 + (int)rnd(2));
    nnloop--;
    place(F, cont);
    flag(ins(F, IR_ADD, T_I64, i, i, 1, 0), F_IMM | (rnd(2) ? F_SAFE : 0));
    if (form == 1) place(F, test);
    if (form < 2) {
      if (end)
        jcc(F, T_I64, i, CC_LT, end, top);
      else
        jcci(F, T_I64, i, CC_LT, limit, top);
    } else if (form == 2) { // while (cond), and a limit
      jcci(F, T_I64, i, CC_GE, limit, out);
      njump_if(top, false);
    } else if (form == 3) {
      jcci(F, T_I64, i, CC_GE, limit, out);
      jmp(F, top);
    } else {
      njump_if(out, false);
      jcci(F, T_I64, i, CC_NE, limit, top);
    }
    ins(F, IR_ENDLOOP, 0, 0, 0, 0, 0);
  }
  place(F, out);
  if (rnd(3) == 0) with_x(flag(ins(F, IR_CAST, nty[2], nto(nty[2], false), i, 0, 0), F_WRAP), T_I64);
  if (rnd(from ? 2 : 6) == 0) ins(F, IR_MOV, T_I64, nto(T_I64, false), i, 0, 0);
}

// The lanes leave a loop at different times, and all that is left of it are counters: then the masks and the
// counters are whole numbers. Those end at the limits of what fits into 8 and 16 bits, or one above.
static void nescape(uint32_t x) {
  static const int32_t TOP[] = {255, 255, 256, 65535, 65535, 65536, 127, 32768};
  uint32_t top = label(F), out = label(F), i = vreg(F, T_I64), j = vreg(F, T_I64), steps = 1 + rnd(20), odd = rnd(12);
  int32_t last = rnd(4) ? TOP[rnd(8)] : 1 + (int32_t)rnd(300), by = rnd(3) ? last / (int32_t)steps : 1,
          from = last - by * (int32_t)steps;
  if (by == 0) by = 1, from = 0, last = (int32_t)steps;
  if (from < 0 || odd == 0) from = -(int32_t)rnd(3), last = from + by * (int32_t)steps;
  int ty = nty[4 + rnd(2)];
  uint32_t a = vreg(F, ty), b = vreg(F, ty), c = vreg(F, T_BOOL), start = rnd(2) ? npick(ty, false) : 0;
  if (!start) with_x(ins(F, IR_CAST, ty, start = vreg(F, ty), x, 0, 0), T_I64);
  ins(F, IR_MOV, ty, a, start, 0, 0), ins(F, IR_MOV, ty, b, npick(ty, true), 0, 0);
  with_x(flag(ins(F, IR_CMP, T_I64, c, x, 5, 0), F_IMM), CC_LT);
  ins(F, IR_ICONST, T_I64, i, 0, (uint32_t)from, from < 0 ? ~0u : 0), ins(F, IR_ICONST, T_I64, j, 0, rnd(3), 0);
  ins(F, IR_LOOP, 0, 0, 0, 0, 0);
  place(F, top);
  for (uint32_t n = 1 + rnd(3); n-- > 0;) {
    ins(F, IR_FMUL, ty, b, a, b, 0), ins(F, rnd(2) ? IR_FADD : IR_FSUB, ty, a, a, rnd(2) ? b : start, 0);
    if (rnd(3) == 0) ins(F, rnd(2) ? IR_XOR : IR_AND, T_BOOL, c, c, ncond(false), 0);
    if (rnd(8) == 0) ins(F, IR_NOT, T_BOOL, c, c, 0, 0);
    if (rnd(8) == 0) ins(F, IR_SEL, T_BOOL, c, ncond(false), c, npick(T_BOOL, rnd(2)));
    uint32_t stay = label(F), kind = rnd(5);
    uint32_t limit = fconst(F, ty, (double)(1 + rnd(200)));
    if (kind == 0)
      with_x(ins(F, IR_JCC, ty, 0, a, limit, out), CC_GT);
    else if (kind == 1)
      flag(with_x(ins(F, IR_JCC, ty, 0, a, limit, stay), CC_GT), F_NOT), jmp(F, out), place(F, stay);
    else if (kind == 2)
      ins(F, rnd(2) ? IR_JNZ : IR_JZ, T_BOOL, 0, c, 0, out);
    else if (kind == 3)
      jcci(F, T_I64, x, CC_EQ, (int32_t)rnd(24), out);
    if (rnd(12) == 0) { // may fail
      uint32_t t = vreg(F, T_BOOL);
      with_x(ins(F, IR_CMP, ty, t, a, fconst(F, ty, 1e6), 0), CC_GT), ins(F, IR_TRAPIF, 0, 0, t, 0, TRAP_NONE);
    }
    if (rnd(4) == 0) flag(ins(F, IR_ADD, T_I64, j, j, 1 + rnd(40), 0), F_IMM);
  }
  if (odd == 1) ins(F, IR_MOV, T_F64, nto(T_F64, false), ty == T_F64 ? a : npick(T_F64, false), 0, 0);
  flag(ins(F, IR_ADD, T_I64, i, i, (uint32_t)by, 0), F_IMM | (rnd(2) ? F_SAFE : 0));
  jcci(F, T_I64, i, CC_LT, last - (rnd(3) ? 0 : by - 1), top);
  ins(F, IR_ENDLOOP, 0, 0, 0, 0, 0);
  place(F, out);
  ins(F, IR_MOV, T_I64, nto(T_I64, false), i, 0, 0);
  if (rnd(2)) ins(F, IR_MOV, T_I64, nto(T_I64, false), j, 0, 0);
  if (rnd(2)) ins(F, IR_MOV, T_BOOL, nto(T_BOOL, false), c, 0, 0);
}

static void nskip(void) { // some rounds leave out the next one
  int ty = F->f.vty[ncounter];
  uint32_t skip = label(F);
  njump_if(skip, false);
  flag(ins(F, IR_ADD, ty, ncounter, ncounter, 1, 0), F_IMM | F_SAFE);
  place(F, skip);
}

static void nstatement(void) {
  uint32_t k = rnd(ndepth > 3 ? 14 : 20);
  nbudget--;
  F->line = 1 + rnd(4000);
  if (nodd == ODD_COUNTER && ncounter && rnd(6) == 0)
    nskip();
  else if (k < 11) {
    narith(false);
  } else if (k < 14) {
    narith(rnd(8) != 0);
  } else if (k < 18) {
    uint32_t other = label(F), out = label(F);
    njump_if(other, rnd(3) == 0);
    nbody(1 + (int)rnd(3));
    bool both = rnd(2);
    if (both) jmp(F, out);
    place(F, other);
    if (both) nbody(1 + (int)rnd(3));
    place(F, out);
  } else if (k == 18 && nnhelper && rnd(2)) {
    uint32_t h = nhelper[rnd(4) ? rnd(nnhelper) & ~1u : rnd(nnhelper)]; // the even ones are small
    calls(F, IR_CALL, h, ARGS(npick(T_I64, false), npick(T_F64, false), npick(T_I64, true)),
          ARGS(nto(T_I64, false), nto(T_F64, false)));
  } else if (nnloop < (ndepth < 6 ? 3 : 2)) {
    ninner();
  }
}

// Set every variable of a round. x: the number of the round, an i64, or 0.
static void nround(uint32_t x) {
  for (int t = 0; t < 7; t++)
    for (int k = 0; k < NV; k++) {
      int ty = nty[t];
      uint32_t v = nvar[ty][k];
      ins(F, IR_MOV, ty, nuni[ty][k], ngiven[ty][k], 0, 0);
      if (!x || k == 2)
        ins(F, IR_MOV, ty, v, ngiven[ty][k], 0, 0);
      else if (ty == T_BOOL)
        flag(with_x(ins(F, IR_CMP, T_I64, v, x, 3 + (uint32_t)k, 0), k ? CC_EQ : CC_GE), F_IMM);
      else if (ty == T_I64)
        flag(ins(F, k ? IR_MUL : IR_SUB, T_I64, v, x, 3, 0), F_IMM);
      else
        with_x(flag(ins(F, IR_CAST, ty, v, k ? nvar[T_I64][1] : x, 0, 0), F_WRAP), T_I64);
      if (ty == T_F64 && x && rnd(2)) ins(F, IR_FMUL, ty, v, v, ngiven[ty][1], 0);
    }
}

static void ntypes(void) {
  static const uint8_t SETS[4][7] = {{T_I64, T_I32, T_U64, T_U8, T_F64, T_F32, T_BOOL},
                                     {T_I64, T_U32, T_I16, T_I64, T_F64, T_F64, T_BOOL},
                                     {T_I64, T_I64, T_I32, T_U16, T_F64, T_F32, T_BOOL},
                                     {T_I64, T_I8, T_U64, T_U32, T_F64, T_F64, T_BOOL}};
  memcpy(nty, SETS[rnd(4)], sizeof nty);
}

static void nvariables(void) {
  for (int t = 0; t < 7; t++)
    for (int k = 0; k < NV; k++) nvar[nty[t]][k] = vreg(F, nty[t]), nuni[nty[t]][k] = vreg(F, nty[t]);
}

static void ngivens(uint32_t i, uint32_t d) {
  for (int t = 0; t < 7; t++)
    for (int k = 0; k < NV; k++) {
      int ty = nty[t];
      uint32_t v = ngiven[ty][k] = vreg(F, ty);
      if (ty_is_float(ty)) {
        if (k)
          ins(F, IR_FCONST, ty, v, 0, 0, k == 1 ? 0x3FD00000 : 0x40080000); // 0.25, 3
        else
          with_x(ins(F, IR_CAST, ty, v, d, 0, 0), T_F64);
      } else if (k || ty == T_BOOL) {
        ins(F, IR_ICONST, ty, v, 0, ty == T_BOOL ? (uint32_t)k & 1 : 1 + rnd(20), 0);
      } else {
        with_x(flag(ins(F, IR_CAST, ty, v, i, 0, 0), F_WRAP), T_I64);
      }
    }
}

static void ncommit(uint32_t x) { // what a round does with its results: one after the other
  uint32_t n = 1 + rnd(5);
  ncommits = true;
  while (n-- > 0) {
    F->line = 1 + rnd(4000);
    uint32_t k = rnd(8), skip = label(F);
    int ty = nint();
    bool maybe = rnd(4) == 0;
    if (maybe) njump_if(skip, false);
    if (k < 2) {
      uint32_t a = rnd(3) ? op2i(F, IR_AND, ty, npick(ty, false), 127) : npick(ty, false);
      ins(F, rnd(4) ? IR_ADD : IR_ADDW, ty, nsum[ty][rnd(2)], nsum[ty][rnd(2)], a, 0);
    } else if (k < 4) {
      ins(F, IR_FADD, T_F64, nsum[T_F64][0], nsum[T_F64][0], npick(T_F64, false), 0);
    } else if (k < 7) {
      ty = rnd(2) ? T_F64 : ty;
      uint32_t ix = op2i(F, IR_AND, T_I64, rnd(4) ? x : npick(T_I64, false), 15);
      if (rnd(3) == 0) flag(ins(F, IR_BOUND, 0, 0, ix, 13 + rnd(4), 0), F_IMM);
      bool any = nodd == ODD_ANY_STORE;
      with_x(ins(F, IR_STX, ty, 0, any ? nread : nwrite, any ? op2i(F, IR_AND, T_I64, ix, 7) : ix, npick(ty, false)),
             any ? 0 : 2);
    } else {
      ins(F, IR_SEL, ty, nsum[ty][1], ncond(false), npick(ty, false), nsum[ty][1]);
    }
    place(F, skip);
  }
  ncommits = false;
}

static void nnest(uint32_t i) {
  static const uint8_t TYPES[] = {T_I64, T_I64, T_I64, T_I64, T_I32, T_U64, T_U32, T_U8, T_I16, T_I8, T_U16};
  int ty = TYPES[rnd(11)];
  uint32_t x = vreg(F, ty), top = label(F), out = label(F), cont = label(F), end = vreg(F, ty),
           wide = ty == T_I64 ? x : vreg(F, T_I64);
  int32_t n = rnd(5) ? 8 + (int32_t)rnd(20) : (int32_t)rnd(9);
  bool imm = rnd(3) == 0, later = rnd(3) == 0; // later: the code behind the loop reads results of the last round
  nodd = rnd(4) ? ODD_NONE : (int)rnd(ODD_COUNT);
  if (later) nvariables(), nround(0);
  ins(F, IR_ICONST, ty, x, 0, rnd(3) ? 0 : rnd(12), 0);
  if (rnd(2))
    ins(F, IR_ICONST, ty, end, 0, (uint32_t)n, 0);
  else
    with_x(flag(ins(F, IR_CAST, ty, end, op2i(F, IR_AND, T_I64, i, rnd(3) ? 31 : 47), 0, 0), rnd(3) ? 0 : F_WRAP),
           T_I64);
  if (rnd(4)) imm ? jcci(F, ty, x, CC_GE, n, out) : jcc(F, ty, x, CC_GE, end, out);
  ins(F, IR_LOOP, 0, 0, 0, 0, 0);
  place(F, top);
  if (ty != T_I64) with_x(ins(F, IR_CAST, T_I64, wide, x, 0, 0), ty);
  if (!later) nvariables();
  nround(wide);
  ncounter = x;
  nnloop = ndepth = 0;
  nbudget = 6 + (int)rnd(22);
  if (rnd(3) == 0) nbody(2);
  if (rnd(3))
    ninner();
  else
    nescape(wide);
  if (rnd(3) == 0) nbody(2);
  if (rnd(3) == 0) ninner();
  if (rnd(16) == 0) {
    nendless(wide);
    if (rnd(4))
      flag(ins(F, IR_BOUND, 0, 0, wide, rnd(24), 0), F_IMM);
    else
      njump_if(out, false); // no: this leaves the loop, which the rule refuses
  }
  ncommit(wide);
  if (nodd == ODD_LATE_COUNTER) nskip();
  if (rnd(64) == 0) ninner();
  ncounter = 0;
  place(F, cont);
  flag(ins(F, IR_ADD, ty, x, x, 1, 0), F_IMM | F_SAFE);
  if (imm)
    jcci(F, ty, x, CC_LT, n, top);
  else
    jcc(F, ty, x, CC_LT, end, top);
  ins(F, IR_ENDLOOP, 0, 0, 0, 0, 0);
  place(F, out);
  if (rnd(4) == 0) store_at(F, ty, nwrite, 15 * 8, x);
  nodd = ODD_NONE;
  if (!later) return;
  for (int k = 0; k < 4; k++) {
    int t = nty[rnd(6)];
    with_x(ins(F, IR_STX, t, 0, nwrite, iconst(F, T_I64, 64 / ty_size(t) + k), npick(t, rnd(3) == 0)), 2);
  }
}

static void nsmall(int form) { // functions that are copied into the nests that call them
  char name[32];
  snprintf(name, sizeof name, "small%d", form);
  F = fn_new(mb, name, T_I64, T_F64, -1);
  uint32_t i = param(F, T_I64), d = param(F, T_F64), u = param(F, T_I64), r = vreg(F, T_I64), e = vreg(F, T_F64),
           other = label(F);
  F->line = 1 + rnd(4000);
  uint32_t t = op2i(F, IR_AND, T_I64, i, 255);
  if (form == 0) {
    ins(F, IR_ADDW, T_I64, r, op2i(F, IR_MUL, T_I64, t, 3), u, 0);
    ins(F, IR_FMA, T_F64, e, d, d, fconst(F, T_F64, 0.5));
  } else if (form == 1) { // two ways out
    jcc(F, T_F64, d, CC_GT, fconst(F, T_F64, 2), other);
    flag(ins(F, IR_SUBW, T_I64, r, i, 7, 0), F_IMM);
    ins(F, IR_FDIV, T_F64, e, d, fconst(F, T_F64, 3), 0);
    done(F, ARGS(r, e));
    place(F, other);
    ins(F, IR_MOV, T_I64, r, t, 0, 0), ins(F, IR_FNEG, T_F64, e, d, 0, 0);
  } else if (form == 2) { // a loop
    uint32_t top = label(F), one = fconst(F, T_F64, 1), most = fconst(F, T_F64, 50);
    ins(F, IR_ICONST, T_I64, r, 0, 0, 0), ins(F, IR_MOV, T_F64, e, one, 0, 0);
    ins(F, IR_LOOP, 0, 0, 0, 0, 0);
    place(F, top);
    ins(F, IR_FMUL, T_F64, e, e, d, 0), ins(F, IR_FADD, T_F64, e, e, one, 0);
    jcc(F, T_F64, e, CC_GT, most, other);
    flag(ins(F, IR_ADD, T_I64, r, r, 1, 0), F_IMM | F_SAFE);
    jcci(F, T_I64, r, CC_LT, 5, top);
    ins(F, IR_ENDLOOP, 0, 0, 0, 0, 0);
    place(F, other);
  } else { // may fail
    flag(ins(F, IR_BOUND, 0, 0, t, 253, 0), F_IMM);
    ins(F, IR_MOV, T_I64, r, t, 0, 0);
    F->line++;
    uint32_t c = vreg(F, T_BOOL);
    with_x(ins(F, IR_CMP, T_F64, c, d, fconst(F, T_F64, -300), 0), CC_LT);
    ins(F, IR_TRAPIF, 0, 0, c, 0, TRAP_NONE);
    ins(F, IR_FABS, T_F64, e, d, 0, 0);
  }
  done(F, ARGS(r, e));
  nhelper[nnhelper++] = mb->m.nfuncs - 1;
}

static void nest_cases(uint32_t n) {
  for (uint32_t c = 0; c < n; c++) {
    reseed(1000000 + c);
    if (c % 8 == 0 && nnhelper < 8) {
      nsmall(nnhelper / 2);
      char name[32];
      snprintf(name, sizeof name, "nested%u", nnhelper);
      F = fn_new(mb, name, T_I64, T_F64, -1);
      uint32_t i = param(F, T_I64), d = param(F, T_F64), u = param(F, T_I64), saved = nnhelper;
      nnhelper = 0;
      F->line = 1 + rnd(4000);
      ntypes(), nvariables(), ngivens(u, d);
      nread = 0;
      nround(i);
      ins(F, IR_MOV, T_F64, nvar[T_F64][0], d, 0, 0);
      nnloop = 3, ndepth = 4, nbudget = 8;
      nbody(4);
      if (rnd(2)) { // two ways out
        uint32_t other = label(F);
        njump_if(other, false);
        done(F, ARGS(nvar[T_I64][0], nvar[T_F64][1]));
        place(F, other);
      }
      uint32_t top = label(F), out = label(F), k = iconst(F, T_I64, 0);
      ins(F, IR_LOOP, 0, 0, 0, 0, 0);
      place(F, top);
      nbody(3);
      njump_if(out, false);
      flag(ins(F, IR_ADD, T_I64, k, k, 1, 0), F_IMM);
      jcci(F, T_I64, k, CC_LT, 5, top);
      ins(F, IR_ENDLOOP, 0, 0, 0, 0, 0);
      place(F, out);
      done(F, ARGS(rnd(2) ? k : nvar[T_I64][1], nvar[T_F64][0]));
      nnhelper = saved;
      nhelper[nnhelper++] = mb->m.nfuncs - 1;
    }
    if (ronly != ~0u && c != ronly) continue;
    begin("nest", IR_NOP, T_I64, (int)c);
    uint32_t i = in(T_I64), d = in(T_F64);
    nread = vreg(F, T_PTR), nwrite = vreg(F, T_PTR);
    flag(ins(F, IR_LEA, T_PTR, nread, P, 1, MEM * 8), F_IMM);
    flag(ins(F, IR_LEA, T_PTR, nwrite, P, 1, (MEM + 8) * 8), F_IMM);
    for (int k = 0; k < 8; k++)
      with_x(ins(F, IR_ST, T_F64, 0, nread, fconst(F, T_F64, k * 0.75 - 2), (uint32_t)k * 8), 1);
    ntypes(), ngivens(i, d);
    for (int t = 0; t < 7; t++)
      for (int k = 0; k < 2; k++)
        nsum[nty[t]][k] = vreg(F, nty[t]),
        ins(F, IR_MOV, nty[t], nsum[nty[t]][k], ngiven[nty[t]][1 + (k & (nty[t] != T_BOOL))], 0, 0);
    nvariables();
    if (rnd(3)) {
      nnest(i);
    } else { // a loop around the nest
      uint32_t y = iconst(F, T_I64, 0), top = label(F);
      ins(F, IR_LOOP, 0, 0, 0, 0, 0);
      place(F, top);
      with_x(ins(F, IR_CAST, T_F64, ngiven[T_F64][2], y, 0, 0), T_I64);
      nnest(i);
      flag(ins(F, IR_ADD, T_I64, y, y, 1, 0), F_IMM | F_SAFE);
      jcci(F, T_I64, y, CC_LT, 2, top);
      ins(F, IR_ENDLOOP, 0, 0, 0, 0, 0);
    }
    if (rnd(4) == 0) nnest(i);
    for (int t = 0; t < 7; t++)
      for (int k = 0; k < 2; k++) out(nsum[nty[t]][k]);
    end();
  }
}
