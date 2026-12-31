// vectors.h - random loops over lists for ops.c, of the kind that src/llvm_vectors.h runs on vectors: every round
// loads, computes, stores and adds something up, and some of what it computes may overflow. Many qualify. The others
// use a result of the round before, or a list that is written at another place, or an operation that is not known
// there. The lists hold small numbers and now and then one near the end of its type. Uses the helpers of random.h.
enum { VPOOL = 10, VWORDS = 40 };

static uint8_t vty3[3];                                 // the types of this loop
static uint32_t vpool[T_COUNT][VPOOL], vnpool[T_COUNT]; // what this round may use
static uint32_t vfixed[T_COUNT][2];
static uint32_t vlist[4], viv, vaway; // lists; the counter; a distance that only the program knows
static int viv_ty;
static uint32_t vsum[3]; // set before the loop
static int vsum_ty[3];
static int32_t vshift; // the largest distance between two places
static bool vclose;    // most places are in one list

static int vtype(void) { return vty3[rnd(3)]; }

static uint32_t vadd_to_pool(int ty, uint32_t v) {
  vpool[ty][vnpool[ty] < VPOOL ? vnpool[ty]++ : rnd(VPOOL)] = v;
  return v;
}

static uint32_t vpick(int ty) {
  uint32_t k = rnd(8);
  if (k == 0 || !vnpool[ty]) return vfixed[ty][rnd(2)];
  if (k == 1 && ty == viv_ty) return viv;
  return vpool[ty][rnd(vnpool[ty])];
}

static uint32_t vindex(void) { // of a place that moves with the counter
  uint32_t k = rnd(vclose ? 12 : 8);
  if (k < 5) return viv;
  if (k < 7) return safe2i(F, IR_ADD, viv_ty, viv, (int32_t)rnd((uint32_t)vshift + 1));
  if (viv_ty != T_I64) return viv;
  return rnd(2) ? safe2(F, IR_ADD, T_I64, viv, vaway) : op2(F, IR_ADDW, T_I64, vaway, viv);
}

static void vload(int ty) {
  uint32_t m = vclose && rnd(4) ? 2 : rnd(4), d = vreg(F, ty), ix = rnd(24) ? vindex() : vaway;
  if (rnd(4)) {
    ins(F, IR_LDX, ty, d, vlist[m], ix, 0)->x = (uint8_t)(m + 1);
  } else {
    uint32_t p = vreg(F, T_PTR);
    ins(F, IR_LEA, T_PTR, p, vlist[m], ix, (uint32_t)ty_size(ty));
    ins(F, IR_LD, ty, d, p, 0, 0)->x = (uint8_t)(m + 1);
  }
  vadd_to_pool(ty, d);
}

static void vstore(int ty, uint32_t v) {
  uint32_t m = vclose && rnd(4) ? 2 : 1 + rnd(3), ix = rnd(40) ? vindex() : vaway;
  if (rnd(4)) {
    ins(F, IR_STX, ty, 0, vlist[m], ix, v)->x = (uint8_t)(m + 1);
  } else {
    uint32_t p = vreg(F, T_PTR);
    ins(F, IR_LEA, T_PTR, p, vlist[m], ix, (uint32_t)ty_size(ty));
    ins(F, IR_ST, ty, 0, p, v, 0)->x = (uint8_t)(m + 1);
  }
}

static uint32_t vcond(void) {
  int ty = vtype();
  uint32_t d = vreg(F, T_BOOL);
  if (rnd(2))
    flag(with_x(ins(F, IR_CMP, ty, d, vpick(ty), rnd(100), 0), (int)rnd(6)), F_IMM);
  else
    with_x(ins(F, IR_CMP, ty, d, vpick(ty), vpick(ty), 0), (int)rnd(6));
  if (rnd(8) == 0) ins(F, IR_NOT, T_BOOL, d, d, 0, 0);
  return vadd_to_pool(T_BOOL, d);
}

static uint32_t vlarge(int ty) { // true in few rounds: a number is near the end of its type
  uint32_t d = vreg(F, T_BOOL);
  const int64_t max =
      ty_is_signed(ty) ? (int64_t)(~0ull >> (65 - 8 * ty_size(ty))) : (int64_t)(~0ull >> (64 - 8 * ty_size(ty)));
  with_x(ins(F, IR_CMP, ty, d, vpick(ty), iconst(F, ty, max - (int64_t)rnd(3)), 0), CC_GE);
  return d;
}

