// llvm_lanes.h - outer loops whose rounds run eight at a time, in step. Included by llvm.c.
//
// LLVM vectorises innermost loops. It gives up when each step needs the result of the one before
// (strict float sums, iterated formulas) or when the loop may end early. If the rounds of the loop
// around it do not depend on each other, eight of them can run side by side instead:
//
//     for i in 0..n                           for i in 0..n by 8
//       compute, with inner loops      ->       compute on vectors, one lane for each round
//       store, add up, print                    for each lane: store, add up, print
//
// The second part of a round runs lane by lane in the old order, so every result has the same bits as
// before. The first part has no effects. If a lane fails a check there, nothing has happened yet: the
// old loop, which also does the last rounds, starts again at the first of the eight and reports it.
//
// Lanes may take different ways. The code is then run from top to bottom with a mask of the active
// lanes: at a jump, the lanes that take it fall asleep until the code gets to the label. A vreg with
// the same value in all active lanes stays a scalar; the others live in vector slots. The same walk
// over the code first finds out which are which, until nothing changes, and then prints.

enum { LANES = 8, MORE_LANES = 16, MAX_NUMBERS = 192, MAX_PLACES = 60, MAX_DEPTH = 4 };
#ifndef HUZ_FUSE // after so many steps the old loop takes over: perhaps it stops before the round that never ends
#define HUZ_FUSE (1 << 30)
#endif

typedef struct {
  uint64_t w[MAX_NUMBERS / 64];
} Set; // of vregs, by their number in the nest

static const Set EVERY = {{~0ull, ~0ull, ~0ull}};

static inline bool set_has(const Set *s, uint32_t i) { return s->w[i / 64] >> i % 64 & 1; }

static inline void set_add(Set *s, uint32_t i) { s->w[i / 64] |= 1ull << i % 64; }

static inline void set_del(Set *s, uint32_t i) { s->w[i / 64] &= ~(1ull << i % 64); }

#define SET_OP(name, expr)                                    \
  static inline Set name(Set a, Set b) {                      \
    for (int i = 0; i < MAX_NUMBERS / 64; i++) a.w[i] = expr; \
    return a;                                                 \
  }
SET_OP(set_or, a.w[i] | b.w[i])
SET_OP(set_and, a.w[i] & b.w[i])
SET_OP(set_minus, a.w[i] & ~b.w[i])

static inline bool set_same(const Set *a, const Set *b) { return !memcmp(a, b, sizeof *a); }

typedef struct {   // what is known at a point of the code
  Set vary;        // the lanes differ: the value is in the vector slot
  Set both;        // they do not, but the vector slot is up to date as well
  uint64_t asleep; // the places where lanes may be sleeping
  bool flows;      // the code here runs, perhaps only for lanes that wake up further down
  bool on;         // lanes may be active
  bool none;       // but perhaps none is
} State;

static State join(State a, State b) {
  if (!a.flows) return b;
  if (!b.flows) return a;
  State r = {.flows = true, .on = a.on || b.on, .none = a.none || b.none, .asleep = a.asleep | b.asleep};
  if (!r.on)
    r.both = EVERY; // nobody has any values
  else
    r.vary = !a.on   ? b.vary
             : !b.on ? a.vary
                     : set_or(a.vary, b.vary),
    r.both = !a.on   ? b.both
             : !b.on ? a.both
                     : set_and(a.both, b.both);
  return r;
}

typedef struct { // a label, or the end of an inner loop
  uint32_t at;   // the instruction
  uint32_t block;
  State jumps; // what is known when a real jump arrives
  Set vary;    // vregs in which the lanes differ from here on
  Set differ;  // the same for the lanes that sleep here
  Set both;    // vregs that the sleeping lanes have in both forms
} Place;

typedef struct {
  uint32_t start, end; // LOOP and ENDLOOP
  uint32_t head, exit; // places
  Set counters;        // vregs kept in both forms: only changed by adding a constant
  bool checked;        // some check in it fails for single lanes
  // the cost of one step, in cycles: eight lanes, and one round alone
  double units, slow, alone_units, alone_slow, chain;
  bool hard; // LLVM cannot vectorise it by itself
} Inner;

typedef struct {
  __int128 lo, hi;
} Range;

static Range type_range(int ty);

static inline bool within(Range a, Range b) { return a.lo >= b.lo && a.hi <= b.hi; }

static bool is_small(Range a) { return within(a, type_range(T_I32)); }

typedef struct Nest {
  Em *e;
  const IrFunc *f;
  uint32_t id;
  uint32_t loop, end;           // LOOP and ENDLOOP
  uint32_t body, commit, latch; // [body, commit) runs in step, [commit, latch) once for each lane
  uint32_t head;                // label
  uint32_t iv;                  // the counter: the same code for iv, iv + 1, ..., iv + 7
  uint32_t block, nblock;       // the blocks of the body
  uint8_t *number;              // by vreg: 1 + its number, for vregs that the nest changes
  uint32_t vreg[MAX_NUMBERS], nnumber;
  uint8_t cell[MAX_NUMBERS]; // type of the elements in the vector slot; T_BOOL: a mask
  uint8_t *place_of;         // by label: 1 + its place
  Place place[MAX_PLACES];
  uint32_t nplace;
  Inner inner[MAX_PLACES]; // all inner loops
  uint32_t ninner, last_inner;
  uint32_t around[MAX_DEPTH], depth; // those around the current instruction
  Set *live;                         // by block: needed at its start
  Set outside;                       // vregs that the code outside the loop reads
  Set restore;    // written in both parts: every lane starts its second part with the value of the first
  Range *range;   // by vreg
  int16_t *late;  // by vreg: latency since the start of the step, -1 = does not depend on the last one
  Set slots;      // vregs that need a vector slot
  uint64_t masks; // places that need one
  State now;
  uint32_t at;                  // the current instruction
  uint8_t mask;                 // type of the elements of masks, see mask_width
  uint8_t lanes;                // rounds at a time: LANES, or MORE_LANES (see more_pays)
  bool word;                    // masks are whole numbers in ordinary registers
  bool early;                   // so it is cheap to ask at once whether lanes that leave a loop were the last
  Set words;                    // so are these counters
  bool ok, changed, say, tally; // no obstacle so far; another round of analysis; print; add up costs
  bool checked;                 // some check fails for single lanes
} Nest;

#ifdef HUZ_WHY_NOT // to see what keeps a loop from running in step
#define obstacle(N)                                                                                                \
  ((void)((N)->ok && fprintf(stderr, "%s: loop %u: line %d, instruction %u %s\n", (N)->e->mod->symbol[(N)->e->fi], \
                             (N)->loop, __LINE__, (N)->at, ir_op_name((N)->f->code[(N)->at].op))),                 \
   (void)((N)->ok = false))
#else
static void obstacle(Nest *N) { N->ok = false; }
#endif
#define refuse(N) (obstacle(N), false)

static inline bool varies(const Nest *N, uint32_t v) {
  return N->number[v] && set_has(&N->now.vary, N->number[v] - 1u);
}

// ---------------------------------------------------------------- vectors as text
static void put_vector(Em *e, Val a) { // a register, or a constant for all lanes
  if (a.k == V_SSA) {
    P("%", a.v);
    return;
  }
  for (int i = 0; i < e->lanes; i++) P(i ? ", " : "<", TV(a));
  P(">");
}

#define VT(ty) ((VtArg){(uint8_t)(ty)})         // <8 x double>, or <16 x double>
#define LANE_BIT(e) (1 << ((e)->lanes - 8) / 4)  // 8, 12 or 16 lanes in the lists of what has to be declared

static Val vec2(Em *e, const char *op, Val a, Val b) {
  room(&e->t, 4096);
  uint32_t r = ssa(e);
  P(op, " ", VT(a.ty), " ");
  put_vector(e, a);
  P(", ");
  put_vector(e, b);
  P("\n");
  return v_ssa(r, a.ty);
}

static Val vec_conv(Em *e, const char *op, Val a, int ty) {
  room(&e->t, 4096);
  uint32_t r = ssa(e);
  P(op, " ", VT(a.ty), " ");
  put_vector(e, a);
  P(" to ", VT(ty), "\n");
  return v_ssa(r, ty);
}

static Val vec_call(Em *e, const char *name, const char *type, const char *flags, Val a, const Val *b, const Val *c) {
  room(&e->t, 4096);
  uint32_t r = ssa(e);
  P("call", flags, VT(a.ty), " @llvm.", name, ".v", (uint32_t)e->lanes, type, "(", VT(a.ty), " ");
  put_vector(e, a);
  if (b) P(", ", VT(b->ty), " "), put_vector(e, *b);
  if (c) P(", ", VT(c->ty), " "), put_vector(e, *c);
  P(")\n");
  return v_ssa(r, a.ty);
}

static Val splat(Em *e, Val a) {
  if (a.k == V_INT || a.k == V_FLT) return a;
  room(&e->t, 4096);
  uint32_t r = ssa(e), q;
  P("insertelement ", VT(a.ty), " poison, ", TV(a), ", i64 0\n");
  q = ssa(e);
  P("shufflevector ", VT(a.ty), " %", r, ", ", VT(a.ty), " poison, ", VT(T_I32), " zeroinitializer\n");
  return v_ssa(q, a.ty);
}

// Elements of another integer type with the same values, or their low bits.
static Val vec_fit(Em *e, Val a, int ty) {
  if (a.k == V_INT) return v_int((int64_t)canon(a.v, ty), ty);
  if (CLS[a.ty] == CLS[ty] || ty_is_float(ty)) return a.ty = (uint8_t)ty, a;
  return vec_conv(e, BITS[a.ty] > BITS[ty] ? "trunc" : ty_is_signed(a.ty) ? "sext" : "zext", a, ty);
}

// Masks: -1 in the lanes that are meant, 0 in the others. Either vectors, or one whole number of 64 or 128
// bits (e->word) that holds the eight elements side by side. Constants are the same for all lanes.
static const char *word_type(const Em *e, int ty) {
  switch (BITS[ty] * e->lanes) {
  case 64: return "i64";
  case 96: return "i96";
  case 128: return "i128";
  case 192: return "i192";
  default: return "i256";
  }
}

static Val to_word(Em *e, Val a) { // the vector a in ordinary registers
  if (a.k == V_INT) return a;
  room(&e->t, 4096);
  uint32_t r = ssa(e);
  P("bitcast ", VT(a.ty), " %", a.v, " to ", word_type(e, a.ty), "\n");
  return v_ssa(r, a.ty);
}

static Val from_word(Em *e, Val a) {
  if (a.k == V_INT) return a;
  room(&e->t, 4096);
  uint32_t r = ssa(e);
  P("bitcast ", word_type(e, a.ty), " %", a.v, " to ", VT(a.ty), "\n");
  return v_ssa(r, a.ty);
}

static Val mask_lanes(Em *e, Val m) { return e->word ? from_word(e, m) : m; } // as a vector

static Val mask_op(Em *e, const char *op, Val a, Val b) {
  if (!e->word) return vec2(e, op, a, b);
  room(&e->t, 4096);
  uint32_t r = ssa(e);
  P(op, " ", word_type(e, e->mask), " ");
  if (a.k == V_INT)
    P(a.v ? "-1" : "0");
  else
    P("%", a.v);
  if (b.k == V_INT)
    P(b.v ? ", -1\n" : ", 0\n");
  else
    P(", %", b.v, "\n");
  return v_ssa(r, e->mask);
}

