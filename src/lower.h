// lower.h - private to lower.c, expr.c and glue.c: from syntax tree to IR.
//
// Every value is a list of scalar registers. Ownership is checked on the way: each heap value has one
// owner, names may borrow from it, and the lender cannot change while a borrow is in scope.
#pragma once
#include "front.h"

typedef enum {
  C_VOID,
  C_INT,   // constant integer or bool; ty NULL = literal whose type is still open
  C_FLT,   // constant float; ty NULL = still open
  C_NONE,  // `none` without a type yet
  C_EMPTY, // `[]` or `{}` without a type yet
  C_STR,   // string literal: data offset i, length n
  C_REG,   // registers r[0 .. ncomp)
  C_MEM,   // memory at addr + off, or element idx of the array at addr
  C_MAYBE, // optional whose payload is at addr, or none if addr is 0
} Cat;

typedef struct Val {
  Type *ty;
  u8 cat;
  u8 ac;    // C_MEM: alias class of the memory itself
  u8 dc;    // alias class of what pointers stored in this value lead to; 0 = look at the variable
  bool var; // C_REG: the registers belong to a variable and may change later
  bool own; // an owned temporary: whoever stores it takes it over
  bool big; // C_INT without type: literal above INT64_MAX
  u32 tmp;  // 1 + index of the temporary this value is, or lives in
  u32 *r;   // C_REG
  u32 addr; // C_MEM
  u32 idx;  // C_MEM: index register, for elements that are one scalar
  i32 off;
  u32 *slots; // C_MEM: explicit offset per component (union payloads), every slot 8 bytes wide
  i32 root;   // variable this value borrows from, or -1
  u32 c0, cn; // which components of that variable
  u32 hfrom;  // holds older than this belong to the bindings this value was reached through
  i64 lo, hi; // range of an integer; for u64 hi == INT64_MAX means unknown

  union {
    i64 i;
    double f;
  };

  u32 n;
} Val;

static inline u32 comp_off(const Val *v, u32 i) { // C_MEM: where component i is, from addr on
  return (u32)(v->off + (i32)(v->slots ? v->slots[i] : v->ty->comps[i].off));
}

// The hidden list of a comprehension. If the loop knows how often it runs, all elements get their room before
// the first round.
typedef struct {
  u32 *r, at;
  i64 rounds;
  bool ready;
} Fill;

typedef enum { VM_OWN, VM_BORROW, VM_MUT /* `!` parameter */, VM_ALIAS /* `!` binding */, VM_ITER } VarMode;

typedef struct Var {
  Sym *name; // NULL for hidden temporaries
  Val at;
  u8 mode;
  bool moved;
  bool once;
  bool holds; // has an entry in holds
  u32 shadow; // what local_of[name] was before
  u32 line;   // where it was moved
  u32 *home;  // `!` payload of a kind in registers: the slots that get its value when the scope ends
  bool moves; // a borrowing name that is set again: it has its own registers and holds all of root
  Fill *fill; // the hidden list of a comprehension
} Var;

typedef struct {
  i32 root;
  u32 c0, cn;
  Sym *by;
} Hold;

typedef struct {
  Type *ty;
  u32 *r;
  bool live;
} Tmp;

typedef struct {
  u32 lab;
  u8 *st;
} Exit;

typedef struct {
  VEC(Exit) e;
} Exits; // branches that meet again

typedef struct Loop {
  struct Loop *up;
  u32 nvars, lcont;
  u8 *st; // which variables were moved when the loop started
  Exits *out;
} Loop;

// A key as the program names it: a variable in registers, a variable in memory, or a constant.
typedef struct {
  enum { KEY_REGS, KEY_MEM, KEY_INT, KEY_TEXT } how;

  u32 n, r[4];
  i64 i;
} KeyName;

typedef struct {
  u32 at, map[3], found[5];
  KeyName key;
} Looked;

struct Lower {
  Diags *d;
  Arena syms, a, *ir; // names; syntax tree and scratch; IR
  Arena irkeep;
  Toks toks;
  Module *m;
  FnInst *fi;
  TyCtx tc;
  VEC(Ins) code;
  VEC(u32) extra;
  VEC(u8) vty;
  VEC(u32) lens;    // registers for lengths and capacities, see IrFunc.lens
  VEC(u8) labref;   // by label: 1 if something jumps to it
  VEC(u32) labfrom; // by label: the first of these jumps, UINT32_MAX if there is none so far
  Looked looked[4]; // the last searches in maps, see looked_up
  u32 nlooked;
  VEC(Var) vars;
  VEC(Hold) holds;
  VEC(Tmp) tmps;
  u32 *local_of, *asg; // by Sym.id
  u32 *mark;           // by Sym.id: loop analysis
  u32 nsyms, epoch, markno;
  bool reach; // can control get here?
  bool fast;  // inside the fast copy of a loop
  bool noretarget;
  bool constant;  // the value of a constant is being computed
  bool homes;     // some variable has a home, see Var
  bool sized;     // some buffer has a size that is a number, see known_sizes
  u32 dead_loops; // loops that were left out because nothing gets there, so that their ends are too
  bool dry;       // this code cannot run and will be thrown away, only its types matter
  u32 line;
  Type *ret;
  u32 *mutp;
  u32 nmutp; // variables of `!` parameters
  Loop *loop;
  u32 nmoves; // counts variables moved away