static void vcompute(void) {
  static const uint8_t CHECKED[] = {IR_ADD, IR_SUB, IR_ADD, IR_SUB, IR_MUL},
                       PLAIN[] = {IR_ADDW, IR_SUBW, IR_MULW, IR_AND, IR_OR, IR_XOR};
  int ty = vtype(), from;
  uint32_t k = rnd(20), d = vreg(F, ty), a = vpick(ty), b = vpick(ty);
  if (k < 7) {
    int op = CHECKED[rnd(ty_size(ty) < 8 || rnd(8) == 0 ? 5 : 4)]; // vectors cannot multiply 64 bits
    if (b == a) b = vpick(ty);
    if (rnd(3) == 0)
      flag(ins(F, op, ty, d, a, (uint32_t)(rnd(4) ? (int32_t)rnd(12) : some_imm()), 0), F_IMM);
    else
      ins(F, op, ty, d, a, b, 0);
  } else if (k < 10) {
    if (rnd(3) == 0)
      flag(ins(F, PLAIN[rnd(6)], ty, d, a, (uint32_t)(int32_t)rnd(100), 0), F_IMM);
    else
      ins(F, PLAIN[rnd(6)], ty, d, a, b, 0);
  } else if (k == 10 && (ty_is_signed(ty) || rnd(4) == 0)) { // of others only 0 has one
    ins(F, IR_NEG, ty, d, a, 0, 0);
  } else if (k < 12) {
    if (rnd(2))
      flag(ins(F, rnd(2) ? IR_SHL : IR_SHR, ty, d, a, rnd(8), 0), F_IMM);
    else
      flag(ins(F, rnd(2) ? IR_SHL : IR_SHR, ty, d, a, op2i(F, IR_AND, ty, rnd(4) ? vfixed[ty][0] : b, 7), 0), F_SAFE);
  } else if (k < 15) {
    from = vtype();
    with_x(flag(ins(F, IR_CAST, ty, d, vpick(from), 0, 0), rnd(3) ? 0 : F_WRAP), from);
  } else if (k < 17) {
    ins(F, IR_SEL, ty, d, vnpool[T_BOOL] && rnd(2) ? vpool[T_BOOL][rnd(vnpool[T_BOOL])] : vcond(), a, b);
  } else if (k == 17) { // if c: d = a + b, as choose.h writes it
    uint32_t bad = iconst(F, T_BOOL, 0), c = vcond(), t = vreg(F, ty);
    static const uint8_t FLAGGING[] = {IR_ADDF, IR_SUBF, IR_MULF};
    ins(F, FLAGGING[rnd(3)], ty, t, a, b, bad);
    ins(F, IR_TRAPIF, 0, 0, op2(F, IR_AND, T_BOOL, bad, c), 0, TRAP_OVERFLOW);
    ins(F, IR_SEL, ty, d, c, t, a);
  } else if (k == 18) {
    ins(F, IR_TRAPIF, 0, 0, vlarge(ty), 0, rnd(2) ? TRAP_NONE : TRAP_CAST);
    return;
  } else if (rnd(6) == 0) { // not known
    ins(F, rnd(2) ? IR_CLZ : IR_CTZ, ty, vadd_to_pool(T_I64, vreg(F, T_I64)), a, 0, 0);
    return;
  } else {
    ins(F, rnd(2) ? IR_MOV : IR_NOT, ty, d, a, 0, 0);
  }
  vadd_to_pool(ty, d);
}

static void vsum_up(uint32_t k) {
  static const uint8_t OPS[] = {IR_ADD, IR_ADD, IR_ADD, IR_SUB, IR_ADDW, IR_SUBW, IR_AND, IR_OR, IR_XOR};
  const int ty = vsum_ty[k];
  const uint32_t v = vsum[k], how = rnd(8), t = vreg(F, ty);
  uint32_t x = vpick(ty);
  if (how < 3) {
    if (rnd(3))
      ins(F, OPS[rnd(9)], ty, v, v, x, 0);
    else
      ins(F, OPS[rnd(3)], ty, v, x, v, 0);
  } else if (how == 3) {
    flag(ins(F, OPS[rnd(4)], ty, v, v, 1 + rnd(3), 0), F_IMM);
  } else if (how == 4) {
    ins(F, OPS[rnd(9)], ty, t, v, x, 0);
    ins(F, IR_MOV, ty, v, t, 0, 0);
  } else if (how == 5) {
    uint32_t bad = iconst(F, T_BOOL, 0), c = vcond();
    ins(F, rnd(4) ? IR_ADDF : IR_SUBF, ty, t, v, x, bad);
    ins(F, IR_TRAPIF, 0, 0, op2(F, IR_AND, T_BOOL, bad, c), 0, TRAP_OVERFLOW);
    ins(F, IR_SEL, ty, v, c, t, v);
  } else {
    uint32_t c = vreg(F, T_BOOL), again = x, m = rnd(4), at = viv;
    if (rnd(2)) { // if a[i] > v: v = a[i]
      ins(F, IR_LDX, ty, x = vreg(F, ty), vlist[m], at, 0)->x = (uint8_t)(m + 1);
      if (m && rnd(4) == 0) ins(F, IR_STX, ty, 0, vlist[m], at, vpick(ty))->x = (uint8_t)(m + 1);
      ins(F, IR_LDX, ty, again = vreg(F, ty), vlist[m], at, 0)->x = (uint8_t)(m + 1);
    }
    bool turned = rnd(2);
    with_x(ins(F, IR_CMP, ty, c, turned ? v : x, turned ? x : v, 0), 2 + (int)rnd(4));
    turned = rnd(2);
    ins(F, IR_SEL, ty, v, c, turned ? v : again, turned ? again : v);
  }
  if (rnd(12) == 0) vadd_to_pool(ty, v); // somebody looks at it
}

