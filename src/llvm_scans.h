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
//   * The same check and load stand in front of the loop, so doing them again changes nothing.
enum { SCAN_BYTES = 64 };

typedef struct {
  const Ins *step, *bound, *load, *test;
  bool up;
  uint32_t lanes;
} Scan;

static bool same_ins(const Ins *a, const Ins *b) {
  return a->op == b->op && a->ty == b->ty && a->x == b->x && a->fl == b->fl && a->dst == b->dst && a->a == b->a &&
         a->b == b->b && a->c == b->c;
}

// Is the loop that starts at instruction k such a loop?
static bool plan_scan(const IrFunc *f, uint32_t k, Scan *s) {
  const Ins *c = f->code;
  if (k < 2 || k + 8 >= f->ncode || c[k].a) return false;
  const Ins *jump = &c[k + 1], *body = &c[k + 2], *step = &c[k + 3], *bound = &c[k + 4], *load = &c[k + 5],
            *top = &c[k + 6], *test = &c[k + 7];
  if (jump->op != IR_JMP || body->op != IR_LABEL || top->op != IR_LABEL || jump->a != top->a || test->op != IR_JCC ||
      test->c != body->a || c[k + 8].op != IR_ENDLOOP)
    return false;
  if ((step->op != IR_ADD && step->op != IR_SUB) || !(step->fl & F_IMM) || step->dst != step->a || BITS[step->ty] != 64)
    return false;
  const int by = (int32_t)step->b * (step->op == IR_ADD ? 1 : -1);
  const uint32_t i = step->dst, x = load->dst;
  if ((by != 1 && by != -1) || bound->op != IR_BOUND || bound->fl & F_IMM || bound->a != i || bound->b == i) return false;
  if (load->op != IR_LDX || load->fl & F_IMM || load->b != i || load->a == i || x == i || x == bound->b || x == load->a)
    return false;
  const int ty = load->ty;
  if (ty >= T_BOOL && !ty_is_float(ty)) return false;
  if (!same_ins(&c[k - 2], bound) || !same_ins(&c[k - 1], load)) return false;
  // the element against a number that stays
  if (BITS[test->ty] != BITS[ty] || ty_is_float(test->ty) != ty_is_float(ty)) return false;
  if (test->fl & F_IMM) {
    if (test->a != x || !imm_fits(test, test->ty)) return false;
  } else if ((test->a == x) == (test->b == x) || test->a == i || test->b == i) {
    return false;
  }
  *s = (Scan){.step = step, .bound = bound, .load = load, .test = test, .up = by > 0,
              .lanes = SCAN_BYTES / (uint32_t)ty_size(ty)};
  return true;
}

static void find_scans(Em *e) {
  const IrFunc *f = e->f;
  Scan s;
  e->nscan = 0;
  for (uint32_t i = 0; i < f->ncode && e->nscan < MAX_SCANS; i++)
    if (f->code[i].op == IR_LOOP && plan_scan(f, i, &s) && e->slot[s.step->dst] && e->slot[s.load->dst])
      e->scan[e->nscan++] = i;
}

// A register, or a number for all lanes.
static void scan_all(Em *e, const Scan *s, Val a) {
  if (a.k != V_INT) return P(a);
  for (uint32_t i = 0; i < s->lanes; i++) P(i ? ", " : "<", TV(a));
  P(">");
}

