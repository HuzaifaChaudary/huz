// llvm_picks.h - the choice between two neighbours of a list, made without a jump. Included by llvm.c.
//
//     if down + 1 < count and heap[down + 1] < heap[down]: down += 1
//
// A loop that walks down a heap goes on with the smaller of two children in every round. Which one that is, is a
// coin: the processor has to guess, it is wrong about every second time, and each wrong guess costs it as much as 15
// to 20 additions. Both children are new in every round, so nothing that the loop has seen tells which of them wins.
// That sets this choice apart from a comparison with a value that the loop carries along (the best so far, a key
// that is looked for): such a comparison mostly ends the same way, and a jump is the right thing for it.
//
// So the step is made without a jump: the comparison gives 0 or 1, and that is added to the counter. LLVM leaves
// such a sum alone. (A choice it may turn back into a jump, and on Intel and AMD it does when the next round waits
// for it.)
//
// In a long list the jump is the better way. There most of the time goes into waiting for memory, and a processor
// that guesses goes on with the next rounds and asks for their memory early; without the jump each round waits for
// the one before. So the program asks in every round how long the list is: the `n` of a test `down + 1 < n` in
// front of the choice, or else the length that the index was checked against. Under a limit it makes the step
// without a jump, and from there on with one. Where the two ways meet depends on the caches of the processor:
// at about 6 MB on an AMD Zen 3, 8 to 16 MB on Intel's, 2 MB on a Neoverse N2, 8 to 10 MB on a Neoverse V3 and on an
// Apple M1, 16 MB on an M5.
//
// What a list had before the rule differs too. For floating-point numbers LLVM keeps the jump everywhere. For
// whole numbers it keeps it on Intel and AMD, and makes a choice without a jump on ARM processors, as huz sets
// them up (tuned for no certain model, which is the faster setting for the rest of a program). So on ARM a long
// heap of whole numbers waited for every read: on a Neoverse N2 a heapsort of 2 million numbers took 2.2 times
// as long as the same in C, whose compiler is tuned for that processor and jumps.
//
// The limits are the ones that change nothing where they are wrong. Where a list had a jump, a low limit gives
// long lists what they had: PICK_X86 on Intel and AMD, PICK_N2 for floating-point numbers on ARM Linux. Where it
// had none, a high limit does: PICK_ARM for whole numbers on ARM, and PICK_N2 on the one processor whose caches
// are known to be that small. A heapsort of random numbers of 8 bytes, time with the rule as a part of the time
// without it:
//
//     size of the list      100 KB  400 KB  800 KB  1.6 MB  3.2 MB  6.4 MB   16 MB   48 MB
//     whole numbers
//       AMD Zen 3            0.65    0.65    0.67    0.76    0.86    0.95    0.97    0.99
//       Intel Xeon           0.59    0.54    0.54    0.57    0.64    0.83    0.94    0.98
//       Neoverse N2          1.00    1.00    1.00    1.00    0.90    0.66    0.58    0.40
//       Neoverse V3          1.00    1.00    1.00    1.00    1.00    0.99    0.84    0.46
//       Apple M1             1.00    1.00    1.00    1.00    0.99    0.97    0.85    0.68
//     floating-point numbers
//       AMD Zen 3            0.69    0.68    0.70    0.76    0.84    0.92    0.97    1.00
//       Intel Xeon           0.56    0.60    0.63    0.67    0.74    0.87    0.96    1.00
//       Neoverse N2          0.68    0.74    0.80    0.91    0.98    0.99    1.02    1.02
//       Neoverse V3          0.62    0.64    0.67    0.68    0.83    0.92    1.00    1.00
//       Apple M1             0.60    0.60    0.65    0.70    0.70    0.82    0.89    0.98
//
// A search for the cheapest ways with a heap is 1.35 to 1.55 times as fast on Intel and AMD. What it costs: a heap
// of numbers that are all equal is 3 to 11% slower there, because that jump was guessed right every time. And the
// question for the length is one more instruction a round: 2% for the same search on a Neoverse N2.
//
// Tried and dropped: the new step for the first 512 KB of a long list and the jump behind that (1.00 to 1.13 at 16
// and 48 MB on AMD Zen 3 and Zen 4); telling LLVM that the old jump is mostly taken (2% slower at 48 MB on Intel
// and AMD, and on ARM it made a choice without a jump of it all the same).
//
// What has to hold:
//   * the jump compares two elements of one list that were loaded in the straight piece of code in front of it, and
//     their places are neighbours: one place was computed there as the other plus or minus 1
//   * the jump skips one step and nothing else, and that step moves a counter from the place of the one neighbour to
//     the place of the other: `down += 1`, or `smaller = right` where `smaller` was `left`
//   * the step cannot stop the program, all of it is in a loop, and a length is at hand
// The jump in front of it that asks whether there is a second neighbour at all (down + 1 < count) stays a jump: it
// goes the same way until the bottom of the heap, and the element must not be loaded where it fails.
enum { PICK_BACK = 32, PICKS = 32, PICK_X86 = 4 << 20, PICK_ARM = 8 << 20, PICK_N2 = 2 << 20 };