static Val vec_mask(Em *e, Val bits) { // from <8 x i1>
  bits.ty = T_BOOL;
  bits = vec_conv(e, "sext", bits, e->mask);
  return e->word ? to_word(e, bits) : bits;
}

static Val mask_splat(Em *e, Val bit) { // the same bit for all lanes
  if (bit.k == V_INT) return v_int(bit.v & 1 ? -1 : 0, e->mask);
  if (!e->word) return splat(e, conv(e, "sext", bit, e->mask));
  room(&e->t, 4096);
  uint32_t r = ssa(e);
  P("sext ", TV(bit), " to ", word_type(e, e->mask), "\n");
  return v_ssa(r, e->mask);
}

static Val vec_not(Em *e, Val m) {
  return m.k == V_INT ? v_int((int64_t)~m.v, e->mask) : mask_op(e, "xor", m, v_int(-1, e->mask));
}

static Val vec_and(Em *e, Val a, Val b) {
  if (a.k == V_INT) return a.v ? b : a;
  if (b.k == V_INT) return b.v ? a : b;
  return mask_op(e, "and", a, b);
}

static Val mask_blend(Em *e, Val mask, Val a, Val b) {
  if (mask.k == V_INT) return mask.v ? a : b;
  return mask_op(e, "or", vec_and(e, a, mask), vec_and(e, b, vec_not(e, mask)));
}

// The lanes of a where the mask is set, of b elsewhere.
static Val vec_blend(Em *e, Val mask, Val a, Val b) {
  if (mask.k == V_INT) return mask.v ? a : b;
  static const uint8_t PLAIN[4] = {T_I64, T_I32, T_I16, T_I8};
  int ty = a.ty, bits = ty == T_F64 ? T_I64 : ty == T_F32 ? T_I32 : PLAIN[width_ix(ty)];
  if (ty_is_float(ty)) a = vec_conv(e, "bitcast", a, bits), b = vec_conv(e, "bitcast", b, bits);
  a.ty = b.ty = (uint8_t)bits;
  mask = vec_fit(e, mask_lanes(e, mask), bits);
  Val x = vec2(e, "and", a, mask), y = vec2(e, "and", b, vec2(e, "xor", mask, v_int(-1, bits)));
  x = vec2(e, "or", x, y);
  if (ty_is_float(ty)) return vec_conv(e, "bitcast", x, ty);
  return x.ty = (uint8_t)ty, x;
}

static Val vec_any(Em *e, Val mask) {
  if (mask.k == V_INT) return v_int(mask.v != 0, T_BOOL);
  if (e->mask != T_I64) { // eight bytes in one register
    room(&e->t, 4096);
    if (!e->word) mask = to_word(e, vec_conv(e, "trunc", mask, T_I8));
    uint32_t r = ssa(e);
    P("icmp ne ", word_type(e, mask.ty), " %", mask.v, ", 0\n");
    return v_ssa(r, T_BOOL);
  }
  room(&e->t, 4096);
  e->used.lanes_any |= LANE_BIT(e);
  uint32_t r = ssa(e);
  P("call i64 @llvm.vector.reduce.or.v", (uint32_t)e->lanes, "i64(", VT(T_I64), " ");
  put_vector(e, mask);
  P(")\n");
  return icmp(e, "ne", v_ssa(r, T_I64), v_int(0, T_I64));
}

// Slots: "active", "bad", "m3" (the lanes sleeping at place 3), "v5" (vreg number 5).
static void put_slot(const Nest *N, const char *what, uint32_t k) {
  Em *e = N->e;
  P("%Q", N->id, ".", what);
  if (k != NONE) P(k);
}

static Val vec_load(const Nest *N, const char *what, uint32_t k, int ty) {
  Em *e = N->e;
  room(&e->t, 4096);
  uint32_t r = ssa(e);
  P("load ", VT(ty), ", ptr ");
  put_slot(N, what, k);
  P("\n");
  return v_ssa(r, ty);
}

static void vec_store(const Nest *N, const char *what, uint32_t k, Val a) {
  Em *e = N->e;
  room(&e->t, 4096);
  P("  store ", VT(a.ty), " ");
  put_vector(e, a);
  P(", ptr ");
  put_slot(N, what, k);
  P("\n");
}

static Val word_load(const Nest *N, const char *what, uint32_t k, int ty) {
  Em *e = N->e;
  room(&e->t, 4096);
  uint32_t r = ssa(e);
  P("load ", word_type(e, ty), ", ptr ");
  put_slot(N, what, k);
  P("\n");
  return v_ssa(r, ty);
}

static void word_store(const Nest *N, const char *what, uint32_t k, Val a, int ty) {
  Em *e = N->e;
  room(&e->t, 4096);
  P("  store ", word_type(e, ty), " ");
  if (a.k == V_INT)
    P(a.v ? "-1" : "0");
  else
    P("%", a.v);
  P(", ptr ");
  put_slot(N, what, k);
  P("\n");
}

static Val mask_load(const Nest *N, const char *what, uint32_t k) {
  return N->word ? word_load(N, what, k, N->mask) : vec_load(N, what, k, N->mask);
}

static void mask_store(const Nest *N, const char *what, uint32_t k, Val m) {
  if (N->word)
    word_store(N, what, k, m, N->mask);
  else
    vec_store(N, what, k, m);
}

// The slots of vregs, except for bools: always as vectors.
static Val cell_load(const Nest *N, uint32_t k) {
  return set_has(&N->words, k) ? from_word(N->e, word_load(N, "v", k, N->cell[k])) : vec_load(N, "v", k, N->cell[k]);
}

static Val all_lanes(Em *e, Val a) { // a constant as a vector value
  if (a.k != V_INT) return a;
  return vec2(e, "or", a, v_int(0, a.ty));
}

static void cell_store(const Nest *N, uint32_t k, Val a) {
  if (set_has(&N->words, k))
    word_store(N, "v", k, to_word(N->e, all_lanes(N->e, a)), N->cell[k]);
  else
    vec_store(N, "v", k, a);
}

static void put_place(const Nest *N, uint32_t p) {
  Em *e = N->e;
  P("%Q", N->id, ".", p);
}

// ---------------------------------------------------------------- values
static Val active(const Nest *N) {
  return N->now.asleep ? mask_load(N, "active", NONE) : v_int(N->now.on ? -1 : 0, N->mask);
}

// Vreg v in all lanes as elements of type ty. Bools: see mask_of.
static Val lanes_of(const Nest *N, uint32_t v, int ty) {
  Em *e = N->e;
  if (varies(N, v)) {
    uint32_t k = N->number[v] - 1u;
    if (N->cell[k] == T_BOOL)
      return vec_fit(e, vec2(e, "and", mask_lanes(e, mask_load(N, "v", k)), v_int(1, N->mask)), ty);
    return vec_fit(e, cell_load(N, k), ty);
  }
  Val a = use(e, v);
  if (ty_is_float(ty)) return splat(e, as(e, a, ty));
  if (a.k == V_INT) return v_int((int64_t)canon(a.v, ty), ty);
  if (CLS[a.ty] != CLS[ty]) a = BITS[ty] == 64 ? to64(e, a) : from64(e, to64(e, a), ty);
  return a.ty = (uint8_t)ty, splat(e, a);
}

static Val mask_of(const Nest *N, uint32_t v) {
  Em *e = N->e;
  return varies(N, v) ? mask_load(N, "v", N->number[v] - 1u) : mask_splat(e, use_as(e, v, T_BOOL));
}

// If inner loops only count with masks and ask whether any lane is left, eight elements of 8 or 16 bits side
// by side in ordinary registers will do, and so they will for counters that stay small: the vector units have
// enough to do. Masks that choose between vectors are vectors, as wide as the widest elements they choose.
static void mask_width(Nest *N, int bits, bool word) {
  if (!N->tally || !N->depth) return;
  N->word &= word;
  if (bits > BITS[N->mask]) N->mask = bits == 64 ? T_I64 : bits == 32 ? T_I32 : T_I16;
}

static int counter_type(const Nest *N, uint32_t k) { // of the elements of a counter
  int ty = N->f->vty[N->vreg[k]];
  Range r = N->range[N->vreg[k]];
  if (within(r, type_range(T_U8))) return T_U8;
  if (within(r, type_range(T_U16))) return T_U16;
  return BITS[ty] == 64 && is_small(r) ? T_I32 : ty;
}

// Do sleeping lanes need what the vector slot of vreg number k holds?
static bool held(const Nest *N, uint32_t k) {
  for (uint64_t p = N->now.asleep; p; p &= p - 1)
    if (set_has(&N->place[__builtin_ctzll(p)].differ, k)) return true;
  return false;
}

static void set_lanes(Nest *N, uint32_t k, Val a) { // a: vector of the type of the slot, or a mask
  Em *e = N->e;
  if (N->cell[k] == T_BOOL) {
    mask_store(N, "v", k, held(N, k) ? mask_blend(e, active(N), a, mask_load(N, "v", k)) : a);
    return;
  }
  if (held(N, k)) a = vec_blend(e, active(N), a, cell_load(N, k));
  cell_store(N, k, a);
}

// Copy the scalar of vreg number k to its vector slot, for the active lanes.
static void spread(Nest *N, uint32_t k) {
  room(&N->e->t, 4096);
  int ty = N->cell[k];
  set_lanes(N, k, ty == T_BOOL ? mask_of(N, N->vreg[k]) : lanes_of(N, N->vreg[k], ty));
}

// Bring the vregs of want to their vector slots, as the place that comes next expects them there.
static Set to_spread(const Nest *N, const Place *p, Set want) {
  return set_minus(set_minus(set_and(want, N->live[p->block - N->block]), N->now.vary), N->now.both);
}

static bool spread_all(Nest *N, Set want) {
  bool any = false;
  for (uint32_t k = 0; k < N->nnumber; k++)
    if (set_has(&want, k)) any = true, spread(N, k);
  return any;
}

// ---------------------------------------------------------------- checks
static void put_bail(Nest *N, Val cond) { // give the eight rounds to the old loop
  Em *e = N->e;
  uint32_t go = e->next++;
  P("  br i1 ", cond, ", label %Q", N->id, ".bail, label %", go, ", !prof " MD_NEVER "\n", go, ":\n");
}

static void bad_lanes(Nest *N, Val mask) { // the active lanes in the mask fail a check
  N->checked = true;
  for (uint32_t i = 0; i < N->depth; i++) N->inner[N->around[i]].checked = true;
  if (N->say)
    mask_store(N, "bad", NONE, mask_op(N->e, "or", mask_load(N, "bad", NONE), vec_and(N->e, active(N), mask)));
}

static void test_bad(Nest *N) {
  if (N->say) put_bail(N, vec_any(N->e, mask_load(N, "bad", NONE)));
}

// All active lanes come to code that is not run in step: a failure, or the slow copy of a loop.
static void give_up(Nest *N) {
  State *s = &N->now;
  Em *e = N->e;
  if (N->say) {
    if (s->none)
      put_bail(N, vec_any(e, active(N)));
    else
      P("  br label %Q", N->id, ".bail\n"), e->open = false;
  }
  if (N->say && s->none) mask_store(N, "active", NONE, v_int(0, N->mask));
  s->flows = s->none;
  s->on = false, s->none = true;
}

// ---------------------------------------------------------------- jumps
// The places between the current instruction and a later one.
static uint64_t places_between(const Nest *N, uint32_t from, uint32_t to) {
  uint64_t m = 0;
  for (uint32_t p = 0; p < N->nplace; p++)
    if (N->place[p].at > from && N->place[p].at < to) m |= 1ull << p;
  return m;
}

