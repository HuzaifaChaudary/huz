// llvm_lines.h - a loop that fills a list starts its writes at the beginning of a line of memory. Included by llvm.c.
//
//     for j in 1..n - 1: b[i * n + j] = 0.25 * (a[(i - 1) * n + j] + ...)
//
// Such a loop runs on vectors from its first round on: of 32 or 64 bytes on Intel's and AMD's processors, of 16 bytes
// on ARM's, where one instruction often writes two of them. Memory comes in lines of 64 bytes, and where the first
// write falls inside a line is chance: a list starts at a line, the loop above at its second number. Then every
// vector, or every second or fourth one, is written across the end of a line, which takes a processor longer than a
// write inside one. Measured with jacobi (1200 x 1200 numbers, 200 times) on an AMD EPYC 9V45: 58 ms as it falls,
// 49 ms when the writes start at a line. Other processors of AMD gain about 10%, those of Intel nothing.
//
// So single rounds come first, in a loop of their own, until the write is at a multiple of LINE bytes, or the address
// behind it is if the loop walks down. A round finds that out just before its write, and then it leaves: the loop
// itself does that round again from its start. These are at most LINE / size - 1 rounds, and they cost more than the
// same rounds on vectors. So a short loop stays as it is: one of less than LINE_LEAST / size^2 rounds.
//
// Intel and AMD: LINE is 64, and a loop needs 96 rounds for numbers of 8 bytes. That limit was measured with
// a[j] = a[j] - f * row[j] over rows of 11 to 1024 numbers of 8 bytes, on AMD Zen 3 (two machines) and Zen 4 and on
// Intel Xeon 8573C and 6975P. From 95 rounds on, lined up writes are faster on all five: by 10 to 40% on AMD, and by
// 8 to 19% on Intel while the rows fit into the second cache. With 64 rounds they are slower on two of the five, with
// 32 on all. An LU decomposition of 900 equations takes 37 ms instead of 46 on Zen 4.
//
// ARM: where the writes should start was measured with three benchmark programs, in ms:
//
//                              as it falls   at 16   at 32   at 64
//     Apple M5       lu            38.7       35.3            35.2
//                    jacobi        48.9       47.0            55.4
//                    knapsack      31.5       26.1            25.9
//     Neoverse N2    lu            79.4       75.1    75.7    77.8
//                    jacobi       127.9      126.2   125.3   125.7
//                    knapsack      78.1       70.8    70.8    70.8
//     Neoverse V3    lu            55.4       50.3    49.9    50.5
//                    jacobi       136.1      138.3   119.8   120.0
//                    knapsack      82.3       74.4    74.4    74.3
//
// An Apple M1 takes 180 to 215 ms for jacobi as it falls and at 16, and 260 to 280 at 32 and at 64. So LINE is 16 on
// Apple's processors and 32 on the others. With the loop of the limit above, an Apple M5 is 6 to 24% faster from 48
// numbers on, and as fast or slower with 17 to 33: there a loop needs 48 rounds for numbers of 8 bytes.
//
// What a loop needs: nothing but its counter ends it, the counter goes up or down by one, there is no jump and no call
// in it, its first write moves by one element with every round, and what stands in front of that write can be done
// twice (see line_again).
//
// Where the write should start on Intel's and AMD's processors was measured for six kinds of loops (up and down,
// filling a list from another one, changing it with another one, changing it with itself) on AMD Zen 3, 4 and 5 and on
// three kinds of Intel Xeon: at a line for all of them, with one exception on Zen 4 (see line_up). On an Intel Xeon
// 8573C the loop that fills a list walking down takes 50 ms from a line and 128 ms from any other place.
#if defined __x86_64__
enum { LINE = 64, LINE_LEAST = 6144 };
#elif defined __aarch64__ && defined __APPLE__
enum { LINE = 16, LINE_LEAST = 3072 };
#else
enum { LINE = 32, LINE_LEAST = 6144 };
#endif
#if defined __x86_64__ || defined __aarch64__
enum { LINE_LOOPS = 64, LINE_STEPS = 512 };
#define LINE_UNKNOWN INT64_MIN

typedef struct {
  const IrFunc *f;
  uint32_t loop, end, latch; // LOOP, ENDLOOP, the first instruction that steps the counter
  uint32_t iv, store;        // the counter; the first write
  bool down, back;           // the counter goes down; so do the addresses
  uint32_t at;               // where in a line the write shall start: 0, or LINE / 2 (see line_up)
  uint32_t least;            // the rounds that the loop needs, times size^2: LINE_LEAST, or less in tests
  bool known;                // the loop is reached only with a round to make (see line_known)
  uint32_t steps;            // how much of the search is left
} Lines;

