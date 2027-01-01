// ir_check.c - tests the promises of ir.h on one function. Only checking builds call it: make CHECK=1, or
// CHECK=ir for the code of the normal build, which has NEW and DEL.
//
// The back ends trust the front end. A loop without its end, or a register that is read on a way that never
// set it, gives wrong machine code far away from the mistake. This stops the compiler at once and says which
// function, which instruction and why.
#include "ir.h"
#include "rt.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HUZ_IR_CHECK
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;

enum { NONE = UINT32_MAX };

// ---------------------------------------------------------------- registers of an instruction
enum { ANY_INT = T_COUNT, INT_BOOL, WORD, FLOATS, ANY }; // more than one type will do

typedef struct {
  u32 reg;
  u8 want;
  bool set;
} Reg;

typedef struct {
  u32 from, to, loop, first_edge, nedges;
  bool live, falls;
} Block; // instructions from .. to-1

typedef struct {
  u32 start, end, up;
} Region; // LOOP and ENDLOOP

typedef struct {
  const IrFunc *f;
  Reg *regs;
  u32 nregs, capregs; // of the instruction in hand: what it reads, then what it sets
  u32 *where;         // by label: the instruction
  Block *blocks;
  u32 nblocks;
  Region *loops;
  u32 nloops; // number 0 is the whole function
  u32 *edges; // blocks where control can go, block after block
} Check;

static const char *const CLASS[] = {[ANY_INT] = "an integer",
                                    [INT_BOOL] = "an integer or bool",
                                    [WORD] = "an integer, bool or ptr",
                                    [FLOATS] = "a float",
                                    [ANY] = "anything"};

static bool fits(int want, int have) {
  switch (want) {
  case ANY_INT: return have < T_BOOL;
  case INT_BOOL: return have <= T_BOOL;
  case WORD: return have <= T_PTR;
  case FLOATS: return ty_is_float(have);
  case ANY: return true;
  default: return want == have || (want <= T_U64 && have <= T_U64); // i64 and u64 mix freely
  }
}

__attribute__((format(printf, 3, 4), noreturn)) static void bad(const Check *c, u32 at, const char *why, ...) {
  static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER;
  pthread_mutex_lock(&one); // never unlocked: the first message is the last
  const IrFunc *f = c->f;
  va_list ap;
  va_start(ap, why);
  fflush(stdout);
  fprintf(stderr, "huz-debug: wrong intermediate code in %s, instruction %u (source line %u): ", f->name, at,
          at < f->ncode ? f->code[at].line & ((1u << 22) - 1) : 0);
  vfprintf(stderr, why, ap);
  va_end(ap);
  IrFunc part = *f;
  u32 from = at > 12 ? at - 12 : 0;
  part.code += from;
  part.ncode = f->ncode - from < 20 ? f->ncode - from : 20;
  fprintf(stderr, "\nhuz-debug: from instruction %u on:\n", from);
  ir_dump_func(&part, stderr);
  fflush(stderr);
  _Exit(99);
}

static void reg(Check *c, u32 at, u32 r, int want, bool set) {
  const IrFunc *f = c->f;
  if (!r || r >= f->nvreg) bad(c, at, "v%u is not a register of this function", r);
  if (!fits(want, f->vty[r]))
    bad(c, at, "v%u is %s, but %s %s %s here", r, ir_ty_name(f->vty[r]), ir_op_name(f->code[at].op),
        set ? "gives" : "takes", want < T_COUNT ? ir_ty_name(want) : CLASS[want]);
  if (c->nregs == c->capregs) c->regs = realloc(c->regs, (c->capregs = c->capregs * 2 + 16) * sizeof *c->regs);
  c->regs[c->nregs++] = (Reg){r, (u8)want, set};
}

static void reads(Check *c, u32 at, u32 r, int want) { reg(c, at, r, want, false); }

static void sets(Check *c, u32 at, u32 r, int want) { reg(c, at, r, want, true); }