// The loop on vectors, in front of the old one, which starts at instruction k.
static void put_scan(Em *e, uint32_t k) {
  Scan s;
  if (!plan_scan(e->f, k, &s)) return; // cannot be
  const Ins *test = s.test;
  const int ty = test->ty, size = ty_size(ty);
  const uint32_t i = s.step->dst;
  room(&e->t, 8192);
  P("  ; ", s.lanes, " elements of a search at once\n");
  const Val lim = bin(e, "sub", use64(e, s.bound->b), v_int(s.lanes, T_I64)), // the last place to start reading
            any = icmp(e, "sge", lim, v_int(0, T_I64)), base = use_as(e, s.load->a, T_PTR);
  Val other = v_int(0, ty); // what the elements are compared with
  if (test->fl & F_IMM) {
    other = imm(test, ty);
  } else {
    const Val one = use_as(e, test->a == s.load->dst ? test->b : test->a, ty);
    const uint32_t r = ssa(e);
    P("insertelement <", s.lanes, " x ", TY(ty), "> poison, ", TV(one), ", i64 0\n");
    const uint32_t all = ssa(e);
    P("shufflevector <", s.lanes, " x ", TY(ty), "> %", r, ", <", s.lanes, " x ", TY(ty), "> poison, <", s.lanes,
      " x i32> zeroinitializer\n");
    other = v_ssa(all, ty);
  }
  P("  br label %S", k, ".head\nS", k, ".head:\n");
  e->epoch++;
  const Val at = use64(e, i), first = s.up ? at : bin(e, "sub", at, v_int(s.lanes - 1, T_I64)),
            go = bin(e, "and", any, icmp(e, "ule", first, lim));
  P("  br i1 ", go, ", label %S", k, ".look, label %S", k, ".out\nS", k, ".look:\n");
  room(&e->t, 8192);
  const uint32_t p = ssa(e);
  P("getelementptr inbounds [", (uint32_t)size, " x i8], ptr ", base, ", i64 ", first, "\n");
  const uint32_t v = ssa(e);
  P("load <", s.lanes, " x ", TY(ty), ">, ptr %", p, ", align 1, !tbaa " MD_HEAP), put_alias(e, s.load->x), P("\n");
  const uint32_t c = ssa(e);
  const bool flip = !(test->fl & F_IMM) && test->b == s.load->dst; // the element stands on the right
  P(ty_is_float(ty) ? "fcmp " : "icmp ", ty_is_float(ty) ? FCC[test->x] : ICC[ty_is_signed(ty)][test->x], " ");
  P("<", s.lanes, " x ", TY(ty), "> ");
  if (flip)
    scan_all(e, &s, other), P(", %", v, "\n");
  else
    P("%", v, ", "), scan_all(e, &s, other), P("\n");
  uint32_t m = ssa(e); // one bit for each element: does it stop the loop?
  P("bitcast <", s.lanes, " x i1> %", c, " to i", s.lanes, "\n");
  if (!(test->fl & F_NOT)) {
    const uint32_t r = ssa(e);
    P("xor i", s.lanes, " %", m, ", -1\n");
    m = r;
  }
  // How many elements stand in front of the first of them, on the way of the loop? All, if there is none: a bit
  // behind the last one says so.
  Val wide = v_ssa(m, T_U64);
  if (s.lanes < 64) {
    const uint32_t w = ssa(e);
    P("zext i", s.lanes, " %", m, " to i64\n");
    wide = v_ssa(w, T_U64);
    if (!s.up) wide = bin(e, "shl", wide, v_int(64 - s.lanes, T_U64));
    wide = bin(e, "or", wide, v_int((int64_t)(1ull << (s.up ? s.lanes : 63 - s.lanes)), T_U64));
  }
  const uint32_t n = ssa(e);
  e->used.bitop[s.up][width_ix(T_U64)] = true;
  P("call i64 @llvm.", BITOP[s.up], ".i64(", TV(wide), ", i1 false)\n");
  def(e, i, bin(e, s.up ? "add" : "sub", at, v_ssa(n, T_I64)));
  const uint32_t none = ssa(e);
  P("icmp eq i", s.lanes, " %", m, ", 0\n");
  P("  br i1 %", none, ", label %S", k, ".head, label %S", k, ".out\nS", k, ".out:\n");
  e->epoch++;
  emit_ins(e, s.bound), emit_ins(e, s.load); // from here the old loop goes on as ever
}