// The fence that keeps the old jump a jump (see pick_steps): for whole numbers on ARM. Where a long list had a jump
// before, it keeps the code that it had.
#ifdef __x86_64__
#define PICK_FENCE false
#else
#define PICK_FENCE true
#endif

typedef struct {
  uint32_t test, step; // the jump, and the step that it skips
  uint32_t end;        // the first instruction behind the labels that follow the step
  uint32_t length;     // the register with the length
  uint32_t small;      // so many elements are a long list
  bool fence;          // the old jump needs the fence to stay one
  int by;              // the step moves the counter by +1 or -1
} Pick;

static uint8_t *pick_targets(const IrFunc *f) { // by label: does a jump go there?
  uint8_t *to = xzalloc(f->nlabels + 1);
  for (uint32_t i = 0; i < f->ncode; i++) {
    const Ins *n = &f->code[i];
    if (n->op == IR_JMP) to[n->a] = 1;
    if (n->op == IR_JCC || n->op == IR_JNZ || n->op == IR_JZ) to[n->c] = 1;
    for (uint32_t k = 0; n->op == IR_SWITCH && k < n->c; k++) to[f->extra[n->b + k]] = 1;
  }
  return to;
}

// Where the straight piece of code in front of instruction i starts: nothing jumps into it, and every instruction in
// it says itself which registers it writes.
static uint32_t pick_start(const IrFunc *f, const uint8_t *to, uint32_t i) {
  uint32_t s = i;
  while (s && i - s < PICK_BACK) {
    const Ins *n = &f->code[s - 1];
    if (n->op == IR_LABEL ? to[n->a] : !OPND[n->op] && n->op != IR_NOP) break; // calls, returns, the ends of loops
    if (n->op == IR_SWITCH) break;
    s--;
  }
  return s;
}

static uint32_t pick_def(const IrFunc *f, uint32_t start, uint32_t i, uint32_t v) { // the last that writes v, or NONE
  while (i-- > start) {
    const Ins *n = &f->code[i];
    const uint8_t o = OPND[n->op];
    if ((o & DD && n->dst == v) || (o & DA && n->a == v) || (o & DB && n->b == v) || (o & DC && n->c == v)) return i;
  }
  return NONE;
}

static int pick_by(const Ins *n) { // how far a step moves its counter: +1, -1, or 0 if it is no such step
  const bool up = n->op == IR_ADD || n->op == IR_ADDW, down = n->op == IR_SUB || n->op == IR_SUBW;
  if ((!up && !down) || !(n->fl & F_IMM) || ((int32_t)n->b != 1 && (int32_t)n->b != -1)) return 0;
  return up ? (int32_t)n->b : -(int32_t)n->b;
}