static void second(Check *c, u32 at, int want) { // operand b: a register or a number
  if (!(c->f->code[at].fl & F_IMM)) reads(c, at, c->f->code[at].b, want);
}

static void type_is(Check *c, u32 at, int want) {
  int ty = c->f->code[at].ty;
  if (ty >= T_COUNT || !fits(want, ty))
    bad(c, at, "%s does not work on %s", ir_op_name(c->f->code[at].op), ir_ty_name(ty));
}

// Calls of one function must agree with each other and with the function. Whoever comes first writes down how.
static void agree(Check *c, u32 at, u32 fn, const u32 *args, u32 nargs, const u32 *res, const u8 *tys, u32 nres) {
  static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
  static char **known;
  static u32 cap;
  const u8 *vty = c->f->vty;
  char *s = malloc(nargs + nres + 2);
  for (u32 i = 0; i < nargs; i++) s[i] = (char)('A' + vty[args[i]]);
  s[nargs] = '>';
  for (u32 i = 0; i < nres; i++) s[nargs + 1 + i] = (char)('A' + (tys ? tys[i] : vty[res[i]]));
  s[nargs + 1 + nres] = 0;
  pthread_mutex_lock(&lock);
  if (fn >= cap) {
    u32 n = fn * 2 + 256;
    known = realloc(known, n * sizeof *known);
    memset(known + cap, 0, (n - cap) * sizeof *known);
    cap = n;
  }
  char *k = known[fn];
  if (!k) known[fn] = s;
  pthread_mutex_unlock(&lock);
  if (!k) return;
  if (strcmp(k, s)) {
    char text[2][512];
    for (u32 j = 0; j < 2; j++) {
      u32 n = 0;
      for (const char *p = j ? s : k; *p && n < 480; p++)
        n += (u32)snprintf(text[j] + n, 32, "%s ", *p == '>' ? "->" : ir_ty_name(*p - 'A'));
    }
    bad(c, at, "function f%u is (%s) here, but (%s) elsewhere", fn, text[1], text[0]);
  }
  free(s);
}

static void list(Check *c, u32 at, u64 n) { // operands in extra
  if (c->f->code[at].b + n > c->f->nextra) bad(c, at, "its operands lie outside of the operand list");
}

