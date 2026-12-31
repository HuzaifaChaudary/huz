// jams.h - random loops around one inner loop for ops.c, of the kind that src/llvm_jam.h runs four rounds at
// a time: straight code, an inner loop that changes the same memory in every round or adds something up, and
// then code that uses the results. Most of them qualify. The others are odd in one way, and the rule has to
// see it: the inner loop depends on the round, or another part reads what it stores, and so on. Uses the
// helpers of random.h.
enum { JV = 3 };

static uint8_t jty[5]; // the types of this program: three integers, then two floats
static uint32_t jgiven[T_COUNT][JV], jfirst[T_COUNT][JV], jkept[T_COUNT], jacc[T_COUNT], jtemp[T_COUNT][2],
    jsum[T_COUNT][2], jlate[T_COUNT];
static uint32_t jmem[5]; // 1 is only read, the inner loop changes 2 and 3, the last part 4
static uint8_t jkind[5]; // the type of what they hold; 1 holds a mixture

enum { JWORDS = 40 }; // each has so many words; the largest index is 37

static uint32_t jround, jstep; // the two counters as i64
static uint32_t jcounter;      // the inner one as it is
static int jcounter_ty;
static uint32_t jseen, jmoving; // what an odd load found; an index that the inner loop changes itself
static int jseen_ty;
static bool jchecks; // the inner loop may stop the program

static enum { IN_NONE, IN_FIRST_PART, IN_INNER_LOOP, IN_LAST_PART } jpart;

static enum {
  JODD_NONE,
  JODD_START,
  JODD_END,
  JODD_PLACE,
  JODD_STILL,
  JODD_TURNS,
  JODD_OTHER_PLACE,
  JODD_OTHER_TYPE,
  JODD_FIRST_LOADS,
  JODD_LAST_LOADS,
  JODD_LAST_STORES,
  JODD_ANY_LOAD,
  JODD_ANY_STORE,
  JODD_READ_SUM,
  JODD_KEPT,
  JODD_ACC,
  JODD_COUNTER,
  JODD_STEP,
  JODD_ELSE,
  JODD_COUNT
} jodd;

static int jint(void) { return jty[rnd(3)]; }

static int jfloat(void) { return jty[3 + rnd(2)]; }

static int jany(void) { return jty[rnd(5)]; }

static uint32_t jpick(int ty) { // something that this part of the round may use
  uint32_t k = rnd(12);
  if (jodd == JODD_READ_SUM && jpart != IN_LAST_PART && k == 0) return jsum[ty][0];
  if (k < 2) return jgiven[ty][rnd(JV)];
  if (k < 4 && (jpart == IN_FIRST_PART || k == 2)) return jkept[ty];
  if (k < 6 && jpart != IN_FIRST_PART) return jacc[ty];
  if (k < 9 && jpart == IN_INNER_LOOP) return jtemp[ty][rnd(2)];
  if (k < 7 && jpart == IN_LAST_PART) return jsum[ty][rnd(2)];
  if (k < 9 && jpart == IN_LAST_PART) return jlate[ty];
  if (k == 9 && ty == T_I64) return jround;
  if (k == 10 && ty == T_I64 && jpart == IN_INNER_LOOP) return jstep;
  return jfirst[ty][rnd(JV)];
}

static uint32_t jto(int ty) {
  switch (jpart) {
  case IN_FIRST_PART: return rnd(4) == 0 ? jkept[ty] : jfirst[ty][rnd(JV)];
  case IN_INNER_LOOP: return jtemp[ty][rnd(2)];
  default: return jodd == JODD_KEPT && rnd(3) == 0 ? jkept[ty] : rnd(3) ? jsum[ty][rnd(2)] : jlate[ty];
  }
}

static uint32_t jcond(void) {
  int ty = rnd(3) ? jint() : jfloat();
  uint32_t d = vreg(F, T_BOOL);
  if (!ty_is_float(ty) && rnd(3))
    flag(with_x(ins(F, IR_CMP, ty, d, jpick(ty), (uint32_t)(rnd(3) ? (int32_t)rnd(40) : some_imm()), 0), (int)rnd(6)),
         F_IMM);
  else
    with_x(ins(F, IR_CMP, ty, d, jpick(ty), jpick(ty), 0), (int)rnd(6));
  return d;
}

