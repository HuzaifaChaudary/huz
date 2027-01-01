// front.h - data structures shared by the lexer, parser, type table and lowering.
#pragma once
#include "backend.h"
#include "ir.h"
#include "os.h"
#include "rt.h"
#include <pthread.h>
#include <setjmp.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t i32;
typedef int64_t i64;
typedef __int128 i128;

// *r = a * b. True if that takes more than 128 bits. __builtin_mul_overflow would need a library that GCC does not have.
static inline bool mul_wide(i128 a, i128 b, i128 *r) {
  const unsigned __int128 x = a < 0 ? -(unsigned __int128)a : (unsigned __int128)a,
                          y = b < 0 ? -(unsigned __int128)b : (unsigned __int128)b, p = x * y;
  const u64 xh = (u64)(x >> 64), yh = (u64)(y >> 64);
  const int nx = xh       ? 128 - __builtin_clzll(xh)
                 : (u64)x ? 64 - __builtin_clzll((u64)x)
                          : 0,
            ny = yh       ? 128 - __builtin_clzll(yh)
                 : (u64)y ? 64 - __builtin_clzll((u64)y)
                          : 0;
  const bool down = (a < 0) != (b < 0);
  *r = (i128)(down ? -p : p);
  if (nx + ny < 128 || !nx || !ny)
    return false; // the product is less than 2 ^ (nx + ny), and at least a quarter of that
  if (nx + ny == 128) return p >> 127 > (down && p << 1 == 0);
  return !(nx + ny == 129 && down && !(x & (x - 1)) && !(y & (y - 1))); // only -2^127 fits
}

#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#define NORETURN __attribute__((noreturn))

typedef struct Sym Sym;
typedef struct Type Type;
typedef struct Decl Decl;
typedef struct Node Node;
typedef struct Module Module;

// ---------------------------------------------------------------- arenas and growable arrays
typedef struct {
  char *p, *end, *base;
  size_t next;
} Arena;

void *arena_more(Arena *a, size_t n);

static inline void *arena_alloc(Arena *a, size_t n) { // not zeroed
  n = (n + 7) & ~(size_t)7;
  if (UNLIKELY((size_t)(a->end - a->p) < n)) return arena_more(a, n);
  void *r = a->p;
  a->p += n;
  return r;
}

void arena_reset(Arena *a); // keep the current block, reuse it from the start

#define VEC(T)  \
  struct {      \
    T *p;       \
    u32 n, cap; \
  }
#define vec_push(v, x)                                     \
  do {                                                     \
    if (UNLIKELY((v)->n == (v)->cap)) {                    \
      (v)->cap = (v)->cap ? (v)->cap * 2 : 64;             \
      (v)->p = realloc((v)->p, (v)->cap * sizeof *(v)->p); \
    }                                                      \
    (v)->p[(v)->n++] = (x);                                \
  } while (0)

// ---------------------------------------------------------------- names
struct Sym {
  const char *s;
  u32 len, hash;
  u32 id;               // dense, starts at 1
  u8 kw;                // token kind if this is a keyword
  u8 bi;                // Builtin number if this is a built-in function
  u8 prim;              // 1 + PrimKind if this names a primitive type
  u8 pure;              // built-in method that never changes its receiver
  _Atomic(Decl *) decl; // all top-level declarations with this name, linked by Decl.same
};

void syms_init(size_t source_bytes);  // room for the names in that much source; grows if there are more
void syms_share(size_t source_bytes); // the same for all files, before other threads start: from now on it does not grow
Sym *sym_intern(Arena *a, const char *s, u32 len, u32 hash);
u32 sym_hash(const char *s, u32 len); // may read up to 16 bytes past the end
Sym *sym_c(const char *s);            // for names the compiler itself knows
extern _Atomic u32 g_nsyms;

// ---------------------------------------------------------------- source files
struct Module {
  Sym *name;
  const char *path;
  const char *src; // NUL-padded by 64 bytes
  u32 len;
  u32 index;
  bool lib; // part of the compiler: compiled as far as it is used
  bool std; // and one of the files in lib/, which programs name with `use`
  VEC(Module *) uses;
};