static void arrive(Nest *N, uint32_t p, State s) { // by a real jump
  State *was = &N->place[p].jumps, now = join(*was, s);
  if (now.flows == was->flows && now.on == was->on && now.none == was->none && now.asleep == was->asleep &&
      set_same(&now.vary, &was->vary) && set_same(&now.both, &was->both))
    return;
  *was = now;
  N->changed = true;
}

static void any_writes(const IrFunc *f, const Ins *n, const uint8_t *number, Set *s) {
  uint32_t o = OPND[n->op];
  if (o & DD && number[n->dst]) set_add(s, number[n->dst] - 1u);
  if (o & (DA) && number[n->a]) set_add(s, number[n->a] - 1u);
  if (o & (DB) && number[n->b]) set_add(s, number[n->b] - 1u);
  if (o & (DC) && number[n->c]) set_add(s, number[n->c] - 1u);
  if (n->op == IR_CALL || n->op == IR_RT)
    for (uint32_t k = n->c & 0xffff; k < (n->c & 0xffff) + (n->c >> 16); k++)
      set_add(s, number[f->extra[n->b + k]] - 1u);
}

// The lanes in mask fall asleep until the code gets to place p.
static void sleep_until(Nest *N, uint32_t p, Val mask) {
  Place *q = &N->place[p];
  State *s = &N->now;
  // What the others change in the meantime differs from then on. If the jump leaves loops, that is
  // everything that their steps change.
  uint32_t from = N->at + 1;
  for (uint32_t i = 0; i < N->depth; i++)
    if (N->inner[N->around[i]].end <= q->at && N->inner[N->around[i]].start < from) from = N->inner[N->around[i]].start;
  Set writes = {0};
  for (uint32_t i = from; i < q->at; i++) any_writes(N->f, &N->f->code[i], N->number, &writes);
  Set differ = set_or(q->differ, set_and(N->live[q->block - N->block], set_or(s->vary, writes))),
      both = set_and(q->both, s->both);
  if (!set_same(&differ, &q->differ) || !set_same(&both, &q->both))
    q->differ = differ, q->both = both, N->changed = true;
  Set save = to_spread(N, q, q->differ);
  for (uint32_t k = 0; N->tally && k < N->nnumber; k++)
    if (set_has(&save, k) && N->cell[k] != T_BOOL && held(N, k)) mask_width(N, BITS[N->cell[k]], false);
  // Lanes that stay awake are saved as well. That does no harm: it happens again when they leave.
  if (N->say) {
    spread_all(N, save);
    mask_store(N, "m", p, mask_op(N->e, "or", mask_load(N, "m", p), mask));
  }
  N->masks |= 1ull << p;
  s->asleep |= 1ull << p;
}

// The condition of a jump: a mask of the lanes that take it, or one bit for all.
static bool jump_varies(const Nest *N, const Ins *n) {
  return n->op != IR_JMP && (varies(N, n->a) || (n->op == IR_JCC && !(n->fl & F_IMM) && varies(N, n->b)));
}

static Val vec_compare(Nest *N, const Ins *n);

static Val jump_mask(Nest *N, const Ins *n) {
  Em *e = N->e;
  if (n->op == IR_JCC) {
    Val m = vec_compare(N, n);
    return n->fl & F_NOT ? vec_not(e, m) : m;
  }
  Val m = mask_of(N, n->a);
  return n->op == IR_JZ ? vec_not(e, m) : m;
}

static Val jump_bit(Nest *N, const Ins *n) {
  Em *e = N->e;
  Val c = v_int(1, T_BOOL);
  bool flip = n->op == IR_JZ || (n->op == IR_JCC && n->fl & F_NOT);
  if (n->op == IR_JCC) c = compare(e, n);
  if (n->op == IR_JNZ || n->op == IR_JZ) {
    c = use(e, n->a);
    if (c.ty != T_BOOL) c = icmp(e, "ne", c, v_int(0, c.ty));
  }
  return flip ? bin(e, "xor", c, v_int(1, T_BOOL)) : c;
}

static Val frozen(Em *e, Val bit) {
  if (bit.k != V_SSA) return bit;
  uint32_t r = ssa(e);
  P("freeze ", TV(bit), "\n");
  return v_ssa(r, bit.ty);
}

// if (bit) goto place p, taking along what the place expects from active lanes, unless nobody is active
static void put_jump(Nest *N, uint32_t p, Val bit, bool nobody) {
  Em *e = N->e;
  static const Set NOTHING;
  Set want = nobody ? NOTHING : to_spread(N, &N->place[p], N->place[p].vary);
  bool edge = !set_same(&want, &NOTHING);
  room(&e->t, 4096);
  if (N->now.none) bit = frozen(e, bit); // nobody may have computed it
  P("  br i1 ", bit, ", label ");
  if (edge)
    P("%Q", N->id, ".e", N->at);
  else
    put_place(N, p);
  P(", label %Q", N->id, ".n", N->at, "\n");
  if (edge) {
    P("Q", N->id, ".e", N->at, ":\n");
    spread_all(N, want);
    P("  br label ");
    put_place(N, p);
    P("\n");
  }
  P("Q", N->id, ".n", N->at, ":\n");
  e->epoch++;
}

static void put_goto(Nest *N, uint32_t p) {
  Em *e = N->e;
  spread_all(N, to_spread(N, &N->place[p], N->place[p].vary));
  P("  br label ");
  put_place(N, p);
  P("\n");
  e->open = false;
}

static bool jump_ahead(Nest *N, const Ins *n, uint32_t p) { // true if some lanes fell asleep
  Em *e = N->e;
  State *s = &N->now;
  Place *q = &N->place[p];
  bool differ = jump_varies(N, n);
  if (!differ && !(s->asleep & places_between(N, N->at, q->at))) { // nobody is left behind: a real jump
    if (N->say && n->op == IR_JMP)
      put_goto(N, p);
    else if (N->say)
      put_jump(N, p, jump_bit(N, n), false);
    arrive(N, p, *s);
    if (n->op == IR_JMP) s->flows = s->on = false, s->none = true;
    return false;
  }
  if (n->op == IR_JMP) {
    sleep_until(N, p, N->say ? active(N) : v_int(0, N->mask));
    if (N->say) mask_store(N, "active", NONE, v_int(0, N->mask));
    s->on = false;
  } else {
    Val m = {0}, a = {0};
    if (N->say) m = differ ? jump_mask(N, n) : mask_splat(e, jump_bit(N, n)), a = active(N);
    sleep_until(N, p, N->say ? vec_and(e, a, m) : m);
    if (N->say) mask_store(N, "active", NONE, vec_and(e, a, vec_not(e, m)));
  }
  return s->none = true;
}

// Go on only if a lane is active. Otherwise go to where the next lanes wake up, or out of the inner loop.
static void need_active(Nest *N) {
  State *s = &N->now;
  if (!s->none) return;
  uint32_t q = N->depth ? N->inner[N->around[N->depth - 1]].exit : NONE;
  for (uint32_t p = 0; p < N->nplace; p++)
    if (s->asleep >> p & 1 && N->place[p].at > N->at && (q == NONE || N->place[p].at < N->place[q].at)) q = p;
  if (q == NONE) return obstacle(N);
  if (N->say) put_jump(N, q, bin(N->e, "xor", vec_any(N->e, active(N)), v_int(1, T_BOOL)), true);
  State nobody = *s;
  nobody.on = false;
  arrive(N, q, nobody);
  s->none = false;
}

// The jump at the end of an inner loop.
static bool ends_soon(const Nest *N, const Inner *l, const Ins *n);

static void next_step(Nest *N, const Ins *n) {
  Em *e = N->e;
  State *s = &N->now;
  Inner *l = &N->inner[N->around[N->depth - 1]];
  bool differ = jump_varies(N, n);
  if (l->checked) test_bad(N);
  if (N->say && !ends_soon(N, l, n)) { // this loop might never end, although an earlier round would fail
    uint32_t r = ssa(e);
    P("load i64, ptr ");
    put_slot(N, "fuse", NONE);
    P("\n");
    Val left = bin(e, "sub", v_ssa(r, T_I64), v_int(1, T_I64));
    P("  store ", TV(left), ", ptr ");
    put_slot(N, "fuse", NONE);
    P("\n");
    put_bail(N, icmp(e, "eq", left, v_int(0, T_I64)));
  }
  Val go = {0};
  if (differ) {
    Val m = {0}, a = {0};
    if (N->say) m = jump_mask(N, n), a = active(N);
    sleep_until(N, l->exit, N->say ? vec_and(e, a, vec_not(e, m)) : m);
    if (N->say) mask_store(N, "active", NONE, a = vec_and(e, a, m)), go = vec_any(e, a);
  } else if (N->say) {
    go = jump_bit(N, n);
    if (s->none) { // the condition may be meaningless if nobody is left
      Val some = vec_any(e, active(N));
      uint32_t r = ssa(e);
      P("select i1 ", some, ", i1 ", go, ", i1 false\n");
      go = v_ssa(r, T_BOOL);
    }
  }
  if (N->say && n->op == IR_JMP && !s->none)
    put_goto(N, l->head);
  else if (N->say)
    put_jump(N, l->head, go, false);
  State again = *s;
  again.none = false;
  arrive(N, l->head, again);
  if (differ || n->op == IR_JMP) s->flows = differ || s->none, s->on = false, s->none = true;
}

static void at_place(Nest *N, uint32_t p) {
  Em *e = N->e;
  Place *q = &N->place[p];
  State *s = &N->now, all = join(*s, q->jumps);
  if (!all.flows) return;
  bool wake = all.asleep >> p & 1;
  if (wake) {
    all.vary = all.on ? set_or(all.vary, q->differ) : q->differ;
    all.both = all.on ? set_and(all.both, q->both) : q->both;
    all.on = true;
    all.asleep &= ~(1ull << p);
  }
  if (!all.asleep) all.none = false; // all lanes are here
  all.vary = set_and(all.vary, N->live[q->block - N->block]);
  all.both = set_minus(all.both, all.vary);
  Set differ = wake ? all.vary : q->differ; // sleeping lanes have to save the same as the others
  if (!set_same(&all.vary, &q->vary) || !set_same(&differ, &q->differ))
    q->vary = all.vary, q->differ = differ, N->changed = true;
  if (N->say) {
    if (s->flows) {
      if (s->on) spread_all(N, to_spread(N, q, all.vary));
      P("  br label ");
      put_place(N, p);
      P("\n");
    }
    P("Q", N->id, ".", p, ":\n");
    e->epoch++;
    e->open = true;
    if (wake) {
      mask_store(N, "active", NONE,
                 all.asleep ? mask_op(e, "or", mask_load(N, "active", NONE), mask_load(N, "m", p))
                            : v_int(-1, N->mask));
      mask_store(N, "m", p, v_int(0, N->mask));
    }
  }
  *s = all;
}

// ---------------------------------------------------------------- ranges
// Bounds of integer vregs, so that checks can go and 64-bit numbers fit into lanes of 32 bits. They
// hold wherever a vreg is used, not only at one place.
static Range type_range(int ty) {
  if (ty == T_PTR || ty_is_float(ty)) ty = T_U64;
  int b = BITS[ty];
  __int128 one = 1;
  return ty_is_signed(ty) ? (Range){-(one << (b - 1)), (one << (b - 1)) - 1} : (Range){0, (one << b) - 1};
}

static inline bool is_empty(Range a) { return a.lo > a.hi; }

