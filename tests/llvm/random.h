// random.h - random programs for ops.c: nested loops, branches, switches, calls, lists that grow,
// buffers with and without alias classes, blocks from the free lists. Every variable is defined up
// front and no result depends on an address or on the bits of a NaN.
enum { RV = 3 }; // variables per type

static uint32_t rv[T_COUNT][RV], rbuf[3], rlist[2][3], rhelper[8], nrhelper;
static int rdepth, rbudget;

static struct {
  uint32_t brk, cont;
} rloop[8];

static int nrloop;

static uint32_t rnd(uint32_t n) { return rnd32() % n; }

static uint32_t rvar(int ty) { return rv[ty][rnd(RV)]; }

static int rint_ty(void) { return INTS[rnd(8)]; }

static uint32_t masked(int32_t mask) { // some variable reduced to 0..mask, as an i64
  int ty = rint_ty();
  uint32_t v = rvar(ty);
  return op2i(F, IR_AND, T_I64, ty == T_I64 ? v : bits(F, T_I64, ty, v), mask);
}

static void rassign(int ty, uint32_t v) { ins(F, IR_MOV, ty, rvar(ty), v, 0, 0); }

static uint32_t rcond(void) {
  int ty = rnd(4) ? rint_ty() : rnd(2) ? T_F64 : T_F32;
  uint32_t d = vreg(F, T_BOOL);
  if (!ty_is_float(ty) && rnd(2))
    flag(with_x(ins(F, IR_CMP, ty, d, rvar(ty), (uint32_t)some_imm(), 0), (int)rnd(6)), F_IMM);
  else
    with_x(ins(F, IR_CMP, ty, d, rvar(ty), rvar(ty), 0), (int)rnd(6));
  return d;
}

static void rjump_if(uint32_t to) { // a conditional jump in one of its forms
  static const uint8_t HINT[] = {0, 0, F_LIKELY, F_UNLIKELY};
  int ty = rnd(4) ? rint_ty() : T_F64, fl = HINT[rnd(4)] | (rnd(3) ? 0 : F_NOT);
  if (rnd(3) == 0)
    flag(ins(F, rnd(2) ? IR_JNZ : IR_JZ, T_BOOL, 0, rcond(), 0, to), fl & ~F_NOT);
  else if (!ty_is_float(ty) && rnd(2))
    flag(jcci(F, ty, rvar(ty), (int)rnd(6), some_imm(), to), fl);
  else
    flag(jcc(F, ty, rvar(ty), (int)rnd(6), rvar(ty), to), fl);
}

static void rarith(void) {
  static const uint8_t WRAPPING[] = {IR_ADDW, IR_SUBW, IR_MULW, IR_AND, IR_OR, IR_XOR},
                       CHECKED[] = {IR_ADD, IR_SUB, IR_MUL, IR_DIV, IR_REM, IR_ADD, IR_SUB};
  static const uint8_t FLAGGING[] = {IR_ADDF, IR_SUBF, IR_MULF},
                       FLOATS[] = {IR_FADD, IR_FSUB, IR_FMUL, IR_FDIV,  IR_FMA,
                                   IR_FMS,  IR_FNEG, IR_FABS, IR_FSQRT, IR_FFLOOR};
  int ty = rint_ty(), k = (int)rnd(12);
  uint32_t a = rvar(ty), b = rvar(ty), d = rnd(3) ? rvar(ty) : vreg(F, ty);
  if (k < 5) {
    int op = WRAPPING[rnd(6)];
    if (rnd(2))
      flag(ins(F, op, ty, d, a, (uint32_t)some_imm(), 0), F_IMM);
    else
      ins(F, op, ty, d, a, b, 0);
  } else if (k < 7) { // may trap, or may break its promise, in which case the run is skipped
    int op = CHECKED[rnd(7)], fl = rnd(5) ? 0 : F_SAFE;
    if (rnd(3))
      flag(ins(F, op, ty, d, a, 1 + rnd(9), 0), F_IMM | fl);
    else
      flag(ins(F, op, ty, d, a, b, 0), fl);
  } else if (k == 7) {
    ins(F, FLAGGING[rnd(3)], ty, d, a, b, rvar(T_BOOL));
  } else if (k == 8) {
    flag(ins(F, rnd(2) ? IR_SHL : IR_SHR, ty, d, a, rnd((uint32_t)ty_size(ty) * 8), 0), F_IMM);
  } else if (k == 9) {
    ins(F, IR_SEL, ty, d, rcond(), a, b);
  } else if (k == 10) {
    int to = rint_ty();
    with_x(flag(ins(F, IR_CAST, to, rvar(to), a, 0, 0), rnd(4) ? F_WRAP : 0), ty);
    return;
  } else {
    ty = rnd(3) ? T_F64 : T_F32;
    if (rnd(4) == 0) {
      int from = rint_ty();
      with_x(ins(F, IR_CAST, ty, rvar(ty), rvar(from), 0, 0), from);
    } else {
      ins(F, FLOATS[rnd(10)], ty, rvar(ty), rvar(ty), rvar(ty), rvar(ty));
    }
    return;
  }
  if (rnd(2)) rassign(ty, d);
}

