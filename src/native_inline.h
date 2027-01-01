// native_inline.h - part of native_regs.h: puts the code of small functions in place of calls to them.
//
// The driver hands out the other functions through native_callee (backend.h). Their vregs and labels are
// moved behind those of the caller, parameters and results become MOVs, and a return becomes a jump to
// the end. Calls inside the copied code are looked at in the same way. Only calls in loops count, because
// the driver may have to lower the function first and elsewhere there is little to win, calls of an `inline
// fun`, and calls of a small function to itself: with two levels of it in one frame, a third of the calls are
// left.

#ifndef HUZ_OTHER
const IrFunc *(*native_callee)(uint32_t buf_index, uint32_t fn);
u32 native_test_inline; // tests: size limit; every call counts, and loops may be copied too
#else
extern u32 native_test_inline;
#endif

#define INL_DEPTH 4

typedef struct {
  Ins *code;
  u32 *extra;
  u8 *vty;
  u32 ncode, nextra, nvreg, nlabels;
  u32 codecap, extracap, vtycap;
  u32 buf, room;                // room: most instructions the result may have
  const IrFunc *root;           // the function being compiled
  u32 inside[INL_DEPTH], depth; // the functions being copied into it, one inside the other
  IrFunc f;
} Inl;

static const IrFunc *worth(Inl *t, u32 fn) {
  bool self = fn && fn == t->root->index;
  for (u32 k = 0; k < t->depth; k++)
    if ((t->inside[k] == fn) != self) return NULL; // a detour back into a function
  if (t->depth >= INL_DEPTH) return NULL;
  const IrFunc *g = self ? t->root : native_callee(t->buf, fn);
  if (!g || (g->flags & (FN_NOINLINE | FN_COLD))) return NULL;
  u32 limit = native_test_inline ? native_test_inline : g->flags & FN_INLINE ? 200 : 48;
  if (g->ncode > limit || t->ncode + g->ncode > t->room) return NULL;
  if (self && t->depth >= (g->ncode <= 24 ? 2 : 1)) return NULL;
  bool returns = false;
  for (u32 i = 0; i < g->ncode; i++) {
    if (g->code[i].op == IR_LOOP && !native_test_inline) return NULL; // the call is nothing against the loop
    returns |= g->code[i].op == IR_RET;
  }
  return returns ? g : NULL;
}

static void inl_add(Inl *t, Ins x) {
  ENSURE(t->code, t->codecap, t->ncode + 1);
  t->code[t->ncode++] = x;
}

static u32 inl_list(Inl *t, const u32 *v, u32 n, u32 shift) {
  ENSURE(t->extra, t->extracap, t->nextra + n);
  for (u32 j = 0; j < n; j++) t->extra[t->nextra + j] = v[j] + shift;
  t->nextra += n;
  return t->nextra - n;
}

