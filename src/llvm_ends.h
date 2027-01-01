// llvm_ends.h - a function that calls itself tests first whether that call would return at once. Included by llvm.c.
//
//     fun place(cols, left, right: u32) int
//       if cols == ALL: ret 1
//       n := 0
//       free := ALL & ~(cols | left | right)
//       while free != 0
//         bit := free & (~free + 1)
//         free ^= bit
//         n += place(cols | bit, (left | bit) << 1, (right | bit) >> 1)
//       ret n
//
// A search that tries every way runs into dead ends. Of the 27 million calls that count the ways to put 14 queens on a
// board, 9.7 million find no free place in their row: they return 0 without one round of their loop. Each of them is
// still a call. Registers are saved and brought back, the stack moves, and the processor has to find its way back.
//
// So the first steps of the function are made where it is called, with the values the call would get: everything up to
// its first ways out. If one of them is taken, the result is there and no call is made. If none is, what is called is
// the rest of the function: a second function that starts behind these steps and gets what they found. In the example
// it starts inside the loop, with `free` as a fourth number, and makes neither test again.
//
// The first steps are the way from the function's start on which nothing is stored, called or allocated. At a jump,
// one side has to lead straight to a return; that side is a way out, and the way goes on with the other. A loop whose
// first test fails is such a way out too. What is copied is exactly what the call would do first, in the same order
// and with the same values, so a step that stops the program stops it at the same line with the same message.
//
// For a function that calls itself in a loop, and for one that is too large for `unroll`. A small one without a loop
// is left to that rule: its copies at the place of the call start with the same tests, and share what they compute.
//
// Where unroll also copies functions with loops, which is everywhere but on x86-64, the rest of a cut function gets
// those copies. queens on ARM servers (Neoverse-N2 and V3): 137 ms with copies alone, 147 ms cut without copies,
// 130 ms with both. Not on Apple's processors: an M2 takes the same time with both as with copies alone, an M5 4% more.
//
// Measured with queens in C, clang 20 -O3, by hand: AMD EPYC 9V45 155 -> 135 ms, EPYC 9V74 157 -> 146, EPYC 7763
// 186 -> 178, Intel Xeon 8370C 210 -> 193, Xeon 6975P 163 -> 156, ARM Neoverse-N2 155 -> 143. With the tests in front
// of the call and the function as it was, so that it makes them again, a third of that.
#if defined __APPLE__ && defined __aarch64__
#define END_WITH_COPIES false
#else
#define END_WITH_COPIES true
#endif
#ifdef __x86_64__
#define END_AGAIN true // see end_after
#else
#define END_AGAIN false
#endif

enum { END_STEPS = 24, END_WAYS = 4, END_OUT = 8, END_WALK = 96, END_LIVE = 8, END_RESULTS = 16, END_AFTER = 4 };

typedef struct {
  uint32_t at;  // the instruction
  uint32_t way; // for a jump: the number of the way out it opens; NONE for the rest
  bool jump;    // the way out is the jump, not the instruction behind it
} EndStep;

typedef struct {
  const IrFunc *f;
  uint32_t *label_at;
  uint32_t nstep, nway, used; // used: the steps up to the last way out
  EndStep step[END_STEPS];

  struct {
    uint32_t n, ret, at[END_OUT]; // what it computes, and its RET
  } way[END_WAYS];

  uint32_t go, pre;                  // the instruction behind the last way out: there the rest starts; the LOOP of
                                     // the outermost loop around it, or the same
  uint8_t *reach;                    // by instruction: the rest can get there
  uint8_t *set;                      // by vreg: a first step or a way out writes it
  uint32_t nlive, live[END_LIVE];    // what the rest gets from the first steps
  uint32_t nknown, known[END_STEPS]; // first steps that the rest makes itself: they set a fixed number it needs
  bool bad;                          // a step reads what the way has not set
  bool again;                        // what follows a call is done again on each way out (see end_after)
} Ends;