static void jjump_if(uint32_t to, bool seldom) { // seldom: in one round of many
  static const uint8_t HINT[] = {0, 0, F_LIKELY, F_UNLIKELY};
  int ty = rnd(3) ? jint() : jfloat(), fl = HINT[rnd(4)];
  if (seldom && rnd(4))
    flag(jcci(F, T_I64, jround, rnd(8) ? CC_EQ : CC_GE, (int32_t)rnd(20), to), fl);
  else if (rnd(3) == 0)
    flag(ins(F, rnd(2) ? IR_JNZ : IR_JZ, T_BOOL, 0, jcond(), 0, to), fl);
  else
    flag(jcc(F, ty, jpick(ty), (int)rnd(6), jpick(ty), to), fl | (rnd(3) ? 0 : F_NOT));
}

static int64_t jmin(int ty) { return !ty_is_signed(ty) ? 0 : (int64_t)(~0ull << (ty_size(ty) * 8 - 1)); }

static void jcheck(int ty) { // may stop the program in one of the rounds
  uint32_t k = rnd(5), a = jpick(ty), near = op2i(F, IR_ADDW, T_I64, jround, (int32_t)rnd(6));
  if (jpart == IN_INNER_LOOP && rnd(2)) near = op2i(F, IR_ADDW, T_I64, jstep, (int32_t)rnd(6));
  int32_t limit = (int32_t)(rnd(3) ? 20 + rnd(20) : rnd(20));
  if (k < 2) {
    if (rnd(2))
      flag(ins(F, IR_BOUND, 0, 0, near, (uint32_t)limit, 0), F_IMM);
    else
      ins(F, IR_BOUND, 0, 0, near, iconst(F, T_I64, limit), 0);
  } else if (k == 2) {
    uint32_t c = vreg(F, T_BOOL);
    flag(with_x(ins(F, IR_CMP, T_I64, c, near, (uint32_t)limit, 0), CC_EQ), F_IMM);
    ins(F, IR_TRAPIF, 0, 0, c, 0, rnd(2) ? TRAP_NONE : TRAP_UNREACHABLE);
  } else if (k == 3) {
    int to = jint();
    with_x(ins(F, IR_CAST, to, jto(to), rnd(2) ? op2i(F, IR_AND, ty, a, 127) : a, 0, 0), ty);
  } else {
    uint32_t b = vreg(F, ty), d = jto(ty);
    with_x(flag(ins(F, IR_CAST, ty, b, op2i(F, IR_SUBW, T_I64, near, limit), 0, 0), F_WRAP), T_I64);
    if (rnd(3) == 0)
      ins(F, rnd(2) ? IR_SHL : IR_SHR, ty, d, a, op2i(F, IR_ADDW, T_I64, near, 0), 0);
    else if (rnd(4) == 0)
      ins(F, IR_NEG, ty, d, rnd(2) ? b : op2i(F, IR_AND, ty, a, 1), 0, 0);
    else
      ins(F, rnd(2) ? IR_DIV : IR_REM, ty, d, rnd(3) ? a : iconst(F, ty, jmin(ty)), b, 0);
  }
}