static Range hull(Range a, Range b) {
  if (is_empty(a)) return b;
  if (is_empty(b)) return a;
  return (Range){a.lo < b.lo ? a.lo : b.lo, a.hi > b.hi ? a.hi : b.hi};
}

static Range right_range(const Range *r, const Ins *n) {
  if (!(n->fl & F_IMM)) return r[n->b];
  __int128 b = (int32_t)n->b;
  // Unsigned types of 64 bits, and all unsigned comparisons, take it as the 64-bit number with these bits.
  if (b < 0 && (n->ty == T_U64 || n->ty == T_PTR || (!ty_is_signed(n->ty) && (n->op == IR_CMP || n->op == IR_JCC))))
    b += (__int128)1 << 64;
  return (Range){b, b};
}

// What a op b can be, if nothing overflows.
static Range exact_range(const Range *r, const Ins *n) {
  Range a = r[n->a], b = right_range(r, n);
  switch (n->op) {
  case IR_ADD: return (Range){a.lo + b.lo, a.hi + b.hi};
  case IR_SUB: return (Range){a.lo - b.hi, a.hi - b.lo};
  default: {
    if (!within(a, type_range(T_I64)) || !within(b, type_range(T_I64)))
      return (Range){-((__int128)1 << 100), (__int128)1 << 100}; // 128 bits might not do
    __int128 x[4] = {a.lo * b.lo, a.lo * b.hi, a.hi * b.lo, a.hi * b.hi};
    Range z = {x[0], x[0]};
    for (int i = 1; i < 4; i++) z = hull(z, (Range){x[i], x[i]});
    return z;
  }
  }
}

static bool cannot_overflow(const Range *r, const Ins *n) {
  return n->fl & F_SAFE || within(exact_range(r, n), type_range(n->ty));
}

static uint32_t target(const Ins *n) { // the label it may jump to; SWITCH and RET are separate
  return n->op == IR_JMP ? n->a : n->op == IR_JCC || n->op == IR_JNZ || n->op == IR_JZ ? n->c : NONE;
}

// Counters. If a loop adds a constant to v at most once in every step, assigns nothing else to it, and goes
// on only if v < n, then v never gets further than n - 1 + the constant, or its first value + the constant.
// A second loop may go on from there, as a copy of the first. That may not happen again and again: so
// either no loop is around them, or v belongs to one round of it, which means it is not set before it.
typedef struct {
  uint32_t adds, known; // assignments of the form v += constant; those in such loops
  uint32_t first;       // the first assignment
  uint32_t test[4];     // the last jumps of these loops
  int64_t steps;        // sum of the constants
  Range start;          // what the other assignments give
} Counter;

static bool adds_constant(const Ins *n) {
  return n->op == IR_ADD && n->a == n->dst && n->fl & F_IMM && (int32_t)n->b > 0;
}

static void read_counter(const IrFunc *f, uint32_t s, uint32_t i, uint32_t around, const uint32_t *label_at,
                         Counter *counter) {
  const Ins *c = f->code, *j = &c[i - 1];
  if (j->op != IR_JCC || j->x != CC_LT || j->fl & F_NOT || ty_is_float(j->ty)) return;
  Counter *v = &counter[j->a];
  uint32_t depth = 0;
  int64_t step = 0;
  if (v->known == 4 || (around != NONE && v->first < around)) return;
  for (uint32_t k = s + 1; k + 1 < i; k++) {
    depth += c[k].op == IR_LOOP, depth -= c[k].op == IR_ENDLOOP;
    if (OPND[c[k].op] & DD && c[k].dst == j->a) {
      if (step || depth || !adds_constant(&c[k])) return;
      step = (int32_t)c[k].b;
    }
    uint32_t to = target(&c[k]);
    if (!depth && ((to != NONE && label_at[to] <= k) || c[k].op == IR_SWITCH)) return; // another way back
  }
  if (step) v->test[v->known++] = i - 1, v->steps += step;
}

static Range range_of(const IrFunc *f, const Ins *n, const Range *r) {
  Range t = type_range(f->vty[n->dst]), x = t;
  uint32_t o = OPND[n->op];
  int64_t c = (int32_t)n->b;
  if ((o & UA && is_empty(r[n->a])) || (o & UB && !(n->fl & F_IMM) && is_empty(r[n->b])) ||
      (o & UC && is_empty(r[n->c])))
    return (Range){1, 0};
  Range a = o & UA ? r[n->a] : t;
  switch (n->op) {
  case IR_ICONST:
    x.lo = x.hi = t.lo < 0 ? (__int128)(int64_t)canon((uint64_t)n->c << 32 | n->b, f->vty[n->dst])
                           : (__int128)canon((uint64_t)n->c << 32 | n->b, f->vty[n->dst]);
    break;
  case IR_MOV: x = a; break;
  case IR_CAST:
    if (!ty_is_float(n->x)) x = a;
    break;
  case IR_ADD:
  case IR_SUB:
  case IR_MUL: x = exact_range(r, n); break;
  case IR_DIV:
    if (n->fl & F_IMM && c > 0) x = (Range){a.lo / c, a.hi / c};
    break;
  case IR_SHR:
    if (n->fl & F_IMM && c >= 0 && c < 64) x = (Range){a.lo >> c, a.hi >> c};
    break;
  case IR_REM:
    if (n->fl & F_IMM && c > 0) x = (Range){a.lo < 0 ? 1 - c : 0, c - 1};
    break;
  case IR_AND:
    if (n->fl & F_IMM && c >= 0) x = (Range){0, c};
    break;
  case IR_SEL: x = hull(r[n->b], r[n->c]); break;
  default: break;
  }
  if (within(x, t)) return x;
  if (n->op != IR_ADD && n->op != IR_SUB && n->op != IR_MUL) return t; // it wrapped
  x = (Range){x.lo < t.lo ? t.lo : x.lo, x.hi > t.hi ? t.hi : x.hi};   // what does not fit has failed
  return is_empty(x) ? t : x;
}

static void find_ranges(const IrFunc *f, Range *r) {
  Counter *counter = xzalloc(f->nvreg * sizeof *counter);
  uint32_t *label_at = xzalloc((f->nlabels + 1ull) * sizeof *label_at), start[64], depth = 0;
  const Range EMPTY = {1, 0};
  for (uint32_t v = 0; v < f->nvreg; v++)
    r[v] = v && ty_is_float(f->vty[v]) ? type_range(T_U64) : EMPTY, counter[v].first = NONE, counter[v].start = EMPTY;
  for (uint32_t i = f->ncode; i-- > 0;) {
    const Ins *n = &f->code[i];
    uint32_t o = OPND[n->op];
    if (n->op == IR_LABEL) label_at[n->a] = i;
    if (o & DD) counter[n->dst].first = i, counter[n->dst].adds += adds_constant(n);
    if (o & DA) r[n->a] = type_range(f->vty[n->a]); // nothing is known about these
    if (o & DB) r[n->b] = type_range(f->vty[n->b]);
    if (o & DC) r[n->c] = type_range(f->vty[n->c]);
    if (n->op != IR_CALL && n->op != IR_RT) continue;
    for (uint32_t k = n->c & 0xffff; k < (n->c & 0xffff) + (n->c >> 16); k++)
      r[f->extra[n->b + k]] = type_range(f->vty[f->extra[n->b + k]]);
  }
  for (uint32_t i = 0; i < f->nparams; i++) r[f->params[i]] = type_range(f->vty[f->params[i]]);
  for (uint32_t i = 0; i < f->ncode; i++) {
    const Ins *n = &f->code[i];
    if (n->op == IR_LOOP && depth++ < 64) start[depth - 1] = i;
    if (n->op != IR_ENDLOOP || !depth || depth-- > 64) continue;
    read_counter(f, start[depth], i, depth ? start[depth - 1] : NONE, label_at, counter);
  }
  for (uint32_t round = 0, more = 1; more; round++) { // until nothing grows; what does not settle can be anything
    more = 0;
    for (uint32_t i = 0; i < f->ncode; i++) {
      const Ins *n = &f->code[i];
      if (!(OPND[n->op] & DD) || ty_is_float(f->vty[n->dst])) continue;
      Counter *c = &counter[n->dst];
      Range x, *to = &r[n->dst];
      if (c->known && c->known == c->adds && adds_constant(n)) {
        if (is_empty(c->start)) continue;
        x = c->start;
        for (uint32_t k = 0; k < c->known; k++) {
          Range end = right_range(r, &f->code[c->test[k]]);
          if (!is_empty(end) && end.hi - 1 > x.hi) x.hi = end.hi - 1;
        }
        x.hi += c->steps;
        if (x.hi > type_range(f->vty[n->dst]).hi) x.hi = type_range(f->vty[n->dst]).hi;
      } else {
        x = range_of(f, n, r);
        c->start = hull(c->start, x);
      }
      x = hull(*to, x);
      if (x.lo == to->lo && x.hi == to->hi) continue;
      *to = round < 6 ? x : type_range(f->vty[n->dst]);
      more = 1;
    }
  }
  for (uint32_t v = 1; v < f->nvreg; v++)
    if (is_empty(r[v])) r[v] = type_range(f->vty[v]);
  free(counter), free(label_at);
}

// Is the loop sure to end soon: v += c in every step, and v < n at its end, both numbers of 32 bits?
static bool ends_soon(const Nest *N, const Inner *l, const Ins *n) {
  const Ins *code = N->f->code;
  if (n->op != IR_JCC || n->x != CC_LT || n->fl & F_NOT || ty_is_float(n->ty) || !N->number[n->a] ||
      (!(n->fl & F_IMM) && N->number[n->b]))
    return false;
  if (right_range(N->range, n).hi > INT32_MAX || N->range[n->a].lo < INT32_MIN) return false;
  uint32_t add = 0;
  for (uint32_t i = l->start + 1; i < l->end; i++) {
    Set s = {0};
    any_writes(N->f, &code[i], N->number, &s);
    if (!set_has(&s, N->number[n->a] - 1u)) continue;
    if (add || code[i].op != IR_ADD || code[i].a != n->a || !(code[i].fl & F_IMM) || (int32_t)code[i].b <= 0)
      return false;
    add = i;
  }
  for (uint32_t i = l->start + 2; i < add; i++) { // jumps over it; the first instruction may jump to the test
    uint32_t to = target(&code[i]);
    if (to == NONE || !N->place_of[to]) continue;
    to = N->place[N->place_of[to] - 1].at;
    if (to > add && to < l->end) return false;
  }
  return add != 0;
}

// ---------------------------------------------------------------- one instruction
// Integers of 64 bits are handled in 32 if all values fit: there are no 64-bit products in NEON.
static int work_type(const Nest *N, const Ins *n) {
  int ty = n->ty == T_PTR ? T_U64 : n->ty;
  if (BITS[ty] != 64 || ty_is_float(ty)) return ty;
  uint32_t o = OPND[n->op];
  if (o & UA && !is_small(N->range[n->a])) return ty;
  if (o & UB && !is_small(right_range(N->range, n))) return ty;
  if (o & UC && !is_small(N->range[n->c])) return ty;
  return is_small(N->range[n->dst]) ? T_I32 : ty;
}

static Val right_lanes(const Nest *N, const Ins *n, int ty) {
  return n->fl & F_IMM ? v_int((int64_t)canon((uint64_t)(int64_t)(int32_t)n->b, ty), ty) : lanes_of(N, n->b, ty);
}

static Val vec_icmp(Em *e, const char *op, Val a, Val b) { return vec_mask(e, vec2(e, op, a, b)); }