// An instruction that can be made ahead of the call: it changes nothing but its result.
static bool end_step(const Ins *n) {
  switch (n->op) {
  case IR_ICONST:
  case IR_FCONST:
  case IR_DATA:
  case IR_MOV:
  case IR_BITS:
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_DIV:
  case IR_REM:
  case IR_ADDW:
  case IR_SUBW:
  case IR_MULW:
  case IR_MULHI:
  case IR_CLZ:
  case IR_CTZ:
  case IR_POPCNT:
  case IR_MATCH:
  case IR_NEG:
  case IR_AND:
  case IR_OR:
  case IR_XOR:
  case IR_NOT:
  case IR_SHL:
  case IR_SHR:
  case IR_FADD:
  case IR_FSUB:
  case IR_FMUL:
  case IR_FDIV:
  case IR_FMA:
  case IR_FMS:
  case IR_FNEG:
  case IR_FABS:
  case IR_FSQRT:
  case IR_FFLOOR:
  case IR_FCEIL:
  case IR_FTRUNC:
  case IR_CMP:
  case IR_SEL:
  case IR_CAST:
  case IR_LD:
  case IR_LDX:
  case IR_LEA:
  case IR_BOUND:
  case IR_TRAPIF: return true;
  default: return false;
  }
}

static bool end_call(const IrFunc *f, uint32_t fi, const Ins *n) { // a call of the function itself
  return n->op == IR_CALL && n->a == fi && (n->c & 0xffff) == f->nparams && n->c >> 16 == f->nrets;
}

// Does the code from `at` lead to a return with nothing but such steps? Then it is way out number w.
static bool end_way(Ends *E, uint32_t at, uint32_t w) {
  const IrFunc *f = E->f;
  E->way[w].n = 0;
  for (uint32_t walked = 0; at < f->ncode && walked < END_WALK; walked++) {
    const Ins *n = &f->code[at];
    switch (n->op) {
    case IR_RET: E->way[w].ret = at; return true;
    case IR_JMP: at = E->label_at[n->a]; break;
    case IR_LABEL:
    case IR_LOOP:
    case IR_ENDLOOP:
    case IR_NOP: at++; break;
    default:
      if (!end_step(n) || E->way[w].n == END_OUT) return false;
      E->way[w].at[E->way[w].n++] = at++;
    }
  }
  return false;
}

static bool end_seen(const Ends *E, uint32_t at) {
  for (uint32_t s = 0; s < E->nstep; s++)
    if (E->step[s].at == at) return true;
  return false;
}

// The first steps of the function and their ways out. False if there is no way out among them.
static bool find_ends(Ends *E) {
  const IrFunc *f = E->f;
  uint32_t at = 0;
  for (uint32_t walked = 0; at < f->ncode && walked < END_WALK && E->nstep < END_STEPS; walked++) {
    const Ins *n = &f->code[at];
    if (end_seen(E, at)) break; // round a loop: that is no longer the start
    switch (n->op) {
    case IR_JMP: at = E->label_at[n->a]; continue;
    case IR_LABEL:
    case IR_LOOP:
    case IR_ENDLOOP:
    case IR_NOP: at++; continue;
    case IR_JCC:
    case IR_JNZ:
    case IR_JZ: {
      if (E->nway == END_WAYS) return true;
      const bool jump = end_way(E, E->label_at[n->c], E->nway);
      if (!jump && !end_way(E, at + 1, E->nway)) return E->nway > 0;
      E->step[E->nstep++] = (EndStep){.at = at, .way = E->nway++, .jump = jump};
      E->used = E->nstep;
      E->go = at = jump ? at + 1 : E->label_at[n->c];
      continue;
    }
    default:
      if (!end_step(n)) return E->nway > 0;
      E->step[E->nstep++] = (EndStep){.at = at++, .way = NONE};
    }
  }
  return E->nway > 0;
}

// Where the program can go on from instruction i: the places, and how many.
static uint32_t end_next(const Ends *E, uint32_t i, uint32_t *to) {
  const IrFunc *f = E->f;
  const Ins *x = &f->code[i];
  uint32_t n = 0;
  switch (x->op) {
  case IR_JMP: to[n++] = E->label_at[x->a]; break;
  case IR_JCC:
  case IR_JNZ:
  case IR_JZ: to[n++] = E->label_at[x->c], to[n++] = i + 1; break;
  case IR_SWITCH:
    for (uint32_t k = 0; k < x->c; k++) to[n++] = E->label_at[f->extra[x->b + k]];
    break;
  case IR_RET:
  case IR_TRAP: break;
  default: to[n++] = i + 1;
  }
  uint32_t kept = 0;
  for (uint32_t k = 0; k < n; k++)
    if (to[k] < f->ncode) to[kept++] = to[k];
  return kept;
}