static void jarith(bool checks) {
  static const uint8_t WRAPPING[] = {IR_ADDW, IR_SUBW, IR_MULW, IR_AND, IR_OR, IR_XOR};
  static const uint8_t FLOATS[] = {IR_FADD, IR_FSUB, IR_FMUL, IR_FMA,   IR_FMS,
                                   IR_FDIV, IR_FNEG, IR_FABS, IR_FSQRT, IR_FFLOOR};
  uint32_t k = rnd(16);
  if (rnd(8) == 0) ins(F, IR_NOP, 0, 0, 0, 0, 0); // as a check leaves that turned out to be needless
  if (checks && rnd(8) == 0) return jcheck(jint());
  if (k < 5) {
    int ty = jfloat();
    ins(F, FLOATS[rnd(rnd(4) ? 5 : 10)], ty, jto(ty), jpick(ty), jpick(ty), jpick(ty));
    return;
  }
  int ty = jint();
  if (k < 8) {
    int op = WRAPPING[rnd(6)];
    if (rnd(2))
      flag(ins(F, op, ty, jto(ty), jpick(ty), (uint32_t)some_imm(), 0), F_IMM);
    else
      ins(F, op, ty, jto(ty), jpick(ty), jpick(ty), 0);
  } else if (k == 8) {
    flag(ins(F, rnd(2) ? IR_SHL : IR_SHR, ty, jto(ty), jpick(ty), rnd((uint32_t)ty_size(ty) * 8), 0), F_IMM);
  } else if (k == 9) {
    ty = jany();
    ins(F, IR_SEL, ty, jto(ty), jcond(), jpick(ty), jpick(ty));
  } else if (k == 10) {
    int to = jany(), from = ty_is_float(to) ? jany() : jint();
    with_x(flag(ins(F, IR_CAST, to, jto(to), jpick(from), 0, 0), F_WRAP), from);
  } else if (k == 11) {
    ty = jany();
    ins(F, IR_MOV, ty, jto(ty), jpick(ty), 0, 0);
  } else if (!checks || k == 12) { // no check, and none needed
    static const uint8_t EXACT[] = {IR_ADD, IR_SUB, IR_MUL};
    uint32_t a = op2i(F, IR_AND, ty, jpick(ty), 15);
    flag(ins(F, EXACT[ty_is_signed(ty) ? rnd(3) : 0], ty, jto(ty), a, rnd(6), 0), F_IMM | F_SAFE);
  } else if (k < 15) {
    static const uint8_t CHECKED[] = {IR_ADD, IR_SUB, IR_MUL};
    uint32_t a = rnd(4) ? op2i(F, IR_AND, ty, jpick(ty), 31) : jpick(ty);
    if (rnd(2))
      flag(ins(F, CHECKED[rnd(3)], ty, jto(ty), a, rnd(5), 0), F_IMM);
    else
      ins(F, CHECKED[rnd(3)], ty, jto(ty), a, rnd(4) ? op2i(F, IR_AND, ty, jpick(ty), 7) : jpick(ty), 0);
  } else {
    jcheck(ty);
  }
}

// A load from the memory that nobody writes, or an odd one.
static void jload(void) {
  int ty = jany(), class = 1;
  uint32_t p = jmem[1], ix = op2i(F, IR_AND, T_I64, rnd(2) ? jround : jpick(T_I64), 15);
  if (jpart == IN_INNER_LOOP && rnd(4))
    ix = rnd(2) ? jstep : op2i(F, IR_AND, T_I64, op2(F, IR_ADDW, T_I64, jstep, jround), 15);
  int m = 1;
  if (jodd == JODD_FIRST_LOADS && jpart == IN_FIRST_PART) m = 2, class = rnd(2) ? 2 : 0;
  if (jodd == JODD_LAST_LOADS && jpart == IN_LAST_PART) m = 2, class = rnd(2) ? 2 : 0;
  if (jodd == JODD_ANY_LOAD && jpart != IN_LAST_PART) m = rnd(2) ? 2 : 4, class = 0;
  if (jodd == JODD_LAST_STORES && jpart != IN_LAST_PART) m = class = 4;
  if (m > 1) p = jmem[m], ty = jkind[m];
  if (rnd(6) == 0)
    ins(F, IR_LD, ty, jto(ty), p, 0, rnd(16) * (uint32_t)ty_size(ty))->x = (uint8_t)class;
  else
    ins(F, IR_LDX, ty, jto(ty), p, ix, 0)->x = (uint8_t)class;
}

static uint32_t jcombine(int ty, uint32_t a, uint32_t b) { // a new value from an old one and one more
  static const uint8_t INTEGER[] = {IR_ADDW, IR_MULW, IR_XOR, IR_SUBW, IR_AND, IR_OR},
                       FLOAT[] = {IR_FADD, IR_FADD, IR_FSUB, IR_FMUL, IR_FDIV};
  if (!ty_is_float(ty)) return op2(F, INTEGER[rnd(6)], ty, a, b);
  uint32_t d = vreg(F, ty);
  if (rnd(3) == 0)
    ins(F, rnd(2) ? IR_FMA : IR_FMS, ty, d, b, jpick(ty), a);
  else
    ins(F, FLOAT[rnd(5)], ty, d, a, b, 0);
  return d;
}