static Val vec_compare(Nest *N, const Ins *n) { // as a mask
  static const char *const FLOATS[6] = {"fcmp oeq", "fcmp une", "fcmp olt", "fcmp ole", "fcmp ogt", "fcmp oge"};
  static const char *const INTS[2][6] = {{"icmp eq", "icmp ne", "icmp ult", "icmp ule", "icmp ugt", "icmp uge"},
                                         {"icmp eq", "icmp ne", "icmp slt", "icmp sle", "icmp sgt", "icmp sge"}};
  if (ty_is_float(n->ty)) return vec_icmp(N->e, FLOATS[n->x], lanes_of(N, n->a, n->ty), lanes_of(N, n->b, n->ty));
  int ty = n->ty == T_PTR ? T_U64 : n->ty;
  if (n->fl & F_IMM && !imm_fits(n, ty))
    ty = ty_is_signed(ty) ? T_I64 : T_U64; // an immediate outside a narrow type
  else if (BITS[ty] == 64 && is_small(N->range[n->a]) && is_small(right_range(N->range, n)))
    ty = T_I32;
  return vec_icmp(N->e, INTS[ty_is_signed(ty)][n->x], lanes_of(N, n->a, ty), right_lanes(N, n, ty));
}

typedef struct {
  float units, slow, alone; // SIMD operations for eight lanes; cycles in the divider; scalar operations
  int late;                 // latency
} Cost;

static Cost cost_of(const Nest *N, const Ins *n) {
  int ty = n->ty, w = work_type(N, n);
  float regs = (float)BITS[ty_is_float(ty) ? ty : w] / 16;
  if (regs < 1) regs = 1;
  switch (n->op) {
  case IR_MOV:
  case IR_ICONST:
  case IR_FCONST: return (Cost){0};
  case IR_FADD:
  case IR_FSUB: return (Cost){regs, 0, 1, 3};
  case IR_FMUL: return (Cost){regs, 0, 1, 4};
  case IR_FMA:
  case IR_FMS: return (Cost){regs * 1.5f, 0, 1, 4};
  case IR_FDIV: return (Cost){regs, regs, 1, 8};
  case IR_FSQRT: return (Cost){regs, regs * 2, 1, 10};
  case IR_MUL:
  case IR_MULW: return (Cost){BITS[w] == 64 ? 36 : regs, 0, 1, 3};
  case IR_DIV:
  case IR_REM: { // by a constant
    bool power = !((int32_t)n->b & ((int32_t)n->b - 1));
    float c = power ? regs * 2 : BITS[w] == 64 ? 60 : regs * 5;
    if (n->op == IR_REM) c += BITS[w] == 64 && !power ? 36 : regs * 2;
    if (power) return ty_is_signed(ty) ? (Cost){c, 0, 3, 3} : (Cost){c, 0, 1, 1}; // alone: a shift or an `and`
    return (Cost){c, 0, 4, 6};
  }
  case IR_CAST: return (Cost){ty_is_float(ty) && !ty_is_float(n->x) && is_small(N->range[n->a]) ? 8 : 4, 0, 1, 4};
  case IR_CMP: return (Cost){regs + 1, 0, 1, 2};
  case IR_SEL: return (Cost){regs, 0, 1, 2};
  default: return (Cost){regs, 0, 1, 1};
  }
}

static void tally(Nest *N, const Ins *n, bool vector, bool check) {
  if (!N->depth) return;
  Inner *l = &N->inner[N->around[N->depth - 1]];
  uint32_t o = OPND[n->op];
  int late = -1;
  if (o & UA && N->late[n->a] > late) late = N->late[n->a];
  if (o & UB && !(n->fl & F_IMM) && N->late[n->b] > late) late = N->late[n->b];
  if (o & UC && N->late[n->c] > late) late = N->late[n->c];
  Cost c = cost_of(N, n);
  if (vector) {
    l->units += c.units + (check ? 12 : 0), l->slow += c.slow;
    l->alone_units += c.alone, l->alone_slow += c.slow ? c.slow / 4 : 0;
    if (late >= 0 && ty_is_float(n->ty) && !(n->fl & F_RELAX) && c.late) l->hard = true;
  } else {
    l->units += c.alone / 2, l->alone_units += c.alone;
  }
  if (o & DD) N->late[n->dst] = (int16_t)(late < 0 ? -1 : late + c.late);
}

static void vec_result(Nest *N, uint32_t v, Val a) {
  uint32_t k = N->number[v] - 1u;
  if (N->cell[k] != T_BOOL && held(N, k)) mask_width(N, BITS[N->cell[k]], false);
  if (N->say) set_lanes(N, k, N->cell[k] == T_BOOL ? a : vec_fit(N->e, a, N->cell[k]));
}

static const char *float_name(int ty) { return ty == T_F32 ? "f32" : "f64"; }

// An instruction whose operands differ between the lanes. Returns its result.
static Val vec_ins(Nest *N, const Ins *n, bool *check) {
  Em *e = N->e;
  bool say = N->say;
  int ty = n->ty == T_PTR ? T_U64 : n->ty, w = work_type(N, n);
  Val none = {0}, a, b, c;
  switch (n->op) {
  case IR_MOV:
    if (ty == T_BOOL) return say ? mask_of(N, n->a) : none;
    return say ? lanes_of(N, n->a, w) : none;
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_ADDW:
  case IR_SUBW:
  case IR_MULW: {
    static const char *const PLAIN[3] = {"add", "sub", "mul"};
    int op = n->op <= IR_MUL ? n->op - IR_ADD : n->op - IR_ADDW;
    if (ty == T_BOOL || (n->fl & F_IMM && !imm_fits(n, ty))) return obstacle(N), none;
    if (n->op <= IR_MUL && !cannot_overflow(N->range, n)) {
      *check = true;
      if (op == 2 && BITS[ty] == 64) return obstacle(N), none; // eight products of 128 bits
      if (!say) return bad_lanes(N, none), none;
      a = lanes_of(N, n->a, ty), b = right_lanes(N, n, ty);
      int k = op + (ty_is_signed(ty) ? OV_SADD : OV_UADD);
      e->used.lanes_ovf[k][width_ix(ty)] |= LANE_BIT(e);
      uint32_t r = ssa(e);
      e->next += 2;
      P("call { ", VT(ty), ", ", VT(T_BOOL), " } @llvm.", OVF[k], ".with.overflow.v", (uint32_t)e->lanes, TY(ty), "(", VT(ty), " ");
      put_vector(e, a), P(", ", VT(ty), " "), put_vector(e, b), P(")\n");
      P("  %", r + 1, " = extractvalue { ", VT(ty), ", ", VT(T_BOOL), " } %", r, ", 0\n");
      P("  %", r + 2, " = extractvalue { ", VT(ty), ", ", VT(T_BOOL), " } %", r, ", 1\n");
      bad_lanes(N, vec_mask(e, v_ssa(r + 2, T_BOOL)));
      return v_ssa(r + 1, ty);
    }
    if (n->op > IR_MUL) w = ty;
    return say ? vec2(e, PLAIN[op], lanes_of(N, n->a, w), right_lanes(N, n, w)) : none;
  }
  case IR_DIV:
  case IR_REM: { // only by constants for which nothing can go wrong
    int32_t d = (int32_t)n->b;
    if (!(n->fl & F_IMM) || d == 0 || d == -1 || !imm_fits(n, ty) || ty == T_BOOL) return obstacle(N), none;
    bool sg = ty_is_signed(w);
    return say ? vec2(e, n->op == IR_DIV ? (sg ? "sdiv" : "udiv") : (sg ? "srem" : "urem"), lanes_of(N, n->a, w),
                      right_lanes(N, n, w))
               : none;
  }
  case IR_SHL:
  case IR_SHR:
    if (n->op == IR_SHL || ty == T_BOOL) w = ty;
    if (!(n->fl & F_IMM) || n->b >= (uint32_t)BITS[w] || ty == T_BOOL) return obstacle(N), none;
    return say ? vec2(e,
                      n->op == IR_SHL   ? "shl"
                      : ty_is_signed(w) ? "ashr"
                                        : "lshr",
                      lanes_of(N, n->a, w), v_int(n->b, w))
               : none;
  case IR_AND:
  case IR_OR:
  case IR_XOR: {
    const char *op = n->op == IR_AND ? "and" : n->op == IR_OR ? "or" : "xor";
    if (ty == T_BOOL)
      return !say ? none
                  : mask_op(e, op, mask_of(N, n->a),
                            n->fl & F_IMM ? v_int(n->b & 1 ? -1 : 0, N->mask) : mask_of(N, n->b));
    return say ? vec2(e, op, lanes_of(N, n->a, w), right_lanes(N, n, w)) : none;
  }
  case IR_NOT:
    if (ty == T_BOOL) return say ? vec_not(e, mask_of(N, n->a)) : none;
    return say ? vec2(e, "xor", lanes_of(N, n->a, w), v_int((int64_t)canon(~0ull, w), w)) : none;
  case IR_FADD:
  case IR_FSUB:
  case IR_FMUL:
  case IR_FDIV: {
    static const char *const OPS[2][4] = {{"fadd", "fsub", "fmul", "fdiv"},
                                          {"fadd reassoc nsz contract", "fsub reassoc nsz contract",
                                           "fmul reassoc nsz contract", "fdiv reassoc nsz contract"}};
    return say ? vec2(e, OPS[(n->fl & F_RELAX) != 0][n->op - IR_FADD], lanes_of(N, n->a, ty), lanes_of(N, n->b, ty))
               : none;
  }
  case IR_FMA:
  case IR_FMS: {
    if (!say) return none;
    a = lanes_of(N, n->a, ty), b = lanes_of(N, n->b, ty), c = lanes_of(N, n->c, ty);
    if (n->op == IR_FMS) {
      uint32_t r = ssa(e);
      P("fneg", relax(n), VT(ty), " "), put_vector(e, a), P("\n");
      a = v_ssa(r, ty);
    }
    bool rx = n->fl & F_RELAX;
    e->used.lanes_fuse[rx][ty == T_F32] |= LANE_BIT(e);
    return vec_call(e, FUSE[rx], float_name(ty), relax(n), a, &b, &c);
  }
  case IR_FNEG: {
    if (!say) return none;
    a = lanes_of(N, n->a, ty);
    uint32_t r = ssa(e);
    P("fneg", relax(n), VT(ty), " "), put_vector(e, a), P("\n");
    return v_ssa(r, ty);
  }
  case IR_FABS:
  case IR_FSQRT:
  case IR_FFLOOR:
  case IR_FCEIL:
  case IR_FTRUNC:
    if (!say) return none;
    e->used.lanes_fun1[n->op - IR_FABS][ty == T_F32] |= LANE_BIT(e);
    return vec_call(e, FUN1[n->op - IR_FABS], float_name(ty), relax(n), lanes_of(N, n->a, ty), NULL, NULL);
  case IR_CMP:
    if (ty == T_BOOL) return obstacle(N), none;
    return say ? vec_compare(N, n) : none;
  case IR_SEL:
    if (ty == T_BOOL) return say ? mask_blend(e, mask_of(N, n->a), mask_of(N, n->b), mask_of(N, n->c)) : none;
    if (BITS[N->f->vty[n->dst]] == 64 && !ty_is_float(ty))
      w = is_small(N->range[n->b]) && is_small(N->range[n->c]) && is_small(N->range[n->dst]) ? T_I32 : ty;
    mask_width(N, BITS[w], false);
    return say ? vec_blend(e, mask_of(N, n->a), lanes_of(N, n->b, w), lanes_of(N, n->c, w)) : none;
  case IR_CAST: {
    int from = n->x == T_PTR ? T_U64 : n->x;
    if (ty == T_BOOL || (from == T_BOOL && ty_is_float(ty))) return obstacle(N), none;
    if (from == T_BOOL) return say ? lanes_of(N, n->a, ty) : none;
    if (ty_is_float(from)) {
      if (!ty_is_float(ty)) return obstacle(N), none;
      if (!say) return none;
      a = lanes_of(N, n->a, from);
      return from == ty ? a : vec_conv(e, ty == T_F64 ? "fpext" : "fptrunc", a, ty);
    }
    if (ty_is_float(ty)) {
      if (BITS[from] == 64 && is_small(N->range[n->a])) from = T_I32;
      return say ? vec_conv(e, ty_is_signed(from) ? "sitofp" : "uitofp", lanes_of(N, n->a, from), ty) : none;
    }
    if (!(n->fl & (F_WRAP | F_SAFE)) && !within(N->range[n->a], type_range(ty))) return obstacle(N), none;
    return say ? vec_fit(e, lanes_of(N, n->a, from), ty) : none;
  }
  case IR_BOUND:
  case IR_TRAPIF:
    *check = true;
    if (!say) return bad_lanes(N, none), none;
    if (n->op == IR_TRAPIF) return bad_lanes(N, mask_of(N, n->a)), none;
    return bad_lanes(N, vec_icmp(e, "icmp uge", lanes_of(N, n->a, T_U64), right_lanes(N, n, T_U64))), none;
  default: return obstacle(N), none;
  }
}