// Walks from where the rest starts. v == NONE: everywhere it can get to, marked in seen. Otherwise: as far as v is not
// written, and true if an instruction on the way reads it. Then the rest needs the value the first steps left in v.
static bool end_walk(const Ends *E, uint32_t v, uint8_t *seen, uint32_t *todo, uint32_t *to) {
  const IrFunc *f = E->f;
  uint32_t n = 0, x[32];
  memset(seen, 0, f->ncode + 1);
  seen[E->go] = 1, todo[n++] = E->go;
  while (n) {
    const uint32_t i = todo[--n];
    if (v != NONE) {
      uint32_t k = reads(f, &f->code[i], x, 32);
      if (k > 32) return true;
      while (k-- > 0)
        if (x[k] == v) return true;
      bool written = false;
      k = writes(f, &f->code[i], x, 32);
      for (uint32_t j = 0; k <= 32 && j < k; j++) written |= x[j] == v;
      if (written) continue;
    }
    for (uint32_t k = end_next(E, i, to); k-- > 0;)
      if (!seen[to[k]]) seen[to[k]] = 1, todo[n++] = to[k];
  }
  return false;
}

// What the rest gets: v, if it reads what the first steps left there.
static void end_needs(Ends *E, uint32_t v, uint8_t *seen, uint32_t *todo, uint32_t *to) {
  for (uint32_t k = 0; k < E->nlive; k++)
    if (E->live[k] == v) return;
  uint32_t by = NONE; // the first step that set it last
  for (uint32_t s = 0; s < E->used; s++)
    if (OPND[E->f->code[E->step[s].at].op] & DD && E->f->code[E->step[s].at].dst == v) by = s;
  for (uint32_t k = 0; k < E->nknown; k++)
    if (by != NONE && E->known[k] == E->step[by].at) return;
  if (!end_walk(E, v, seen, todo, to)) return;
  const int op = by == NONE ? IR_NOP : E->f->code[E->step[by].at].op;
  if (op == IR_ICONST || op == IR_FCONST || op == IR_DATA)
    E->known[E->nknown++] = E->step[by].at;
  else if (E->nlive == END_LIVE)
    E->bad = true;
  else
    E->live[E->nlive++] = v;
}

// Where the rest can get to, and what it needs for that. False if this function cannot be cut in two.
static bool end_rest(Ends *E) {
  const IrFunc *f = E->f;
  uint32_t *todo = xzalloc((f->ncode + 1) * sizeof *todo), *to = xzalloc((f->nextra + 4) * sizeof *to);
  uint8_t *seen = xzalloc(f->ncode + 1);
  end_walk(E, NONE, E->reach, todo, to);
  // A loop that the first steps walked into is entered through its LOOP, and nothing of a round may lie between
  // that and the place where the rest starts: only labels, and the jump to the loop's first test, which the rest
  // never makes.
  E->pre = E->go;
  for (uint32_t i = E->go, closed = 0; i-- > 0;) {
    const int op = f->code[i].op;
    if (op == IR_ENDLOOP)
      closed++;
    else if (op == IR_LOOP && closed)
      closed--;
    else if (op == IR_LOOP)
      E->pre = i;
  }
  bool fine = true;
  for (uint32_t i = E->pre; i < E->go; i++) {
    const int op = f->code[i].op;
    fine &= op == IR_LOOP || op == IR_LABEL || (!E->reach[i] && (op == IR_JMP || op == IR_NOP));
  }
  for (uint32_t k = 0; fine && k < f->nparams; k++) end_needs(E, f->params[k], seen, todo, to);
  for (uint32_t s = 0; fine && s < E->used; s++)
    if (OPND[f->code[E->step[s].at].op] & DD) end_needs(E, f->code[E->step[s].at].dst, seen, todo, to);
  free(todo), free(to), free(seen);
  return fine && !E->bad;
}

