// llvm_inline.h - copies small functions into the loops that call them. Included by llvm.c.
//
// LLVM inlines on its own. But the rule in llvm_lanes.h has to see a whole nest of loops at once, so
// calls that stand in its way are replaced here: calls of small functions that only compute, inside
// loops that are, or would become, a loop around loops.

// Instructions that only compute. They may fail, and they may read memory.
static bool only_computes(const Ins *n) {
  switch (n->op) {
  case IR_ST:
  case IR_STX:
  case IR_GROW:
  case IR_NEW:
  case IR_DEL:
  case IR_SWITCH:
  case IR_RET:
  case IR_CALL:
  case IR_FNADDR: return false;
  case IR_RT: return n->a == RT_check_fail;
  default: return true;
  }
}

enum { PLAIN_MAX = 80, PLAIN_RESULTS = 8, PLAIN_NO = 0xff };

static uint32_t plain(Mod *mod, uint32_t g);

static uint32_t plain_call(Mod *mod, const Ins *n) { // the same for the function that n calls
  const IrFunc *g = mod->m->funcs[n->a];
  return (n->c & 0xffff) == g->nparams && n->c >> 16 == g->nrets && g->nrets <= PLAIN_RESULTS ? plain(mod, n->a)
                                                                                              : PLAIN_NO;
}

// 1 + the depth of the loops in function g if it is small and only computes, else PLAIN_NO.
static uint32_t plain(Mod *mod, uint32_t g) {
  uint8_t *known = &mod->plain[g];
  if (*known) return *known;
  *known = PLAIN_NO; // also the answer when it calls itself
  const IrFunc *f = mod->m->funcs[g];
  if (f->ncode > PLAIN_MAX || f->flags & (FN_NOINLINE | FN_COLD)) return PLAIN_NO;
  uint32_t depth = 0, deepest = 0, size = f->ncode;
  for (uint32_t i = 0; i < f->ncode; i++) {
    const Ins *n = &f->code[i];
    uint32_t d = depth += n->op == IR_LOOP;
    depth -= n->op == IR_ENDLOOP;
    if (n->op == IR_CALL) {
      uint32_t p = plain_call(mod, n);
      if (p == PLAIN_NO) return PLAIN_NO;
      d += p - 1, size += mod->m->funcs[n->a]->ncode;
    } else if (n->op != IR_RET && !only_computes(n)) {
      return PLAIN_NO;
    }
    if (d > deepest) deepest = d;
  }
  if (deepest > 2 || size > PLAIN_MAX) return PLAIN_NO;
  return *known = (uint8_t)(1 + deepest);
}

typedef struct {
  IrFunc f;
  uint32_t codecap, extracap, vregcap;
} Copy;

static uint32_t copy_extra(Copy *c, const uint32_t *x, uint32_t n, uint32_t v0) { // a list of vregs
  if (c->f.nextra + n > c->extracap)
    c->f.extra = xrealloc(c->f.extra, (c->extracap = (c->extracap + n) * 2 + 64) * sizeof *c->f.extra);
  for (uint32_t i = 0; i < n; i++) c->f.extra[c->f.nextra + i] = x[i] + v0;
  return (c->f.nextra += n) - n;
}

static void copy_ins(Copy *c, Ins n) {
  if (c->f.ncode == c->codecap)
    c->f.code = xrealloc(c->f.code, (c->codecap = c->codecap * 2 + 256) * sizeof *c->f.code);
  c->f.code[c->f.ncode++] = n;
}