// If no lane is active, the operands of n may be nonsense. Must it not run then?
static bool needs_sense(const Ins *n) {
  switch (n->op) {
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_NEG:
  case IR_BOUND:
  case IR_TRAPIF:
  case IR_LD:
  case IR_LDX:
  case IR_LEA: return true;
  case IR_DIV:
  case IR_REM: return !(n->fl & F_IMM) || n->b + 1 < 2;
  case IR_SHL:
  case IR_SHR: return !(n->fl & F_IMM);
  case IR_CAST: return !ty_is_float(n->ty) && !(n->fl & F_WRAP);
  default: return false;
  }
}

static void step_ins(Nest *N, const Ins *n) {
  Em *e = N->e;
  State *s = &N->now;
  uint32_t o = OPND[n->op];
  if (n->op == IR_NOP || n->op == IR_PREFETCH) return;
  if (!only_computes(n)) return obstacle(N);
  bool differ =
      (o & UA && varies(N, n->a)) || (o & UB && !(n->fl & F_IMM) && varies(N, n->b)) || (o & UC && varies(N, n->c));
  if (differ) {
    if (o & (DA | DB | DC) || n->op == IR_LD || n->op == IR_LDX) return obstacle(N); // no gathers
    bool check = false;
    Val r = vec_ins(N, n, &check);
    if (N->tally) tally(N, n, true, check);
    if (!N->ok || !(o & DD)) return;
    vec_result(N, n->dst, r);
    set_add(&N->slots, N->number[n->dst] - 1u);
    set_add(&s->vary, N->number[n->dst] - 1u);
    set_del(&s->both, N->number[n->dst] - 1u);
    return;
  }
  // The same for all active lanes.
  bool exact = n->op >= IR_ADD && n->op <= IR_MUL && cannot_overflow(N->range, n);
  if (!exact && needs_sense(n)) need_active(N);
  if (!N->ok) return;
  if (N->tally) tally(N, n, false, false);
  uint32_t k = o & DD ? N->number[n->dst] - 1u : NONE;
  bool counter = false;
  if (k != NONE && n->op == IR_ADD && n->a == n->dst && n->fl & F_IMM && set_has(&s->both, k))
    for (uint32_t i = 0; i < N->depth; i++) counter |= set_has(&N->inner[N->around[i]].counters, k);
  if (N->say) {
    Ins t = *n;
    if (exact) t.op += IR_ADDW - IR_ADD;
    if (n->op != IR_LD && n->op != IR_LDX) t.fl &= ~F_SAFE; // no promises: the old loop might stop before this round
    e->bail = N->id;
    emit_ins(e, &t);
    e->bail = NONE;
    if (counter) { // active lanes are -1 in the mask
      int ty = N->cell[k];
      uint64_t c = canon((uint64_t)(int64_t)(int32_t)n->b, ty);
      if (set_has(&N->words, k)) { // no element overflows, so nothing runs into its neighbour
        Val m = active(N), was = word_load(N, "v", k, ty);
        uint32_t ones = to_word(e, vec2(e, "or", v_int((int64_t)c, ty), v_int(0, ty))).v;
        if (m.k != V_INT) m = mask_op(e, "and", m, v_ssa(ones, ty)), ones = m.v;
        room(&e->t, 4096);
        uint32_t r = ssa(e);
        P("add nuw ", word_type(e, ty), " %", was.v, ", %", ones, "\n");
        word_store(N, "v", k, v_ssa(r, ty), ty);
      } else {
        Val m = vec_fit(e, mask_lanes(e, active(N)), ty), was = vec_load(N, "v", k, ty);
        vec_store(N, "v", k,
                  c == 1 ? vec2(e, "sub", was, m)
                         : vec2(e, "add", was,
                                m.k == V_INT ? v_int((int64_t)c, ty) : vec2(e, "and", m, v_int((int64_t)c, ty))));
      }
    }
  }
  if (o & DD) set_del(&s->vary, k), set_del(&s->both, k);
  if (counter) set_add(&s->both, k), mask_width(N, BITS[counter_type(N, k)], BITS[counter_type(N, k)] <= 16);
  if (o & DC && N->number[n->c]) set_del(&s->vary, N->number[n->c] - 1u), set_del(&s->both, N->number[n->c] - 1u);
}

// ---------------------------------------------------------------- the walk
static uint32_t loop_end(const IrFunc *f, uint32_t i) {
  uint32_t depth = 0;
  for (;; i++) {
    depth += f->code[i].op == IR_LOOP;
    if (f->code[i].op == IR_ENDLOOP && !--depth) return i;
  }
}

static void enter_loop(Nest *N, uint32_t i) {
  uint32_t k = 0;
  while (k < N->ninner && N->inner[k].start != i) k++;
  if (k == N->ninner || N->depth == MAX_DEPTH) return obstacle(N);
  need_active(N);
  Inner *l = &N->inner[k];
  N->around[N->depth++] = k;
  for (uint32_t v = 0; v < N->nnumber; v++) { // from here on they are kept in both forms
    if (!set_has(&l->counters, v) || set_has(&N->now.vary, v) || set_has(&N->now.both, v)) continue;
    if (N->say) spread(N, v);
    set_add(&N->slots, v);
    set_add(&N->now.both, v);
  }
  if (!N->tally) return;
  for (uint32_t v = 1; v < N->f->nvreg; v++) N->late[v] = -1;
  const Set *live = &N->live[N->place[l->head].block - N->block], *vary = &N->place[l->head].jumps.vary;
  for (uint32_t v = 0; v < N->nnumber; v++)
    if (set_has(live, v) && set_has(vary, v)) N->late[N->vreg[v]] = 0;
}

// Go through the code of a round until the lanes are together again behind the last inner loop.
static void walk(Nest *N) {
  const IrFunc *f = N->f;
  State *s = &N->now;
  uint32_t far = 0; // the last label that something jumps to
  bool left = false;
  *s = (State){.flows = true, .on = true};
  set_add(&s->vary, N->number[N->iv] - 1u);
  N->depth = 0;
  N->commit = 0;
  for (uint32_t i = N->body; i < N->latch && N->ok; i++) {
    const Ins *n = &f->code[i];
    if (!N->depth && i > N->last_inner && far < i && s->on && !s->asleep) {
      N->commit = i;
      return;
    }
    N->at = i;
    if (N->say) room(&N->e->t, 1 << 15);
    if (n->op == IR_LABEL) {
      at_place(N, N->place_of[n->a] - 1u);
    } else if (n->op == IR_LOOP && (!s->on || n->a == 1)) {
      if (s->on) give_up(N);
      i = loop_end(f, i);
    } else if (n->op == IR_LOOP) {
      enter_loop(N, i);
    } else if (n->op == IR_ENDLOOP) {
      N->depth--;
      at_place(N, N->inner[N->around[N->depth]].exit);
    } else if (!s->on) {
      continue; // nobody gets here
    } else if (n->op == IR_JMP || n->op == IR_JCC || n->op == IR_JNZ || n->op == IR_JZ) {
      uint32_t p = N->place_of[target(n)] - 1u;
      if (N->place[p].at > i) {
        if (N->place[p].at > far) far = N->place[p].at;
        if (N->tally && N->depth && jump_varies(N, n)) {
          Inner *l = &N->inner[N->around[N->depth - 1]];
          l->units += 12, l->alone_units += 2, l->hard |= N->place[p].at > l->end;
        }
        left |= jump_ahead(N, n, p) && N->early && N->depth && N->place[p].at >= N->inner[N->around[N->depth - 1]].end;
      } else if (N->depth && i + 1 == N->inner[N->around[N->depth - 1]].end &&
                 p == N->inner[N->around[N->depth - 1]].head) {
        if (N->tally) {
          Inner *l = &N->inner[N->around[N->depth - 1]];
          const Set *live = &N->live[N->place[p].block - N->block];
          for (uint32_t v = 0; v < N->nnumber; v++)
            if (set_has(live, v) && varies(N, N->vreg[v]) && N->late[N->vreg[v]] > l->chain)
              l->chain = N->late[N->vreg[v]];
          l->units += jump_varies(N, n) ? 18 : s->none ? 6 : 0, l->alone_units += 1, l->hard |= jump_varies(N, n);
        }
        next_step(N, n);
      } else {
        obstacle(N);
      }
    } else if (n->op == IR_TRAP || (n->op == IR_RT && n->a == RT_check_fail)) {
      give_up(N);
    } else {
      step_ins(N, n);
    }
    if (!left || !s->on || !N->depth) continue;
    left = false; // some lanes have left the loop: were they the last?
    if (!s->none) continue;
    need_active(N);
    if (N->say) { // keeps LLVM from joining this jump with the one at the end of the step
      Em *e = N->e;
      P("  call void asm sideeffect \"\", \"\"()\n");
    }
  }
}

// Walk until nothing changes.
static void settle(Nest *N) {
  uint32_t rounds = 0;
  do N->changed = false, walk(N);
  while (N->ok && N->changed && rounds++ < 100);
  if (N->changed) obstacle(N);
}

static void start_again(Nest *N) {
  for (uint32_t p = 0; p < N->nplace; p++)
    N->place[p] = (Place){.at = N->place[p].at, .block = N->place[p].block, .both = EVERY};
  N->slots = (Set){0}, N->masks = 0;
}