// ---------------------------------------------------------------- tokens
typedef enum {
  TK_EOF,
  TK_NL,
  TK_INDENT,
  TK_DEDENT,
  TK_ID,
  TK_INT,
  TK_FLT,
  TK_STR,
  TK_CHR,
  TK_LP,
  TK_RP,
  TK_LB,
  TK_RB,
  TK_LC,
  TK_RC,
  TK_COMMA,
  TK_COLON,
  TK_DOT,
  TK_DOTDOT,
  TK_DOTDOTEQ,
  TK_DECL /* := */,
  TK_ASSIGN,
  TK_BANG,
  TK_QUEST,
  // binary operators; the order matches BinOp
  TK_ADD,
  TK_SUB,
  TK_MUL,
  TK_DIV,
  TK_REM,
  TK_ADDW,
  TK_SUBW,
  TK_MULW,
  TK_ADDR,
  TK_SUBR,
  TK_MULR,
  TK_AND,
  TK_OR,
  TK_XOR,
  TK_SHL,
  TK_SHR,
  TK_EQ,
  TK_NE,
  TK_LT,
  TK_LE,
  TK_GT,
  TK_GE,
  // the same operators followed by '='
  TK_ADD_A,
  TK_SUB_A,
  TK_MUL_A,
  TK_DIV_A,
  TK_REM_A,
  TK_ADDW_A,
  TK_SUBW_A,
  TK_MULW_A,
  TK_ADDR_A,
  TK_SUBR_A,
  TK_MULR_A,
  TK_AND_A,
  TK_OR_A,
  TK_XOR_A,
  TK_SHL_A,
  TK_SHR_A,
  TK_TILDE,
  // keywords
  TK_USE,
  TK_CONST,
  TK_REC,
  TK_KIND,
  TK_FUN,
  TK_TEST,
  TK_IF,
  TK_THEN,
  TK_ELIF,
  TK_ELSE,
  TK_WHILE,
  TK_FOR,
  TK_IN,
  TK_REV,
  TK_RET,
  TK_BREAK,
  TK_CONTINUE,
  TK_PICK,
  TK_KAND,
  TK_KOR,
  TK_KNOT,
  TK_TRUE,
  TK_FALSE,
  TK_NONE,
  TK_COPY,
  TK_BOX,
  TK_CHECK,
  TK_SAY,
  TK_PUT,
  TK_OWN,
  TK_INLINE,
  TK_COUNT
} TokKind;

typedef struct {
  u8 k;
  u8 flag; // strings: 1 = has escapes or '{'. ints: 1 = larger than INT64_MAX
  u16 col;
  u32 line;

  union {
    Sym *sym;
    u64 u;
    double f;

    struct {
      u32 pos, len;
    };
  };
} Tok;

typedef struct {
  Tok *p;
  u32 n, cap;
} Toks;

// ---------------------------------------------------------------- errors
typedef struct {
  u32 file, line, col;
  char *msg;
} Diag;

typedef struct {
  Arena *arena;
  jmp_buf *out; // where to continue after the first error of a declaration
  VEC(Diag) list;
} Diags;

NORETURN void fail_at(Diags *d, Module *m, u32 line, u32 col, const char *fmt, ...)
    __attribute__((format(printf, 5, 6)));

void diag_print(const Diag *d); // main.c

void lex(Toks *o, Diags *d, Arena *syms, Module *m, u32 pos, u32 end, u32 line, bool nested);
const char *brace_end(const char *p);
int escape(const char *s, u32 n, u32 *len);

