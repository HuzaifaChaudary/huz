// extern.c - functions that huz does not compile: their declaration, which types can cross, and the call.
//
//   extern "huz"                                      # several functions of one library
//     fun find(text: str, part: str) int = "str_find" # under a name of our own
//   extern "huz" fun exit(code: int)                  # one alone
//
// Each of them becomes a declaration of its own (D_FUN) that has an Extern. The library "huz" is the runtime: only
// files of huz's own library may use it, and the types must be those that HUZ_RT in rt.h gives the function.
#include "lower.h"
#include <unistd.h>

enum { MOST = 32 }; // parameters, as in calls of functions of huz

// ---------------------------------------------------------------- the declaration
static bool word(const char *p, const char *w) {
  const size_t n = strlen(w);
  const char c = p[n];
  return !memcmp(p, w, n) && !((c | 32) >= 'a' && (c | 32) <= 'z') && !(c >= '0' && c <= '9') && c != '_';
}

// Only the quote behind it makes extern a word of the language, so that old programs may use it as a name
bool extern_starts(const char *p) { return word(p, "extern") && p[6 + strspn(p + 6, " ")] == '"'; }

// Over the rest of a line to its end. depth: how many brackets are open.
static const char *over_line(const char *p, const char *end, int *depth) {
  for (; p < end && *p != '\n'; p++) {
    if (*p == '#') {
      while (p < end && *p != '\n') p++;
      break;
    }
    if (*p == '"') {
      for (p++; p < end && *p != '"' && *p != '\n'; p++) p += *p == '\\' && p[1] != '\n';
      if (*p != '"') break;
    } else if (*p == '\'' && p[1] == '\\' && p[2] && p[3] == '\'')
      p += 3;
    else if (*p == '\'' && p[1] && p[2] == '\'')
      p += 2;
    *depth += (*p == '(' || *p == '[' || *p == '{') - (*p == ')' || *p == ']' || *p == '}');
  }
  return p < end ? p : end;
}

// A file that belongs to huz: it is part of the compiler, or lies in a folder named lib of huz's repository, which is
// known by one of its source files. Many other projects have a folder of that name.
static bool of_huz(const Module *m) {
  const int dir = (int)(os_file_name(m->path) - m->path) - 4; // what stands before lib/
  if (m->lib) return true;
  if (dir < 0 || memcmp(m->path + dir, "lib", 3) || (dir && !strchr("/\\", m->path[dir - 1]))) return false;
  for (int up = 0; up <= 6; up += 3) { // lib/ itself, or tests/lang/lib/
    char path[4096];
    const int n = snprintf(path, sizeof path, "%.*s%.*ssrc/extern.c", dir, m->path, up, "../../");
    if (n < (int)sizeof path && !access(path, R_OK)) return true;
  }
  return false;
}

static Decl *one_function(const Extern *from, Decl *d, u32 pos, u32 line) {
  Decl *f = new_decl(D_FUN, d->m, pos, line);
  f->end = d->end;
  f->ext = malloc(sizeof *f->ext);
  *f->ext = *from;
  return f;
}

void extern_split(Diags *dg, Decl *d) {
  Module *m = d->m;
  const char *s = m->src, *end = s + d->end, *p = s + d->pos + 6, *start = s + d->pos;
  p += strspn(p, " ") + 1;
  Extern from = {.lib = p};
  while (p < end && *p != '"' && *p != '\n') p++;
  from.lib_len = (u32)(p - from.lib);
  const u32 col = (u32)(from.lib - start);
  if (*p != '"' || !from.lib_len) fail_at(dg, m, d->line, col, "expected the name of a library in quotes");
  const bool huz = from.lib_len == 3 && !memcmp(from.lib, "huz", 3);
  if (!huz) fail_at(dg, m, d->line, col, "extern works only with \"huz\" so far");
  if (!of_huz(m)) fail_at(dg, m, d->line, col, "extern \"huz\" is only for the files of huz's own library");
  p++;
  p += strspn(p, " ");
  if (word(p, "fun")) {
    one_function(&from, d, (u32)(p - s), d->line);
    return;
  }
  if (*p != '\n' && *p != '\r' && *p != '#')
    fail_at(dg, m, d->line, (u32)(p - start) + 1, "expected 'fun', or a new line and an indented list of functions");
  Decl *f = NULL;
  int depth = 0;
  u32 line = d->line, indent = 0;
  for (p = over_line(p, end, &depth); p < end; p = over_line(p, end, &depth)) { // p is at the end of a line
    const char *from_left = ++p;
    line++;
    p += strspn(p, " ");
    const u32 in = (u32)(p - from_left);
    if (p >= end || *p == '\n' || *p == '\r' || *p == '#' || depth > 0) continue;
    if (!indent) indent = in;
    if (in > indent) continue; // parameters on a line of their own
    if (in < indent) fail_at(dg, m, line, in + 1, "this indentation matches no open block");
    if (!word(p, "fun"))
      fail_at(dg, m, line, in + 1, "expected 'fun' and a function of %.*s", (int)from.lib_len, from.lib);
    if (f) f->end = (u32)(from_left - s);
    f = one_function(&from, d, (u32)(p - s), line);
  }
  if (!f) fail_at(dg, m, d->line, d->col, "expected an indented list of functions");
}

