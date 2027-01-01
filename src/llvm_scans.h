// llvm_scans.h - loops that only look for the place where a list stops being small (or large). Included by llvm.c.
//
//     while a[i] < pivot: i += 1
//
// One round after the other, the jump at the end of such a loop is a coin that the processor has to guess. In a
// quicksort it guesses wrong about every second time, and each wrong guess costs as much as 15 to 20 additions. But
// the compiler knows how long the list is, so the loop may read ahead, and that gives two things:
//
//   * A look, in front of the loop: the next SCAN_ONE elements are compared one by one, with no jump between them, and
//     the counter moves to the first that stops the loop. That is straight code without a guess. Then the old loop
//     starts there: it makes its index check, loads a[i] and stops at once; or there was no such element, or no room
//     to read ahead, and it goes on round by round as ever.
//   * Vectors, for a search that turns out to be long: each time the counter of the old loop comes to a multiple of
//     SCAN_EVERY, a loop takes SCAN_BYTES of the list a round, until it finds an element that stops, and gives the
//     counter back to the old loop at that element. A short search hardly ever gets there. Starting the vectors costs
//     as much as 30 to 40 rounds of the old loop, so they do not start at once: with a multiple of 16 a quicksort
//     was 3 to 6% slower than with the look alone, with 64 it is 0 to 3%.
//
// A loop that walks down (j -= 1) reads below j. A search that finds nothing walks out of the list in the old loop, so
// that mistake is reported as ever.
//
// Measured in ms, without and with the rule:
//
//                       Zen 3   Zen 4   Zen 5   Xeon 8573C   Xeon 8370C   Neoverse N2   Apple M5
//     quicksort, 3 M    275 193 226 160 237 142   309 192      293 194      171 148     155 110
//     2000 elements      71  31  62  24  56  21    65  20       60  23       77  50      56  19
//
// The look takes 6 elements. On ARM servers it takes 4: 6 cost 1 to 5% there (two kinds of machine), on Intel and Zen 5
// 6 bring 3 to 8% more than 4, and for Zen 3, Zen 4 and the M5 it is the same to 2%.
enum { SCAN_ONE = 6, SCAN_BYTES = 64, SCAN_EVERY = 64, SCAN_ONE_ARM_SERVER = 4 }; // tests: HUZ_LLVM_SCANS=ONE,BYTES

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

// May `count` elements be read from the counter on, on the way of the loop? Jumps to S<k>.<yes> or to S<k>.<no>, and
// gives the place of the lowest of them. One comparison: the lowest place is below the number of places where
// `count` elements begin, and a counter below 0 is a huge number without a sign.
static Val scan_room(Em *e, const Scan *s, uint32_t k, Val at, uint32_t count, const char *yes, const char *no) {
  const Val len = s->bound->fl & F_IMM ? v_int((int32_t)s->bound->b, T_I64) : use64(e, s->bound->b),
            first = s->up ? at : bin(e, "sub", at, v_int(count - 1, T_I64)), less = bin(e, "sub", len, v_int(count - 1, T_I64)),
            any = icmp(e, "ugt", len, v_int(count - 1, T_I64));
  const uint32_t places = ssa(e);
  P("select i1 ", any, ", ", TV(less), ", i64 0\n");
  const Val go = icmp(e, "ult", first, v_ssa(places, T_I64));
  P("  br i1 ", go, ", label %S", k, ".", yes, ", label %S", k, ".", no, "\nS", k, ".", yes, ":\n");
  return first;
}