// ---------------------------------------------------------------- syntax tree
typedef enum {
  // expressions
  N_INT,
  N_FLT,
  N_STR,
  N_INTERP,
  N_BOOL,
  N_NONE,
  N_ID,
  N_BIN,
  N_NEG,
  N_INV,
  N_NOT,
  N_ANDAND,
  N_OROR,
  N_CALL,
  N_IDX,
  N_SLICE,
  N_FIELD,
  N_LIST,
  N_FILL,
  N_MAPLIT,
  N_TUPLE,
  N_IFX,
  N_PICKX,
  N_MUT,
  N_COPY,
  N_BOX,
  N_IN,
  N_NAMED,
  N_FMT,
  N_WCAST,
  N_RANGE,
  // types
  N_TNAME,
  N_TLIST,
  N_TMAP,
  N_TOPT,
  N_TBOX,
  N_TTUP,
  // statements
  N_LET,
  N_LETT,
  N_SET,
  N_SETT,
  N_EXPR,
  N_IF,
  N_WHILE,
  N_FOR,
  N_RET,
  N_BREAK,
  N_CONTINUE,
  N_SAY,
  N_CHECK,
  N_PICK,
  N_ARM,
  N_PAT,
  N_BIND
} NodeKind;

enum {            // Node.fl
  NF_MUTS = 1,    // evaluating this expression may change a variable
  NF_SAFE = 2,    // arithmetic or index proven safe in the fast copy of a loop
  NF_BANG = 4,    // name was written with '!'
  NF_BIG = 8,     // integer literal above INT64_MAX
  NF_NL = 16,     // say: end the line
  NF_REV = 32,    // for: walk downwards
  NF_INCL = 64,   // range: includes its end
  NF_ONCE = 128,  // let: the name is never assigned again
  NF_HOIST = 256, // index base evaluated before the loop
};

struct Node {
  u8 k, op;
  u16 fl;
  u32 line;
  u16 col;
  u16 pad;
  u32 n; // element count, string length, format digits
  Node *a, *b, *c;
  Node *next; // next sibling in a list

  union {
    Sym *sym;
    i64 i;
    double f;
    const char *s;
  };

  Node *d;
}; // 64 bytes

typedef struct {
  Tok *t;
  Module *m;
  Arena *a;    // nodes
  Arena *syms; // new names
  Diags *d;
  u32 depth;
  u32 *asg; // by Sym.id: equals epoch if the function being parsed assigns or mutates the name; or NULL
  u32 epoch;
} Parser;

Node *parse_body(Parser *p); // statements up to TK_EOF
Node *parse_fun_body(Parser *p, bool *is_expr);
Node *parse_type(Parser *p);
Node *parse_expr(Parser *p);
NORETURN void parse_fail(Parser *p, const char *what);

// ---------------------------------------------------------------- types
typedef enum {
  TY_VOID,
  TY_INT,
  TY_FLOAT,
  TY_BOOL,
  TY_STR,
  TY_LIST,
  TY_MAP,
  TY_OPT,
  TY_BOX,
  TY_REC,
  TY_KIND,
  TY_TUPLE,
  TY_NONE /* the type of a bare `none` */,
  TY_PARAM,
  TY_PTR /* an address that other code gave us, never null */
} TypeKind;

typedef struct {
  u8 ty;
  bool len;
  u32 off;
} Comp; // one scalar of a flattened value, and where it lives in memory; len: a length or capacity

typedef struct {
  Sym *name;
  Type *ty;
  u32 comp;
  u32 off;
  Node *def;
} Field;

typedef struct {
  Sym *name;
  Decl *owner;
  u32 tag;
  u32 nfields;
  Field *fields;
  u32 *slot;
} Variant;

struct Type {
  u8 kind;
  u8 ir;      // IrTy of int, float, bool
  bool pod;   // owns nothing: copying the bits is a real copy
  bool niche; // the first component is a pointer that is never null
  u32 id;
  Type *elem;  // list, option, box; map value
  Type *key;   // map key
  Decl *decl;  // record, kind
  Type **args; // generic arguments, tuple members
  u32 nargs;
  u32 ncomp;
  Comp *comps;
  u32 size, align;
  u32 nfields;
  Field *fields; // record and tuple
  u32 nvariants;
  Variant *variants;
  Type *entry; // map: record type of one table entry
  _Atomic(Type *) list_of, opt_of, box_of;
  _Atomic u32 helper_fn[16]; // by FnKind: 1 + function index
  _Atomic u32 ready;         // layout is complete
  const char *name;
};