static void rmemory(void) {
  uint32_t which = rnd(3), ix = masked(15);
  int ty = which == 2 ? T_F64 : rint_ty(), cls = rnd(4) ? (int)which + 1 : 0; // class 0: anything goes
  if (rnd(2))
    with_x(ins(F, IR_STX, ty, 0, rbuf[which], ix, rvar(ty)), cls);
  else
    with_x(ins(F, IR_LDX, ty, rvar(ty), rbuf[which], ix, 0), cls);
}

static void rlists(void) { // push, or read an element, or drop one
  uint32_t k = rnd(2), *l = rlist[k], skip = label(F);
  int ty = k ? T_U16 : T_I64, cls = 4 + (int)k;
  if (rnd(3)) {
    with_x(ins(F, IR_GROW, 0, (uint32_t)ty_size(ty), l[0], l[1], l[2]), rnd(2) ? cls : 0);
    with_x(ins(F, IR_STX, ty, 0, l[0], l[2], rvar(ty)), cls);
    flag(ins(F, IR_ADD, T_I64, l[2], l[2], 1, 0), F_IMM | F_SAFE);
    return;
  }
  jcci(F, T_I64, l[2], CC_EQ, 0, skip);
  uint32_t ix = safe2(F, IR_REM, T_U64, bits(F, T_U64, T_I64, masked(1023)), bits(F, T_U64, T_I64, l[2]));
  ins(F, IR_BOUND, 0, 0, ix, l[2], 0);
  with_x(ins(F, IR_LDX, ty, rvar(ty), l[0], ix, 0), cls);
  if (rnd(3) == 0) flag(ins(F, IR_SUB, T_I64, l[2], l[2], 1, 0), F_IMM | F_SAFE);
  place(F, skip);
}

static void rblocks(void) {
  uint32_t size = 8 + rnd(20) * 8, p = vreg(F, T_PTR), q = vreg(F, T_PTR);
  int ty = rint_ty();
  ins(F, IR_NEW, T_PTR, p, 0, 0, size);
  store_at(F, ty, p, 0, rvar(ty));
  ins(F, IR_NEW, T_PTR, q, 0, 0, rnd(2) ? size : 24);
  store_at(F, ty, q, 0, rvar(ty));
  ins(F, IR_LD, ty, rvar(ty), p, 0, 0);
  if (rnd(2)) {
    uint32_t t = p;
    ins(F, IR_LD, ty, rvar(ty), q, 0, 0);
    p = q, q = t;
    ins(F, IR_DEL, 0, 0, q, 0, size);
  } // else q leaks
}

static void rstatement(void);

static void rbody(int n) {
  rdepth++;
  while (n-- > 0 && rbudget > 0) rstatement();
  rdepth--;
}

static void rstatement(void) {
  uint32_t k = rnd(rdepth > 3 ? 13 : 20);
  rbudget--;
  F->line = 1 + rnd(4000);
  if (k < 8) {
    rarith();
  } else if (k < 10) {
    rmemory();
  } else if (k == 10) {
    rlists();
  } else if (k == 11) {
    if (nrloop && rnd(2))
      rjump_if(rnd(2) ? rloop[nrloop - 1].brk : rloop[nrloop - 1].cont);
    else
      rblocks();
  } else if (k == 12) {
    if (!nrhelper) return;
    calls(F, IR_CALL, rhelper[rnd(nrhelper)], ARGS(rvar(T_I64), rvar(T_F64), rvar(T_U8), masked(3)),
          ARGS(rvar(T_I64), rvar(T_F64), rvar(T_U8)));
  } else if (k < 16) { // if, with or without else
    uint32_t other = label(F), out = label(F);
    rjump_if(other);
    rbody(1 + (int)rnd(3));
    bool both = rnd(2);
    if (both) jmp(F, out);
    place(F, other);
    if (both) rbody(1 + (int)rnd(3));
    place(F, out);
  } else if (k < 19) { // loop
    if (nrloop == 3) return;
    uint32_t i = vreg(F, T_I64), top = label(F), cont = label(F), out = label(F),
             n = rnd(2) ? masked(7) : iconst(F, T_I64, 1 + rnd(9));
    ins(F, IR_ICONST, T_I64, i, 0, 0, 0);
    jcc(F, T_I64, i, CC_GE, n, out);
    ins(F, IR_LOOP, 0, 0, rnd(5) == 0, 0, 0);
    place(F, top);
    rloop[nrloop].brk = out, rloop[nrloop++].cont = cont;
    rassign(T_I32, bits(F, T_I32, T_I64, i));
    rbody(2 + (int)rnd(4));
    nrloop--;
    place(F, cont);
    flag(ins(F, IR_ADD, T_I64, i, i, 1, 0), F_IMM | F_SAFE);
    if (rnd(2))
      jcc(F, T_I64, i, CC_LT, n, top);
    else
      jcc(F, T_I64, i, CC_GE, n, out), jmp(F, top);
    ins(F, IR_ENDLOOP, 0, 0, 0, 0, 0);
    place(F, out);
  } else { // switch
    uint32_t n = 2 + rnd(4), lab[5], out = label(F), v = safe2i(F, IR_REM, T_I64, masked(255), (int32_t)n);
    for (uint32_t i = 0; i < n; i++) lab[i] = i && rnd(5) == 0 ? lab[i - 1] : label(F);
    ins(F, IR_SWITCH, T_I64, 0, v, list(F, lab, n), n);
    for (uint32_t i = 0; i < n; i++) {
      if (i && lab[i] == lab[i - 1]) continue;
      place(F, lab[i]);
      rbody(1 + (int)rnd(2));
      if (rnd(4)) jmp(F, out); // else fall through to the next case
    }
    place(F, out);
  }
}