// The odd access itself; what it finds counts for the results.
static void jodd_load(void) {
  bool first =
      jpart == IN_FIRST_PART && (jodd == JODD_FIRST_LOADS || jodd == JODD_ANY_LOAD || jodd == JODD_LAST_STORES);
  bool inner = jpart == IN_INNER_LOOP && (jodd == JODD_ANY_LOAD || jodd == JODD_LAST_STORES);
  bool last = jpart == IN_LAST_PART && jodd == JODD_LAST_LOADS;
  if (!(first || inner || last) || rnd(4) == 0) return;
  int m = jodd == JODD_LAST_STORES || (jodd == JODD_ANY_LOAD && rnd(2)) ? 4 : 2, ty = jkind[m];
  if (jseen && jseen_ty != ty) return;
  if (!jseen && jpart == IN_INNER_LOOP) return; // it has to be there in rounds without a step
  uint32_t d = vreg(F, ty), ix = op2i(F, IR_AND, T_I64, jpart == IN_INNER_LOOP && rnd(2) ? jstep : jround, 15);
  ins(F, IR_LDX, ty, d, jmem[m], ix, 0)->x =
      (uint8_t)(jodd == JODD_ANY_LOAD || (jodd != JODD_LAST_STORES && rnd(2)) ? 0 : m);
  if (jseen)
    ins(F, IR_MOV, ty, jseen, jcombine(ty, jseen, d), 0, 0);
  else
    ins(F, IR_MOV, ty, jseen = vreg(F, jseen_ty = ty), d, 0, 0);
}

static void jcode(uint32_t n, bool checks) {
  while (n-- > 0) {
    F->line = 1 + rnd(4000);
    if (rnd(4) == 0)
      jload();
    else
      jarith(checks);
  }
}

static uint32_t jbase[2], jshift[2]; // where the inner loop stores: set in the first part or before the loop

// One change of memory: load, compute, store, at a place that moves with the step.
static void jchange(int q, int ty, int form) {
  uint32_t p = jbase[q], ix = jstep, class = 2 + (uint32_t)q;
  int32_t off = form & 3;
  if (form & 4) ix = safe2i(F, IR_ADD, T_I64, ix, off);
  if (form & 8) ix = safe2(F, IR_ADD, T_I64, ix, jshift[q]);
  if (form & 16) ix = safe2(F, IR_ADD, T_I64, jshift[q], ix);
  if (jodd == JODD_PLACE && rnd(2)) ix = op2(F, IR_ADDW, T_I64, ix, op2i(F, IR_AND, T_I64, jround, 3));
  if (jodd == JODD_STILL) ix = jshift[q];
  if (jodd == JODD_TURNS) { // it comes back to a place
    uint32_t k = jcounter_ty == T_U8 && ty_size(ty) == 1 && rnd(2) ? 6 : rnd(jmoving ? 6 : 4);
    if (k < 2)
      ix = op2i(F, k ? IR_AND : IR_SHR, T_I64, ix, 3);
    else if (k == 2)
      ix = safe2(F, IR_ADD, T_I64, jstep, op2i(F, IR_AND, T_I64, jstep, 3));
    else if (k == 3)
      ix = safe2(F, IR_ADD, T_I64, jstep,
                 safe2(F, IR_MUL, T_I64, jstep, safe2(F, IR_SUB, T_I64, iconst(F, T_I64, 10), jstep)));
    else if (k < 6)
      ix = op2(F, IR_ADDW, T_I64, jstep, jmoving);
    else
      with_x(flag(ins(F, IR_CAST, T_I64, ix = vreg(F, T_I64), op2i(F, IR_MULW, T_U8, jcounter, 64), 0, 0), F_SAFE),
             T_U8);
  }
  uint32_t near = 0;
  if (jodd == JODD_OTHER_PLACE && rnd(2))
    near = op2i(F, IR_ADDW, T_I64, jstep, 1 + (int32_t)rnd(3)),
    ix = op2i(F, IR_ADDW, T_I64, jstep, 1 + (int32_t)rnd(3));
  bool direct = form & 32;
  uint32_t at = 0, old = vreg(F, ty), n = 1 + rnd(2);
  if (direct) flag(ins(F, IR_LEA, T_PTR, at = vreg(F, T_PTR), p, ix, (uint32_t)ty_size(ty)), 0);
  while (n-- > 0) {
    bool load = rnd(4);
    uint32_t value = jpick(ty), other = ix;
    int with = ty;
    if (jodd == JODD_OTHER_PLACE && rnd(2)) other = near ? near : op2i(F, IR_ADDW, T_I64, ix, 1);
    if (jodd == JODD_OTHER_TYPE && !ty_is_float(ty) && rnd(2)) with = ty == T_U8 ? T_I16 : T_U8;
    if (load && other == ix && with == ty && direct)
      ins(F, IR_LD, ty, old, at, 0, 0)->x = (uint8_t)class;
    else if (load && with == ty)
      ins(F, IR_LDX, ty, old, p, other, 0)->x = (uint8_t)class;
    else if (load)
      ins(F, IR_LDX, with, old = vreg(F, with), p, ix, 0)->x = (uint8_t)class;
    if (load && with != ty)
      value = vreg(F, ty), with_x(flag(ins(F, IR_CAST, ty, value, old, 0, 0), F_WRAP), with), old = vreg(F, ty);
    else if (load && jchecks && !ty_is_float(ty) && rnd(2))
      value = op2(F, rnd(2) ? IR_ADD : IR_MUL, ty, old, value);
    else if (load)
      value = jcombine(ty, old, value);
    if (jodd == JODD_ANY_STORE) class = 0;
    if (direct && rnd(2))
      ins(F, IR_ST, ty, 0, at, value, 0)->x = (uint8_t)class;
    else
      ins(F, IR_STX, ty, 0, p, ix, value)->x = (uint8_t)class;
    if (rnd(3) == 0) jcode(1, false);
  }
}

