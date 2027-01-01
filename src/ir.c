// ir.c - names and a readable dump of the IR, for debugging and tests.
#include "ir.h"
#include "rt.h"
#include <stdio.h>
#include <string.h>

static const char *OP[] = {
#define X(n) #n,
    IR_OPS(X)
#undef X
};
static const char *TY[T_COUNT] = {"i64", "u64", "i32", "u32", "i16", "u16", "i8", "u8", "bool", "ptr", "f64", "f32"};
static const char *CC[] = {"==", "!=", "<", "<=", ">", ">="};
static const char *RTN[] = {
#define X(n, r, a) #n,
    HUZ_RT(X)
#undef X
};

const char *ir_op_name(int op) { return op >= 0 && op < IR_OP_COUNT ? OP[op] : "?"; }

const char *ir_ty_name(int ty) { return ty >= 0 && ty < T_COUNT ? TY[ty] : "?"; }

CFun *g_cfuns;
uint32_t g_ncfuns;

void ir_dump_func(const IrFunc *f, void *file) {
  FILE *o = file;
  fprintf(o, "fun %s(", f->name);
  for (uint32_t i = 0; i < f->nparams; i++)
    fprintf(o, "%sv%u:%s", i ? ", " : "", f->params[i], ir_ty_name(f->vty[f->params[i]]));
  fprintf(o, ") ->");
  for (uint32_t i = 0; i < f->nrets; i++) fprintf(o, " %s", ir_ty_name(f->rets[i]));
  fprintf(o, "\n");
  for (uint32_t i = 0; i < f->ncode; i++) {
    const Ins *n = &f->code[i];
    if (n->op == IR_LABEL) {
      fprintf(o, " L%u:\n", n->a);
      continue;
    }
    fprintf(o, "    ");
    if (n->dst && n->op != IR_GROW) fprintf(o, "v%u = ", n->dst);
    fprintf(o, "%s.%s", ir_op_name(n->op), ir_ty_name(n->ty));
    switch (n->op) {
    case IR_ICONST: fprintf(o, " %lld", (long long)((uint64_t)n->c << 32 | n->b)); break;
    case IR_FCONST: {
      uint64_t u = (uint64_t)n->c << 32 | n->b;
      double d;
      memcpy(&d, &u, 8);
      fprintf(o, " %.17g", d);
      break;
    }
    case IR_CALL:
    case IR_RT: {
      uint32_t na = n->c & 0xffff, nr = n->c >> 16;
      if (n->op == IR_RT)
        fprintf(o, " %s(", n->a < RT_COUNT ? RTN[n->a] : n->a - CFUN < g_ncfuns ? g_cfuns[n->a - CFUN].name : "?");
      else
        fprintf(o, " f%u(", n->a);
      for (uint32_t k = 0; k < na; k++) fprintf(o, "%sv%u", k ? ", " : "", f->extra[n->b + k]);
      fprintf(o, ")");
      for (uint32_t k = 0; k < nr; k++) fprintf(o, "%sv%u", k ? ", " : " -> ", f->extra[n->b + na + k]);
      break;
    }
    case IR_RET:
      for (uint32_t k = 0; k < n->c; k++) fprintf(o, " v%u", f->extra[n->b + k]);
      break;
    case IR_JMP: fprintf(o, " L%u", n->a); break;
    case IR_JNZ:
    case IR_JZ: fprintf(o, " v%u L%u", n->a, n->c); break;
    case IR_SWITCH:
      fprintf(o, " v%u [", n->a);
      for (uint32_t k = 0; k < n->c; k++) fprintf(o, " L%u", f->extra[n->b + k]);
      fprintf(o, " ]");
      break;
    case IR_CMP:
    case IR_JCC:
      fprintf(o, " v%u %s ", n->a, CC[n->x]);
      if (n->fl & F_IMM)
        fprintf(o, "%d", (int32_t)n->b);
      else
        fprintf(o, "v%u", n->b);
      if (n->op == IR_JCC) fprintf(o, " L%u", n->c);
      break;
    default:
      if (n->a) fprintf(o, " v%u", n->a);
      if (n->fl & F_IMM)
        fprintf(o, " #%d", (int32_t)n->b);
      else if (n->b)
        fprintf(o, " %u", n->b);
      if (n->c) fprintf(o, " %d", (int32_t)n->c);
    }
    if (n->fl & F_SAFE) fprintf(o, " safe");
    if (n->fl & F_NOT) fprintf(o, " not");
    if (n->fl & F_WRAP) fprintf(o, " wrap");
    if (n->fl & F_RELAX) fprintf(o, " relax");
    fprintf(o, "\n");
  }
}