static void look(Check *c, u32 at) { // fills in regs

  static const struct {
    const char *res, *args;
  } SIG[] = {

#define X(n, r, a) {r, a},
      HUZ_RT(X)
#undef X
  };
  const IrFunc *f = c->f;
  const Ins *n = &f->code[at];
  const u32 *e = f->extra + n->b;
  c->nregs = 0;
  if (n->op >= IR_OP_COUNT) bad(c, at, "there is no instruction %u", n->op);
  switch ((IrOp)n->op) {
  case IR_NOP:
  case IR_LABEL:
  case IR_JMP:
  case IR_LOOP:
  case IR_ENDLOOP:
  case IR_OP_COUNT: break;
  case IR_ICONST: {
    type_is(c, at, WORD);
    int64_t v = (int64_t)((u64)n->c << 32 | n->b);
    int bits = 8 * ty_size(n->ty);
    if (n->ty == T_BOOL ? v < 0 || v > 1
                        : bits < 64 && (ty_is_signed(n->ty) ? v != (int64_t)((u64)v << (64 - bits)) >> (64 - bits)
                                                            : (u64)v >> bits))
      bad(c, at, "%lld is not a number of type %s", (long long)v, ir_ty_name(n->ty));
    sets(c, at, n->dst, n->ty);
    break;
  }
  case IR_FCONST:
    type_is(c, at, FLOATS);
    sets(c, at, n->dst, n->ty);
    break;
  case IR_DATA:
  case IR_FNADDR: sets(c, at, n->dst, T_PTR); break;
  case IR_MOV:
    reads(c, at, n->a, n->ty);
    sets(c, at, n->dst, n->ty);
    break;
  case IR_BITS:
    if (n->x >= T_COUNT || ty_size(n->x) != ty_size(n->ty))
      bad(c, at, "BITS from %s to %s", ir_ty_name(n->x), ir_ty_name(n->ty));
    reads(c, at, n->a, n->x);
    sets(c, at, n->dst, n->ty);
    break;
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_DIV:
  case IR_REM:
  case IR_ADDW:
  case IR_SUBW:
  case IR_MULW:
    type_is(c, at, ANY_INT);
    reads(c, at, n->a, n->ty);
    second(c, at, n->ty);
    sets(c, at, n->dst, n->ty);
    break;
  case IR_ADDF:
  case IR_SUBF:
  case IR_MULF:
    type_is(c, at, ANY_INT);
    reads(c, at, n->a, n->ty);
    second(c, at, n->ty);
    reads(c, at, n->c, T_BOOL);
    sets(c, at, n->dst, n->ty);
    sets(c, at, n->c, T_BOOL);
    if (n->dst == n->c) bad(c, at, "v%u is the result and the flag", n->c);
    break;
  case IR_MULHI:
    reads(c, at, n->a, T_U64);
    second(c, at, T_U64);
    sets(c, at, n->dst, T_U64);
    break;
  case IR_MATCH:
    reads(c, at, n->a, T_U64);
    reads(c, at, n->b, T_U64);
    sets(c, at, n->dst, T_U64);
    break;
  case IR_CLZ:
  case IR_CTZ:
  case IR_POPCNT:
    type_is(c, at, ANY_INT);
    reads(c, at, n->a, n->ty);
    sets(c, at, n->dst, T_I64);
    break;
  case IR_NEG:
    type_is(c, at, ANY_INT);
    reads(c, at, n->a, n->ty);
    sets(c, at, n->dst, n->ty);
    break;
  case IR_NOT:
    type_is(c, at, INT_BOOL);
    reads(c, at, n->a, n->ty);
    sets(c, at, n->dst, n->ty);
    break;
  case IR_AND:
  case IR_OR:
  case IR_XOR:
    type_is(c, at, INT_BOOL);
    reads(c, at, n->a, n->ty);
    second(c, at, n->ty);
    sets(c, at, n->dst, n->ty);
    break;
  case IR_SHL:
  case IR_SHR:
    type_is(c, at, ANY_INT);
    reads(c, at, n->a, n->ty);
    second(c, at, ANY_INT);
    sets(c, at, n->dst, n->ty);
    break;
  case IR_FADD:
  case IR_FSUB:
  case IR_FMUL:
  case IR_FDIV:
    type_is(c, at, FLOATS);
    reads(c, at, n->a, n->ty);
    reads(c, at, n->b, n->ty);
    sets(c, at, n->dst, n->ty);
    break;
  case IR_FMA:
  case IR_FMS:
    type_is(c, at, FLOATS);
    reads(c, at, n->a, n->ty);
    reads(c, at, n->b, n->ty);
    reads(c, at, n->c, n->ty);
    sets(c, at, n->dst, n->ty);
    break;
  case IR_FNEG:
  case IR_FABS:
  case IR_FSQRT:
  case IR_FFLOOR:
  case IR_FCEIL:
  case IR_FTRUNC:
    type_is(c, at, FLOATS);
    reads(c, at, n->a, n->ty);
    sets(c, at, n->dst, n->ty);
    break;
  case IR_CMP:
  case IR_JCC: { // as 64 bits, a narrow index can be compared with a length
    int want = n->ty <= T_U64 ? ANY_INT : n->ty;
    if (n->x > CC_GE) bad(c, at, "there is no condition %u", n->x);
    if (n->fl & F_IMM && ty_is_float(n->ty)) bad(c, at, "a float is compared with an integer");
    reads(c, at, n->a, want);
    second(c, at, want);
    if (n->op == IR_CMP) sets(c, at, n->dst, T_BOOL);
    break;
  }
  case IR_SEL:
    reads(c, at, n->a, T_BOOL);
    reads(c, at, n->b, n->ty);
    reads(c, at, n->c, n->ty);
    sets(c, at, n->dst, n->ty);
    break;
  case IR_CAST:
    reads(c, at, n->a, n->x);
    sets(c, at, n->dst, n->ty);
    break;
  case IR_LD:
    reads(c, at, n->a, T_PTR);
    sets(c, at, n->dst, n->ty);
    break;
  case IR_ST:
    reads(c, at, n->a, T_PTR);
    reads(c, at, n->b, n->ty);
    break;
  case IR_LDX:
    reads(c, at, n->a, T_PTR);
    second(c, at, ANY_INT);
    sets(c, at, n->dst, n->ty);
    break;
  case IR_STX:
    reads(c, at, n->a, T_PTR);
    second(c, at, ANY_INT);
    reads(c, at, n->c, n->ty);
    break;
  case IR_LEA:
    reads(c, at, n->a, T_PTR);
    second(c, at, ANY_INT);
    sets(c, at, n->dst, T_PTR);
    break;
  case IR_BOUND:
    reads(c, at, n->a, ANY_INT);
    second(c, at, ANY_INT);
    break;
  case IR_TRAPIF: reads(c, at, n->a, T_BOOL); // fall through
  case IR_TRAP:
    if (!n->c || n->c >= TRAP_COUNT) bad(c, at, "there is no trap %u", n->c);
    break;
  case IR_GROW:
    reads(c, at, n->a, T_PTR);
    reads(c, at, n->b, T_I64);
    reads(c, at, n->c, T_I64);
    sets(c, at, n->a, T_PTR);
    sets(c, at, n->b, T_I64);
    if (!n->dst) bad(c, at, "elements without a size");
    break;
  case IR_NEW:
    if (!n->c || n->c > HUZ_SMALL_MAX) bad(c, at, "NEW of %u bytes", n->c);
    sets(c, at, n->dst, T_PTR);
    break;
  case IR_DEL:
    if (!n->c || n->c > HUZ_SMALL_MAX) bad(c, at, "DEL of %u bytes", n->c);
    reads(c, at, n->a, T_PTR);
    break;
  case IR_CALL: {
    u32 na = n->c & 0xffff, nr = n->c >> 16;
    list(c, at, na + nr);
    for (u32 i = 0; i < na; i++) reads(c, at, e[i], ANY);
    for (u32 i = 0; i < nr; i++) sets(c, at, e[na + i], ANY);
    agree(c, at, n->a, e, na, e + na, NULL, nr);
    break;
  }
  case IR_RT: {
    u32 na = n->c & 0xffff, nr = n->c >> 16;
    if (n->a >= CFUN && n->a - CFUN < g_ncfuns) {
      const CFun *x = &g_cfuns[n->a - CFUN];
      if (na != x->nargs || nr != (x->result != T_COUNT))
        bad(c, at, "%u arguments and %u results, but %s has %u", na, nr, x->name, x->nargs);
      list(c, at, na + nr);
      for (u32 i = 0; i < na; i++) reads(c, at, e[i], x->arg[i] < T_PTR ? INT_BOOL : x->arg[i]);
      if (nr) sets(c, at, e[na], x->result);
      break;
    }
    if (n->a >= RT_COUNT) bad(c, at, "there is no runtime function %u", n->a);
    const char *args = SIG[n->a].args, *res = SIG[n->a].res;
    if (na != strlen(args) || nr != strlen(res))
      bad(c, at, "%u arguments and %u results instead of %zu and %zu", na, nr, strlen(args), strlen(res));
    list(c, at, na + nr);
    for (u32 i = 0; i < na; i++) reads(c, at, e[i], args[i] == 'p' ? T_PTR : args[i] == 'd' ? T_F64 : INT_BOOL);
    for (u32 i = 0; i < nr; i++) sets(c, at, e[na + i], res[i] == 'p' ? T_PTR : res[i] == 'd' ? T_F64 : INT_BOOL);
    if (nr == 2 && e[na] == e[na + 1]) bad(c, at, "both results go to v%u", e[na]);
    break;
  }
  case IR_JNZ:
  case IR_JZ: reads(c, at, n->a, WORD); break;
  case IR_SWITCH:
    list(c, at, n->c);
    reads(c, at, n->a, ANY_INT);
    if (!n->c) bad(c, at, "a SWITCH without targets");
    break;
  case IR_RET:
    list(c, at, n->c);
    if (n->c != f->nrets) bad(c, at, "%u results instead of %u", n->c, f->nrets);
    for (u32 i = 0; i < n->c; i++) reads(c, at, e[i], f->rets[i]);
    break;
  case IR_PREFETCH: reads(c, at, n->a, T_PTR); break;
  }
}