// The instruction for the caller: it reads and writes the caller's copies of the function's values.
static Ins end_copy(Copy *c, Ends *E, Ins n, uint32_t *map) {
  const uint8_t o = OPND[n.op];
  if (o & UA) E->bad |= map[n.a] == NONE, n.a = map[n.a];
  if (o & UB && !(n.fl & F_IMM)) E->bad |= map[n.b] == NONE, n.b = map[n.b];
  if (o & UC) E->bad |= map[n.c] == NONE, n.c = map[n.c];
  if (o & DD) {
    if (map[n.dst] == NONE) map[n.dst] = jam_vreg(c, E->f->vty[n.dst]);
    n.dst = map[n.dst];
  }
  if (n.op == IR_LD || n.op == IR_LDX) n.x = 0; // the classes of the lists are those of the call, not of the caller
  return n;
}

// A way out often gives a number that is known there, as 0 and 1 are in the example. Then what the caller does with
// the result is done again on each way out, where the number can be used: n += 0 is no sum at all, and the dead end,
// the most common of the three ways, goes straight to the next round. Otherwise it jumps to a sum with 0 and its
// test and back, and all three ways meet in front of one add. Returns how many instructions behind the call at `at`
// that is: those up to the last one that reads a result, of the next few that change nothing but their results.
//
// On Intel's and AMD's processors. queens in ms, C (clang -O3), huz before and huz with this:
//     Intel Xeon 8573C   208   233   201        AMD EPYC 9V74      154   150   144
//     Intel Xeon 6975P   156   162   158        AMD EPYC 7763      184   179   174
//     AMD Zen 5          155   151   147        AMD EPYC 9V45      153   148   145
// An AMD Zen 3 under Windows takes 187 and 189. Not on ARM's processors: a Neoverse N2 takes 125 ms before and 130
// with it (C 141), and there the rest of the function has copies that share what the ways out compute.
static uint32_t end_after(const Ends *E, uint32_t at) {
  const IrFunc *f = E->f;
  const Ins *call = &f->code[at];
  bool known = false;
  for (uint32_t w = 0; E->again && w < E->nway; w++) {
    const Ins *r = &f->code[E->way[w].ret];
    for (uint32_t k = 0; k < f->nrets; k++) {
      const uint32_t v = f->extra[r->b + k];
      for (uint32_t q = 0; q < E->way[w].n + E->used; q++) {
        const Ins *n = &f->code[q < E->way[w].n ? E->way[w].at[q] : E->step[q - E->way[w].n].at];
        known |= n->op == IR_ICONST && n->dst == v;
      }
    }
  }
  uint32_t more = 0;
  for (uint32_t k = 0; known && k < END_AFTER && at + 1 + k < f->ncode; k++) {
    const Ins *n = &f->code[at + 1 + k];
    if (!end_step(n)) break;
    const uint8_t o = OPND[n->op];
    const uint32_t r[3] = {o & UA ? n->a : NONE, o & UB && !(n->fl & F_IMM) ? n->b : NONE, o & UC ? n->c : NONE};
    for (uint32_t x = 0; x < f->nrets; x++) {
      const uint32_t v = f->extra[call->b + f->nparams + x];
      if (r[0] == v || r[1] == v || r[2] == v) more = k + 1;
    }
  }
  return more;
}

