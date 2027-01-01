// llvm_scans.h - loops that only look for the place where a list stops being small (or large). Included by llvm.c.
//
//     while a[i] < pivot: i += 1
//
// One round after the other, the jump at the end of such a loop is a coin that the processor has to guess: in a
// quicksort it guesses wrong about every second time, and each wrong guess costs as much as 15 to 20 additions. But
// the compiler knows how long the list is, so the loop may read ahead. In front of the old loop a new one takes 64
// bytes of the list at once:
//
//     load a[i .. i + 7]; compare all with pivot; i += the number of elements in front of the first that stops the loop
//
// That is straight code without a guess. Then the old loop starts at the new i: it makes the index check again,
// loads a[i], and stops at once, or it does the rounds for which the list was too short to read 64 bytes. A loop that
// walks down (j -= 1) reads the 64 bytes below j. What a loop needs:
//   * Its round is: step the counter by one, check the index, load the element, compare it with a number that is
//     the same in all rounds. Nothing else.
//   * The same load stands in front of the loop, so doing it again changes nothing.
enum { SCAN_ONE = 4, SCAN_BYTES = 64, SCAN_TWO = 8 }; // tests set others with HUZ_LLVM_SCANS=ONE,BYTES,TWO

typedef struct {
  const Ins *step, *bound, *load, *test, *number;
  bool up, kept; // kept: the loop keeps the element in a register of its own, and starts with it
} Scan;

static bool same_ins(const Ins *a, const Ins *b) {
  return a->op == b->op && a->ty == b->ty && a->x == b->x && a->fl == b->fl && a->dst == b->dst && a->a == b->a &&
         a->b == b->b && a->c == b->c;
}

// Is the loop that starts at instruction k such a loop? There are two ways to write it:
//
//     while a[i] < key: i += 1          LOOP, JMP top, body:, step, top:, check, load, test -> body, ENDLOOP
//
//     x := a[i]                         LOOP, JMP top, body:, step, check, load, top:, test -> body, ENDLOOP
//     while x < key                     (the element goes around in x, and the same load stands in front of the
//       i += 1                          loop: so i is a place of the list, and loading it again gives the same)
//       x = a[i]
static bool plan_scan(const IrFunc *f, uint32_t k, Scan *s) {
  const Ins *c = f->code;
  if (k < 1 || k + 9 >= f->ncode || c[k].a) return false;
  const Ins *jump = &c[k + 1], *body = &c[k + 2], *step = &c[k + 3];
  const bool kept = c[k + 6].op == IR_LABEL; // the second way
  // a constant that the element is compared with may stand in front of the test
  const Ins *number = c[k + 7].op == IR_ICONST || c[k + 7].op == IR_FCONST ? &c[k + 7] : NULL, *test = &c[k + 7 + !!number];
  const Ins *top = &c[kept ? k + 6 : k + 4], *bound = &c[kept ? k + 4 : k + 5], *load = &c[kept ? k + 5 : k + 6];
  if (jump->op != IR_JMP || body->op != IR_LABEL || top->op != IR_LABEL || jump->a != top->a || test->op != IR_JCC ||
      test->c != body->a || test[1].op != IR_ENDLOOP)
    return false;
  if ((step->op != IR_ADD && step->op != IR_SUB) || !(step->fl & F_IMM) || step->dst != step->a || BITS[step->ty] != 64)
    return false;
  const int by = (int32_t)step->b * (step->op == IR_ADD ? 1 : -1);
  const uint32_t i = step->dst, x = load->dst;
  // the check may be proven: then it stands there as a NOP that still says what was checked (see ranges.c)
  if ((by != 1 && by != -1) || (bound->op != IR_BOUND && (bound->op != IR_NOP || bound->x != 2)) || bound->a != i)
    return false;
  if (!(bound->fl & F_IMM) && bound->b == i) return false;
  if (load->op != IR_LDX || load->fl & F_IMM || load->b != i || load->a == i || x == i || x == load->a) return false;
  if (!(bound->fl & F_IMM) && x == bound->b) return false;
  const int ty = load->ty;
  if (ty >= T_BOOL && !ty_is_float(ty)) return false;
  if (kept && !same_ins(&c[k - 1], load)) return false;
  // the element against a number that stays
  if (BITS[test->ty] != BITS[ty] || ty_is_float(test->ty) != ty_is_float(ty)) return false;
  if (test->fl & F_IMM) {
    if (test->a != x || !imm_fits(test, test->ty)) return false;
  } else if ((test->a == x) == (test->b == x) || test->a == i || test->b == i) {
    return false;
  }
  if (number && (test->fl & F_IMM || number->dst != (test->a == x ? test->b : test->a))) return false;
  *s = (Scan){.step = step, .bound = bound, .load = load, .test = test, .number = number, .up = by > 0, .kept = kept};
  return true;
}