// The look, in front of the old loop, which starts at instruction k.
static void put_scan(Em *e, uint32_t k) {
  Scan s;
  const uint32_t count = e->mod->scan_one;
  if (!count || !plan_scan(e->f, k, &s)) return;
  const Ins *test = s.test;
  const int ty = test->ty, size = ty_size(ty);
  const uint32_t i = s.step->dst;
  const bool flip = !(test->fl & F_IMM) && test->b == s.load->dst; // the element stands on the right
  room(&e->t, 4096);
  P("  ; a search looks at ", count, " elements\n");
  if (s.number) emit_ins(e, s.number);
  const Val at = use64(e, i), first = scan_room(e, &s, k, at, count, "one", "out"), base = use_as(e, s.load->a, T_PTR),
            other = test->fl & F_IMM ? imm(test, ty) : use_as(e, flip ? test->a : test->b, ty);
  const uint32_t p = ssa(e);
  P("getelementptr inbounds [", (uint32_t)size, " x i8], ptr ", base, ", i64 ", first, "\n");
  // From the last element to the first: the nearest that stops gives the number of elements in front of it.
  Val n = v_int(count, T_I64);
  for (uint32_t t = count; t-- > 0;) {
    room(&e->t, 2048);
    // These loads are `volatile` only to keep them as they are. Else LLVM's SLP pass, on processors with AVX-512,
    // makes one vector compare of them and then moves every bit of the mask out on its own, which takes longer
    // (quicksort on a Xeon 6975P: 226 ms instead of 158).
    const Val q = address(e, v_ssa(p, T_PTR), (int64_t)(s.up ? t : count - 1 - t) * size);
    const uint32_t x = ssa(e);
    P("load volatile ", TY(ty), ", ptr ", q, ", align 1, !tbaa " MD_HEAP), put_alias(e, s.load->x), P("\n");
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
  def(e, i, bin(e, s.up ? "add" : "sub", at, n));
  P("  br label %S", k, ".out\nS", k, ".out:\n");
  e->epoch++;
  if (s.kept) emit_ins(e, s.bound), emit_ins(e, s.load); // from here the old loop goes on as ever
}

// The vectors, in the old loop behind the step of its counter. The loop on vectors is a function of its own, one for
// each kind of search in a part: inside the old loop it took registers from the short searches, which never use it
// (quicksort on an Apple M5: 116 ms with it inside, 109 with a call).
static void put_long_scan(Em *e, uint32_t k) {
  Scan s;
  if (e->mod->scan_bytes < 2 || !plan_scan(e->f, k, &s)) return;
  const Ins *test = s.test;
  const int ty = test->ty;
  const uint32_t i = s.step->dst, lanes = e->mod->scan_bytes / (uint32_t)ty_size(ty);
  const bool flip = !(test->fl & F_IMM) && test->b == s.load->dst; // the element stands on the right
  const ScanKind kind = {(uint8_t)ty, (uint8_t)test->x, (uint8_t)lanes, s.up, (test->fl & F_NOT) != 0, flip};
  Used *u = &e->used;
  uint32_t id = 0;
  while (id < u->nscans && memcmp(&u->scans[id], &kind, sizeof kind)) id++;
  if (lanes < 2 || id == sizeof u->scans / sizeof *u->scans) return;
  if (id == u->nscans) u->scans[u->nscans++] = kind;
  room(&e->t, 4096);
  if (s.number) emit_ins(e, s.number);
  const Val here = use64(e, i), turn = icmp(e, "eq", bin(e, "and", here, v_int(SCAN_EVERY - 1, T_I64)), v_int(0, T_I64));
  P("  br i1 ", turn, ", label %S", k, ".long, label %S", k, ".back, !prof " MD_NEVER "\nS", k, ".long:\n");
  const Val base = use_as(e, s.load->a, T_PTR),
            len = s.bound->fl & F_IMM ? v_int((int32_t)s.bound->b, T_I64) : use64(e, s.bound->b),
            other = test->fl & F_IMM ? imm(test, ty) : use_as(e, flip ? test->a : test->b, ty);
  const uint32_t r = ssa(e);
  P("call fastcc i64 @scan.", id, "(ptr ", base, ", ", TV(len), ", ", TV(here), ", ", TV(other), ")\n");
  def(e, i, v_ssa(r, T_I64));
  P("  br label %S", k, ".back\nS", k, ".back:\n");
  e->epoch++;
}

// i64 @scan.N(list, its length, the counter, what the elements are compared with): the counter at the first element
// from there on that stops the search, or where the list has no room for another vector. Only the long way adds to
// the counter, so a round does not wait for the place of a bit in the round before.
static void put_scan_functions(Em *e) {
  const Used *u = &e->used;
  for (uint32_t id = 0; id < u->nscans; id++) {
    const ScanKind *s = &u->scans[id];
    const uint32_t lanes = s->lanes, size = (uint32_t)ty_size(s->ty);
    const bool real = ty_is_float(s->ty);
    room(&e->t, 4096);
    P("define internal fastcc i64 @scan.", id, "(ptr nocapture readonly %a, i64 %len, i64 %i, ", TY(s->ty),
      " %key) noinline nounwind memory(argmem: read) #0 {\ne:\n  %less = sub i64 %len, ", lanes - 1, "\n");
    P("  %any = icmp ugt i64 %len, ", lanes - 1, "\n  %places = select i1 %any, i64 %less, i64 0\n");
    P("  %one = insertelement <", lanes, " x ", TY(s->ty), "> poison, ", TY(s->ty), " %key, i64 0\n");
    P("  %all = shufflevector <", lanes, " x ", TY(s->ty), "> %one, <", lanes, " x ", TY(s->ty), "> poison, <", lanes,
      " x i32> zeroinitializer\n  br label %head\nhead:\n  %at = phi i64 [ %i, %e ], [ %next, %look ]\n");
    P("  %first = sub i64 %at, ", s->up ? 0 : lanes - 1, "\n  %go = icmp ult i64 %first, %places\n");
    P("  br i1 %go, label %look, label %out\nlook:\n");
    P("  %p = getelementptr inbounds [", size, " x i8], ptr %a, i64 %first\n  %v = load <", lanes, " x ", TY(s->ty),
      ">, ptr %p, align 1\n");
    P("  %c = ", real ? "fcmp " : "icmp ", real ? FCC[s->cc] : ICC[ty_is_signed(s->ty)][s->cc], " <", lanes, " x ",
      TY(s->ty), s->flip ? "> %all, %v\n" : "> %v, %all\n");
    // one bit for each element: does it stop the loop? With `not` the jump back is taken if the comparison is false.
    P("  %bits = bitcast <", lanes, " x i1> %c to i", lanes, "\n  %m = xor i", lanes, " %bits, ", s->not ? "0\n" : "-1\n");
    P("  %none = icmp eq i", lanes, " %m, 0\n  %next = ", s->up ? "add" : "sub", " i64 %at, ", lanes,
      "\n  br i1 %none, label %head, label %found\nfound:\n");
    P("  %n = call i", lanes, " @llvm.", BITOP[s->up], ".i", lanes, "(i", lanes, " %m, i1 true)\n");
    P("  %by = zext i", lanes, " %n to i65\n  %steps = trunc i65 %by to i64\n  %r = ", s->up ? "add" : "sub",
      " i64 %at, %steps\n  ret i64 %r\nout:\n  ret i64 %at\n}\n");
  }
}