// ---------------------------------------------------------------- finding nests
// The counting at the end of the loop, its places and inner loops. False if the loop has another shape.
static bool read_nest(Nest *N) {
  const IrFunc *f = N->f;
  const Ins *c = f->code, *test = &c[N->end - 1], *step = test - 1;
  if (c[N->loop].a == 1 || N->end - N->loop < 6 || c[N->loop + 1].op != IR_LABEL) return refuse(N);
  N->head = c[N->loop + 1].a, N->body = N->loop + 2, N->latch = N->end - 2;
  if (test->op != IR_JCC || test->c != N->head || test->x != CC_LT || test->fl & F_NOT || ty_is_float(test->ty) ||
      test->ty == T_PTR)
    return refuse(N);
  if (step->op != IR_ADD || step->dst != test->a || step->a != step->dst || !(step->fl & F_IMM) || step->b != 1 ||
      !(step->fl & F_SAFE))
    return refuse(N);
  N->iv = step->dst;
  if (f->vty[N->iv] != test->ty) return refuse(N);
  for (uint32_t i = N->body, depth = 0; i < N->end; i++) {
    const Ins *n = &c[i];
    if (n->op == IR_LABEL || n->op == IR_ENDLOOP) {
      if (N->nplace == MAX_PLACES) return refuse(N);
      N->place[N->nplace] = (Place){.at = i, .both = EVERY};
      if (n->op == IR_LABEL) N->place_of[n->a] = (uint8_t)(1 + N->nplace);
      N->nplace++;
    }
    if (n->op == IR_LOOP) {
      if (depth == MAX_DEPTH) return refuse(N);
      N->inner[N->ninner] = (Inner){.start = i, .end = loop_end(f, i)};
      depth++;
      if (++N->ninner == MAX_PLACES) return refuse(N);
    }
    if (n->op == IR_ENDLOOP) depth--, N->last_inner = i;
  }
  if (!N->ninner) return refuse(N);
  for (uint32_t k = 0; k < N->ninner; k++) { // the head of an inner loop is where its last instruction jumps to
    Inner *l = &N->inner[k];
    const Ins *j = &c[l->end - 1];
    uint32_t to = target(j);
    if (to == NONE || !N->place_of[to]) return refuse(N);
    l->head = N->place_of[to] - 1u;
    if (N->place[l->head].at < l->start || N->place[l->head].at > l->end) return refuse(N);
    for (uint32_t p = 0; p < N->nplace; p++)
      if (N->place[p].at == l->end) l->exit = p;
  }
  // No other way in or out.
  for (uint32_t i = 0; i < f->ncode; i++) {
    const Ins *n = &c[i];
    bool inside = i >= N->body && i < N->end;
    if (inside && (n->op == IR_RET || n->op == IR_SWITCH)) return refuse(N);
    uint32_t to = target(n);
    if (to == NONE || i == N->end - 1) continue;
    if (to == N->head || inside != (N->place_of[to] != 0)) return refuse(N);
  }
  return true;
}

static uint32_t reads(const IrFunc *f, const Ins *n, uint32_t v[], uint32_t max) { // its operands, or max + 1
  uint32_t k = 0, o = OPND[n->op];
  if (o & UA) v[k++] = n->a;
  if (o & UB && !(n->fl & F_IMM)) v[k++] = n->b;
  if (o & UC) v[k++] = n->c;
  if (n->op != IR_CALL && n->op != IR_RT && n->op != IR_RET) return k;
  uint32_t count = n->op == IR_RET ? n->c : n->c & 0xffff;
  if (count > max) return max + 1;
  for (; k < count; k++) v[k] = f->extra[n->b + k];
  return k;
}

// Number the vregs that the nest changes, and find where they are needed.
static bool find_live(Nest *N) {
  Em *e = N->e;
  const IrFunc *f = N->f;
  for (uint32_t i = N->body; i < N->end; i++) {
    const Ins *n = &f->code[i];
    uint32_t v[4], k = 0, o = OPND[n->op], results = n->op == IR_CALL || n->op == IR_RT ? n->c >> 16 : 0;
    if (o & DD) v[k++] = n->dst;
    if (o & DA) v[k++] = n->a;
    if (o & DB) v[k++] = n->b;
    if (o & DC) v[k++] = n->c;
    for (uint32_t r = 0; r < k + results; r++) {
      uint32_t x = r < k ? v[r] : f->extra[n->b + (n->c & 0xffff) + r - k];
      if (N->number[x]) continue;
      if (N->nnumber == MAX_NUMBERS) return refuse(N);
      N->vreg[N->nnumber] = x;
      N->number[x] = (uint8_t)++N->nnumber;
    }
  }
  N->block = e->lab[N->head];
  uint32_t last = N->block;
  while (last < e->nb && e->blk[last].start < N->end) last++;
  N->nblock = last - N->block;
  for (uint32_t b = N->block, p = 0; b < last && p < N->nplace; p++) {
    while (e->blk[b].end <= N->place[p].at) b++;
    N->place[p].block = b;
  }
  for (uint32_t i = 0; i < f->ncode; i++) {
    uint32_t v[64], count = i > N->loop && i < N->end ? 0 : reads(f, &f->code[i], v, 64);
    if (count > 64) return refuse(N);
    while (count-- > 0)
      if (N->number[v[count]]) set_add(&N->outside, N->number[v[count]] - 1u);
  }
  N->live = xzalloc((N->nblock + 1) * sizeof *N->live);
  for (bool more = true; more;) {
    more = false;
    for (uint32_t b = N->nblock; b-- > 0;) {
      const Blk *k = &e->blk[N->block + b];
      Set s = {0};
      for (uint32_t j = 0, to; (to = succ(e, N->block + b, j)) != NONE; j++)
        s = set_or(s, to >= N->block && to < last ? N->live[to - N->block] : N->outside);
      for (uint32_t i = k->end; i-- > k->start;) {
        const Ins *n = &f->code[i];
        Set w = {0};
        any_writes(f, n, N->number, &w);
        s = set_minus(s, w);
        uint32_t v[64], count = reads(f, n, v, 64);
        if (count > 64) return refuse(N);
        for (uint32_t r = 0; r < count; r++)
          if (N->number[v[r]]) set_add(&s, N->number[v[r]] - 1u);
      }
      if (!set_same(&s, &N->live[b])) N->live[b] = s, more = true;
    }
  }
  return true;
}

// Do the two parts of a round leave each other alone, in this round and across rounds?
static bool separate(Nest *N) {
  const IrFunc *f = N->f;
  Set carried = N->live[0], early = {0}, late = {0};
  uint32_t v[64], loads = 0;
  bool class[256] = {false};
  set_del(&carried, N->number[N->iv] - 1u);
  for (uint32_t i = N->body; i < N->commit; i++) {
    const Ins *n = &f->code[i];
    any_writes(f, n, N->number, &early);
    if (n->op == IR_LD || n->op == IR_LDX) class[n->x] = true, loads++;
    for (uint32_t k = reads(f, n, v, 64); k-- > 0;) // a sum that the inner loops use would need the round before
      if (N->number[v[k]] && set_has(&carried, N->number[v[k]] - 1u)) return refuse(N);
  }
  for (uint32_t i = N->commit; i < N->latch; i++) {
    const Ins *n = &f->code[i];
    any_writes(f, n, N->number, &late);
    uint32_t to = target(n);
    if (n->op == IR_LOOP || (to != NONE && N->place[N->place_of[to] - 1].at < i)) return refuse(N);
    if (!loads) continue;
    if (n->op == IR_ST || n->op == IR_STX || n->op == IR_GROW) {
      if (!n->x || class[0] || class[n->x]) return refuse(N);
    } else if (n->op == IR_CALL || n->op == IR_DEL || n->op == IR_NEW) {
      return refuse(N);
    } else if (n->op == IR_RT && (n->a < RT_out_str || n->a > RT_out_bool)) {
      return refuse(N);
    }
  }
  static const Set NOTHING;
  Set clash = set_and(early, carried);
  if (!set_same(&clash, &NOTHING) || set_has(&early, N->number[N->iv] - 1u) || set_has(&late, N->number[N->iv] - 1u))
    return refuse(N);
  N->restore = set_and(early, late);
  return true;
}

// Is it worth it? Lanes that leave a loop early do nothing until the last one is through, so then one
// step of all lanes may not cost much more than a step of a single round.
static bool pays(Nest *N) {
  bool hard = false;
  for (uint32_t k = 0; k < N->ninner; k++) {
    const Inner *l = &N->inner[k];
    if (N->f->code[l->start].a == 1 || l->alone_units == 0) continue;
    double step = l->units / 4 > l->slow ? l->units / 4 : l->slow, alone = l->alone_units / 6;
    if (alone < l->chain) alone = l->chain;
    if (alone < l->alone_slow) alone = l->alone_slow;
    bool uneven = N->place[l->exit].jumps.asleep || N->masks;
    if (step > alone * (uneven ? 2.5 : 4)) return refuse(N);
    hard |= l->hard || (l->chain >= 4);
  }
  return hard;
}

#ifdef __x86_64__
// The longest way, in cycles, from a value that the loop changes to the same value one step later: no step can be
// faster than that, however many units compute. Ways over two values that change each other are not looked for.
static int recurrence(const Nest *N, const Inner *l) {
  const IrFunc *f = N->f;
  int16_t *late = xrealloc(NULL, f->nvreg * sizeof *late);
  int most = 0;
  for (uint32_t k = 0; k < N->nnumber; k++) {
    const uint32_t v = N->vreg[k];
    bool written = false;
    memset(late, 0xff, f->nvreg * sizeof *late); // -1: it does not depend on v
    late[v] = 0;
    for (uint32_t i = l->start; i < l->end; i++) {
      const Ins *n = &f->code[i];
      const uint32_t o = OPND[n->op];
      int at = -1;
      if (o & UA && late[n->a] > at) at = late[n->a];
      if (o & UB && !(n->fl & F_IMM) && late[n->b] > at) at = late[n->b];
      if (o & UC && late[n->c] > at) at = late[n->c];
      if (!(o & DD)) continue;
      written |= n->dst == v;
      late[n->dst] = (int16_t)(at < 0 ? -1 : at + cost_of(N, n).late);
    }
    if (written && late[v] > most) most = late[v];
  }
  free(late);
  return most;
}
#endif

// Sixteen rounds at a time? In mandelbrot's z = z * z + c a step waits ten cycles for the one before, and eight
// rounds of it are work for six: half of the vector units stand still. A second eight rounds fill them, and as many
// steps do twice the work: mandelbrot takes 31 ms instead of 44 on an AMD Zen 4 and 49 instead of 73 on an Intel
// Xeon 8573C. It does not pay if the divider is what a step waits for, or if the units are busy: then twice the
// rounds take twice as long, and the lanes that have left their loop wait longer for the last one.
// Only with registers of 64 bytes. In 16 registers of 32 bytes the four values of sixteen rounds do not fit, they
// go through memory, and what is left of the gain is 7% (AMD Zen 3: 55.3 and 51.6 ms); twelve rounds LLVM takes
// apart into single numbers. With registers of 16 bytes (arm64) eight rounds keep the units busy already (Apple M5:
// 39.4 ms, and 39.9 with sixteen).
static bool more_pays(const Nest *N) {
#ifdef __x86_64__
  if (!enabled(N->e->mod, OPT_sixteen) || !N->e->mod->wide512) return false;
  bool any = false;
  for (uint32_t k = 0; k < N->ninner; k++) {
    const Inner *l = &N->inner[k];
    if (N->f->code[l->start].a == 1 || l->alone_units == 0) continue;
    if (l->slow > 0 || recurrence(N, l) * 8 < l->units * 1.25) return false; // units / 8: cycles for eight rounds
    any = true;
  }
  return any;
#else
  return (void)N, false;
#endif
}

static void free_nest(Nest *N) {
  free(N->number), free(N->place_of), free(N->live), free(N->range), free(N->late), free(N);
}