typedef enum { P_INT, P_I32, P_I16, P_I8, P_U64, P_U32, P_U16, P_U8, P_F64, P_F32, P_BOOL, P_STR, P_COUNT } Prim;

extern Type *g_prim[P_COUNT], *ty_void, *ty_none, *ty_ptr;
void types_init(void);
Type *ty_list(Type *e);
Type *ty_opt(Type *e);
Type *ty_box(Type *e);
Type *ty_map(Type *k, Type *v);
Type *ty_tuple(Type **v, u32 n);
Type *ty_nominal(Decl *d, Type **args, u32 n); // record or kind, maybe generic
void ty_layout(Type *t);                       // fills comps, size, fields; needs all declarations parsed
const char *ty_name(Type *t);
u32 ty_key(Type *t); // a number that is the same in every run, unlike t->id

static inline void ty_need(Type *t) {
  if (UNLIKELY(!atomic_load_explicit(&t->ready, memory_order_acquire))) ty_layout(t);
}

typedef struct {
  Sym *name;
  Type *ty;
} TBind; // a type parameter bound to a concrete type

typedef struct {
  Module *m;
  Diags *d;
  TBind *binds;
  u32 nbinds;
} TyCtx;

Type *ty_resolve(TyCtx *c, Node *n);

// ---------------------------------------------------------------- declarations
typedef enum { D_FUN, D_REC, D_KIND, D_CONST, D_TEST, D_STMT, D_USE, D_VARIANT, D_EXTERN } DeclKind;

typedef enum { M_READ, M_MUT, M_OWN } Mode;

typedef struct {
  Sym *name;
  Node *tyn;
  Type *ty;
  Node *def;
  u8 mode;
  u32 line, col;
} Param;

typedef struct { // where a function comes from that huz does not compile, see extern.c
  const char *lib; // the name of its library; "huz" is the runtime
  u32 lib_len;
  Sym *name; // what it is called there
  u32 id;    // what IR_RT calls: a runtime function, or CFUN + its place in g_cfuns
  u32 fixed; // C: how many parameters stand in front of `..`; UINT32_MAX: it takes no others
} Extern;

struct Decl {
  u8 kind;
  bool bad; // had an error; do not use
  bool inl;
  bool is_expr; // function body is a single expression
  Sym *name;
  Module *m;
  u32 pos, end, line, col;
  Decl *same; // next declaration with this name
  Sym **tparams;
  u32 ntparams;
  Param *params; // function parameters, record fields
  u32 nparams;
  Node *retn;
  Type *ret;
  u32 body; // source position where the body starts
  u32 body_line;
  u32 fn; // function index if not generic
  Extern *ext; // a function of other code, or NULL
  // kinds
  Decl **vars; // variants, as D_VARIANT declarations
  u32 nvars;
  Decl *owner; // variant -> kind
  u32 tag;
  // constants
  Node *init, *tyn;
  _Atomic int const_state; // 0 not evaluated, 1 running, 2 done
  Type *cty;
  u8 ccat;

  union {
    i64 i;
    double f;
  };

  u32 cdata, clen;
  Type *type0;       // the type itself when not generic
  const char *title; // tests
  u32 title_len;
};

Decl *find_decl(Sym *s, Module *m);
Decl *find_method(Sym *s, Module *m, Type *t); // what x.s(...) calls, if x has the type t
void clash(Diags *d, Module *m, Node *n, Sym *s); // after find_decl failed: an error if two used files have an s

// ---------------------------------------------------------------- functions to compile
typedef enum {
  FK_USER,
  FK_MAIN,
  FK_TESTS,
  FK_DROP,
  FK_COPY,
  FK_EQ,
  FK_ORDER,
  FK_HASH,
  FK_FIND,
  FK_FINDANY,
  FK_ADD,
  FK_GROW,
  FK_REMOVE,
  FK_SAY,
  FK_TEXT
} FnKind;

typedef struct FnInst {
  u8 kind;
  Decl *d;
  Type *ty;     // helper functions: the type they work on
  Type **targs; // generic arguments
  Type **ptys;  // concrete parameter types (generic instances)
  Type *ret;
  const char *name;
  IrFunc *ir; // kept only for optimised builds
} FnInst;