static void vloop(uint32_t input) {
  int largest = 1;
  for (int t = 0; t < 3; t++)
    if (ty_size(vty3[t]) > largest) largest = ty_size(vty3[t]);
  const int32_t room = VWORDS * 8 / largest, most = room / 8 * 5;
  vshift = room / 8 * 3 - 1;
  static const uint8_t COUNTERS[] = {T_I64, T_I64, T_I64, T_I64, T_I32, T_U64, T_U32};
  const int ty = viv_ty = COUNTERS[rnd(7)];
  const bool down = rnd(3) == 0, late = rnd(2) || down; // late: the test sees the number of this round
  int32_t mask = 15;
  while (mask * 2 + 1 < most) mask = mask * 2 + 1;
  // Every length from 1 on, also if the operands are at the edge of a type.
  uint32_t n = op2i(F, IR_ADDW, T_I64, op2i(F, IR_AND, T_I64, rnd(3) ? input : op2i(F, IR_SHR, T_I64, input, 3), mask),
                    rnd(4) ? 1 : most - mask);
  uint32_t rounds = vreg(F, ty), end = vreg(F, ty);
  with_x(flag(ins(F, IR_CAST, ty, rounds, n, 0, 0), F_SAFE), T_I64);
  flag(ins(F, IR_SUB, ty, end, rounds, 1, 0), F_IMM | F_SAFE); // the last number
  uint32_t top = label(F), next = label(F), x = viv = vreg(F, ty), zero = iconst(F, ty, 0);
  ins(F, IR_MOV, ty, x, down ? end : zero, 0, 0);
  for (int t = 0; t < T_COUNT; t++) vnpool[t] = 0;
  ins(F, IR_LOOP, 0, 0, 0, 0, 0);
  place(F, top);
  const bool lines = rnd(2);
  uint32_t left = rnd(6), stores = 0;
  vclose = rnd(3) == 0;
  vload(vty3[0]), vload(rnd(3) ? vty3[0] : vtype());
  const uint32_t usual = rnd(8), first = vpool[vty3[0]][0]; // what most loops do
  if (usual < 6) {
    static const uint8_t OPS[] = {IR_ADD, IR_ADD, IR_SUB, IR_ADDW};
    const int from = vty3[0], to = usual == 5 ? vty3[2] : from;
    const uint32_t d = vreg(F, to);
    if (usual < 3)
      ins(F, OPS[rnd(4)], to, d, first, vpool[from][vnpool[from] - 1], 0);
    else if (usual < 5)
      ins(F, OPS[rnd(4)], to, d, first, vfixed[from][rnd(2)], 0);
    else
      with_x(ins(F, IR_CAST, to, d, first, 0, 0), from);
    vadd_to_pool(to, d);
    if (rnd(2)) vstore(to, d), stores++;
  }
  for (; left > 0; left--) {
    if (lines) F->line = 1 + rnd(4000);
    uint32_t k = rnd(8);
    if (k < 2) {
      vload(vtype());
    } else if (k < 6) {
      vcompute();
    } else if (stores < 2) {
      int to = vtype();
      vstore(to, vpick(to)), stores++;
    }
  }
  for (uint32_t k = rnd(3) ? rnd(3) : 0; k-- > 0;) vsum_up(k);
  if (rnd(3)) {
    int to = vtype();
    vstore(to, vpick(to));
  }
  uint32_t last = 0;
  if (rnd(8) == 0) last = vsum_ty[2] == vty3[0] ? vpick(vty3[0]) : 0;
  if (last) ins(F, IR_MOV, vsum_ty[2], vsum[2], last, 0, 0); // only the last round counts
  place(F, next);
  if (late) {
    uint32_t c = vreg(F, ty);
    ins(F, IR_MOV, ty, c, x, 0, 0);
    flag(ins(F, down ? IR_SUBW : IR_ADDW, ty, x, x, 1, 0), F_IMM);
    if (down && rnd(2))
      jcci(F, ty, c, CC_NE, 0, top);
    else
      jcc(F, ty, c, CC_NE, down ? zero : end, top);
  } else {
    flag(ins(F, IR_ADD, ty, x, x, 1, 0), F_IMM | F_SAFE);
    jcc(F, ty, x, rnd(3) ? CC_LT : CC_NE, rounds, top);
  }
  ins(F, IR_ENDLOOP, 0, 0, 0, 0, 0);
  if (!late) out(x);
}