  struct {
    u32 key, id;
  } acs[255];

  u32 nacs;
  u8 acp[256]; // union-find over alias classes
  IrFunc f;
};

#define AC_ANY 255 // Val.dc: may be any memory
#define err(L, n, ...) fail_at((L)->d, (L)->m, (n)->line, (n)->col, __VA_ARGS__)
#define SV(y) (int)(y)->len, (y)->s

// ---- lower.c
u32 vr(Lower *L, int ty);
u32 comp_reg(Lower *L, const Comp *c);
Ins *emit(Lower *L, int op, int ty, u32 dst, u32 a, u32 b, u32 c);
u32 new_label(Lower *L);
void label(Lower *L, u32 l);
void refer(Lower *L, u32 l);
void jmp(Lower *L, u32 l);
void jcc(Lower *L, int cc, int ty, u32 a, u32 b, u32 l, int fl);
void jcci(Lower *L, int cc, int ty, u32 a, i32 imm, u32 l, int fl);
void jnz(Lower *L, u32 a, u32 l, int fl);
void jz(Lower *L, u32 a, u32 l, int fl);
u32 iconst(Lower *L, int ty, i64 v);
u32 data_ptr(Lower *L, u32 at, u32 len, u32 align);
u32 fconst(Lower *L, int ty, double v);
u32 op2(Lower *L, int op, int ty, u32 a, u32 b, int fl);
u32 op2i(Lower *L, int op, int ty, u32 a, i32 imm, int fl);
void mov(Lower *L, int ty, u32 dst, u32 src);
u32 *regs(Lower *L, u32 n);
void call_ir(Lower *L, int op, u32 callee, const u32 *args, u32 na, const u32 *rets, u32 nr);
u32 rt1(Lower *L, int fn, int ty, u32 n, ...);              // one result
void rt0(Lower *L, int fn, u32 n, ...);                     // no result
void rt_grow(Lower *L, int fn, u32 p, u32 cap, u32 n, ...); // results go to p and cap

Val vreg_val(Type *t, u32 *r);
Val scalar_val(Lower *L, Type *t, u32 r);
Val int_val(Type *t, i64 v);
Val load_comp_range(Lower *L, Val *v, u32 c0, u32 n, Type *t); // part of a value
u32 *to_regs(Lower *L, Val *v);                                // all components in registers
u32 to_reg(Lower *L, Val *v);                                  // the only component
void store(Lower *L, Val *place, u32 *r);                      // raw write of all components
Val snapshot(Lower *L, Val v);                                 // independent of later changes to variables
Val coerce(Lower *L, Val v, Type *want, Node *n);
Val settle(Lower *L, Val v, Node *n); // give open literals their default type
bool whole_var(Lower *L, Val *v);
u32 *consume(Lower *L, Val *v, Node *n); // take ownership; returns registers
void type_range(Type *t, i64 *lo, i64 *hi);
void add_tmp(Lower *L, Val *v); // v is an owned temporary now
void flush_tmps(Lower *L, u32 from);
void hold(Lower *L, Val *v, Sym *by);
void check_free(Lower *L, Val *v, Node *n); // may v change now?
u8 alias_class(Lower *L, Val *list, bool deep);
void alias_merge(Lower *L, u8 a, u8 b);
void alias_escape(Lower *L, Val *a, Val *b); // the buffers of a may now belong to b
u32 declare(Lower *L, Sym *name, Val at, int mode, Node *n);
Var *find_var(Lower *L, Sym *s);
void scope_close(Lower *L, u32 nvars, u32 nholds);
void branch_exit(Lower *L, Exits *x);
void join(Lower *L, Exits *x);
void keep_tmps(Lower *L, u32 from);
void drop_live_tmps(Lower *L, u32 from, u32 except); // emit the drops, keep the bookkeeping
Type *lhs_type(Lower *L, Node *n); // type of a place expression without evaluating it; NULL if it is none
void pick(Lower *L, Node *n, Type *want, Val *dst);
Val own_var_regs(Lower *L, Val *v, u32 *r);
void for_stmt(Lower *L, Node *n, Fill *fill);
void fill_room(Lower *L, Fill *f, u32 rounds, i64 known);
void stmts(Lower *L, Node *n);
void block(Lower *L, Node *n); // statements in their own scope
void set_moved(Lower *L, const u8 *st);
u8 *moved_now(Lower *L);