static void find_scans(Em *e) {
  const IrFunc *f = e->f;
  Scan s;
  e->nscan = 0;
  for (uint32_t i = 0; i < f->ncode && e->nscan < MAX_SCANS; i++)
    if (f->code[i].op == IR_LOOP && plan_scan(f, i, &s) && e->slot[s.step->dst] && (!s.kept || e->slot[s.load->dst]))
      e->scan[e->nscan++] = i;
}

// A register, or a number for all lanes.
static void scan_all(Em *e, uint32_t lanes, Val a) {
  if (a.k != V_INT) return P(a);
  for (uint32_t i = 0; i < lanes; i++) P(i ? ", " : "<", TV(a));
  P(">");
}

// May `count` elements be read from the counter on, on the way of the loop? Jumps to S<k>.<yes> or to S<k>.out, and
// gives the place of the lowest of them.
static Val scan_room(Em *e, const Scan *s, uint32_t k, Val at, uint32_t count, const char *yes) {
  const Val len = s->bound->fl & F_IMM ? v_int((int32_t)s->bound->b, T_I64) : use64(e, s->bound->b),
            lim = bin(e, "sub", len, v_int(count, T_I64)), // the last place to start reading
            first = s->up ? at : bin(e, "sub", at, v_int(count - 1, T_I64)), some = icmp(e, "sge", lim, v_int(0, T_I64)),
            go = bin(e, "and", some, icmp(e, "ule", first, lim));
  P("  br i1 ", go, ", label %S", k, ".", yes, ", label %S", k, ".out\nS", k, ".", yes, ":\n");
  return first;
}

// A look: the next `count` elements are compared one by one, without a jump between them, and the counter moves to
// the first that stops the loop, or behind them all. If there was none, the code goes on at S<k>.<more>.
static void scan_look(Em *e, const Scan *s, uint32_t k, uint32_t count, const char *name, const char *more) {
  const Ins *test = s->test;
  const int ty = test->ty, size = ty_size(ty);
  const uint32_t i = s->step->dst;
  const bool flip = !(test->fl & F_IMM) && test->b == s->load->dst; // the element stands on the right
  room(&e->t, 4096);
  const Val at = use64(e, i), first = scan_room(e, s, k, at, count, name), base = use_as(e, s->load->a, T_PTR),
            other = test->fl & F_IMM ? imm(test, ty) : use_as(e, flip ? test->a : test->b, ty);
  const uint32_t p = ssa(e);
  P("getelementptr inbounds [", (uint32_t)size, " x i8], ptr ", base, ", i64 ", first, "\n");
  // From the last element to the first: the nearest that stops gives the number of elements in front of it.
  Val n = v_int(count, T_I64);
  for (uint32_t t = count; t-- > 0;) {
    room(&e->t, 2048);
    // These loads are `volatile` only to keep them as they are. Else LLVM's SLP pass, on processors with AVX-512,
    // makes one vector compare of them and then moves every bit of the mask out on its own, which takes longer.
    const Val q = address(e, v_ssa(p, T_PTR), (int64_t)(s->up ? t : count - 1 - t) * size);
    const uint32_t x = ssa(e);
    P("load volatile ", TY(ty), ", ptr ", q, ", align 1, !tbaa " MD_HEAP), put_alias(e, s->load->x), P("\n");
    const uint32_t c = ssa(e);
    P(ty_is_float(ty) ? "fcmp " : "icmp ", ty_is_float(ty) ? FCC[test->x] : ICC[ty_is_signed(ty)][test->x], " ", TY(ty));
    if (flip)
      P(" ", other, ", %", x, "\n");
    else
      P(" %", x, ", ", other, "\n");
    const uint32_t r = ssa(e); // with F_NOT the jump back is taken if the comparison is false: then true stops
    if (test->fl & F_NOT)
      P("select i1 %", c, ", i64 ", t, ", i64 ", n, "\n");
    else
      P("select i1 %", c, ", i64 ", n, ", i64 ", t, "\n");
    n = v_ssa(r, T_I64);
  }
  def(e, i, bin(e, s->up ? "add" : "sub", at, n));
  if (more) {
    const Val none = icmp(e, "eq", n, v_int(count, T_I64));
    P("  br i1 ", none, ", label %S", k, ".", more, ", label %S", k, ".out, !prof " MD_NEVER "\n");
  } else {
    P("  br label %S", k, ".out\n");
  }
}