u32 fn_helper(int kind, Type *t); // index of a per-type helper function
u32 fn_generic(Decl *d, Type **targs, Type **ptys, Type *ret);
u32 fn_add(FnInst *f);
FnInst *fn_at(u32 i);
extern _Atomic u32 g_nfns;

// ---------------------------------------------------------------- module data (string literals)
u32 data_add(const void *p, u32 n, u32 align);
extern u8 *g_data;
extern _Atomic u32 g_ndata;
extern u32 g_masks; // 16 bytes of ones, then 16 of zeros

// ---------------------------------------------------------------- built-in functions
typedef enum {
  BI_NONE,
  BI_SQRT,
  BI_ABS,
  BI_MIN,
  BI_MAX,
  BI_FLOOR,
  BI_CEIL,
  BI_TRUNC,
  BI_SIN,
  BI_COS,
  BI_TAN,
  BI_ATAN2,
  BI_EXP,
  BI_LOG,
  BI_POW,
  BI_FMOD,
  BI_CLOCK,
  BI_ARGS,
  BI_READ,
  BI_WRITE,
  BI_INPUT,
  BI_EXIT,
  BI_MUST,
  BI_PANIC,
  BI_SWAP,
  BI_POPCOUNT,
  BI_CLZ,
  BI_CTZ,
  BI_MULHI,
  BI_BITS,
  BI_FROM_BITS,
  BI_HASH,
  BI_ARGC,
  BI_ARGV,
  BI_COUNT
} Builtin;

// Names the lowering compares against, interned once.
typedef struct {
  Sym *by, *len, *push, *pop, *clear, *insert, *remove, *reverse, *sort, *swap, *reserve, *truncate, *fill, *last,
      *first, *find, *starts, *ends, *trim, *to_int, *to_u64, *to_f64, *main, *it, *under, *has, *keys, *values, *sum,
      *index, *join, *bytes, *cap, *append, *split, *lines, *valid, *hex, *unhex, *pack, *unpack;
} Names;

extern Names S;

// ---------------------------------------------------------------- lowering (one per thread)
typedef struct Lower Lower;
Lower *lower_new(Diags *d);
// Lower function i. The result lives in the lowering's arenas until the next call unless keep.
IrFunc *lower_fn(Lower *l, u32 i, bool keep);
u32 lower_max_line(void);

// ---------------------------------------------------------------- declarations of a program (decl.c)
void names_init(void);
Module *module_load(Diags *d, const char *path, Sym *name, Module *user, u32 line, u32 col); // also what it uses
Module *module_text(const char *name, const char *src, u32 len);
Module *module_used(Module *m, const char *name, u32 len); // what `use` means in m, or NULL
bool modules_follow(void);                                 // load all used files now
void program_declare(Lower *l, Diags *d); // find, parse and check all declarations
void lower_const(Lower *l, Decl *d);
void data_init(void);
void fn_table_init(void);
Decl *new_decl(int kind, Module *m, u32 pos, u32 line); // at the end of g_decls

// ---------------------------------------------------------------- functions of other code (extern.c)
bool extern_starts(const char *p);                                 // does the line at p declare some?
void extern_split(Diags *dg, Decl *d);                             // one D_FUN for each function in it
void extern_rest(Diags *dg, Toks *tk, Arena *syms, Decl *d);       // what follows the types of such a function
void extern_check(Diags *dg, Decl *d);                             // now that its types are known
// Adds the list for huz_find_cfuns to the data of the program and gives the place where it starts; 0: the program calls
// no such function. out: the program that is written, or NULL if it runs here.
u64 extern_list(const char *out, u64 *size);

// Front end driver state
extern Module **g_mods;
extern u32 g_nmods;
extern Decl **g_decls; // in source order
extern u32 g_ndecls;
extern Module *g_prelude;

void math_files(const Module *m);                  // math.c
extern bool g_test_mode, g_check_only, g_optimise; // g_optimise: LLVM comes next