// ---- expr.c
Val ex(Lower *L, Node *n, Type *want);    // any expression
Val ex_to(Lower *L, Node *n, Type *want); // converted to exactly `want`
Val place(Lower *L, Node *n, bool mut);
Val optional_place(Lower *L, Node *n); // where an expression lives, if it lives anywhere
Val unbox(Lower *L, Val *b);           // the place a box points to
void cond(Lower *L, Node *n, u32 lt, u32 lf, u32 fall);
Val arith(Lower *L, Node *n, int op, Val a, Val b);
Val default_value(Lower *L, Type *t, Node *n); // 0, "", [], {}, none
void say(Lower *L, Node *n);
void str_append(Lower *L, Val *dst, Node *n); // dst is a str place in registers
Decl *const_ready(Lower *L, Decl *d, Node *n);

// ---- extern.c
Val extern_call(Lower *L, Decl *d, Val *v); // v: its arguments

// ---- math.c
Decl *math_fun(int builtin);
double math_now(Decl *d, u32 fn, const double *x, u32 n);
Val none_of(Lower *L, Type *opt);
u32 is_some(Lower *L, Val *opt); // BOOL register
Val payload(Lower *L, Val *opt); // the value inside, as part of the same place
Val variant_field(Lower *L, Val *u, Variant *w, u32 i);
void write_home(Lower *L, Var *v);
void text_body(Lower *L, Type *t, u32 *r, Val *d); // helper: the text of a part, quoted; d NULL = standard output
u32 union_tag(Lower *L, Val *u);
bool same_expr(Node *a, Node *b);

Val protect(Lower *L, Val v, Node *later);                        // keep v valid while `later` is evaluated
Val seq(Lower *L, Type *t, Val *v, Node **at, u32 n, u32 *order); // record or tuple from its fields
bool fused(Lower *L, Node *n, int op, Val *x, Node *mul, Val *out);
Val mul_add(Lower *L, Node *n, int op, Val x, Val p, Val q);
Decl *named(Lower *L, Node *n);

// ---- ahead.c
typedef struct { // a loop whose rounds look up map entries
  Node *body;    // its statements
  Sym *iv;       // the name that counts the rounds, and its type
  Type *ty;
  Sym *item; // for item in list
  Val *list;
  Node *at[8]; // map[key]
  u32 n;
  Node *far[4]; // list[index] in a loop with a step
  u32 nfar;
  Sym *step[4];     // early reads: numbers that the loop steps itself
  u32 runner[4][2]; // the two copies of each that run ahead: near and far
  u32 nstep, on;    // on: a register, true if the loop is long and its lists are large
  bool near;        // the near copy finds places that follow from elements
} Ahead;

void look_ahead(Lower *L, Ahead *a, u32 i, u32 last, bool rev);
void look_far(Lower *L, Ahead *a, u32 i, u32 jump, u32 wide, bool rev);
void early_start(Lower *L, Ahead *a, u32 rounds, u32 lo, u32 last, int t);
void early_look(Lower *L, Ahead *a);
#define FAR_ROUNDS 96
Node *read_body(Lower *L, Decl *d); // lower.c: the statements of another function in this file, or NULL

// ---- glue.c
void map_fetch(Lower *L, Val *m, u32 key); // start to load the entry of an integer key
void drop(Lower *L, Type *t, u32 *r);      // release what the registers own
void drop_place(Lower *L, Val *v);
u32 *copy_regs(Lower *L, Type *t, u32 *r);    // deep copy
u32 equal(Lower *L, Type *t, u32 *a, u32 *b); // BOOL register
u32 order(Lower *L, Type *t, u32 *a, u32 *b); // I64 register: below 0 if a comes first, 0 if they are equal
bool ordered(Type *t);
u32 hash_regs(Lower *L, Type *t, u32 *r);
void text_part(Lower *L, Type *t, u32 *r, Val *d); // calls text_body
void lower_glue(Lower *L, FnInst *fi);
void first16(Lower *L, u32 p, u32 n, u32 slow, u32 *w); // loads a text of 1 to 16 bytes as two words
Type *map_entry(Type *map);                             // a tuple, the value comes last

static inline Node *key_node(Node *n) { return n->k == N_COPY ? n->a : n; } // m[copy k]: a map copies its keys anyway

Val map_find(Lower *L, Val *m, Val *key,
             Node *n); // optional place: addr 0 when missing. n: the key in the program, or NULL
Val map_slot(Lower *L, Val *m, Val *key, u32 *is_new, Node *n);
Val map_remove(Lower *L, Val *m, Val *key, Node *n);
void map_reserve(Lower *L, Val *m, u32 extra);

typedef struct {
  Type *en;
  u32 ptr, cap, base, bits, pos;
  u32 entry; // address of the current entry
  u32 done;  // label to place behind the loop
} Walk;

void walk_init(Lower *L, Walk *w, Type *map, u32 *r); // visit all entries of a map that is not empty
void walk_step(Lower *L, Walk *w);                    // at the top of the loop
u32 *walk_key(Lower *L, Type *map, u32 entry);        // the key of an entry, borrowed