// The body of g, which is function fn. `list` holds the arguments and results as numbered by the code around it, plus `outer`
static void copy_in(Inl *t, const IrFunc *g, u32 fn, const u32 *list, u32 outer, u32 line) {
  u32 vb = t->nvreg, lb = t->nlabels, end = lb + g->nlabels;
  bool jumps = false;
  t->nvreg += g->nvreg;
  t->nlabels += g->nlabels + 1;
  ENSURE(t->vty, t->vtycap, t->nvreg);
  memcpy(t->vty + vb, g->vty, g->nvreg);
  t->inside[t->depth++] = fn;
  for (u32 k = 0; k < g->nparams; k++)
    inl_add(
        t,
        (Ins){.op = IR_MOV, .ty = g->vty[g->params[k]], .dst = vb + g->params[k], .a = outer + list[k], .line = line});
  for (u32 i = 0; i < g->ncode; i++) {
    Ins x = g->code[i];
    switch (x.op) {
    case IR_CALL: {
      const IrFunc *h = worth(t, x.a);
      if (h) {
        copy_in(t, h, x.a, g->extra + x.b, vb, x.line);
        continue;
      }
    } // fall through
    case IR_RT: x.b = inl_list(t, g->extra + x.b, (x.c & 0xffff) + (x.c >> 16), vb); break;
    case IR_SWITCH:
      x.a += vb;
      x.b = inl_list(t, g->extra + x.b, x.c, lb);
      break;
    case IR_LABEL:
    case IR_JMP: x.a += lb; break;
    case IR_RET:
      for (u32 j = 0; j < x.c; j++)
        inl_add(t, (Ins){.op = IR_MOV,
                         .ty = g->rets[j],
                         .dst = outer + list[g->nparams + j],
                         .a = vb + g->extra[x.b + j],
                         .line = x.line});
      if (i + 1 == g->ncode) continue;
      x = (Ins){.op = IR_JMP, .a = end, .line = x.line};
      jumps = true;
      break;
    default: {
      u32 k = OPK[x.op];
      if (k & A) x.a += vb;
      if ((k & B) && !(x.fl & F_IMM)) x.b += vb;
      if (k & C) x.c += vb;
      if (k & D) x.dst += vb;
      if (x.op == IR_JCC || x.op == IR_JNZ || x.op == IR_JZ) x.c += lb;
      if (x.op == IR_LD || x.op == IR_ST || x.op == IR_LDX || x.op == IR_STX) x.x = 0; // its classes are not ours
    }
    }
    inl_add(t, x);
  }
  if (jumps) inl_add(t, (Ins){.op = IR_LABEL, .a = end, .line = line});
  t->depth--;
}

static const IrFunc *expand(Inl *t, const IrFunc *f, u32 buf) { // f itself if there is nothing to do
  u32 done = 0, loops = 0, cold = 0; // the first `done` instructions of f are copied; loops around this place
  t->ncode = 0;
  t->buf = buf;
  t->depth = 0;
  t->root = f;
  t->room = native_test_inline ? 1u << 20 : f->ncode * 2 + 300;
  for (u32 i = 0; i < f->ncode; i++) {
    const Ins *in = &f->code[i];
    if (in->op == IR_LOOP) {
      loops++;
      cold += cold || in->a == 1;
      continue;
    }
    if (in->op == IR_ENDLOOP) {
      loops -= loops > 0;
      cold -= cold > 0;
      continue;
    }
    bool wanted = loops || in->x & CALL_INLINE || native_test_inline || (in->a && in->a == f->index);
    if (in->op != IR_CALL || cold || !wanted) continue;
    const IrFunc *g = worth(t, in->a);
    if (!g) continue;
    if (!done) {
      t->nextra = f->nextra;
      t->nvreg = f->nvreg;
      t->nlabels = f->nlabels;
      ENSURE(t->extra, t->extracap, f->nextra + 1);
      ENSURE(t->vty, t->vtycap, f->nvreg);
      memcpy(t->extra, f->extra, f->nextra * sizeof(u32));
      memcpy(t->vty, f->vty, f->nvreg);
    }
    ENSURE(t->code, t->codecap, t->ncode + i - done);
    memcpy(t->code + t->ncode, f->code + done, (i - done) * sizeof(Ins));
    t->ncode += i - done;
    done = i + 1;
    copy_in(t, g, in->a, f->extra + in->b, 0, in->line);
  }
  if (!done) return f;
  ENSURE(t->code, t->codecap, t->ncode + f->ncode - done);
  memcpy(t->code + t->ncode, f->code + done, (f->ncode - done) * sizeof(Ins));
  t->ncode += f->ncode - done;
  t->f = *f;
  t->f.code = t->code;
  t->f.ncode = t->ncode;
  t->f.extra = t->extra;
  t->f.nextra = t->nextra;
  t->f.vty = t->vty;
  t->f.nvreg = t->nvreg;
  t->f.nlabels = t->nlabels;
  return &t->f;
}

static void inl_free(Inl *t) {
  free(t->code);
  free(t->extra);
  free(t->vty);
}