// Behind the types: nothing, or = and its name in the library
void extern_rest(Diags *dg, Toks *tk, Arena *syms, Decl *d) {
  Extern *x = d->ext;
  x->name = d->name;
  if (d->ntparams) fail_at(dg, d->m, d->line, d->col, "a function of another library has no type parameters");
  if (d->nparams > MOST) fail_at(dg, d->m, d->line, d->col, "a function of another library has at most 32 parameters");
  lex(tk, dg, syms, d->m, d->body, d->end, d->body_line, false);
  const Tok *t = tk->p;
  if (t->k == TK_ASSIGN && t[1].k == TK_STR) {
    const char *name = d->m->src + t[1].pos;
    const u32 n = t[1].len;
    if (n != strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$") || !n)
      fail_at(dg, d->m, t[1].line, t[1].col, "expected the name of a function in quotes");
    x->name = sym_intern(syms, name, n, sym_hash(name, n));
    t += 2;
  }
  if (t->k == TK_NL) t++;
  if (t->k != TK_EOF)
    fail_at(dg, d->m, t->line, t->col, "expected the end of the line: this function has its body in its library");
}

// ---------------------------------------------------------------- which types can cross
static const struct {
  const char *name, *res, *args;
} RTS[] = {

#define X(n, r, a) {#n, r, a},
    HUZ_RT(X)
#undef X
};

static bool is_text(const Sym *s, const char *text) { return s->len == strlen(text) && !memcmp(s->s, text, s->len); }

static bool is_number(const Type *t) { return t->kind == TY_INT || t->kind == TY_FLOAT || t->kind == TY_BOOL; }

static bool has_buffer(const Type *t) { return t->kind == TY_STR || t->kind == TY_LIST; }

// The letters of HUZ_RT for an argument of this type, or NULL
static const char *arg_letters(const Type *t, int mode) {
  if (mode == M_MUT) return is_number(t) ? "p" : t->kind == TY_LIST ? "pi" : NULL;
  if (mode != M_READ) return NULL;
  return t->kind == TY_FLOAT ? "d" : is_number(t) ? "i" : has_buffer(t) ? "pi" : NULL;
}

static const char *result_letters(const Type *t) {
  switch (t->kind) {
  case TY_VOID: return "";
  case TY_INT:
  case TY_BOOL: return "i";
  case TY_FLOAT: return "d";
  case TY_STR:
  case TY_LIST: return "pi";
  case TY_OPT: return has_buffer(t->elem) ? "pi" : is_number(t->elem) ? "ii" : NULL;
  case TY_TUPLE:
    return t->nargs == 2 && result_letters(t->args[0]) && result_letters(t->args[1]) &&
                   !strcmp(result_letters(t->args[0]), "i") && !strcmp(result_letters(t->args[1]), "i")
               ? "ii"
               : NULL;
  default: return NULL;
  }
}

void extern_check(Diags *dg, Decl *d) {
  Extern *x = d->ext;
  char args[2 * MOST + 1]; // at most two letters for each
  u32 n = 0;
  for (u32 i = 0; i < d->nparams; i++) {
    const Param *p = &d->params[i];
    const char *l = arg_letters(p->ty, p->mode);
    if (!l)
      fail_at(dg, d->m, p->line, p->col, "the runtime cannot take %s%s",
              p->mode == M_MUT   ? "a changing "
              : p->mode == M_OWN ? "an own "
                                 : "",
              ty_name(p->ty));
    n += (u32)snprintf(args + n, sizeof args - n, "%s", l);
  }
  args[n] = 0;
  const char *res = result_letters(d->ret);
  if (!res) fail_at(dg, d->m, d->line, d->col, "the runtime cannot give back %s", ty_name(d->ret));
  for (x->rt = 0; x->rt < RT_COUNT && !is_text(x->name, RTS[x->rt].name);) x->rt++;
  if (x->rt == RT_COUNT)
    fail_at(dg, d->m, d->line, d->col, "the runtime has no function %.*s (see HUZ_RT in src/rt.h)", SV(x->name));
  if (strcmp(args, RTS[x->rt].args) || strcmp(res, RTS[x->rt].res))
    fail_at(dg, d->m, d->line, d->col, "%.*s is \"%s\" -> \"%s\" in src/rt.h, but \"%s\" -> \"%s\" here", SV(x->name),
            RTS[x->rt].args, RTS[x->rt].res, args, res);
}

// ---------------------------------------------------------------- the call
enum { CELL = 16 }; // bytes of the block that holds a number while other code may change it

static u32 cell_new(Lower *L) {
  u32 p = vr(L, T_PTR);
  if (CELL <= HUZ_SMALL_MAX)
    emit(L, IR_NEW, T_PTR, p, 0, 0, CELL);
  else {
    u32 n = iconst(L, T_I64, CELL);
    call_ir(L, IR_RT, RT_alloc, &n, 1, &p, 1);
  }
  return p;
}

static void cell_free(Lower *L, u32 p) {
  if (CELL <= HUZ_SMALL_MAX)
    emit(L, IR_DEL, 0, 0, p, 0, CELL);
  else
    rt0(L, RT_free, 2, p, iconst(L, T_I64, CELL));
}

static u32 truth(Lower *L, u32 r, int ty) { // a bool from a number that is 0 if it is false
  u32 d = vr(L, T_BOOL);
  Ins *i = emit(L, IR_CMP, ty, d, r, 0, 0);
  i->x = CC_NE;
  i->fl = F_IMM;
  return d;
}

static u32 cast(Lower *L, u32 r, int from, int to, int fl) {
  if (from == to) return r;
  u32 d = vr(L, to);
  Ins *i = emit(L, IR_CAST, to, d, r, 0, 0);
  i->x = (u8)from;
  i->fl = (u8)fl;
  return d;
}

// A number that the runtime gave back in 64 bits. Only those that the type has count.
static u32 narrow(Lower *L, u32 r, const Type *t) {
  if (t->kind == TY_BOOL) return truth(L, r, T_I64);
  if (t->kind == TY_FLOAT) { // the bits of an f64
    u32 d = vr(L, T_F64);
    emit(L, IR_BITS, T_F64, d, r, 0, 0)->x = T_I64;
    return cast(L, d, T_F64, t->ir, 0);
  }
  return cast(L, r, T_I64, t->ir, F_WRAP);
}

Val extern_call(Lower *L, Decl *d, Val *v) {
  const Extern *x = d->ext;
  u32 args[2 * MOST], na = 0, cells[MOST], res[2], nr = 0;
  for (u32 i = 0; i < d->nparams; i++) {
    const Type *t = d->params[i].ty;
    u32 *r = to_regs(L, &v[i]);
    if (d->params[i].mode == M_MUT && is_number(t)) {
      args[na++] = cells[i] = cell_new(L);
      emit(L, IR_ST, t->ir, 0, cells[i], r[0], 0);
    } else
      args[na++] = t->ir == T_F32 && t->kind == TY_FLOAT ? cast(L, r[0], T_F32, T_F64, 0) : r[0];
    if (has_buffer(t)) args[na++] = r[1];
  }
  for (const char *l = RTS[x->rt].res; *l; l++) res[nr++] = vr(L, *l == 'p' ? T_PTR : *l == 'd' ? T_F64 : T_I64);
  call_ir(L, IR_RT, x->rt, args, na, res, nr);
  for (u32 i = 0; i < d->nparams; i++) {
    const Type *t = d->params[i].ty;
    if (d->params[i].mode != M_MUT || !is_number(t)) continue;
    u32 now = vr(L, t->ir);
    emit(L, IR_LD, t->ir, now, cells[i], 0, 0);
    cell_free(L, cells[i]);
    store(L, &v[i], &now);
  }
  Type *t = d->ret, *e = t->kind == TY_OPT ? t->elem : t;
  ty_need(t);
  if (!nr) return (Val){.ty = ty_void, .cat = C_VOID, .root = -1};
  u32 *r = regs(L, 3);
  if (has_buffer(e)) { // a block that now is ours and has exactly the bytes that are in use. Null: none
    r[0] = res[0];
    r[1] = r[2] = res[1];
    if (e == t) vec_push(&L->lens, res[1]);
  } else if (t->kind == TY_TUPLE) {
    r[0] = narrow(L, res[0], t->args[0]);
    r[1] = narrow(L, res[1], t->args[1]);
  } else if (t->kind == TY_OPT) {
    r[0] = narrow(L, res[0], e);
    r[1] = truth(L, res[1], T_I64);
  } else
    r[0] = t->kind == TY_FLOAT ? cast(L, res[0], T_F64, t->ir, 0) : narrow(L, res[0], t);
  Val o = vreg_val(t, r);
  if (!t->pod) add_tmp(L, &o);
  return o;
}
