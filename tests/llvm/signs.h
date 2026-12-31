// signs.h - random programs whose float sums often cancel, so that the sign of zero shows whether a
// back end regrouped them: sums of products with one rounding, negations of what is made of them, in
// branches, loops, calls and memory. Included by ops.c.
enum { GV = 6 }; // variables of each type

static uint32_t gv[2][GV], gbits, ghelper[2][3];
static int gleft;

static int gty(int t) { return t ? T_F32 : T_F64; }

static uint32_t gvar(int t) { return gv[t][rnd(GV)]; }

static uint32_t gset(int t, int op, uint32_t a, uint32_t b, uint32_t c) {
  uint32_t d = rnd(3) ? gvar(t) : vreg(F, gty(t));
  ins(F, op, gty(t), d, a, b, c);
  return d;
}

static uint32_t gbit(void) { return op2i(F, IR_AND, T_I64, gbits, 1 << rnd(24)); }

static void gbody(int n, int depth);

static void gstatement(int depth) {
  int t = rnd(4) == 0;
  uint32_t a = gvar(t), b = gvar(t), c = gvar(t);
  switch (rnd(22)) {
  case 0:
  case 1:
  case 2:
  case 3: a = gset(t, IR_FMA, a, b, c); break;
  case 4:
  case 5:
  case 6:
  case 7: a = gset(t, IR_FMS, a, b, c); break;
  case 8:
  case 9:
  case 10: a = gset(t, IR_FNEG, a, 0, 0); break;
  case 11: a = gset(t, IR_FMUL, a, b, 0); break;
  case 12: a = gset(t, rnd(2) ? IR_FADD : IR_FSUB, a, b, 0); break;
  case 13: a = gset(t, IR_FDIV, a, fconst(F, gty(t), rnd(2) ? -1 : 2), 0); break;
  case 14:
    a = rnd(2) ? gset(t, IR_FMUL, a, fconst(F, gty(t), -1), 0) : gset(t, IR_FSUB, fconst(F, gty(t), -0.0), a, 0);
    break;
  case 15: a = gset(t, IR_MOV, a, 0, 0); break;
  case 16: {
    uint32_t cond = vreg(F, T_BOOL);
    with_x(flag(ins(F, IR_CMP, T_I64, cond, gbit(), 0, 0), F_IMM), CC_NE);
    a = gset(t, IR_SEL, cond, a, b);
    break;
  }
  case 17: { // through memory
    int32_t at = (MEM + (int32_t)rnd(6) + 8 * t) * 8;
    if (rnd(2)) store_at(F, gty(t), P, at, a);
    if (rnd(4)) ins(F, IR_LD, gty(t), a = rnd(2) ? gvar(t) : vreg(F, gty(t)), P, 0, (uint32_t)at);
    break;
  }
  case 18: with_x(ins(F, IR_CAST, gty(!t), gvar(!t), a, 0, 0), gty(t)); break;
  case 19: { // one way or two
    uint32_t other = label(F), end = label(F);
    if (depth > 3) break;
    jcci(F, T_I64, gbit(), CC_EQ, 0, other);
    gbody(1 + (int)rnd(4), depth + 1);
    if (rnd(2)) {
      jmp(F, end);
      place(F, other);
      if (rnd(3)) ins(F, rnd(2) ? IR_FNEG : IR_FMS, gty(t), gvar(t), a, b, c); // the same as before
      gbody(1 + (int)rnd(3), depth + 1);
      place(F, end);
    } else {
      place(F, other);
    }
    break;
  }
  case 20: { // a loop
    uint32_t i = iconst(F, T_I64, 0), top = label(F);
    if (depth > 2) break;
    ins(F, IR_LOOP, 0, 0, 0, 0, 0);
    place(F, top);
    gbody(1 + (int)rnd(5), depth + 1);
    flag(ins(F, IR_ADD, T_I64, i, i, 1, 0), F_IMM | F_SAFE);
    if (rnd(2))
      jcci(F, T_I64, i, CC_LT, 1 + (int32_t)rnd(3), top);
    else
      jcc(F, T_I64, i, CC_LT, op2i(F, IR_AND, T_I64, gbits, 7), top);
    ins(F, IR_ENDLOOP, 0, 0, 0, 0, 0);
    break;
  }
  default: calls(F, IR_CALL, ghelper[t][rnd(3)], (uint32_t[]){a, b, c}, 3, (uint32_t[]){gvar(t)}, 1); break;
  }
  // Often the next one works with this result.
  if (rnd(3) == 0 && F->f.vty[a] == gty(t)) gv[t][rnd(GV)] = a;
}

static void gbody(int n, int depth) {
  uint32_t kept[2][GV];
  memcpy(kept, gv, sizeof gv);
  while (n-- > 0 && gleft-- > 0) gstatement(depth);
  if (depth) memcpy(gv, kept, sizeof gv); // what is new in here need not be set behind it
}

static void sign_cases(uint32_t n) {
  for (int t = 0; t < 2; t++)
    for (int k = 0; k < 3; k++) {
      static const uint8_t OPS[3] = {IR_FNEG, IR_FMS, IR_FMA};
      char name[32];
      snprintf(name, sizeof name, "sign%d.%d", t, k);
      Fn *f = fn_new(mb, name, gty(t), -1);
      f->f.flags = FN_INLINE;
      uint32_t a = param(f, gty(t)), b = param(f, gty(t)), c = param(f, gty(t)), d = vreg(f, gty(t));
      ins(f, OPS[k], gty(t), d, a, k ? b : 0, k ? c : 0);
      done(f, ARGS(d));
      ghelper[t][k] = mb->m.nfuncs - 1;
    }
  for (uint32_t c = 0; c < n; c++) {
    reseed(3000000 + c);
    if (ronly != ~0u && c != ronly) continue;
    begin("sign", IR_NOP, T_I64, (int)c);
    uint32_t i = in(T_I64);
    gbits = in(T_I64);
    // Every variable is -1, 0, 1 or 2, with either sign, also at 0.
    for (int k = 0; k < 2 * GV; k++) {
      int t = k >= GV, ty = gty(t);
      uint32_t x = vreg(F, ty), y = vreg(F, ty), cond = vreg(F, T_BOOL), d = gv[t][k - t * GV] = vreg(F, ty);
      with_x(flag(ins(F, IR_CAST, ty, x, op2i(F, IR_AND, T_I64, op2i(F, IR_SHR, T_I64, i, k * 3), 3), 0, 0), F_SAFE),
             T_I64);
      ins(F, IR_FSUB, ty, x, x, fconst(F, ty, 1), 0);
      ins(F, IR_FNEG, ty, y, x, 0, 0);
      with_x(flag(ins(F, IR_CMP, T_I64, cond, op2i(F, IR_AND, T_I64, op2i(F, IR_SHR, T_I64, i, k * 3 + 2), 1), 0, 0),
                  F_IMM),
             CC_NE);
      ins(F, IR_SEL, ty, d, cond, x, y);
      if (k % GV != 5) store_at(F, ty, P, (MEM + k % GV + 8 * t) * 8, d);
    }
    for (int t = 0; t < 2; t++) store_at(F, gty(t), P, (MEM + 5 + 8 * t) * 8, gv[t][0]);
    gleft = 6 + (int)rnd(30);
    gbody(gleft, 0);
    for (int k = 0; k < 2 * GV; k++) out(gv[k / GV][k % GV]);
    end();
  }
}