static void jinner(int counter, uint32_t start, uint32_t end, int32_t last, int by, bool guard, const int form[2],
                   int n, bool checks) {
  uint32_t j = vreg(F, counter), top = label(F), out = label(F);
  bool imm = !end;
  int cc = by < 0 ? CC_GT : rnd(4) || by > 1 || jodd == JODD_STEP || jodd == JODD_END ? CC_LT : CC_NE;
  ins(F, IR_MOV, counter, j, start, 0, 0);
  if (guard && imm)
    jcci(F, counter, j, by > 0 ? CC_GE : CC_LE, last, out);
  else if (guard)
    jcc(F, counter, j, by > 0 ? CC_GE : CC_LE, end, out);
  ins(F, IR_LOOP, 0, 0, 0, 0, 0);
  place(F, top);
  jpart = IN_INNER_LOOP;
  jstep = jcounter = j, jcounter_ty = counter, jchecks = checks;
  if (counter != T_I64)
    with_x(flag(ins(F, IR_CAST, T_I64, jstep = vreg(F, T_I64), j, 0, 0), rnd(2) ? F_SAFE : 0), counter);
  for (int t = 0; t < 5; t++) // these belong to one step
    for (int k = 0; k < 2; k++)
      ins(F, IR_MOV, jty[t], jtemp[jty[t]][k], k ? jgiven[jty[t]][0] : jfirst[jty[t]][k], 0, 0);
  jcode(rnd(4), checks);
  jodd_load();
  for (int q = 0; q < n; q++) jchange(q, jkind[2 + q], form[q]);
  if (jmoving) flag(ins(F, IR_ADDW, T_I64, jmoving, jmoving, (uint32_t)-(1 + (int32_t)rnd(2)), 0), F_IMM);
  for (uint32_t k = n ? rnd(3) : 1 + rnd(2); k-- > 0;) { // sums of the inner loop
    int ty = rnd(3) ? jfloat() : jint();
    ins(F, IR_MOV, ty, jacc[ty], jcombine(ty, jacc[ty], jpick(ty)), 0, 0);
  }
  if (jodd == JODD_STEP && rnd(2)) flag(ins(F, IR_ADDW, counter, j, j, 1, 0), F_IMM);
  if (jodd == JODD_END && end && rnd(2)) {
    uint32_t less = vreg(F, counter);
    with_x(flag(ins(F, IR_CAST, counter, less, op2i(F, IR_AND, T_I64, jround, 1), 0, 0), F_WRAP), T_I64);
    ins(F, IR_SUBW, counter, end, end, less, 0);
  }
  flag(ins(F, IR_ADD, counter, j, j, (uint32_t)by, 0), F_IMM | F_SAFE);
  if (imm)
    jcci(F, counter, j, cc, last, top);
  else
    jcc(F, counter, j, cc, end, top);
  ins(F, IR_ENDLOOP, 0, 0, 0, 0, 0);
  place(F, out);
}