// ---------------------------------------------------------------- the way of control
static bool ends(const Ins *n) { // control does not go on behind it
  return n->op == IR_JMP || n->op == IR_SWITCH || n->op == IR_RET || n->op == IR_TRAP ||
         (n->op == IR_RT && (n->a == RT_trap || n->a == RT_check_fail || n->a == RT_exit));
}

static u32 targets(const Check *c, const Ins *n, const u32 **t) { // the labels it can jump to
  *t = n->op == IR_JMP ? &n->a : n->op == IR_SWITCH ? c->f->extra + n->b : &n->c;
  return n->op == IR_SWITCH ? n->c : n->op == IR_JMP || n->op == IR_JCC || n->op == IR_JNZ || n->op == IR_JZ;
}

static void find_blocks(Check *c) {
  const IrFunc *f = c->f;
  u32 nedges = 0, open = 0, *block_at = calloc(f->ncode + 1, sizeof *block_at);
  const u32 *t;
  c->where = malloc((f->nlabels + 1) * sizeof(u32));
  memset(c->where, 0xff, (f->nlabels + 1) * sizeof(u32));
  c->blocks = calloc(f->ncode + 1, sizeof *c->blocks);
  c->loops = calloc(f->ncode + 1, sizeof *c->loops);
  c->loops[0] = (Region){0, f->ncode, 0};
  c->nloops = 1;
  for (u32 i = 0; i < f->ncode; i++) {
    const Ins *n = &f->code[i];
    if (n->op == IR_LABEL) {
      if (n->a >= f->nlabels) bad(c, i, "there is no label L%u", n->a);
      if (c->where[n->a] != NONE) bad(c, i, "L%u is also at instruction %u", n->a, c->where[n->a]);
      c->where[n->a] = i;
    }
    if (n->op == IR_LOOP) {
      c->loops[c->nloops] = (Region){i, NONE, open};
      open = c->nloops++;
    }
    if (!i || n->op == IR_LABEL || n->op == IR_LOOP || n->op == IR_ENDLOOP || ends(n - 1) || targets(c, n - 1, &t)) {
      c->blocks[c->nblocks++] = (Block){.from = i, .loop = open, .falls = true};
      block_at[i] = c->nblocks;
    }
    Block *b = &c->blocks[c->nblocks - 1];
    b->to = i + 1;
    b->falls = !ends(n);
    nedges += targets(c, n, &t) + 1;
    if (n->op == IR_ENDLOOP) {
      if (!open) bad(c, i, "ENDLOOP without LOOP");
      c->loops[open].end = i;
      open = c->loops[open].up;
    }
  }
  if (open) bad(c, c->loops[open].start, "LOOP without ENDLOOP");
  if (!c->nblocks) bad(c, 0, "no code");
  c->edges = malloc((nedges + 1) * sizeof *c->edges);
  nedges = 0;
  for (u32 k = 0; k < c->nblocks; k++) {
    Block *b = &c->blocks[k];
    u32 at = b->to - 1, nt = targets(c, &f->code[at], &t);
    b->first_edge = nedges;
    for (u32 j = 0; j < nt; j++) {
      if (t[j] >= f->nlabels || c->where[t[j]] == NONE) bad(c, at, "it jumps to L%u, which is nowhere", t[j]);
      u32 to = c->where[t[j]], in = c->blocks[block_at[to] - 1].loop, out = b->loop;
      if (to <= at && (!b->loop || to < c->loops[b->loop].start))
        bad(c, at, "it jumps back to L%u, out of the innermost loop around it", t[j]);
      while (out > in) out = c->loops[out].up; // loops have higher numbers than those around them
      if (out != in) bad(c, at, "it jumps to L%u, in the middle of a loop that it is not in", t[j]);
      c->edges[nedges++] = block_at[to] - 1;
    }
    if (b->falls) {
      if (k + 1 == c->nblocks) continue; // see below
      c->edges[nedges++] = k + 1;
    }
    b->nedges = nedges - b->first_edge;
  }
  free(block_at);
}