// The first steps in place of one call, and a call of the rest (function number `rest`) behind them. On the ways out,
// the `more` instructions behind the call (they start at `next`) are made there, and the way goes on at `after`.
static void put_ends(Copy *c, Ends *E, const Ins *call, uint32_t rest, uint32_t *map, uint32_t next, uint32_t more,
                     uint32_t after) {
  const IrFunc *f = E->f;
  JamOut o = {.c = c, .line = call->line};
  memset(map, 0xff, f->nvreg * sizeof *map);
  for (uint32_t k = 0; k < f->nparams; k++) { // a value that no step writes is the caller's own
    const uint32_t p = f->params[k], arg = f->extra[call->b + k];
    if (!(E->set[p] & 1)) {
      map[p] = arg;
    } else {
      if (map[p] == NONE) map[p] = jam_vreg(c, f->vty[p]);
      jam_ins(&o, IR_MOV, f->vty[p], map[p], arg, 0, 0, 0, 0);
    }
  }
  uint32_t out[END_WAYS], x[END_LIVE + END_RESULTS];
  const uint32_t done = c->f.nlabels++;
  for (uint32_t w = 0; w < E->nway; w++) out[w] = c->f.nlabels++;
  for (uint32_t s = 0; s < E->used; s++) {
    Ins n = end_copy(c, E, f->code[E->step[s].at], map);
    if (E->step[s].way != NONE) {
      n.c = out[E->step[s].way];
      n.fl &= (uint8_t)~(F_LIKELY | F_UNLIKELY);
      if (!E->step[s].jump) { // the way out is not to jump
        if (n.op == IR_JCC)
          n.fl ^= F_NOT;
        else
          n.op = n.op == IR_JNZ ? IR_JZ : IR_JNZ;
      }
    }
    copy_ins(c, n);
  }
  for (uint32_t k = 0; k < E->nlive; k++) E->bad |= map[E->live[k]] == NONE, x[k] = map[E->live[k]];
  for (uint32_t k = 0; k < f->nrets; k++) x[E->nlive + k] = f->extra[call->b + f->nparams + k];
  Ins n = *call;
  n.a = rest, n.b = copy_extra(c, x, E->nlive + f->nrets, 0), n.c = E->nlive | f->nrets << 16;
  copy_ins(c, n);
  jam_ins(&o, IR_JMP, 0, 0, done, 0, 0, 0, 0);
  for (uint32_t w = 0; w < E->nway; w++) {
    jam_ins(&o, IR_LABEL, 0, 0, out[w], 0, 0, 0, 0);
    for (uint32_t k = 0; k < E->way[w].n; k++) copy_ins(c, end_copy(c, E, f->code[E->way[w].at[k]], map));
    // The results. One of them may be read for another, so all are taken first. A value that comes back where it
    // came from is not moved at all: then nothing but calls writes it, which is what `kept` looks for.
    const Ins *r = &f->code[E->way[w].ret];
    uint32_t from[END_RESULTS];
    for (uint32_t k = 0; k < f->nrets; k++) {
      const uint32_t v = f->extra[r->b + k], to = f->extra[call->b + f->nparams + k];
      E->bad |= map[v] == NONE;
      from[k] = map[v];
      if (from[k] != to && f->nrets > 1)
        jam_ins(&o, IR_MOV, f->rets[k], from[k] = jam_vreg(c, f->rets[k]), map[v], 0, 0, 0, 0);
    }
    for (uint32_t k = 0; k < f->nrets; k++) {
      const uint32_t to = f->extra[call->b + f->nparams + k];
      if (from[k] != to) jam_ins(&o, IR_MOV, f->rets[k], to, from[k], 0, 0, 0, 0);
    }
    for (uint32_t k = 0; k < more; k++) copy_ins(c, f->code[next + k]);
    jam_ins(&o, IR_JMP, 0, 0, more ? after : done, 0, 0, 0, 0);
  }
  jam_ins(&o, IR_LABEL, 0, 0, done, 0, 0, 0, 0);
}

// The function with the first steps in place of each call of itself (whole), or the rest of it as a function of
// its own, number `rest`.
static IrFunc *end_make(Ends *E, uint32_t fi, uint32_t rest, bool whole) {
  const IrFunc *f = E->f;
  Copy *c = start_copy(f);
  uint32_t *map = xzalloc((f->nvreg + 1) * sizeof *map), go = NONE, after = NONE, after_at = NONE;
  if (!whole) {
    JamOut o = {.c = c};
    for (uint32_t k = 0; k < E->nknown; k++) copy_ins(c, f->code[E->known[k]]);
    jam_ins(&o, IR_JMP, 0, 0, go = c->f.nlabels++, 0, 0, 0, 0);
  }
  for (uint32_t i = 0; i < f->ncode; i++) {
    const Ins *n = &f->code[i];
    if (i == after_at) copy_ins(c, (Ins){.op = IR_LABEL, .a = after, .line = n->line});
    if (!whole && i == E->pre) copy_ins(c, (Ins){.op = IR_LABEL, .a = go, .line = n->line});
    if (!whole && !E->reach[i] && n->op != IR_LOOP && n->op != IR_ENDLOOP) continue; // what only the first steps need
    if (end_call(f, fi, n)) {
      const uint32_t more = end_after(E, i);
      if (more) after = c->f.nlabels++, after_at = i + 1 + more;
      put_ends(c, E, n, rest, map, i + 1, more, after);
    } else {
      copy_ins(c, *n);
    }
  }
  free(map);
  return &c->f;
}

