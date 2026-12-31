// llvm_lines.h - a loop that fills a list starts its writes at the beginning of a 64-byte line. Included by llvm.c.
//
//     for j in 1..n - 1: b[i * n + j] = 0.25 * (a[(i - 1) * n + j] + ...)
//
// LLVM runs such a loop on vectors of 32 or 64 bytes from its first round on. Memory comes in lines of 64 bytes, and
// where the first write falls inside a line is chance: a list starts at a line, the loop above at its second number.
// Then every vector, or every second one, is written across the end of a line, which takes a processor longer than a
// write inside one. Measured with jacobi (1200 x 1200 numbers, 200 times) on an AMD EPYC 9V45: 58 ms as it falls,
// 49 ms when the writes start at a line. Other processors of AMD gain 5 to 10%, those of Intel nothing.
//
// So single rounds come first, in a loop of their own, until the address of the write is a multiple of 64. Just before
// its write a round finds that out, and if so it leaves: the loop itself does that round again, from its start. These
// are at most 64 / size - 1 rounds, and they cost more than the same rounds on vectors. So a loop of less than
// 65536 / size^2 rounds stays as it is (1024 rounds for numbers of 8 bytes): there they would cost more than they bring.
//
// What a loop needs: nothing but its counter ends it, the counter goes up by one, there is no jump and no call in it,
// and it writes with an index that it has made itself.
enum { LINE_LOOPS = 64, LINE = 64 };

typedef struct {
  const IrFunc *f;
  uint32_t loop, end, latch; // LOOP, ENDLOOP, the step of the counter
  uint32_t iv, store;        // the counter; the first write
} Lines;

#ifdef __x86_64__
static bool plan_lines(Lines *L) {
  const IrFunc *f = L->f;
  const Ins *c = f->code, *test = &c[L->end - 1], *step = test - 1;
  if (L->end - L->loop < 6 || c[L->loop].a || c[L->loop + 1].op != IR_LABEL) return false;
  if (test->op != IR_JCC || test->c != c[L->loop + 1].a || test->x != CC_LT || test->fl & F_NOT || BITS[test->ty] != 64)
    return false;
  if (step->op != IR_ADD || step->dst != test->a || step->a != step->dst ||
      (step->fl & (F_IMM | F_SAFE)) != (F_IMM | F_SAFE) || step->b != 1)
    return false;
  L->iv = step->dst, L->latch = L->end - 2, L->store = NONE;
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
    case IR_STX:
      if (L->store != NONE) break;
      if (n->fl & F_IMM || !(n->b == L->iv || touched(f, L->loop + 2, i, n->b, true))) return false;
      L->store = i;
      break;
    default: break;
    }
  }
  if (L->store == NONE || touched(f, L->loop, L->latch, L->iv, true)) return false;
  return test->fl & F_IMM || !touched(f, L->loop, L->end, test->b, true);
}

static void put_lines(Copy *c, const Lines *L) {
  const IrFunc *f = L->f;
  const Ins *code = f->code, *step = &code[L->latch], *test = step + 1, *st = &code[L->store];
  const Jam J = {.f = f, .iv = L->iv};
  JamOut o = {.c = c, .J = &J, .line = test->line};
  const uint32_t top = c->f.nlabels++, old = c->f.nlabels++, size = (uint32_t)ty_size(st->ty);
  jam_ins(&o, IR_JCC, T_I64, 0, put_left(&o, test), 65536 / (size * size), old, CC_LT, F_IMM);
  const uint32_t last = jam_vreg(c, test->ty);
  jam_ins(&o, IR_ADDW, test->ty, last, L->iv, LINE / size, 0, 0, F_IMM);
  jam_ins(&o, IR_LOOP, 0, 0, 2, 0, 0, 0, 0);
  jam_ins(&o, IR_LABEL, 0, 0, top, 0, 0, 0, 0);
  for (uint32_t i = L->loop + 2; i < L->latch; i++) {
    if (i == L->store) {
      const uint32_t at = jam_vreg(c, T_PTR), bits = jam_vreg(c, T_I64), low = jam_vreg(c, T_I64);
      jam_ins(&o, IR_LEA, T_PTR, at, st->a, st->b, size, 0, 0);
      jam_ins(&o, IR_BITS, T_I64, bits, at, 0, 0, T_PTR, 0);
      jam_ins(&o, IR_AND, T_I64, low, bits, LINE - 1, 0, 0, F_IMM);
      jam_ins(&o, IR_JCC, T_I64, 0, low, 0, old, CC_EQ, F_IMM);
    }
    if (code[i].op != IR_LABEL && code[i].op != IR_NOP) copy_ins(c, code[i]);
  }
  copy_ins(c, *step);
  jam_ins(&o, IR_JCC, test->ty, 0, L->iv, last, top, CC_LT, 0);
  jam_ins(&o, IR_ENDLOOP, 0, 0, 0, 0, 0, 0, 0);
  jam_ins(&o, IR_LABEL, 0, 0, old, 0, 0, 0, 0);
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
    if (good && plan_lines(&plan[n])) n++;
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