static void rprologue(uint32_t i, uint32_t d, uint32_t u) { // give every variable a value
  for (int t = 0; t < 8; t++)
    for (int k = 0; k < RV; k++) {
      uint32_t v = rv[INTS[t]][k] = vreg(F, INTS[t]);
      if (k == 0)
        with_x(flag(ins(F, IR_CAST, INTS[t], v, t & 1 ? u : i, 0, 0), F_WRAP), t & 1 ? F->f.vty[u] : F->f.vty[i]);
      else
        set_const(F, INTS[t], v, some_imm());
    }
  for (int k = 0; k < RV; k++) {
    rv[T_BOOL][k] = iconst(F, T_BOOL, k & 1);
    rv[T_F64][k] = vreg(F, T_F64), rv[T_F32][k] = vreg(F, T_F32);
    if (k == 0)
      ins(F, IR_MOV, T_F64, rv[T_F64][k], d, 0, 0);
    else
      ins(F, IR_MOV, T_F64, rv[T_F64][k], fconst(F, T_F64, k * 1.5 - 2), 0, 0);
    with_x(ins(F, IR_CAST, T_F32, rv[T_F32][k], rv[T_F64][k], 0, 0), T_F64);
  }
  for (int k = 0; k < 3; k++) {
    rbuf[k] = rt1(F, RT_alloc, T_PTR, ARGS(iconst(F, T_I64, 128)));
    rt0(F, RT_fill, ARGS(rbuf[k], iconst(F, T_I64, k), iconst(F, T_I64, 128)));
  }
  for (int k = 0; k < 2; k++)
    rlist[k][0] = iconst(F, T_PTR, 0), rlist[k][1] = iconst(F, T_I64, 0), rlist[k][2] = iconst(F, T_I64, 0);
}

static void repilogue(void) {
  for (int k = 0; k < 3; k++) rt0(F, RT_free, ARGS(rbuf[k], iconst(F, T_I64, 128)));
  for (int k = 0; k < 2; k++) {
    uint32_t skip = label(F);
    jcci(F, T_I64, rlist[k][1], CC_EQ, 0, skip);
    rt0(F, RT_free, ARGS(rlist[k][0], op2i(F, IR_MULW, T_I64, rlist[k][1], k ? 2 : 8)));
    place(F, skip);
  }
}

static void random_cases(uint32_t n) {
  for (uint32_t c = 0; c < n; c++) {
    reseed(c);
    nrloop = rdepth = 0;
    if (c % 6 == 0 && c / 6 < 8) { // a helper that later programs call
      char name[32];
      snprintf(name, sizeof name, "helper%u", c / 6);
      F = fn_new(mb, name, T_I64, T_F64, T_U8, -1);
      if (c % 4) F->f.flags = FN_INLINE;
      uint32_t i = param(F, T_I64), d = param(F, T_F64), u = param(F, T_U8), l = param(F, T_I64);
      rprologue(i, d, u);
      rassign(T_I64, l);
      rbudget = 14;
      rbody(8);
      repilogue();
      done(F, ARGS(rvar(T_I64), rvar(T_F64), rvar(T_U8)));
      rhelper[nrhelper++] = mb->m.nfuncs - 1;
    }
    if (ronly != ~0u && c != ronly) continue;
    begin("random", IR_NOP, T_I64, (int)c);
    static const uint8_t KIND[4][3] = {
        {T_I64, T_F64, T_U64}, {T_I32, T_F64, T_U8}, {T_I16, T_F64, T_I64}, {T_U32, T_F64, T_I8}};
    const uint8_t *kind = KIND[rnd(4)];
    uint32_t i = in(kind[0]), d = in(kind[1]), u = in(kind[2]);
    rprologue(i, d, u);
    rbudget = 20 + (int)rnd(50);
    rbody(rbudget);
    repilogue();
    for (int t = 0; t < 8; t++) out(rv[INTS[t]][0]), out(rv[INTS[t]][1]);
    for (int k = 0; k < RV; k++) out(rv[T_F64][k]), out(rv[T_F32][k]), out(rv[T_BOOL][k]);
    out(rv[T_I64][2]), out(rlist[0][2]), out(rlist[1][2]);
    end();
  }
}