// ---------------------------------------------------------------- the module with such functions cut in two
typedef struct EndSplit {
  IrModule m;
  IrFunc **made;
  void **own; // the names and parameter lists of the new functions
  uint32_t nmade, nown;
} EndSplit;

static uint32_t recursion_levels(const IrFunc *f, uint32_t fi);

static void free_ends(EndSplit *s) {
  if (!s) return;
  for (uint32_t k = 0; k < s->nmade; k++) free_copy(s->made[k]);
  for (uint32_t k = 0; k < s->nown; k++) free(s->own[k]);
  free(s->made), free(s->own), free(s->m.funcs), free(s);
}

// NULL if no function of m is cut. unroll: that rule is on. again: see end_after.
static EndSplit *split_ends(const IrModule *m, bool unroll, bool again) {
  EndSplit *s = NULL;
  for (uint32_t fi = 0; fi < m->nfuncs; fi++) {
    const IrFunc *f = m->funcs[fi];
    uint32_t calls = 0, loops = 0, inside = 0;
    if (f->flags || f->nrets > END_RESULTS) continue;
    for (uint32_t i = 0; i < f->ncode; i++) {
      loops += f->code[i].op == IR_LOOP, loops -= f->code[i].op == IR_ENDLOOP;
      if (end_call(f, fi, &f->code[i])) calls++, inside += loops > 0;
    }
    // Without a loop the copies of unroll do the same, and share what they compute (see order_calls).
    if (!calls || (unroll && !(inside && END_WITH_COPIES) && recursion_levels(f, fi))) continue;
    Ends E = {.f = f, .label_at = xzalloc((f->nlabels + 1) * sizeof *E.label_at), .again = again};
    E.reach = xzalloc(f->ncode + 1), E.set = xzalloc(f->nvreg + 1);
    for (uint32_t i = 0; i < f->ncode; i++)
      if (f->code[i].op == IR_LABEL) E.label_at[f->code[i].a] = i;
    IrFunc *whole = NULL, *rest = NULL;
    if (find_ends(&E) && end_rest(&E)) {
      for (uint32_t k = 0; k < E.used; k++)
        if (OPND[f->code[E.step[k].at].op] & DD) E.set[f->code[E.step[k].at].dst] |= 1;
      for (uint32_t w = 0; w < E.nway; w++)
        for (uint32_t k = 0; k < E.way[w].n; k++)
          if (OPND[f->code[E.way[w].at[k]].op] & DD) E.set[f->code[E.way[w].at[k]].dst] |= 1;
      const uint32_t ri = s ? s->m.nfuncs : m->nfuncs;
      whole = end_make(&E, fi, ri, true), rest = end_make(&E, fi, ri, false);
      if (E.bad) free_copy(whole), free_copy(rest), whole = rest = NULL;
    }
    if (rest) {
      if (!s) {
        s = xzalloc(sizeof *s);
        s->m = *m;
        s->m.funcs = xrealloc(NULL, (m->nfuncs * 2ull + 1) * sizeof *s->m.funcs);
        memcpy(s->m.funcs, m->funcs, m->nfuncs * sizeof *s->m.funcs);
        s->made = xzalloc(m->nfuncs * 2ull * sizeof *s->made), s->own = xzalloc(m->nfuncs * 2ull * sizeof *s->own);
      }
      const size_t len = strlen(f->name);
      char *name = xzalloc(len + 8);
      memcpy(name, f->name, len), memcpy(name + len, ".rest", 6);
      uint32_t *params = xzalloc((E.nlive + 1) * sizeof *params);
      memcpy(params, E.live, E.nlive * sizeof *params);
      rest->name = name, rest->params = params, rest->nparams = E.nlive, rest->index = s->m.nfuncs;
      s->own[s->nown++] = name, s->own[s->nown++] = params;
      s->made[s->nmade++] = whole, s->made[s->nmade++] = rest;
      s->m.funcs[fi] = whole, s->m.funcs[s->m.nfuncs++] = rest;
#ifdef HUZ_IR_CHECK
      ir_check(whole), ir_check(rest);
#endif
    }
    free(E.label_at), free(E.reach), free(E.set);
  }
  return s;
}