// The loop on vectors for a search that has shown to be long: `lanes` elements a round.
static void scan_long(Em *e, const Scan *s, uint32_t k, uint32_t lanes) {
  const Ins *test = s->test;
  const int ty = test->ty, size = ty_size(ty);
  const uint32_t i = s->step->dst;
  const bool flip = !(test->fl & F_IMM) && test->b == s->load->dst;
  room(&e->t, 8192);
  const Val base = use_as(e, s->load->a, T_PTR),
            other = test->fl & F_IMM ? imm(test, ty) : use_as(e, flip ? test->a : test->b, ty);
  Val all = other; // the same for all lanes
  if (other.k != V_INT) {
    const uint32_t r = ssa(e);
    P("insertelement <", lanes, " x ", TY(ty), "> poison, ", TV(other), ", i64 0\n");
    const uint32_t v = ssa(e);
    P("shufflevector <", lanes, " x ", TY(ty), "> %", r, ", <", lanes, " x ", TY(ty), "> poison, <", lanes,
      " x i32> zeroinitializer\n");
    all = v_ssa(v, ty);
  }
  P("  br label %S", k, ".head\nS", k, ".head:\n");
  e->epoch++;
  const Val at = use64(e, i), first = scan_room(e, s, k, at, lanes, "look");
  const uint32_t p = ssa(e);
  P("getelementptr inbounds [", (uint32_t)size, " x i8], ptr ", base, ", i64 ", first, "\n");
  const uint32_t v = ssa(e);
  P("load <", lanes, " x ", TY(ty), ">, ptr %", p, ", align 1, !tbaa " MD_HEAP), put_alias(e, s->load->x), P("\n");
  const uint32_t c = ssa(e);
  P(ty_is_float(ty) ? "fcmp " : "icmp ", ty_is_float(ty) ? FCC[test->x] : ICC[ty_is_signed(ty)][test->x], " <", lanes,
    " x ", TY(ty), "> ");
  if (flip)
    scan_all(e, lanes, all), P(", %", v, "\n");
  else
    P("%", v, ", "), scan_all(e, lanes, all), P("\n");
  uint32_t m = ssa(e); // one bit for each element: does it stop the loop?
  P("bitcast <", lanes, " x i1> %", c, " to i", lanes, "\n");
  if (!(test->fl & F_NOT)) {
    const uint32_t r = ssa(e);
    P("xor i", lanes, " %", m, ", -1\n");
    m = r;
  }
  const uint32_t z = ssa(e);
  P("icmp eq i", lanes, " %", m, ", 0\n");
  P("  br i1 %", z, ", label %S", k, ".more, label %S", k, ".found\nS", k, ".more:\n");
  // The long way only adds to the counter: the next round does not wait for the place of a bit.
  def(e, i, bin(e, s->up ? "add" : "sub", at, v_int(lanes, T_I64)));
  P("  br label %S", k, ".head\nS", k, ".found:\n");
  e->epoch++;
  const uint32_t n = ssa(e); // how many elements stand in front of the first that stops, on the way of the loop
  P("call i", lanes, " @llvm.", BITOP[s->up], ".i", lanes, "(i", lanes, " %", m, ", i1 true)\n");
  if (lanes == 64)
    e->used.bitop[s->up][width_ix(T_U64)] = true;
  else
    e->used.scan[s->up] |= (uint8_t)lanes; // a power of two
  Val by = v_ssa(n, T_I64);
  if (lanes < 64) {
    const uint32_t w = ssa(e);
    P("zext i", lanes, " %", n, " to i64\n");
    by = v_ssa(w, T_I64);
  }
  def(e, i, bin(e, s->up ? "add" : "sub", at, by));
  P("  br label %S", k, ".out\n");
}

// The new code in front of the old loop, which starts at instruction k.
static void put_scan(Em *e, uint32_t k) {
  Scan s;
  if (!plan_scan(e->f, k, &s)) return; // cannot be
  const uint32_t one = e->mod->scan_one, two = one ? e->mod->scan_two : 0,
                 lanes = e->mod->scan_bytes / (uint32_t)ty_size(s.test->ty);
  const bool vec = lanes > 1;
  if (!one && !vec) return;
  room(&e->t, 1024);
  P("  ; a search: ", one, " and ", two, " elements one by one, then ", vec ? lanes : 0, " at once\n");
  if (s.number) emit_ins(e, s.number);
  if (one) scan_look(e, &s, k, one, "one", two ? "two" : vec ? "long" : NULL);
  if (two) {
    P("S", k, ".two:\n");
    e->epoch++;
    scan_look(e, &s, k, two, "next", vec ? "long" : NULL);
  }
  if (vec) {
    if (one) P("S", k, ".long:\n"), e->epoch++;
    scan_long(e, &s, k, lanes);
  }
  room(&e->t, 1024);
  P("S", k, ".out:\n");
  e->epoch++;
  if (s.kept) emit_ins(e, s.bound), emit_ins(e, s.load); // from here the old loop goes on as ever
}