static void jam(uint32_t i) {
  static const uint8_t OUTER[] = {T_I64, T_I64, T_I64, T_I64, T_I32, T_U64, T_U32, T_U8, T_I16, T_I8, T_U16};
  static const uint8_t INNER[] = {T_I64, T_I64, T_I64, T_I64, T_I32, T_U64, T_U32, T_U8, T_I16};
  int ty = OUTER[rnd(11)], counter = INNER[rnd(9)], by = 1 + (rnd(4) ? 0 : (int)rnd(3)),
      n = rnd(4) ? 1 + (int)rnd(2) : 0;
  uint32_t x = vreg(F, ty), end = 0, top = label(F), next = label(F), out = label(F), after = label(F);
  int32_t rounds = (int32_t)rnd(21) * by, few = (int32_t)rnd(21);
  jodd = rnd(2) ? JODD_NONE : (int)rnd(JODD_COUNT);
  jseen = jmoving = 0;
  bool endless = rnd(24) == 0; // the end is as far below the start as it can be: one round
  if (endless) ty = T_I64, F->f.vty[x] = T_I64;
  bool turned = ty_is_signed(counter) && rnd(8) == 0, checks = !n || jodd == JODD_ELSE || rnd(16) == 0;
  // The outer loop: from a small number to an end that is given or known.
  ins(F, IR_ICONST, ty, x, 0, endless ? 1 + rnd(2) : rnd(3) ? 0 : rnd(3), 0);
  if (endless)
    end = iconst(F, ty, jmin(ty));
  else if (rnd(3))
    with_x(flag(ins(F, IR_CAST, ty, end = vreg(F, ty), op2i(F, IR_AND, T_I64, i, 31), 0, 0), F_WRAP), T_I64);
  if (rnd(4) && !endless) end ? jcc(F, ty, x, CC_GE, end, out) : jcci(F, ty, x, CC_GE, rounds, out);
  // The inner one.
  if (jodd == JODD_TURNS) few = (int32_t)rnd(10);
  int32_t from = (int32_t)rnd(3), stop = from + few, stride = turned ? -1 : 1 + (rnd(4) ? 0 : (int)rnd(2));
  uint32_t start = iconst(F, counter, turned ? stop : from), given = 0;
  if (!turned && jodd != JODD_TURNS && rnd(3))
    with_x(flag(ins(F, IR_CAST, counter, given = vreg(F, counter),
                    op2i(F, IR_AND, T_I64, rnd(2) ? i : jgiven[T_I64][1], 15), 0, 0),
                F_WRAP),
           T_I64);
  uint32_t limit = given;
  int form[2];
  for (int q = 0; q < 2; q++) form[q] = (int)rnd(64), jbase[q] = jmem[2 + q], jshift[q] = iconst(F, T_I64, rnd(4));
  uint32_t shift[2] = {jshift[0], jshift[1]}, base[2] = {jbase[0], jbase[1]};
  bool inside = rnd(2); // the first part computes the places and the end again in every round
  ins(F, IR_LOOP, 0, 0, 0, 0, 0);
  place(F, top);
  F->line = 1 + rnd(4000);
  jpart = IN_FIRST_PART;
  jround = x;
  if (ty != T_I64) with_x(ins(F, IR_CAST, T_I64, jround = vreg(F, T_I64), x, 0, 0), ty);
  for (int t = 0; t < 5; t++) { // set in every round, before anything else
    int to = jty[t];
    for (int k = 0; k < JV; k++) {
      uint32_t ix = op2i(F, IR_AND, T_I64, op2i(F, IR_MULW, T_I64, jround, 1 + (int32_t)rnd(5)), 15),
               v = jfirst[to][k] = vreg(F, to);
      if (rnd(3))
        ins(F, IR_LDX, to, v, jmem[1], ix, 0)->x = 1;
      else
        with_x(flag(ins(F, IR_CAST, to, v, ix, 0, 0), F_WRAP), T_I64);
    }
    for (int k = 0; k < 2; k++) jtemp[to][k] = vreg(F, to);
    jacc[to] = vreg(F, to);
    if (jodd == JODD_ACC && rnd(2))
      jacc[to] = jsum[to][1];
    else if (rnd(2))
      ins(F, IR_MOV, to, jacc[to], jgiven[to][rnd(JV)], 0, 0);
    else if (ty_is_float(to))
      ins(F, IR_FCONST, to, jacc[to], 0, 0, 0);
    else
      ins(F, IR_ICONST, to, jacc[to], 0, rnd(3), 0);
  }
  jodd_load();
  jcode(rnd(5), true);
  if (rnd(4) == 0) { // a part of the code that some rounds leave out: what it sets keeps an older value
    uint32_t skip = label(F);
    jjump_if(skip, true);
    jcode(1 + rnd(3), true);
    place(F, skip);
  }
  if (rnd(6) == 0) { // two ways
    uint32_t other = label(F), join = label(F);
    jjump_if(other, true);
    jcode(1 + rnd(2), true);
    jmp(F, join);
    place(F, other);
    jcode(1 + rnd(2), true);
    place(F, join);
  }
  if (rnd(4) == 0) jjump_if(rnd(2) ? next : after, true); // no inner loop in this round
  jcode(rnd(3), true);
  if (jodd == JODD_TURNS && rnd(2)) ins(F, IR_ICONST, T_I64, jmoving = vreg(F, T_I64), 0, 20, 0);
  if (inside) {
    for (int q = 0; q < 2; q++) {
      jshift[q] = rnd(2) ? op2i(F, IR_ADD, T_I64, shift[q], 0) : op2i(F, IR_MULW, T_I64, shift[q], 1);
      if (rnd(2))
        flag(ins(F, IR_LEA, T_PTR, jbase[q] = vreg(F, T_PTR), base[q], rnd(3), 8), F_IMM);
      else
        ins(F, IR_LEA, T_PTR, jbase[q] = vreg(F, T_PTR), base[q], shift[q], 8);
    }
    if (given) limit = rnd(2) ? op2i(F, IR_SUB, counter, given, 0) : op2i(F, IR_MULW, counter, given, 1);
  }
  if (jodd == JODD_START || (jodd == JODD_END && !limit)) {
    uint32_t t = op2i(F, IR_AND, T_I64, jround, 1);
    uint32_t w = vreg(F, counter);
    with_x(flag(ins(F, IR_CAST, counter, w, t, 0, 0), F_WRAP), T_I64);
    start = op2(F, turned ? IR_SUBW : IR_ADDW, counter, start, w);
  } else if (jodd == JODD_END) {
    uint32_t t = op2i(F, IR_AND, T_I64, jround, 3);
    uint32_t w = vreg(F, counter);
    with_x(flag(ins(F, IR_CAST, counter, w, t, 0, 0), F_WRAP), T_I64);
    limit = op2(F, IR_ADDW, counter, given, w);
  }
  bool guard = rnd(4) || limit || few == 0 || jodd == JODD_START;
  uint32_t cold = 0, join = label(F);
  if (rnd(3) == 0) { // two copies of the inner loop; a test before them selects one
    uint32_t bad = iconst(F, T_BOOL, 0), t = vreg(F, T_I64), c = vreg(F, T_BOOL);
    flag(ins(F, IR_MULF, T_I64, t, jround, 1 + rnd(3), bad), F_IMM);
    flag(ins(F, IR_ADDF, T_I64, t, t, rnd(9), bad), F_IMM);
    with_x(ins(F, IR_CMP, T_U64, c, t, iconst(F, T_I64, rnd(3) ? 100 : rnd(60)), 0), CC_GE);
    ins(F, IR_OR, T_BOOL, bad, bad, c, 0);
    flag(ins(F, IR_JNZ, T_BOOL, 0, bad, 0, cold = label(F)), F_UNLIKELY);
  }
  jinner(counter, start, limit, turned ? from : stop, stride, guard, form, n, checks);
  if (cold) {
    jmp(F, join);
    place(F, cold);
    uint32_t at = F->f.ncode;
    jinner(counter, start, limit, turned ? from : stop, stride, guard, form, n, true);
    while (F->f.code[at].op != IR_LOOP) at++;
    F->f.code[at].a = 1;
    place(F, join);
  }
  place(F, after);
  // The last part.
  jpart = IN_LAST_PART;
  for (int t = 0; t < 5; t++) ins(F, IR_MOV, jty[t], jlate[jty[t]] = vreg(F, jty[t]), jfirst[jty[t]][0], 0, 0);
  if (jodd == JODD_LAST_LOADS) jseen = 0;
  jodd_load();
  if (jseen) ins(F, IR_MOV, jseen_ty, jsum[jseen_ty][0], jcombine(jseen_ty, jsum[jseen_ty][0], jseen), 0, 0);
  for (uint32_t k = 1 + rnd(4); k-- > 0;) {
    F->line = 1 + rnd(4000);
    int to = jany();
    uint32_t skip = label(F);
    bool maybe = rnd(4) == 0;
    if (maybe) jjump_if(skip, false);
    if (rnd(3)) {
      ins(F, IR_MOV, to, jsum[to][rnd(2)], jcombine(to, jsum[to][rnd(2)], rnd(2) ? jacc[to] : jpick(to)), 0, 0);
    } else if (rnd(3)) {
      int m = jodd == JODD_LAST_STORES && rnd(4) == 0 ? 2 : 4;
      uint32_t ix = op2i(F, IR_AND, T_I64, rnd(4) ? jround : jpick(T_I64), 15);
      ins(F, IR_STX, jkind[m], 0, jmem[m], ix, jpick(jkind[m]))->x = (uint8_t)m;
    } else {
      jcode(1 + rnd(2), true);
    }
    place(F, skip);
  }
  if (jodd == JODD_COUNTER) {
    uint32_t skip = label(F);
    jjump_if(skip, true);
    flag(ins(F, IR_ADD, ty, x, x, 1, 0), F_IMM | F_SAFE);
    place(F, skip);
  }
  place(F, next);
  flag(ins(F, IR_ADD, ty, x, x, (uint32_t)by, 0), F_IMM | F_SAFE);
  if (end)
    jcc(F, ty, x, CC_LT, end, top);
  else
    jcci(F, ty, x, CC_LT, rounds, top);
  ins(F, IR_ENDLOOP, 0, 0, 0, 0, 0);
  place(F, out);
  if (rnd(4) == 0) store_at(F, ty, jmem[4], 38 * 8, x);
  jodd = JODD_NONE;
  jpart = IN_NONE;
}