// ---------------------------------------------------------------- registers on every way
// Only registers that are read in a block before they are set there have a number here, and so a bit. This looks at
// those whose bits are in the words from `at` on.
typedef struct {
  u32 *number, *first; // by register: its number or 0; where it is set first, + 1 (0: a parameter)
  u32 at, words;
} Slice;

static bool bit(const Slice *s, u32 r, u32 *w, u64 *m) {
  u32 n = s->number[r];
  *w = n / 64 - s->at, *m = 1ull << n % 64;
  return n && *w < s->words;
}

static void check_slice(Check *c, const Slice *s) {
  const IrFunc *f = c->f;
  u32 words = s->words, w;
  u64 m, *bits = calloc((size_t)c->nblocks * 4 * words, 8);
#define SET(k, what) (bits + ((size_t)(k) * 4 + (what)) * words)

  enum { READ, SETS, HAVE, NEED }; // by block: read before set, set, set on every way to here, needed from here on

  for (u32 k = 0; k < c->nblocks; k++) {
    u64 *rd = SET(k, READ), *st = SET(k, SETS);
    for (u32 i = c->blocks[k].from; i < c->blocks[k].to; i++) {
      look(c, i);
      for (u32 j = 0; j < c->nregs; j++) {
        if (!bit(s, c->regs[j].reg, &w, &m)) continue;
        if (c->regs[j].set)
          st[w] |= m;
        else if (!(st[w] & m))
          rd[w] |= m;
      }
    }
    memset(SET(k, HAVE), k ? 0xff : 0, words * 8);
  }
  for (u32 i = 0; i < f->nparams; i++)
    if (bit(s, f->params[i], &w, &m)) SET(0, HAVE)[w] |= m;
  c->blocks[0].live = true;
  for (bool again = true; again;) {
    again = false;
    for (u32 k = 0; k < c->nblocks; k++) {
      Block *b = &c->blocks[k];
      u64 *have = SET(k, HAVE), *st = SET(k, SETS);
      if (!b->live) continue;
      for (u32 j = 0; j < b->nedges; j++) {
        u32 to = c->edges[b->first_edge + j];
        u64 *h = SET(to, HAVE);
        bool less = !c->blocks[to].live;
        c->blocks[to].live = true;
        for (w = 0; w < words; w++) {
          u64 v = h[w] & (have[w] | st[w]);
          less |= v != h[w];
          h[w] = v;
        }
        again |= less && to <= k;
      }
    }
  }
  for (u32 k = 0; k < c->nblocks; k++) {
    bool miss = false;
    for (w = 0; w < words; w++) miss |= (SET(k, READ)[w] & ~SET(k, HAVE)[w]) != 0;
    if (!miss || !c->blocks[k].live) continue;
    for (u32 i = c->blocks[k].from; i < c->blocks[k].to; i++) {
      look(c, i);
      for (u32 j = 0; j < c->nregs; j++) {
        u32 r = c->regs[j].reg;
        if (bit(s, r, &w, &m) && SET(k, READ)[w] & ~SET(k, HAVE)[w] & m)
          bad(c, i,
              s->first[r] == NONE ? "v%u is read, but never set"
                                  : "v%u is read, but not set on every way to here (first at instruction %u)",
              r, s->first[r] - 1);
      }
    }
  }
  for (bool again = true; again;) {
    again = false;
    for (u32 k = c->nblocks; k-- > 0;) {
      Block *b = &c->blocks[k];
      u64 *need = SET(k, NEED), *st = SET(k, SETS), *rd = SET(k, READ);
      for (w = 0; w < words; w++) {
        u64 v = 0;
        for (u32 j = 0; j < b->nedges; j++) v |= SET(c->edges[b->first_edge + j], NEED)[w];
        v = rd[w] | (v & ~st[w]);
        if (v != need[w]) {
          need[w] = v;
          again = true;
        }
      }
    }
  }
  for (u32 k = 0; k < c->nblocks; k++) {
    Block *b = &c->blocks[k];
    for (u32 j = 0; b->live && j < b->nedges; j++) {
      u32 to = c->edges[b->first_edge + j], start = c->loops[b->loop].start;
      if (to > k) continue;
      for (u32 r = 1; r < f->nvreg; r++)
        if (bit(s, r, &w, &m) && SET(to, NEED)[w] & m && s->first[r] > start)
          bad(c, b->to - 1, "v%u is first set inside the loop (instruction %u), but keeps its value for the next round",
              r, s->first[r] - 1);
    }
  }
#undef SET
  free(bits);
}