// Append the code of g with its vregs moved by v0 and its labels by l0. A return stores the results in
// dst and jumps behind the copy; at the top level (dst NULL) it stays. Calls marked in here, or all if it
// is NULL, are replaced by the code of the functions.
static void copy_code(Copy *c, const Mod *mod, const IrFunc *g, uint32_t v0, uint32_t l0, const uint32_t *dst,
                      const uint8_t *here) {
  uint32_t end = NONE;
  for (uint32_t i = 0; i < g->ncode; i++) {
    Ins n = g->code[i];
    uint8_t o = OPND[n.op];
    if (o & (UA | DA)) n.a += v0;
    if (o & (UB | DB) && !(n.fl & F_IMM)) n.b += v0;
    if (o & (UC | DC)) n.c += v0;
    if (o & DD) n.dst += v0;
    if (dst && (n.op == IR_LD || n.op == IR_LDX)) n.x = 0; // alias classes hold within one function
    switch (n.op) {
    case IR_LABEL:
    case IR_JMP: n.a += l0; break;
    case IR_JCC:
    case IR_JNZ:
    case IR_JZ: n.c += l0; break;
    case IR_SWITCH: n.b = copy_extra(c, g->extra + n.b, n.c, l0); break;
    case IR_RT: n.b = copy_extra(c, g->extra + n.b, (n.c & 0xffff) + (n.c >> 16), v0); break;
    case IR_RET:
      if (!dst) {
        n.b = copy_extra(c, g->extra + n.b, n.c, v0);
        break;
      }
      for (uint32_t k = 0; k < g->nrets; k++)
        copy_ins(c, (Ins){.op = IR_MOV, .ty = g->rets[k], .dst = dst[k], .a = g->extra[n.b + k] + v0, .line = n.line});
      if (i + 1 == g->ncode) continue;
      if (end == NONE) end = c->f.nlabels++;
      n = (Ins){.op = IR_JMP, .a = end, .line = n.line};
      break;
    case IR_CALL: {
      const uint32_t *x = g->extra + n.b, na = n.c & 0xffff, nr = n.c >> 16;
      if (here && !here[i]) {
        n.b = copy_extra(c, x, na + nr, v0);
        break;
      }
      const IrFunc *h = mod->m->funcs[n.a];
      uint32_t v1 = c->f.nvreg, l1 = c->f.nlabels, results[PLAIN_RESULTS];
      if (v1 + h->nvreg > c->vregcap) c->f.vty = xrealloc(c->f.vty, c->vregcap = (v1 + h->nvreg) * 2);
      memcpy(c->f.vty + v1, h->vty, h->nvreg);
      c->f.vty[v1] = T_I64;
      c->f.nvreg += h->nvreg, c->f.nlabels += h->nlabels;
      for (uint32_t k = 0; k < na; k++)
        copy_ins(
            c,
            (Ins){.op = IR_MOV, .ty = h->vty[h->params[k]], .dst = h->params[k] + v1, .a = x[k] + v0, .line = n.line});
      for (uint32_t k = 0; k < nr; k++) results[k] = x[na + k] + v0;
      copy_code(c, mod, h, v1, l1, results, NULL);
      continue;
    }
    default: break;
    }
    copy_ins(c, n);
  }
  if (end != NONE) copy_ins(c, (Ins){.op = IR_LABEL, .a = end});
}

// The function with the calls in its nests replaced, or NULL if there is nothing to do.
static IrFunc *inline_in_nests(Mod *mod, uint32_t fi) {
  enum { DEEP = 32 };

  const IrFunc *f = mod->m->funcs[fi];

  struct {
    uint32_t start, inner;
    bool cold;
  } loop[DEEP]; // inner: how deep the loops in it are nested

  uint32_t depth = 0;
  uint8_t *here = NULL; // which calls to replace
  for (uint32_t i = 0; i < f->ncode; i++) {
    const Ins *n = &f->code[i];
    if (n->op == IR_LOOP) {
      if (depth == DEEP) break;
      loop[depth].start = i, loop[depth].inner = 0, loop[depth++].cold = n->a == 1;
    } else if (n->op == IR_CALL && depth) {
      uint32_t p = plain_call(mod, n);
      if (p != PLAIN_NO && p - 1 > loop[depth - 1].inner) loop[depth - 1].inner = p - 1;
    } else if (n->op == IR_ENDLOOP && depth) {
      uint32_t inner = loop[--depth].inner;
      if (depth && inner + 1 > loop[depth - 1].inner) loop[depth - 1].inner = inner + 1;
      if (inner != 1 || loop[depth].cold) continue;
      for (uint32_t k = loop[depth].start; k < i; k++) {
        const Ins *c = &f->code[k];
        if (c->op != IR_CALL || plain_call(mod, c) == PLAIN_NO) continue;
        if (!here) here = xzalloc(f->ncode);
        here[k] = 1;
      }
    }
  }
  if (!here) return NULL;
  Copy *c = xzalloc(sizeof *c);
  c->f = *f;
  c->f.code = NULL, c->f.ncode = 0, c->f.extra = NULL, c->f.nextra = 0;
  c->f.vty = xrealloc(NULL, c->vregcap = f->nvreg);
  memcpy(c->f.vty, f->vty, f->nvreg);
  copy_code(c, mod, f, 0, 0, NULL, here);
  free(here);
  return &c->f;
}

static void free_copy(IrFunc *f) { // f may be NULL; the rest belongs to the original
  if (f) free(f->code), free(f->extra), free(f->vty), free(f);
}
