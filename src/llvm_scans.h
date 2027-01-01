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
enum { SCAN_ONE = 8, SCAN_BYTES = 0 }; // tests set others with HUZ_LLVM_SCANS=ONE,BYTES

typedef struct {
  const Ins *step, *bound, *load, *test;
  bool up;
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
  // the check may be proven: then it stands there as a NOP that still says what was checked (see ranges.c)
  if ((by != 1 && by != -1) || (bound->op != IR_BOUND && (bound->op != IR_NOP || bound->x != 2)) || bound->a != i)
    return false;
  if (!(bound->fl & F_IMM) && bound->b == i) return false;
  if (load->op != IR_LDX || load->fl & F_IMM || load->b != i || load->a == i || x == i || x == load->a) return false;
  if (!(bound->fl & F_IMM) && x == bound->b) return false;
  const int ty = load->ty;
  if (ty >= T_BOOL && !ty_is_float(ty)) return false;
  // The loop starts with the element at i in its hands. So i is a place of the list, and loading it again is the same.
  if (!same_ins(&c[k - 1], load)) return false;
  // the element against a number that stays
  if (BITS[test->ty] != BITS[ty] || ty_is_float(test->ty) != ty_is_float(ty)) return false;
  if (test->fl & F_IMM) {
    if (test->a != x || !imm_fits(test, test->ty)) return false;
  } else if ((test->a == x) == (test->b == x) || test->a == i || test->b == i) {
    return false;
  }
  *s = (Scan){.step = step, .bound = bound, .load = load, .test = test, .up = by > 0};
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
static void scan_all(Em *e, uint32_t lanes, Val a) {
  if (a.k != V_INT) return P(a);
  for (uint32_t i = 0; i < lanes; i++) P(i ? ", " : "<", TV(a));
  P(">");
}

// May `count` elements be read from the counter on, on the way of the loop? Jumps to S<k>.<yes> or S<k>.<no>, and
// gives the place of the lowest of them.
static Val scan_room(Em *e, const Scan *s, uint32_t k, Val at, uint32_t count, const char *yes, const char *no) {
  const Val len = s->bound->fl & F_IMM ? v_int((int32_t)s->bound->b, T_I64) : use64(e, s->bound->b),
            lim = bin(e, "sub", len, v_int(count, T_I64)), // the last place to start reading
            first = s->up ? at : bin(e, "sub", at, v_int(count - 1, T_I64)),
            go = bin(e, "and", icmp(e, "sge", lim, v_int(0, T_I64)), icmp(e, "ule", first, lim));
  P("  br i1 ", go, ", label %S", k, ".", yes, ", label %S", k, ".", no, "\nS", k, ".", yes, ":\n");
  return first;
}

// The new code in front of the old loop, which starts at instruction k. It has two parts, and each can be left out:
//   one   so many elements are compared one by one, without a jump between them, once. That is for the search that
//         ends after a few elements: it is short, and no step waits for a vector.
//   bytes so many bytes of the list are compared in a vector, again and again. That is for the long search.
static void put_scan(Em *e, uint32_t k) {
  Scan s;
  if (!plan_scan(e->f, k, &s)) return; // cannot be
  const Ins *test = s.test;
  const int ty = test->ty, size = ty_size(ty);
  const uint32_t i = s.step->dst, one = e->mod->scan_one, lanes = e->mod->scan_bytes / (uint32_t)size;
  const bool flip = !(test->fl & F_IMM) && test->b == s.load->dst, vec = lanes > 1; // the element stands on the right
  const char *cmp = ty_is_float(ty) ? "fcmp " : "icmp ", *cc = ty_is_float(ty) ? FCC[test->x] : ICC[ty_is_signed(ty)][test->x];
  if (!one && !vec) return;
  room(&e->t, 8192);
  P("  ; a search: ", one, " elements one by one, then ", vec ? lanes : 0, " at once\n");
  const Val base = use_as(e, s.load->a, T_PTR),
            other = test->fl & F_IMM ? imm(test, ty) : use_as(e, test->a == s.load->dst ? test->b : test->a, ty);
  Val all = other; // the same for all lanes
  if (vec && other.k != V_INT) {
    const uint32_t r = ssa(e);
    P("insertelement <", lanes, " x ", TY(ty), "> poison, ", TV(other), ", i64 0\n");
    const uint32_t v = ssa(e);
    P("shufflevector <", lanes, " x ", TY(ty), "> %", r, ", <", lanes, " x ", TY(ty), "> poison, <", lanes,
      " x i32> zeroinitializer\n");
    all = v_ssa(v, ty);
  }
  if (one) {
    const Val at = use64(e, i), first = scan_room(e, &s, k, at, one, "one", vec ? "head" : "out");
    const uint32_t p = ssa(e);
    P("getelementptr inbounds [", (uint32_t)size, " x i8], ptr ", base, ", i64 ", first, "\n");
    // For each element, the nearest first: does it stop the loop?
    Val stop[33], count = v_int(one, T_I64), none = v_int(0, T_BOOL);
    for (uint32_t t = 0; t < one; t++) {
      room(&e->t, 2048);
      const Val x = load(e, address(e, v_ssa(p, T_PTR), (int64_t)(s.up ? t : one - 1 - t) * size), ty, s.load->x, false);
      const uint32_t c = ssa(e);
      P(cmp, cc, " ", TY(ty), " ", flip ? other : x, ", ", flip ? x : other, "\n");
      stop[t] = v_ssa(c, T_BOOL);
      if (!(test->fl & F_NOT)) stop[t] = bin(e, "xor", stop[t], v_int(1, T_BOOL));
    }
    if (e->mod->scan_form == 0) {
      // The number of elements in front of the first that stops: from the last to the first, the nearer one wins.
      for (uint32_t t = one; t-- > 0;) {
        const uint32_t r = ssa(e);
        P("select i1 ", stop[t], ", i64 ", t, ", i64 ", count, "\n");
        count = v_ssa(r, T_I64);
      }
      if (vec) none = icmp(e, "eq", count, v_int(one, T_I64));
    } else if (e->mod->scan_form == 1) {
      // 1 for each element as long as none has stopped: their sum
      Val on = v_int(1, T_BOOL);
      for (uint32_t t = 0; t < one; t++) {
        const Val go = bin(e, "xor", stop[t], v_int(1, T_BOOL));
        on = t ? bin(e, "and", on, go) : go;
        const Val n = conv(e, "zext", on, T_I64);
        count = t ? bin(e, "add", count, n) : n;
      }
      none = on;
    } else {
      // One bit for each, and one more behind the last, put together as a tree
      Val bit[33];
      for (uint32_t t = 0; t < one; t++) {
        bit[t] = conv(e, "zext", stop[t], T_U64);
        if (t) bit[t] = bin(e, "shl", bit[t], v_int(t, T_U64));
      }
      for (uint32_t n = one; n > 1; n = (n + 1) / 2) {
        for (uint32_t t = 0; t < n / 2; t++) bit[t] = bin(e, "or", bit[2 * t], bit[2 * t + 1]);
        if (n & 1) bit[n / 2] = bit[n - 1];
      }
      const Val marked = bin(e, "or", bit[0], v_int((int64_t)1 << one, T_U64));
      const uint32_t n = ssa(e);
      e->used.bitop[1][width_ix(T_U64)] = true;
      P("call i64 @llvm.cttz.i64(", TV(marked), ", i1 true)\n");
      count = v_ssa(n, T_I64);
      if (vec) none = icmp(e, "eq", bit[0], v_int(0, T_U64));
    }
    def(e, i, bin(e, s.up ? "add" : "sub", at, count));
    if (vec)
      P("  br i1 ", none, ", label %S", k, ".head, label %S", k, ".out, !prof " MD_NEVER "\n");
    else
      P("  br label %S", k, ".out\n");
  } else {
    P("  br label %S", k, ".head\n");
  }
  if (vec) {
    room(&e->t, 8192);
    P("S", k, ".head:\n");
    e->epoch++;
    const Val at = use64(e, i), first = scan_room(e, &s, k, at, lanes, "look", "out");
    const uint32_t p = ssa(e);
    P("getelementptr inbounds [", (uint32_t)size, " x i8], ptr ", base, ", i64 ", first, "\n");
    const uint32_t v = ssa(e);
    P("load <", lanes, " x ", TY(ty), ">, ptr %", p, ", align 1, !tbaa " MD_HEAP), put_alias(e, s.load->x), P("\n");
    const uint32_t c = ssa(e);
    P(cmp, cc, " <", lanes, " x ", TY(ty), "> ");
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
    def(e, i, bin(e, s.up ? "add" : "sub", at, v_int(lanes, T_I64)));
    P("  br label %S", k, ".head\nS", k, ".found:\n");
    e->epoch++;
    const uint32_t n = ssa(e); // how many elements stand in front of the first that stops, on the way of the loop
    P("call i", lanes, " @llvm.", BITOP[s.up], ".i", lanes, "(i", lanes, " %", m, ", i1 true)\n");
    if (lanes == 64)
      e->used.bitop[s.up][width_ix(T_U64)] = true;
    else
      e->used.scan[s.up] |= (uint8_t)lanes; // a power of two
    Val by = v_ssa(n, T_I64);
    if (lanes < 64) {
      const uint32_t w = ssa(e);
      P("zext i", lanes, " %", n, " to i64\n");
      by = v_ssa(w, T_I64);
    }
    def(e, i, bin(e, s.up ? "add" : "sub", at, by));
    P("  br label %S", k, ".out\n");
  }
  room(&e->t, 1024);
  P("S", k, ".out:\n");
  e->epoch++;
  emit_ins(e, s.bound), emit_ins(e, s.load); // from here the old loop goes on as ever
}