static void check_ways(Check *c) {
  const IrFunc *f = c->f;
  u32 *stamp = calloc(f->nvreg, sizeof *stamp), n = 0;
  Slice s = {.number = calloc(f->nvreg, sizeof *s.number), .first = malloc(f->nvreg * sizeof *s.first)};
  memset(s.first, 0xff, f->nvreg * sizeof *s.first);
  for (u32 k = 0; k < c->nblocks; k++)
    for (u32 i = c->blocks[k].from; i < c->blocks[k].to; i++) {
      look(c, i);
      for (u32 j = 0; j < c->nregs; j++) {
        u32 r = c->regs[j].reg;
        if (c->regs[j].set) {
          stamp[r] = k + 1;
          if (s.first[r] == NONE) s.first[r] = i + 1;
        } else if (stamp[r] != k + 1 && !s.number[r])
          s.number[r] = ++n;
      }
    }
  for (u32 i = 0; i < f->nparams; i++) {
    u32 r = f->params[i];
    if (!r || r >= f->nvreg) bad(c, 0, "parameter %u is v%u, which is not a register", i, r);
    if (s.first[r] == 0) bad(c, 0, "v%u is two parameters", r);
    s.first[r] = 0;
  }
  // in slices: all at once, a function with ten thousand blocks and registers would take a gigabyte
  for (; s.at <= n / 64; s.at += s.words) {
    s.words = n / 64 + 1 - s.at < 64 ? n / 64 + 1 - s.at : 64;
    check_slice(c, &s);
  }
  const Block *last = &c->blocks[c->nblocks - 1];
  if (last->live && last->falls) bad(c, f->ncode - 1, "control runs off the end");
  free(stamp);
  free(s.number);
  free(s.first);
}

void ir_check(const IrFunc *f) {
  Check c = {.f = f};
  for (u32 r = 1; r < f->nvreg; r++)
    if (f->vty[r] >= T_COUNT) bad(&c, 0, "v%u has no type", r);
  find_blocks(&c);
  check_ways(&c);
  if (f->index) agree(&c, 0, f->index, f->params, f->nparams, NULL, f->rets, f->nrets);
  free(c.regs);
  free(c.where);
  free(c.blocks);
  free(c.loops);
  free(c.edges);
}
#endif