static void vector_cases(uint32_t count) {
  for (uint32_t c = 0; c < count; c++) {
    reseed(4000000 + c);
    if (ronly != ~0u && c != ronly) continue;
    begin("vector", IR_NOP, T_I64, (int)c);
    uint32_t i = in(T_I64), j = in(T_I64);
    // One, two or three types; the third one may be anything.
    vty3[0] = INTS[rnd(3) ? rnd(8) : 0], vty3[1] = rnd(3) ? vty3[0] : INTS[rnd(8)],
    vty3[2] = rnd(2) ? vty3[0] : INTS[rnd(8)];
    for (uint32_t k = 0; k < 4; k++)
      flag(ins(F, IR_LEA, T_PTR, vlist[k] = vreg(F, T_PTR), P, MEM + k * VWORDS, 8), F_IMM);
    const int main = vty3[0], bits = 8 * ty_size(main);
    const uint64_t ones = ~0ull >> (64 - bits), each = ~0ull / ones; // each: 1 in every element of a word
    for (uint32_t k = 0; k < 4; k++) {
      // Small numbers, or some that are nearly too large, or below 0.
      const uint64_t most = rnd(3) ? (rnd(4) ? 7 : 63) : ones >> (1 + rnd(8)),
                     turn = ty_is_signed(main) && rnd(4) == 0 ? ~0ull : 0;
      const uint32_t mask = iconst(F, T_I64, (int64_t)(each * most)), other = iconst(F, T_I64, (int64_t)turn);
      for (uint32_t q = 0, word = 0; q < VWORDS; q++) {
        if (q % 8 == 0) {
          const uint32_t by = iconst(F, T_I64, (int64_t)rnd32() << 32 | rnd32() | 1);
          word = op2(F, IR_XOR, T_I64, op2(F, IR_MULW, T_I64, q % 16 ? i : j, by),
                     iconst(F, T_I64, (int64_t)rnd32() << 33 ^ rnd32()));
        }
        store_at(F, T_I64, vlist[k], (int32_t)q * 8,
                 op2(F, IR_XOR, T_I64, op2(F, IR_AND, T_I64, op2i(F, IR_SHR, T_I64, word, q % 8 * 5), mask), other));
      }
    }
    for (uint32_t k = rnd(4); k-- > 0;) { // some large ones, mostly near the start
      const int64_t top = (int64_t)(ones >> ty_is_signed(main));
      const int64_t v = rnd(3) ? top - (int64_t)rnd(9) : ty_is_signed(main) ? -top - 1 + (int64_t)rnd(9) : top / 2;
      store_at(F, main, vlist[rnd(4)], (int32_t)(rnd(4) ? rnd(12) : rnd(200u / (uint32_t)(bits / 8))) * bits / 8,
               iconst(F, main, v));
    }
    for (int t = 0; t < 8; t++) {
      with_x(flag(ins(F, IR_CAST, INTS[t], vfixed[INTS[t]][0] = vreg(F, INTS[t]),
                      op2i(F, IR_AND, T_I64, j, rnd(3) ? 7 : 127), 0, 0),
                  F_WRAP),
             T_I64);
      vfixed[INTS[t]][1] = iconst(F, INTS[t], rnd(4) || !ty_is_signed(INTS[t]) ? (int64_t)rnd(20) : -(int64_t)rnd(20));
      if (rnd(6) == 0)
        with_x(flag(ins(F, IR_CAST, INTS[t], vfixed[INTS[t]][1] = vreg(F, INTS[t]), j, 0, 0), F_WRAP), T_I64);
    }
    vfixed[T_BOOL][0] = vfixed[T_BOOL][1] = in(T_BOOL);
    vaway = op2i(F, IR_AND, T_I64, rnd(2) ? i : j, ty_size(main) == 8 ? 7 : 15);
    for (int k = 0; k < 3; k++) {
      vsum_ty[k] = k < 2 && rnd(3) == 0 ? vty3[1] : main;
      with_x(
          flag(ins(F, IR_CAST, vsum_ty[k], vsum[k] = vreg(F, vsum_ty[k]), rnd(3) ? iconst(F, T_I64, rnd(3)) : j, 0, 0),
               F_WRAP),
          T_I64);
    }
    vloop(i);
    if (rnd(4) == 0) vloop(j);
    for (int k = 0; k < 3; k++) out(vsum[k]);
    end();
  }
}