// How long is the list, or the part of it that the loop walks in? Looks in the straight piece of code for a test
// `place < n` that jumps to the same label as the choice, and else for the index test of one of the two places, or
// for what is left of it. Gives the register, or NONE. A wrong answer would cost time and nothing else.
static uint32_t pick_length(const IrFunc *f, uint32_t start, uint32_t i, uint32_t p, uint32_t q) {
  const Ins *c = f->code, *t = &c[i];
  for (uint32_t k = i; k-- > start;) {
    const Ins *n = &c[k];
    if (n->op != IR_JCC || n->c != t->c || n->fl & F_IMM || ty_is_float(n->ty)) continue;
    const bool not = n->fl & F_NOT;
    uint32_t place, than;
    if ((n->x == CC_LT && not) || (n->x == CC_GE && !not)) place = n->a, than = n->b; // goes on where a < b
    else if ((n->x == CC_GT && not) || (n->x == CC_LE && !not)) place = n->b, than = n->a; // goes on where a > b
    else continue;
    // is it one of the two places, or a number next to them?
    const uint32_t d = pick_def(f, start, k, place);
    const bool sum = d != NONE && (c[d].op == IR_ADD || c[d].op == IR_ADDW || c[d].op == IR_SUB || c[d].op == IR_SUBW);
    const bool next = sum && c[d].fl & F_IMM && (c[d].a == p || c[d].a == q);
    if (place == p || place == q || next) return than;
  }
  for (uint32_t k = i; k-- > start;) {
    const Ins *n = &c[k];
    if ((n->op == IR_BOUND || (n->op == IR_NOP && n->x)) && !(n->fl & F_IMM) && (n->a == p || n->a == q)) return n->b;
  }
  return NONE;
}

// Is the jump at instruction i such a choice?
static bool plan_pick(const IrFunc *f, const uint8_t *to, uint32_t i, uint32_t bytes, Pick *p) {
  const Ins *c = f->code, *t = &c[i];
  if (t->op != IR_JCC || t->fl & (F_IMM | F_LIKELY | F_UNLIKELY)) return false;
  uint32_t j = i + 1;
  while (j < f->ncode && c[j].op == IR_LABEL) j++; // another way to the step finds it in the old code
  if (j + 1 >= f->ncode) return false;
  // behind the step comes the label that the jump goes to, with nothing in between but a jump to a label next to it
  const Ins *s = &c[j];
  uint32_t k = j + 1, go = NONE;
  if (c[k].op == IR_JMP) go = c[k++].a;
  bool there = false, gone = go == NONE;
  for (; k < f->ncode && c[k].op == IR_LABEL; k++) there |= c[k].a == t->c, gone |= c[k].a == go;
  if (!there || !gone || k == f->ncode) return false;

  const uint32_t start = pick_start(f, to, i), la = pick_def(f, start, i, t->a), lb = pick_def(f, start, i, t->b);
  if (la == NONE || lb == NONE) return false;
  const Ins *x = &c[la], *y = &c[lb];
  if (x->op != IR_LDX || y->op != IR_LDX || (x->fl | y->fl) & F_IMM || x->a != y->a) return false;
  const uint32_t list = pick_def(f, start, i, x->a);
  if (list != NONE && list > (la < lb ? la : lb)) return false;
  for (int turn = 0; turn < 2; turn++) {
    // `from` is the place that was computed from the other, `base`
    const uint32_t from = turn ? y->b : x->b, base = turn ? x->b : y->b, lfrom = turn ? lb : la, lbase = turn ? la : lb;
    const uint32_t d = pick_def(f, start, i, from), db = pick_def(f, start, i, base);
    if (d == NONE || d > lfrom || c[d].a != base || from == base || !pick_by(&c[d])) continue;
    if (db != NONE && (db > d || db > lbase)) continue; // the other place has changed since
    if (f->vty[s->dst] != f->vty[from] || f->vty[s->dst] != f->vty[base]) continue;
    const uint32_t length = pick_length(f, start, i, from, base), small = bytes / (uint32_t)ty_size(x->ty);
    if (length == NONE) return false;
    if (ty_is_float(f->vty[length]) || f->vty[length] == T_PTR || f->vty[length] == T_BOOL) return false;
    if (s->op == IR_MOV && (s->a == from || s->a == base)) {
      const uint32_t now = s->a == from ? base : from; // what the counter has to hold
      if (s->dst != now) {
        const uint32_t dd = pick_def(f, start, i, s->dst), dn = pick_def(f, start, i, now);
        if (dd == NONE || c[dd].op != IR_MOV || c[dd].a != now || (dn != NONE && dn > dd)) continue;
      }
      *p = (Pick){.test = i, .step = j, .end = k, .length = length, .small = small,
                  .by = now == base ? pick_by(&c[d]) : -pick_by(&c[d])};
      return true;
    }
    if (s->dst != base || s->a != base || pick_by(s) != pick_by(&c[d])) continue;
    if ((s->op == IR_ADD || s->op == IR_SUB) && !(s->fl & F_SAFE)) continue; // it can stop the program
    *p = (Pick){.test = i, .step = j, .end = k, .length = length, .small = small, .by = pick_by(s)};
    return true;
  }
  return false;
}