static void jam_cases(uint32_t n) {
  for (uint32_t c = 0; c < n; c++) {
    reseed(2000000 + c);
    if (ronly != ~0u && c != ronly) continue;
    begin("jam", IR_NOP, T_I64, (int)c);
    uint32_t i = in(T_I64), d = in(T_F64);
    for (uint32_t k = 1; k <= 4; k++)
      flag(ins(F, IR_LEA, T_PTR, jmem[k] = vreg(F, T_PTR), P, MEM + (k - 1) * JWORDS, 8), F_IMM);
    uint32_t v = op2i(F, IR_ADDW, T_I64, op2i(F, IR_AND, T_I64, i, 1023), 1);
    for (uint32_t k = 0; k < 16; k++) { // mostly small numbers, and some doubles
      if (rnd(3))
        ins(F, IR_ST, T_F64, 0, jmem[1], fconst(F, T_F64, (int32_t)rnd(64) * (rnd(2) ? 0.1 : 0.25) - 4), k * 8)->x = 1;
      else
        ins(F, IR_ST, T_I64, 0, jmem[1], op2i(F, IR_MULW, T_I64, v, 1 + (int32_t)rnd(9)), k * 8)->x = 1;
    }
    for (int t = 0; t < 5; t++) {
      static const uint8_t WHOLE[] = {T_I64, T_I64, T_I32, T_U8, T_U32, T_I16, T_U16, T_I8, T_U64};
      int ty;
    again:
      ty = t < 3 ? WHOLE[rnd(9)] : t == 3 ? T_F64 : T_F32;
      for (int k = 0; k < t; k++)
        if (jty[k] == ty) goto again;
      if (t == 0) ty = T_I64;
      jty[t] = (uint8_t)ty;
      for (int k = 0; k < JV + 3; k++) {
        uint32_t a = vreg(F, ty);
        if (ty_is_float(ty) && k)
          ins(F, IR_FCONST, ty, a, 0, k & 1 ? 0x9999999A : 0, k & 1 ? 0x3FD99999 : 0x40080000); // 0.4, 3
        else if (ty_is_float(ty))
          with_x(ins(F, IR_CAST, ty, a, d, 0, 0), T_F64);
        else if (k)
          ins(F, IR_ICONST, ty, a, 0, 1 + rnd(20), 0);
        else
          with_x(flag(ins(F, IR_CAST, ty, a, i, 0, 0), F_WRAP), T_I64);
        *(k < JV ? &jgiven[ty][k] : k == JV ? &jkept[ty] : &jsum[ty][k - JV - 1]) = a;
      }
    }
    for (int k = 2; k <= 4; k++) jkind[k] = jty[rnd(5)];
    if (rnd(3)) {
      jam(i);
    } else { // a loop around it
      uint32_t y = iconst(F, T_I64, 0), top = label(F);
      ins(F, IR_LOOP, 0, 0, 0, 0, 0);
      place(F, top);
      with_x(ins(F, IR_CAST, T_F64, jgiven[T_F64][2], y, 0, 0), T_I64);
      jam(i);
      flag(ins(F, IR_ADD, T_I64, y, y, 1, 0), F_IMM | F_SAFE);
      jcci(F, T_I64, y, CC_LT, 2, top);
      ins(F, IR_ENDLOOP, 0, 0, 0, 0, 0);
    }
    if (rnd(4) == 0) jam(i);
    for (int t = 0; t < 5; t++) out(jsum[jty[t]][0]), out(jsum[jty[t]][1]), out(jkept[jty[t]]);
    end();
  }
}
