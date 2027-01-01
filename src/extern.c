// extern.c - functions that huz does not compile: their declaration, which types can cross, and the call.
//
//   extern "sqlite3"                                  # several functions of one library
//     fun sqlite3_close(db: ptr?) i32
//     fun version() str? = "sqlite3_libversion"       # under a name of our own
//   extern "c" fun getpid() i32                       # one alone
//
// Each of them becomes a declaration of its own (D_FUN) that has an Extern. Functions of a library in C are called as C
// calls them (see CFun in ir.h) and are found when the program starts (rt_extern.h). The library "huz" is the runtime:
// only files of huz's own library may use it, and the types must be those that HUZ_RT in rt.h gives the function.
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
  f->ext->fixed = UINT32_MAX;
  return f;
}

static bool is_huz(const Extern *x) { return x->lib_len == 3 && !memcmp(x->lib, "huz", 3); }

static void library_name(Diags *dg, const Decl *d, const Extern *x, u32 col) {
  const char *wrong = is_huz(x) ? of_huz(d->m) ? NULL : "extern \"huz\" is only for the files of huz's own library"
                      : x->lib_len == 2 && !memcmp(x->lib, "js", 2)
                          ? "functions of a web page can only be called by programs that run in one"
                      : x->lib_len > 250                 ? "the name of this library is too long"
                      : memchr(x->lib, '\\', x->lib_len) ? "write / between the folders, on every system"
                                                         : NULL;
  if (wrong) fail_at(dg, d->m, d->line, col, "%s", wrong);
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
  library_name(dg, d, &from, col);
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

// ---------------------------------------------------------------- which types can cross to a library in C
static bool is_number(const Type *t) { return t->kind == TY_INT || t->kind == TY_FLOAT || t->kind == TY_BOOL; }

static bool maybe_null(const Type *t) { return t->kind == TY_OPT && t->elem->kind == TY_PTR; }

static const char *text(const char *s, size_t n) {
  char *c = calloc(1, n + 1);
  return memcpy(c, s, n);
}

// What C gets for a parameter of this type. T_COUNT: it cannot take it, and *why says more
static int to_c(const Type *t, int mode, const char **why) {
  *why = "; numbers, bool, ptr and ptr? can cross";
  if (mode == M_MUT) {
    if (is_number(t) || maybe_null(t)) return T_PTR;
    if (t->kind == TY_PTR) *why = ", because C could put a null there; write ptr?";
  } else if (mode == M_READ) {
    if (is_number(t)) return t->ir;
    if (t->kind == TY_PTR || maybe_null(t)) return T_PTR;
  } else
    *why = ", because C does not know how to release it; leave out own";
  return T_COUNT;
}

static int from_c(const Type *t, const char **why) {
  *why = "; nothing, a number, bool, ptr and ptr? can come back";
  if (t->kind == TY_FLOAT) return t->ir;
  if (is_number(t)) return T_I64;
  return t->kind == TY_PTR || maybe_null(t) ? T_PTR : T_COUNT;
}

// These take a changing number of arguments, which some systems pass in another way. Nothing else would say so.
static bool takes_more(const char *name) {
  static const char *const NAMES[] = {"printf", "fprintf", "sprintf", "snprintf", "asprintf", "dprintf",  "scanf",
                                      "fscanf", "sscanf",  "open",    "openat",   "fcntl",    "ioctl",    "execl",
                                      "execle", "execlp",  "semctl",  "sem_open", "syscall",  "syslog",   "err",
                                      "errx",   "warn",    "warnx",   "wprintf",  "fwprintf", "swprintf", "wscanf",
                                      "ulimit", "fwscanf", "swscanf"};
  for (size_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++)
    if (!strcmp(name, NAMES[i])) return true;
  return false;
}

static void check_c(Diags *dg, Decl *d) {
  Extern *x = d->ext;
  const char *why, *file = os_file_name(d->m->path);
  CFun f = {.lib = text(x->lib, x->lib_len), .name = text(x->name->s, x->name->len), .nargs = (u8)d->nparams};
  f.folder =
      memchr(x->lib, '/', x->lib_len) ? file == d->m->path ? "." : text(d->m->path, (size_t)(file - d->m->path)) : "";
  f.more = x->fixed != UINT32_MAX;
  f.nfixed = f.more ? (u8)x->fixed : f.nargs;
  for (u32 i = 0; i < d->nparams; i++) {
    const Param *p = &d->params[i];
    int ty = to_c(p->ty, p->mode, &why);
    if (ty == T_COUNT) fail_at(dg, d->m, p->line, p->col, "C cannot take %s%s", ty_name(p->ty), why);
    if (i >= f.nfixed) ty = ty == T_F32 ? T_F64 : ty_size(ty) < 4 ? T_I32 : ty; // as C does it
    f.arg[i] = (u8)ty;
  }
  f.result = (u8)(d->ret->kind == TY_VOID ? T_COUNT : from_c(d->ret, &why));
  if (f.result == T_COUNT && d->ret->kind != TY_VOID)
    fail_at(dg, d->m, d->line, d->col, "C cannot give back %s%s", ty_name(d->ret), why);
  if (!f.more && !strcmp(f.lib, "c") && takes_more(f.name))
    fail_at(dg, d->m, d->line, d->col, "%s takes more arguments in C than it names; write .. where they start", f.name);
  if (!(g_ncfuns & (g_ncfuns - 1))) g_cfuns = realloc(g_cfuns, (g_ncfuns ? g_ncfuns * 2 : 1) * sizeof f);
  x->id = CFUN + g_ncfuns;
  g_cfuns[g_ncfuns++] = f;
}

// ---------------------------------------------------------------- which types can cross to the runtime
static const struct {
  const char *name, *res, *args;
} RTS[] = {

#define X(n, r, a) {#n, r, a},
    HUZ_RT(X)
#undef X
};

static bool is_text(const Sym *s, const char *text) { return s->len == strlen(text) && !memcmp(s->s, text, s->len); }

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
  if (!is_huz(x)) {
    check_c(dg, d);
    return;
  }
  if (x->fixed != UINT32_MAX) fail_at(dg, d->m, d->line, d->col, "the runtime has no function with ..");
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
  for (x->id = 0; x->id < RT_COUNT && !is_text(x->name, RTS[x->id].name);) x->id++;
  if (x->id == RT_COUNT)
    fail_at(dg, d->m, d->line, d->col, "the runtime has no function %.*s (see HUZ_RT in src/rt.h)", SV(x->name));
  if (strcmp(args, RTS[x->id].args) || strcmp(res, RTS[x->id].res))
    fail_at(dg, d->m, d->line, d->col, "%.*s is \"%s\" -> \"%s\" in src/rt.h, but \"%s\" -> \"%s\" here", SV(x->name),
            RTS[x->id].args, RTS[x->id].res, args, res);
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

static u32 cast(Lower *L, u32 r, int from, int to, int fl) { // from and to are IrTy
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

static u32 from_cell(Lower *L, u32 cell, int ty) { // what it holds now, and the end of it
  u32 r = vr(L, ty == T_BOOL ? T_U8 : ty);         // what was written there may be another number than 0 and 1
  emit(L, IR_LD, L->vty.p[r], r, cell, 0, 0);
  cell_free(L, cell);
  return ty == T_BOOL ? truth(L, r, T_U8) : r;
}

static Val c_result(Lower *L, Type *t, u32 res) {
  u32 *r = regs(L, 1);
  r[0] = t->kind == TY_BOOL  ? truth(L, cast(L, res, T_I64, T_U8, F_WRAP), T_U8)
         : t->kind == TY_INT ? cast(L, res, T_I64, t->ir, F_WRAP)
                             : res;
  if (t->kind == TY_PTR) {
    u32 null = vr(L, T_BOOL);
    Ins *i = emit(L, IR_CMP, T_PTR, null, res, 0, 0);
    i->x = CC_EQ;
    i->fl = F_IMM;
    emit(L, IR_TRAPIF, 0, 0, null, 0, TRAP_NULL);
  }
  return vreg_val(t, r);
}

Val extern_call(Lower *L, Decl *d, Val *v) {
  const u32 id = d->ext->id;
  CFun *c = id >= CFUN ? &g_cfuns[id - CFUN] : NULL;
  u32 args[2 * MOST], na = 0, cells[MOST], res[2], nr = 0;
  for (u32 i = 0; i < d->nparams; i++) {
    const Type *t = d->params[i].ty;
    u32 *r = to_regs(L, &v[i]);
    if (d->params[i].mode == M_MUT && !has_buffer(t)) {
      args[na++] = cells[i] = cell_new(L);
      emit(L, IR_ST, t->comps[0].ty, 0, cells[i], r[0], 0);
    } else if (t->kind == TY_FLOAT && t->ir == T_F32 && (!c || i >= c->nfixed)) // they take only f64
      args[na++] = cast(L, r[0], T_F32, T_F64, 0);
    else
      args[na++] = r[0];
    if (has_buffer(t)) args[na++] = r[1];
  }
  if (!c)
    for (const char *l = RTS[id].res; *l; l++) res[nr++] = vr(L, *l == 'p' ? T_PTR : *l == 'd' ? T_F64 : T_I64);
  else if (c->result != T_COUNT)
    res[nr++] = vr(L, c->result);
  call_ir(L, IR_RT, id, args, na, res, nr);
  if (c && L->reach && !L->dry) atomic_store_explicit(&c->used, true, memory_order_relaxed);
  for (u32 i = 0; i < d->nparams; i++) {
    const Type *t = d->params[i].ty;
    if (d->params[i].mode != M_MUT || has_buffer(t)) continue;
    u32 now = from_cell(L, cells[i], t->comps[0].ty);
    store(L, &v[i], &now);
  }
  Type *t = d->ret, *e = t->kind == TY_OPT ? t->elem : t;
  ty_need(t);
  if (!nr) return (Val){.ty = ty_void, .cat = C_VOID, .root = -1};
  if (c) return c_result(L, t, res[0]);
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

// ---------------------------------------------------------------- the list of functions to find
static char *slashes(char *path) {
  for (char *c = path; *c; c++)
    if (*c == '\\') *c = '/';
  return path;
}

// The way from one folder to another: both as the system names them in full
static const char *way(const char *from, const char *to) {
  size_t same = 0; // so much of both is the same, up to the end of a folder's name
  for (size_t i = 0;; i++) {
    if ((!from[i] || from[i] == '/') && (!to[i] || to[i] == '/')) same = i;
    if (!from[i] || from[i] != to[i]) break;
  }
  u32 up = 0;
  for (const char *c = from + same; *c; c++) up += *c == '/' && c[1];
  char *s = calloc(1, up * 3 + strlen(to) + 2), *p = s;
  for (; up; up--) p = (char *)memcpy(p, "../", 3) + 3;
  strcpy(p, to[same] ? to + same + 1 : ".");
  return s;
}

u64 extern_list(const char *out, u64 *size) {
  u32 cap = 1 << 12, n = 4;
  bool any = false;
  char *b = malloc(cap), here[4096] = ".";
  if (out) snprintf(here, sizeof here, "%.*s", (int)(os_file_name(out) - out), out);
  char *to = os_full_path(*here ? here : ".");
  for (u32 i = 0; i < g_ncfuns; i++) {
    const CFun *f = &g_cfuns[i];
    const bool used = atomic_load(&f->used);
    const char *folder = f->folder;
    if (used && *folder) { // a program that is written finds it wherever both are moved to together
      char *full = os_full_path(folder);
      folder = !full ? "." : out && to ? way(slashes(to), slashes(full)) : slashes(full);
    }
    const u32 need = (u32)(strlen(f->lib) + strlen(folder) + strlen(f->name) + 3);
    if (n + need > cap) b = realloc(b, cap = (n + need) * 2);
    any |= used;
    if (used)
      n += (u32)snprintf(b + n, need, "%s%c%s%c%s", f->lib, 0, folder, 0, f->name) + 1;
    else
      b[n++] = 0;
  }
  memcpy(b, &g_ncfuns, 4);
  const u64 at = any ? data_add(b, n, 1) : 0;
  g_calls_c = any;
  *size = at ? n : 0;
  free(b);
  return at;
}