// The function with such choices made without a jump, or NULL. Loops that run in step stay.
static IrFunc *pick_steps(const Em *e, const IrFunc *f) {
  uint32_t n = 0, depth = 0;
  uint8_t *to = NULL;
  Pick plan[PICKS];
  for (uint32_t i = 0; i < f->ncode && n < PICKS; i++) {
    const Ins *t = &f->code[i];
    depth += t->op == IR_LOOP, depth -= t->op == IR_ENDLOOP && depth;
    if (!depth || t->op != IR_JCC) continue;
    bool good = true;
    for (uint32_t q = 0; q < e->nnest; q++) good &= e->nest[q]->loop > i || e->nest[q]->end < i;
    if (!good) continue;
    if (!to) to = pick_targets(f);
    const bool real = ty_is_float(f->code[i].ty);
    if (!plan_pick(f, to, i, real ? e->mod->pick_small_f : e->mod->pick_small, &plan[n])) continue;
    plan[n++].fence = real ? e->mod->pick_fence_f : e->mod->pick_fence;
  }
  free(to);
  if (!n) return NULL;
  Copy *c = start_copy(f);
  for (uint32_t i = 0, k = 0; i < f->ncode; i++) {
    const Ins *t = &f->code[i];
    if (k < n && i == plan[k].end) copy_ins(c, (Ins){.op = IR_LABEL, .a = c->f.nlabels - 1}), k++; // behind both ways
    // The fence is an instruction that does nothing, but LLVM does not know that. So it cannot run the step in every
    // round and choose afterwards, neither in its own code nor later in the machine's (on ARM it does that to every
    // jump around one cheap instruction, whatever is said about how often the jump is taken).
    if (k < n && i == plan[k].step && plan[k].fence) copy_ins(c, (Ins){.op = IR_NOP, .a = 6, .line = t->line});
    if (k == n || i != plan[k].test) {
      copy_ins(c, *t);
      continue;
    }
    const Pick *p = &plan[k];
    const uint32_t counter = f->code[p->step].dst, line = t->line, old = c->f.nlabels, done = old + 1;
    const uint8_t ty = f->vty[counter];
    c->f.nlabels += 2;
    Ins far = {.op = IR_JCC, .ty = f->vty[p->length], .x = CC_GE, .fl = F_IMM, .a = p->length, .b = p->small};
    far.c = old, far.line = line;
    copy_ins(c, far);
    copy_ins(c, (Ins){.op = IR_NOP, .a = 5, .line = line}); // a line of text for people and tests
    uint32_t yes = jam_vreg(c, T_BOOL);
    copy_ins(c, (Ins){.op = IR_CMP, .ty = t->ty, .x = t->x, .dst = yes, .a = t->a, .b = t->b, .line = line});
    if (!(t->fl & F_NOT)) { // the jump was made when the comparison held, so the step belongs to the other case
      const uint32_t no = jam_vreg(c, T_BOOL);
      copy_ins(c, (Ins){.op = IR_NOT, .ty = T_BOOL, .dst = no, .a = yes, .line = line});
      yes = no;
    }
    const uint32_t one = jam_vreg(c, ty);
    copy_ins(c, (Ins){.op = IR_CAST, .ty = ty, .x = T_BOOL, .fl = F_SAFE, .dst = one, .a = yes, .line = line});
    copy_ins(c, (Ins){.op = p->by > 0 ? IR_ADD : IR_SUB, .ty = ty, .fl = F_SAFE, .dst = counter, .a = counter, .b = one,
                      .line = line});
    // And the old jump for a long list, with a fence in front of its step (see there)
    copy_ins(c, (Ins){.op = IR_JMP, .a = done, .line = line});
    copy_ins(c, (Ins){.op = IR_LABEL, .a = old});
    copy_ins(c, *t);
  }
#ifdef HUZ_IR_CHECK
  ir_check(&c->f);
#endif
  return &c->f;
}