// By how much does v, as instruction `at` reads it, change when the counter goes up by one?
static int64_t line_moves(Lines *L, uint32_t v, uint32_t at) {
  const IrFunc *f = L->f;
  if (v == L->iv) return 1;
  if (!L->steps || touched(f, at, L->end, v, true)) return LINE_UNKNOWN; // a later round sees what this one writes
  L->steps--;
  for (uint32_t i = at; i-- > L->loop + 2;) {
    const Ins *n = &f->code[i];
    uint32_t w[4], nw = writes(f, n, w, 4), r[4];
    bool here = nw > 4;
    while (!here && nw-- > 0) here = w[nw] == v;
    if (!here) continue;
    if (!(OPND[n->op] & DD) || n->dst != v) return LINE_UNKNOWN;
    uint32_t nr = reads(f, n, r, 4);
    if (nr > 4) return LINE_UNKNOWN;
    int64_t by[4];
    bool same = true;
    for (uint32_t k = 0; k < nr; k++) {
      if ((by[k] = line_moves(L, r[k], i)) == LINE_UNKNOWN) return LINE_UNKNOWN;
      same &= by[k] == 0;
    }
    if (same) return 0;
    switch (n->op) {
    case IR_MOV: return by[0];
    case IR_CAST: return n->fl & F_SAFE && !ty_is_float(n->ty) && !ty_is_float(n->x) ? by[0] : LINE_UNKNOWN;
    case IR_ADD:
    case IR_ADDW:
    case IR_ADDF: return by[0] + (n->fl & F_IMM ? 0 : by[1]);
    case IR_SUB:
    case IR_SUBW:
    case IR_SUBF: return by[0] - (n->fl & F_IMM ? 0 : by[1]);
    default: return LINE_UNKNOWN;
    }
  }
  return 0; // from outside the loop
}

// A round that leaves in front of its write is made again by the loop itself, from its start. So what stands in
// front of the write must come out the same the second time: it stores nothing, and it changes no number that a
// round reads before it has written it, such as a sum, or a number that each round makes from the one before.
static bool line_again(const Lines *L) {
  const IrFunc *f = L->f;
  if (L->store - L->loop > LINE_STEPS) return false;
  for (uint32_t i = L->loop + 2; i < L->store; i++) {
    const Ins *n = &f->code[i];
    uint32_t w[4], nw = writes(f, n, w, 4);
    if (n->op == IR_ST || nw > 4) return false;
    const bool flags = n->op == IR_ADDF || n->op == IR_SUBF || n->op == IR_MULF;
    while (nw-- > 0) {
      if (flags && w[nw] == n->c && n->c != n->dst) continue; // a flag that is set twice is set
      bool fresh = false;                                      // the round has written it before it reads it
      for (uint32_t j = L->loop + 2; j <= i && !fresh; j++) {
        uint32_t r[4], nr = reads(f, &f->code[j], r, 4);
        if (nr > 4) return false;
        while (nr-- > 0)
          if (r[nr] == w[nw]) return false;
        fresh = j < i && touched(f, j, j + 1, w[nw], true);
      }
    }
  }
  return true;
}

static bool line_target(const IrFunc *f, uint32_t label) { // does a jump go there?
  for (uint32_t i = 0; i < f->ncode; i++) {
    const Ins *n = &f->code[i];
    if (n->op == IR_JMP && n->a == label) return true;
    if ((n->op == IR_JCC || n->op == IR_JNZ || n->op == IR_JZ) && n->c == label) return true;
    for (uint32_t k = 0; n->op == IR_SWITCH && k < n->c; k++)
      if (f->extra[n->b + k] == label) return true;
  }
  return false;
}

// Is the loop reached only with a round to make? Its own test comes behind the first round, so that is known only
// if a test in front of it leaves unless the counter's first number is below the end (above it, counting down), and
// nothing gets to the loop past that test.
static bool line_known(const Lines *L) {
  const IrFunc *f = L->f;
  const Ins *c = f->code, *test = &c[L->end - 1];
  if (test->x == CC_NE || L->loop < 2 || c[L->loop - 1].op != IR_MOV || c[L->loop - 1].dst != L->iv) return false;
  const uint32_t first = c[L->loop - 1].a;
  for (uint32_t i = L->loop - 1, steps = LINE_STEPS; i-- > 0 && steps-- > 0;) {
    const Ins *n = &c[i];
    uint32_t w[4], nw = writes(f, n, w, 4);
    if (nw > 4) return false;
    while (nw-- > 0)
      if (w[nw] == first || (!(test->fl & F_IMM) && w[nw] == test->b)) return false;
    switch (n->op) {
    case IR_LABEL:
      if (line_target(f, n->a)) return false;
      break;
    case IR_JCC:
      if (n->a == first && n->b == test->b && n->ty == test->ty && n->x == (L->down ? CC_LE : CC_GE) &&
          (n->fl & (F_IMM | F_NOT)) == (test->fl & F_IMM))
        return true;
      break;
    case IR_LOOP:
    case IR_ENDLOOP:
    case IR_JMP:
    case IR_RET:
    case IR_SWITCH:
    case IR_TRAP: return false;
    default: break;
    }
  }
  return false;
}