static Nest *plan_nest(Em *e, uint32_t loop, uint32_t end, uint32_t id) {
  const IrFunc *f = e->f;
  Nest *N = xzalloc(sizeof *N);
  N->e = e, N->f = f, N->id = id, N->loop = loop, N->end = end, N->mask = T_I8, N->word = true, N->ok = true, N->lanes = LANES;
  N->number = xzalloc(f->nvreg), N->place_of = xzalloc(f->nlabels + 1ull);
  N->range = xrealloc(NULL, f->nvreg * sizeof *N->range), N->late = xzalloc(f->nvreg * sizeof *N->late);
  const Ins *test = &f->code[end - 1];
  if (!read_nest(N) || !find_live(N) || (!(test->fl & F_IMM) && N->number[test->b])) return free_nest(N), NULL;
  find_ranges(f, N->range);
  for (uint32_t k = 0; k < N->nnumber; k++) {
    uint32_t v = N->vreg[k];
    int ty = f->vty[v] == T_PTR ? T_U64 : f->vty[v];
    N->cell[k] = (uint8_t)(BITS[ty] == 64 && !ty_is_float(ty) && is_small(N->range[v]) ? T_I32 : ty);
  }
  settle(N);
  if (N->ok && N->commit) { // counters that sleeping lanes need: cheaper to count twice than to save each time
    for (uint32_t k = 0; k < N->ninner; k++) {
      Inner *l = &N->inner[k];
      for (uint32_t v = 0; v < N->nnumber; v++) {
        uint32_t adds = 0;
        bool wanted = false;
        for (uint32_t p = 0; p < N->nplace; p++) wanted |= N->place[p].at >= l->end && set_has(&N->place[p].differ, v);
        for (uint32_t i = l->start; wanted && i < l->end; i++) {
          Set w = {0};
          const Ins *n = &f->code[i];
          any_writes(f, n, N->number, &w);
          if (set_has(&w, v)) adds += n->op == IR_ADD && n->a == n->dst && n->fl & F_IMM ? 1 : 2;
        }
        if (adds == 1 && !set_has(&N->place[l->head].jumps.vary, v))
          set_add(&l->counters, v), N->cell[v] = (uint8_t)(f->vty[N->vreg[v]]);
      }
    }
    start_again(N);
    settle(N);
    N->tally = true;
    walk(N);
    N->tally = false;
    for (uint32_t k = 0; k < N->ninner; k++)
      for (uint32_t v = 0; v < N->nnumber; v++)
        if (set_has(&N->inner[k].counters, v)) N->cell[v] = (uint8_t)counter_type(N, v);
    if (!N->word && N->mask == T_I8) N->mask = T_I16;
    for (uint32_t k = 0; k < N->ninner; k++)
      for (uint32_t v = 0; N->word && v < N->nnumber; v++)
        if (set_has(&N->inner[k].counters, v)) N->cell[v] = N->mask == T_I8 ? T_U8 : T_U16, set_add(&N->words, v);
    if (N->ok && N->word && N->masks) N->early = true, start_again(N), settle(N);
    for (uint32_t p = 0; p < N->nplace; p++) N->slots = set_or(N->slots, set_or(N->place[p].vary, N->place[p].differ));
  }
  if (N->ok && N->commit && N->latch - N->commit <= 48 && separate(N) && (e->mod->any_nest || pays(N))) {
    N->lanes = e->mod->more_lanes ? e->mod->more_lanes : more_pays(N) ? MORE_LANES : LANES;
    return N;
  }
  free_nest(N);
  return NULL;
}

// Find the loops of the current function whose rounds can run in step: loops around loops, but not around
// a nest that was found already.
static void find_nests(Em *e) {
  const IrFunc *f = e->f;
  e->nnest = 0;
  uint32_t depth = 0;

  struct {
    uint32_t start;
    bool inner, taken;
  } loop[64];

  for (uint32_t i = 0; i < f->ncode; i++) {
    if (f->code[i].op == IR_LOOP) {
      if (depth == 64) return;
      loop[depth].start = i, loop[depth].taken = false, loop[depth++].inner = false;
    } else if (f->code[i].op == IR_ENDLOOP && depth) {
      depth--;
      if (loop[depth].inner && !loop[depth].taken && e->nnest < MAX_NESTS) {
        Nest *N = plan_nest(e, loop[depth].start, i, e->nnest);
        if (N) e->nest[e->nnest++] = N, loop[depth].taken = true;
        // Lanes jump over code that every round of the old loop runs, so these vregs have to live in memory.
        for (uint32_t k = 0; N && k < N->nnumber; k++) e->slot[N->vreg[k]] = 1;
      }
      if (depth) loop[depth - 1].inner = true, loop[depth - 1].taken |= loop[depth].taken;
    }
  }
}

// ---------------------------------------------------------------- printing a nest
static void put_mask_type(const Nest *N) {
  Em *e = N->e;
  if (N->word)
    P(word_type(e, N->mask));
  else
    P(VT(N->mask));
}

static void put_nest_slots(Em *e) { // at the start of the function
  for (uint32_t q = 0; q < e->nnest; q++) {
    const Nest *N = e->nest[q];
    e->lanes = N->lanes;
    room(&e->t, 256);
    P("  %Q", q, ".active = alloca "), put_mask_type(N), P("\n  %Q", q, ".bad = alloca "), put_mask_type(N),
        P("\n  %Q", q, ".fuse = alloca i64\n");
    for (uint32_t k = 0; k < N->nnumber; k++) {
      room(&e->t, 128);
      if (set_has(&N->slots, k) || N->vreg[k] == N->iv) {
        P("  %Q", q, ".v", k, " = alloca ");
        if (N->cell[k] == T_BOOL)
          put_mask_type(N);
        else if (set_has(&N->words, k))
          P(word_type(e, N->cell[k]));
        else
          P(VT(N->cell[k]));
        P("\n");
      }
    }
    for (uint64_t m = N->masks; m; m &= m - 1) {
      room(&e->t, 128);
      P("  %Q", q, ".m", (uint32_t)__builtin_ctzll(m), " = alloca "), put_mask_type(N), P("\n");
    }
  }
}

static void emit_code(Em *e, uint32_t from, uint32_t to);

// The loop that runs eight rounds at a time, in front of the old one.
static void put_nest(Em *e, Nest *N) {
  const IrFunc *f = N->f;
  const Ins *test = &f->code[N->end - 1];
  int ty = test->ty;
  uint32_t q = N->id;
  room(&e->t, 4096);
  Val end = test->fl & F_IMM ? imm(test, ty) : use_as(e, test->b, ty), at = use_as(e, N->iv, ty),
      left = bin(e, "sub", end, at);
  Val enough =
      bin(e, "and", icmp(e, ty_is_signed(ty) ? "slt" : "ult", at, end), icmp(e, "uge", left, v_int(N->lanes, ty)));
  P("  br i1 ", enough, ", label %Q", q, ".go, label %L", N->head, "\nQ", q, ".go:\n");
  e->epoch++;
  e->mask = N->mask, e->word = N->word, e->lanes = N->lanes;
  Val first = use(e, N->iv);
  uint32_t k = N->number[N->iv] - 1u;
  int cell = N->cell[k];
  Val v = splat(e, BITS[cell] == BITS[first.ty] ? first : from64(e, to64(e, first), cell));
  uint32_t r = ssa(e);
  P("add ", VT(cell), " ");
  put_vector(e, v);
  for (int i = 0; i < N->lanes; i++) P(i ? ", " : ", <", TY(cell), " ", (uint32_t)i);
  P(">\n");
  cell_store(N, k, v_ssa(r, cell));
  mask_store(N, "active", NONE, v_int(-1, N->mask));
  mask_store(N, "bad", NONE, v_int(0, N->mask));
  for (uint64_t m = N->masks; m; m &= m - 1) mask_store(N, "m", (uint32_t)__builtin_ctzll(m), v_int(0, N->mask));
  room(&e->t, 1024);
  P("  store i64 ", (uint64_t)HUZ_FUSE, ", ptr %Q", q, ".fuse\n");

  N->say = true;
  walk(N);
  if (N->checked) test_bad(N);
  // Now nothing can fail any more except what the rounds do one after the other. That and the code behind
  // the loop may read results of the first part.
  Set want = N->outside, need = {0}, same = {0};
  for (uint32_t i = N->commit; i < N->latch; i++) {
    uint32_t x[64], n = reads(f, &f->code[i], x, 64);
    while (n-- > 0)
      if (N->number[x[n]]) set_add(&want, N->number[x[n]] - 1u);
  }
  Val whole[MAX_NUMBERS]; // one value for each lane, or one for all, which the second part of a lane changes
  for (uint32_t i = 0; i < N->nnumber; i++) {
    if (!set_has(&want, i) || i == k) continue;
    room(&e->t, 256);
    if (set_has(&N->now.vary, i))
      set_add(&need, i), whole[i] = N->cell[i] == T_BOOL    ? mask_load(N, "v", i)
                                    : set_has(&N->words, i) ? word_load(N, "v", i, N->cell[i])
                                                            : vec_load(N, "v", i, N->cell[i]);
    else if (set_has(&N->restore, i))
      set_add(&same, i), whole[i] = use(e, N->vreg[i]);
  }
  for (uint32_t lane = 0; lane < N->lanes; lane++) {
    room(&e->t, 1024);
    def(e, N->iv, lane ? bin(e, "add", first, v_int(lane, first.ty)) : first);
    for (uint32_t i = 0; i < N->nnumber; i++) {
      room(&e->t, 1024);
      if (lane && set_has(&same, i)) def(e, N->vreg[i], whole[i]);
      if (!set_has(&need, i)) continue;
      uint32_t x = ssa(e), to = f->vty[N->vreg[i]];
      if (set_has(&N->words, i) || (N->cell[i] == T_BOOL && N->word)) {
        P("lshr ", word_type(e, whole[i].ty), " %", whole[i].v, ", ", lane * (uint32_t)BITS[whole[i].ty], "\n");
        x = ssa(e);
        P("trunc ", word_type(e, whole[i].ty), " %", x - 1, " to ", TY(whole[i].ty), "\n");
      } else {
        P("extractelement ", VT(whole[i].ty), " ");
        put_vector(e, whole[i]);
        P(", i64 ", lane, "\n");
      }
      Val a = v_ssa(x, whole[i].ty);
      if (to == T_BOOL)
        a = icmp(e, "ne", a, v_int(0, N->mask));
      else if (!ty_is_float(to))
        a = from64(e, to64(e, a), to == T_PTR ? T_U64 : (int)to);
      def(e, N->vreg[i], a);
    }
    snprintf(e->prefix, sizeof e->prefix, "Q%u.%u.", q, MAX_PLACES + lane);
    emit_code(e, N->commit, N->latch);
  }
  strcpy(e->prefix, "L");
  room(&e->t, 4096);
  Val next = bin(e, "add", first, v_int(N->lanes, first.ty));
  def(e, N->iv, next);
  left = bin(e, "sub", test->fl & F_IMM ? imm(test, ty) : use_as(e, test->b, ty), as(e, next, ty));
  enough = icmp(e, "uge", left, v_int(N->lanes, ty));
  uint32_t few = e->next++;
  P("  br i1 ", enough, ", label %Q", q, ".go, label %", few, "\n", few, ":\n");
  Val done = icmp(e, "eq", left, v_int(0, ty));
  P("  br i1 ", done, ", label %Q", q, ".out, label %L", N->head, "\n");
  P("Q", q, ".bail:\n  br label %L", N->head, "\n");
  N->say = false;
  e->epoch++;
  e->open = false;
}

static void end_nest(Em *e, const Nest *N) { // behind the old loop
  room(&e->t, 256);
  if (e->open) P("  br label %Q", N->id, ".out\n");
  P("Q", N->id, ".out:\n");
  e->epoch++;
  e->open = true;
}