static bool plan_lines(Lines *L) {
  const IrFunc *f = L->f;
  const Ins *c = f->code, *test = &c[L->end - 1], *step = test - 1;
  if (L->end - L->loop < 6 || c[L->loop].a || c[L->loop + 1].op != IR_LABEL) return false;
  if (test->op != IR_JCC || test->c != c[L->loop + 1].a || test->fl & F_NOT || BITS[test->ty] != 64) return false;
  const bool up = step->op == IR_ADD || step->op == IR_ADDW;
  if (!up && step->op != IR_SUB && step->op != IR_SUBW) return false;
  if (step->a != step->dst || !(step->fl & F_IMM) || step->b != 1) return false;
  L->iv = step->dst, L->down = !up, L->latch = L->end - 2, L->store = NONE, L->steps = LINE_STEPS;
  if (test->x == CC_NE) { // the test sees the counter as it was before the step
    const Ins *was = step - 1;
    if (was->op != IR_MOV || was->dst != test->a || was->a != L->iv || was->dst == L->iv) return false;
    L->latch--;
  } else if (test->x != (up ? CC_LT : CC_GT) || test->a != L->iv) {
    return false;
  }
  for (uint32_t i = L->loop + 2; i < L->latch; i++) {
    const Ins *n = &c[i];
    switch (n->op) {
    case IR_LABEL: // only the one where the round ends
      if (i + 1 != L->latch) return false;
      break;
    case IR_LOOP:
    case IR_ENDLOOP:
    case IR_CALL:
    case IR_RT:
    case IR_RET:
    case IR_SWITCH:
    case IR_GROW:
    case IR_NEW:
    case IR_DEL:
    case IR_JMP:
    case IR_JCC:
    case IR_JNZ:
    case IR_JZ:
    case IR_TRAP: return false;
    case IR_STX: {
      if (L->store != NONE) break;
      if (n->fl & F_IMM) return false;
      const int64_t by = line_moves(L, n->b, i);
      if (by != 1 && by != -1) return false;
      L->store = i, L->back = (by < 0) != L->down;
      break;
    }
    default: break;
    }
  }
  if (L->store == NONE || touched(f, L->loop, L->latch, L->iv, true) || !line_again(L)) return false;
  return test->fl & F_IMM || !touched(f, L->loop, L->end, test->b, true);
}

// Does the loop read the list that it writes, at another place?
static bool line_reads_itself(const Lines *L) {
  const Ins *code = L->f->code, *st = &code[L->store];
  for (uint32_t i = L->loop + 1; i < L->end; i++)
    if (code[i].op == IR_LDX && code[i].a == st->a && code[i].b != st->b) return true;
  return false;
}

static void put_lines(Copy *c, const Lines *L) {
  const IrFunc *f = L->f;
  const Ins *code = f->code, *test = &code[L->end - 1], *st = &code[L->store];
  JamOut o = {.c = c, .line = test->line};
  const uint32_t top = c->f.nlabels++, old = c->f.nlabels++, size = (uint32_t)ty_size(st->ty);
  const uint32_t end = test->fl & F_IMM ? jam_const(&o, T_I64, (int32_t)test->b) : test->b;
  const uint32_t left = jam_vreg(c, T_I64), last = jam_vreg(c, test->ty);
  jam_ins(&o, IR_SUBW, T_I64, left, L->down ? L->iv : end, L->down ? end : L->iv, 0, 0, 0);
  const uint32_t least = L->least / (size * size), single = LINE / size + 1; // the loop itself needs one round
  jam_ins(&o, IR_JCC, T_I64, 0, left, least > single ? least : single, old, CC_LT, F_IMM);
  jam_ins(&o, L->down ? IR_SUBW : IR_ADDW, test->ty, last, L->iv, LINE / size, 0, 0, F_IMM);
  jam_ins(&o, IR_LOOP, 0, 0, 2, 0, 0, 0, 0);
  jam_ins(&o, IR_LABEL, 0, 0, top, 0, 0, 0, 0);
  for (uint32_t i = L->loop + 2; i < L->end - 1; i++) {
    if (i == L->store) {
      const uint32_t at = jam_vreg(c, T_PTR), low = jam_vreg(c, T_I64);
      uint32_t bits = jam_vreg(c, T_I64);
      jam_ins(&o, IR_LEA, T_PTR, at, st->a, st->b, size, 0, 0);
      jam_ins(&o, IR_BITS, T_I64, bits, at, 0, 0, T_PTR, 0);
      if (L->back) { // the vectors end behind this element
        const uint32_t behind = jam_vreg(c, T_I64);
        jam_ins(&o, IR_ADDW, T_I64, behind, bits, size, 0, 0, F_IMM);
        bits = behind;
      }
      jam_ins(&o, IR_AND, T_I64, low, bits, LINE - 1, 0, 0, F_IMM);
      jam_ins(&o, IR_JCC, T_I64, 0, low, L->at, old, CC_EQ, F_IMM);
    }
    if (code[i].op != IR_LABEL && code[i].op != IR_NOP) copy_ins(c, code[i]);
  }
  jam_ins(&o, IR_JCC, test->ty, 0, L->iv, last, top, L->down ? CC_GT : CC_LT, 0);
  jam_ins(&o, IR_ENDLOOP, 0, 0, 0, 0, 0, 0, 0);
  jam_ins(&o, IR_LABEL, 0, 0, old, 0, 0, 0, 0);
  // The loop has two ways in now, and LLVM no longer sees that it starts with a round to make: it then counts the
  // rounds as max(first, end - 1) - first + 1, and for a loop with such a count it makes no copies side by side
  // (one vector a round instead of four). So it is told. Here that is true on both ways: with fewer than `least`
  // rounds the counter is as the test in front of the loop saw it, and else the single rounds were fewer than
  // those that were left. An LU decomposition of 900 equations on an Apple M5: 38.7 ms as it falls, 38.8 with
  // lined up writes and one vector a round, 35.0 with four; on an AMD Zen 3 63, 61 and 55.
  if (L->known) jam_ins(&o, IR_NOP, test->ty, 0, 4, L->iv, end, 0, L->down ? F_NOT : 0);
}

// The function with such loops in front of those that fill lists, or NULL. Loops that run in step stay.
static IrFunc *line_up(const Em *e, const IrFunc *f) {
  uint32_t n = 0, loop = NONE;
  Lines plan[LINE_LOOPS];
  for (uint32_t i = 0; i < f->ncode && n < LINE_LOOPS; i++) {
    if (f->code[i].op == IR_LOOP) loop = i;
    if (f->code[i].op != IR_ENDLOOP || loop == NONE) continue;
    bool good = true;
    for (uint32_t q = 0; q < e->nnest; q++) good &= e->nest[q]->loop > i || e->nest[q]->end < loop;
    plan[n] = (Lines){.f = f, .loop = loop, .end = i};
    if (!good || !plan_lines(&plan[n])) {
      loop = NONE;
      continue;
    }
    // The one exception that was measured. An AMD Zen 4 writes 64 bytes as two halves. Five kinds of loops that
    // huz turns into 64-byte vectors itself take the same time there whether their writes start at a line or in the
    // middle of one, to 3%, and both are 8% faster than other places. But a loop that walks down a list and reads
    // further down the same list (knapsack: best[w] = max(best[w], best[w - weight] + value)) takes 26 ms with
    // writes from the middle, 31 ms as it falls and 35 ms with writes from a line, on three machines. Why is not
    // known; the same loop walking up has no such wish. So that loop starts in the middle.
    plan[n].at = e->mod->zen4 && plan[n].back && line_reads_itself(&plan[n]) ? LINE / 2 : 0;
    plan[n].least = e->mod->line_least, plan[n].known = line_known(&plan[n]);
    n++;
    loop = NONE; // only innermost loops
  }
  if (!n) return NULL;
  Copy *c = start_copy(f);
  for (uint32_t i = 0, k = 0; i < f->ncode; i++) {
    if (k < n && i == plan[k].loop) put_lines(c, &plan[k++]);
    copy_ins(c, f->code[i]);
  }
#ifdef HUZ_IR_CHECK
  ir_check(&c->f);
#endif
  return &c->f;
}
#else
static IrFunc *line_up(const Em *e, const IrFunc *f) { return (void)e, (void)f, NULL; } // not measured on other processors
#endif
