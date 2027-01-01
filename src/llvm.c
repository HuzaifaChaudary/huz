// llvm.c - the optimising back end: huz IR -> LLVM IR text -> clang -> executable.
//
//   text       append-only buffers and number formatting
//   analysis   blocks, dominators, which vregs need a stack slot
//   emission   one function at a time, then the module around it
//   nests      outer loops that run eight rounds in step (llvm_inline.h, llvm_lanes.h)
//   loops      inner loops that are written anew (llvm_jam.h, llvm_chains.h, llvm_vectors.h)
//   processes  clang behind pipes
//   tools      where clang lives and which flags fit this machine (cached)
//   cache      object files by the hash of what they were made from
//   compiling  the parts of the program, several at a time
//   linking    patching the program into a prelinked runtime image, or the system linker
//   elsewhere  programs for other systems: the runtime is compiled for them, linker.c does the rest
//   parts      how a large program is cut
//
// The text of a part must depend on nothing but its functions, or the cache would be useless: function
// numbers and data offsets come from racing threads, and one new line moves all lines below it. So
// functions go by name, every part has its own copy of the constants it uses, and checks point into
// tables of line numbers that are filled in when the program is linked.
//
// A vreg that is assigned once, at a place that dominates every use, becomes an LLVM value directly.
// Every other vreg becomes a stack slot, which LLVM turns into SSA form. Checks branch to cold
// blocks at the end of the function that call huz_trap.
//
// The file has a second use: compiled with -DHUZ_IMAGE_STUB it is the placeholder program that the
// prelinked runtime image is built with (see "linking").
#ifdef HUZ_IMAGE_STUB
__asm__(".section __HUZ,__text,regular,pure_instructions\n"
        ".globl _huz_main\n.globl _huz_files\n"
        ".p2align 4\n_huz_main: b _huz_main\n" // becomes a jump to the real program
        ".p2align 4\n_huz_files: .long 0\n"    // the file names of the program go here
        ".text\n.globl _huz_imports\n.p2align 2\n"
        "_huz_imports:\n" // library functions that LLVM may call on its own
        "bl _memcpy\nbl _memmove\nbl _memset\nbl _bzero\nbl _memcmp\nbl _bcmp\nbl _memchr\nbl _strlen\n"
        "bl _memset_pattern4\nbl _memset_pattern8\nbl _memset_pattern16\n");
#else
#include "backend.h"
#include "bytes.h"
#include "cpu.h"
#include "embed.h"
#include "linker.h"
#include "os.h"
#include "rt.h"
#include "runtime.h"
#include "sha256.h"
#include "target.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#define NONE UINT32_MAX

// ================================================================ text
typedef struct {
  char *base, *p, *end;
} Txt;

static __attribute__((noinline)) void txt_grow(Txt *t, size_t need) {
  size_t len = (size_t)(t->p - t->base), cap = (size_t)(t->end - t->base);
  cap = cap ? cap * 2 : 1 << 16;
  while (cap < len + need) cap *= 2;
  t->base = xrealloc(t->base, cap);
  t->p = t->base + len;
  t->end = t->base + cap;
}

static inline void room(Txt *t, size_t need) {
  if (UNLIKELY((size_t)(t->end - t->p) < need)) txt_grow(t, need);
}

static inline void put(Txt *t, const char *s, size_t n) {
  memcpy(t->p, s, n);
  t->p += n;
}

static inline void put_u(Txt *t, uint64_t v) {
  char b[40];
  int i = 20;
  while (v >= 10) {
    uint64_t q = v / 10;
    b[--i] = (char)('0' + (v - q * 10));
    v = q;
  }
  b[--i] = (char)('0' + v);
  memcpy(t->p, b + i, 20); // always 20 bytes: a fixed size is two moves, and there is room
  t->p += 20 - i;
}

static inline void put_i(Txt *t, int64_t v) {
  if (v < 0) *t->p++ = '-';
  put_u(t, v < 0 ? 0 - (uint64_t)v : (uint64_t)v);
}

// ================================================================ types and values
static const char LT[T_COUNT][8] = {"i64", "i64", "i32", "i32", "i16",    "i16",
                                    "i8",  "i8",  "i1",  "ptr", "double", "float"};
static const uint8_t LTLEN[T_COUNT] = {3, 3, 3, 3, 3, 3, 2, 2, 2, 3, 6, 5};
static const uint8_t CLS[T_COUNT] = {0, 0, 1, 1, 2, 2, 3, 3, 4, 5, 6, 7}; // same class = same LLVM type
static const uint8_t BITS[T_COUNT] = {64, 64, 32, 32, 16, 16, 8, 8, 1, 64, 64, 32};

typedef enum { V_SSA, V_INT, V_FLT, V_DATA, V_FN } ValKind;

typedef struct {
  uint64_t v; // LLVM value number, canonical integer, f64 bits, offset in the part's data or function index
  uint8_t k, ty;
} Val;

static inline Val v_ssa(uint32_t n, int ty) { return (Val){n, V_SSA, (uint8_t)ty}; }

static inline Val v_int(int64_t v, int ty) { return (Val){(uint64_t)v, V_INT, (uint8_t)ty}; }

static inline Val v_f64(double d, int ty) {
  Val r = {0, V_FLT, (uint8_t)ty};
  memcpy(&r.v, &d, 8);
  return r;
}

// The canonical 64-bit form of the low bits of v in type ty.
static inline uint64_t canon(uint64_t v, int ty) {
  int sh = 64 - BITS[ty];
  return ty_is_signed(ty) ? (uint64_t)((int64_t)(v << sh) >> sh) : v << sh >> sh;
}

static inline int width_ix(int ty) { return CLS[ty] & 3; } // i64 i32 i16 i8 -> 0..3

// ================================================================ what each instruction reads and writes
enum { UA = 1, UB = 2, UC = 4, DD = 8, DA = 16, DB = 32, DC = 64 };

static const uint8_t OPND[IR_OP_COUNT] = {
    [IR_ICONST] = DD,
    [IR_FCONST] = DD,
    [IR_DATA] = DD,
    [IR_FNADDR] = DD,
    [IR_NEW] = DD,
    [IR_MOV] = DD | UA,
    [IR_BITS] = DD | UA,
    [IR_CLZ] = DD | UA,
    [IR_CTZ] = DD | UA,
    [IR_POPCNT] = DD | UA,
    [IR_NEG] = DD | UA,
    [IR_NOT] = DD | UA,
    [IR_FNEG] = DD | UA,
    [IR_FABS] = DD | UA,
    [IR_FSQRT] = DD | UA,
    [IR_FFLOOR] = DD | UA,
    [IR_FCEIL] = DD | UA,
    [IR_FTRUNC] = DD | UA,
    [IR_CAST] = DD | UA,
    [IR_LD] = DD | UA,
    [IR_ADD] = DD | UA | UB,
    [IR_SUB] = DD | UA | UB,
    [IR_MUL] = DD | UA | UB,
    [IR_DIV] = DD | UA | UB,
    [IR_REM] = DD | UA | UB,
    [IR_ADDW] = DD | UA | UB,
    [IR_SUBW] = DD | UA | UB,
    [IR_MULW] = DD | UA | UB,
    [IR_ADDF] = DD | UA | UB | UC | DC,
    [IR_SUBF] = DD | UA | UB | UC | DC,
    [IR_MULF] = DD | UA | UB | UC | DC,
    [IR_MULHI] = DD | UA | UB,
    [IR_MATCH] = DD | UA | UB,
    [IR_AND] = DD | UA | UB,
    [IR_OR] = DD | UA | UB,
    [IR_XOR] = DD | UA | UB,
    [IR_SHL] = DD | UA | UB,
    [IR_SHR] = DD | UA | UB,
    [IR_FADD] = DD | UA | UB,
    [IR_FSUB] = DD | UA | UB,
    [IR_FMUL] = DD | UA | UB,
    [IR_FDIV] = DD | UA | UB,
    [IR_CMP] = DD | UA | UB,
    [IR_LDX] = DD | UA | UB,
    [IR_LEA] = DD | UA | UB,
    [IR_FMA] = DD | UA | UB | UC,
    [IR_FMS] = DD | UA | UB | UC,
    [IR_SEL] = DD | UA | UB | UC,
    [IR_ST] = UA | UB,
    [IR_BOUND] = UA | UB,
    [IR_JCC] = UA | UB,
    [IR_STX] = UA | UB | UC,
    [IR_TRAPIF] = UA,
    [IR_DEL] = UA,
    [IR_PREFETCH] = UA,
    [IR_JNZ] = UA,
    [IR_JZ] = UA,
    [IR_SWITCH] = UA,
    [IR_GROW] = UA | UB | UC | DA | DB,
};

// ================================================================ runtime calls
static const char *const RT_NAME[RT_COUNT] = {
#define X(n, r, a) #n,
    HUZ_RT(X)
#undef X
};
static const char *const RT_RES[RT_COUNT] = {
#define X(n, r, a) r,
    HUZ_RT(X)
#undef X
};
static const char *const RT_ARG[RT_COUNT] = {
#define X(n, r, a) a,
    HUZ_RT(X)
#undef X
};

enum { RT_ARGS = 16 }; // at most
#define X(n, r, a) _Static_assert(sizeof(a) <= RT_ARGS + 1, #n " has too many arguments");
HUZ_RT(X)
#undef X

// What LLVM may assume about the runtime, read off rt.c. Memory effects are stated only for
// functions that touch neither the free lists in huz_ctx nor memory they were not handed.
//
// A trap counts as a function that never comes back but has no other effect. That way a function that
// only computes stays pure although it has checks, and equal calls of it are made once. It is sound as
// long as no function with a visible effect is marked willreturn: LLVM may move something that might
// not come back above a call only if that call is sure to return, so output still precedes the trap.
#define READS "nounwind willreturn nosync nofree memory(argmem: read)"
#define PRINTS "nounwind memory(inaccessiblemem: readwrite)"
static const char *const RT_ATTR[RT_COUNT] = {
    [RT_trap] = "cold noreturn nounwind memory(none)",
    [RT_check_fail] = "cold noreturn nounwind memory(argmem: read)",
    [RT_exit] = "noreturn nounwind memory(inaccessiblemem: readwrite)",
    // Not allocsize: a block may be larger than what was asked for, and when it is freed and handed out
    // again, the next owner uses all of it. LLVM can follow the address through the free list.
    [RT_alloc] = "nounwind",
    [RT_zalloc] = "nounwind",
    [RT_grow] = "cold nounwind",
    [RT_out_str] = "nounwind memory(argmem: read, inaccessiblemem: readwrite)",
    [RT_out_int] = PRINTS,
    [RT_out_uint] = PRINTS,
    [RT_out_f64] = PRINTS,
    [RT_out_fix] = PRINTS,
    [RT_out_byte] = PRINTS,
    [RT_out_bool] = PRINTS,
    [RT_fmt_int] = "nounwind willreturn nosync nofree memory(argmem: write)",
    [RT_fmt_uint] = "nounwind willreturn nosync nofree memory(argmem: write)",
    [RT_fmt_f64] = "nounwind willreturn memory(argmem: readwrite, inaccessiblemem: readwrite)",
    [RT_fmt_fix] = "nounwind willreturn memory(argmem: readwrite, inaccessiblemem: readwrite)",
    [RT_str_eq] = READS,
    [RT_str_cmp] = READS,
    [RT_str_hash] = READS,
    [RT_words] = READS,
    [RT_str_find] = READS,
    [RT_parse_int] = READS,
    [RT_parse_uint] = READS,
    [RT_parse_f64] = READS,
    [RT_byte_mask] = READS,
    [RT_utf8] = READS,
    [RT_unpack] = READS,
    [RT_pack] = "nounwind willreturn nosync nofree memory(argmem: write)",
    [RT_write_file] = "nounwind memory(argmem: read, inaccessiblemem: readwrite)",
    [RT_arg_count] = "nounwind willreturn nosync nofree memory(inaccessiblemem: read)",
    [RT_arg] = "nounwind willreturn nosync nofree memory(inaccessiblemem: read)",
};

static inline bool rt_never_returns(uint32_t id) { return id == RT_trap || id == RT_check_fail || id == RT_exit; }

// ================================================================ switches
// HUZ_NO=name,name (or all) turns optimisations off, so that a benchmark can show what each of them
// brings. backend.h has those of the front end.
#define SWITCHES(X)                                                                                      \
  X(merge)   /* a function that only computes is pure although it may trap: equal calls are made once */ \
  X(order)   /* f(n - 2) + f(n - 1) calls f(n - 1) first, see order_calls */                             \
  X(unroll)  /* recursive functions are inlined into themselves a few levels deep */                     \
  X(ends)    /* a function tests before it calls itself if that call returns at once, see llvm_ends.h */ \
  X(jam)     /* an outer loop runs four rounds at once around its inner loop */                          \
  X(wide)    /* four rounds of the loop around such a nest go together, see llvm_jam.h */                \
  X(lanes)   /* eight rounds of an outer loop run in step, one in each lane of the vectors */            \
  X(sixteen) /* x86-64 with AVX-512: sixteen, if the steps of its inner loop wait for each other */     \
  X(chains)  /* h = h * 31 + x: several rounds are made at a time and then joined, see llvm_chains.h */  \
  X(tiny)    /* a tiny loop that jumps about in memory does four rounds between two tests of its end */  \
  X(place)   /* functions are moved a little so that their loops do not lie in bad places */             \
  X(whole)   /* a loop that writes whole records of four 8-byte fields is not run in vectors of two */   \
  X(tables)  /* x86-64: a loop that looks up what it has just read is not run in vectors */              \
  X(lines)   /* x86-64: a loop that fills a list starts its writes at a 64-byte line, see llvm_lines.h */ \
  X(vectors) /* loops over lists run on vectors although they have checks, see llvm_vectors.h */         \
  X(scans)   /* a loop that looks for an element reads ahead in the list, see llvm_scans.h */            \
  X(kept)    /* what a function gives back as it got it, the caller does not take from the result */  \
  X(small)   /* LLVM is told to inline small functions, see looks_large() */                            \
  X(streams) /* Apple: a loop that reads three to five places and writes one gets two copies */         \
  X(bytes)   /* a loop that moves bits of bytes and looks them up in a small table, see llvm_bytes.h */ \
  X(picks)   /* a short list: the smaller of two neighbours is chosen without a jump, see llvm_picks.h */ \
  X(pairs)   /* Apple: two rounds of a loop compute side by side before they store, see llvm_pairs.h */ \
  X(twins)   /* Apple: two neighbouring fields that change the same way are computed together, see llvm_twins.h */

enum {

#define X(name) OPT_##name,
  SWITCHES(X)
#undef X
};

static uint32_t switched_off(void) {
  static const char *const NAMES[] = {
#define X(name) #name,
      SWITCHES(X) "all", FRONT_SWITCHES(X)
#undef X
  };
  uint32_t off = 0;
  for (const char *s = getenv("HUZ_NO"); s && *s;) {
    size_t n = strcspn(s, ","), k = 0, count = sizeof NAMES / sizeof *NAMES, all = count - OFF_COUNT - 1;
    while (k < count && (strlen(NAMES[k]) != n || memcmp(NAMES[k], s, n))) k++;
    if (k < all)
      off |= 1u << k;
    else if (k == all)
      off = ~0u;
    else if (k == count)
      fprintf(stderr, "huz: HUZ_NO: there is no optimisation called %.*s\n", (int)n, s);
    s += n + (s[n] == ',');
  }
  return off;
}

// ================================================================ things that need a declaration
enum { OV_SADD, OV_SSUB, OV_SMUL, OV_UADD, OV_USUB, OV_UMUL };

static const char *const OVF[6] = {"sadd", "ssub", "smul", "uadd", "usub", "umul"};
static const char *const BITOP[3] = {"ctlz", "cttz", "ctpop"};
static const char *const FUN1[5] = {"fabs", "sqrt", "floor", "ceil", "trunc"};
static const char *const FUSE[2] = {"fma", "fmuladd"};
static const char *const SAT[2] = {"fptosi", "fptoui"};
static const char *const FW[2] = {"f64", "f32"};

enum { MEM_COPY, MEM_MOVE, MEM_FILL };

typedef struct { // a search on vectors: the type of the elements, the comparison, and which way the loop walks
  uint8_t ty, cc, lanes;
  bool up, not, flip;
} ScanKind;

typedef struct {
  bool ovf[6][4], bitop[3][4], fun1[5][2], fuse[2][2], sat[2][4][2], mem[3], prefetch, rt[RT_COUNT];
  bool assume;
  bool scopes; // llvm.experimental.noalias.scope.decl
  uint8_t lanes_any, lanes_ovf[6][4], lanes_fun1[5][2], lanes_fuse[2][2]; // the same on vectors: see LANE_BIT
  bool two_fun1[2][2], two_fuse[2];                                           // on vectors of two: llvm_pairs.h
  uint16_t reduce[8], stop[2];                                                 // see vl_shape()
  ScanKind scans[24];                                                          // see put_long_scan()
  uint8_t nscans;
  bool minus0[2], fence[2];                                                    // see find_sums()
  bool traps, fails; // the functions that look up the line and call huz_trap or huz_check_fail
  bool frees;        // the function that releases a block of unknown size
  bool same;         // the one that compares two texts if one of them has a known, small length
  uint8_t tbl;       // ARM, bit k: TBL with k + 1 tables of 16 bytes. x86-64: PSHUFB, and a sum (llvm_bytes.h)
} Used;

// ================================================================ state
typedef struct {
  char *text; // LLVM name with its @, quoted if needed
  uint32_t len;
} Name;

typedef struct { // facts about the module, shared by the parts it is split into
  const IrModule *m;
  uint32_t *order, n;  // the functions that can run: callers before what they call
  const char **symbol; // the name of each function, made unique
  char *symbol_arena;
  size_t symbols_size;
  Name *name; // the same as LLVM writes it
  char *name_arena;
  uint32_t *line, *line_at; // the lines at which function i may fail, sorted: line[line_at[i] .. line_at[i + 1]]
  uint8_t *reach;           // function can run
  uint8_t *addr_taken;      // needs the C calling convention
  uint8_t *shared;          // called from another part
  uint32_t *part;           // which part defines it
  uint32_t *weight;         // of each part: its number of instructions, about
  uint8_t *levels;          // how many levels of its recursion to unroll
  struct EndSplit *ends;    // the module with the functions that call themselves cut in two, or NULL
  uint8_t *plain;           // see plain() in llvm_inline.h
  IrFunc **flat;            // the function with small calls in its nests replaced or its own calls ordered, or NULL
  uint8_t *ordered;         // it is the latter
  uint8_t **kept;           // which parameter each result always is, plus 1: see find_kept
  uint32_t nparts;
  uint32_t off;  // optimisations that are switched off, one bit per OPT_*
  bool any_nest; // for tests: run nests in step even if that does not pay
  bool pairs;    // llvm_pairs.h: on this processor two rounds of a loop compute side by side
  bool twins;    // llvm_twins.h: on this processor two neighbouring fields are computed together
  uint32_t line_least; // LINE_LEAST, or what a test has set: see llvm_lines.h
  uint32_t pick_small, pick_small_f; // llvm_picks.h: from so many bytes on a list is a long one; _f: of floats
  bool pick_fence, pick_fence_f, n2; // llvm_picks.h; n2: the processor is a Neoverse N2
  uint8_t more_lanes; // for tests: and so many rounds at a time (12 or 16)
  uint8_t scan_one, scan_bytes; // a search: a look at so many elements, vectors of so many bytes, see llvm_scans.h
  bool fuses;    // there are sums of products with one rounding
  const char *triple, *layout;
  bool old; // LLVM 16 to 18: no range(...) in signatures, no trunc nuw
  bool wide512, zen4; // x86-64: the processor has registers of 64 bytes (AVX-512); it is an AMD Zen 4
  bool tables;        // it looks up the bytes of a vector in a table: ARM, and x86-64 with AVX2
} Mod;

static inline bool enabled(const Mod *m, int opt) { return !(m->off >> opt & 1); }

typedef struct {
  uint32_t start, end;  // instructions
  uint32_t label;       // or NONE
  uint32_t idom, order; // order = reverse postorder number + 1, 0 = unreachable
  uint32_t pre, size;   // interval in the dominator tree
  uint32_t npred;
  bool cold; // holds the start of a rarely run loop copy
} Blk;

typedef struct {
  uint32_t kind, line;
} TrapSite;

typedef struct { // a constant
  uint64_t hash;
  uint32_t at, n; // n = 0: free entry
} Item;

enum { MAX_NESTS = 16, MAX_VLOOPS = 64, MAX_SCANS = 64, MAX_PAIRS = 8, MAX_TWINS = 64 };

enum {           // what is known about a vreg
  IS_SUM = 1,    // it may hold a float sum with one rounding or something made of it, see find_sums()
  IS_LOADED = 2, // or it was loaded, perhaps from where one was stored
  IS_LENGTH = 4, // see IrFunc.lens
  IS_HINT = 8    // it is the address of an IR_PREFETCH, which may lie outside its list
};

typedef struct {
  Txt t, md; // module text, metadata
  const Mod *mod;
  const IrFunc *f;
  uint32_t part;
  uint32_t fi;            // the current function
  uint32_t level, levels; // it is copy number level of levels copies that unroll its recursion
  uint32_t next;          // next unnamed LLVM value
  // per vreg
  Val *val;
  uint32_t *stamp; // val is current while stamp == epoch (slots only)
  uint32_t *slot;  // LLVM number of the stack slot + 1, or 0
  uint32_t *defblk;
  uint8_t *is; // IS_* bits
  uint32_t vcap, epoch;
  // per block
  Blk *blk;
  uint32_t *order, *stack; // blocks in reverse postorder; work list
  uint32_t nb, bcap, cur;
  // per label
  uint32_t *lab, *labmd;
  uint32_t lcap;
  TrapSite *trap;
  uint32_t ntrap, trapcap;
  uint32_t cls[256];            // metadata number of the scope lists of an alias class, 0 = none
  uint32_t nmd;                 // next metadata number
  uint32_t cold_loops;          // how many of the loops around the current instruction are cold copies
  bool whole;                   // the loop around it is one that writes_whole_records or looks_up
  bool tiny;                    // or one that jumps_about
  bool streams;                 // or one that reads_streams
  bool counts;                  // the innermost of them is one that LLVM may make work on vectors
  bool open;                    // the current LLVM block still needs a terminator
  bool switches;                // the function needs its shared unreachable block
  bool copying;                 // the function belongs to another part and is here only for inlining
  char prefix[24];              // of labels
  struct Nest *nest[MAX_NESTS]; // loops of the current function that run in step
  uint32_t nnest, bail;         // bail: the nest that a failing check leaves, or NONE

  struct {
    uint32_t loop, end;
    bool last;         // the last round runs in the old loop
  } vloop[MAX_VLOOPS]; // loops of the current function that also run on vectors

  uint32_t nvloop;
  uint32_t scan[MAX_SCANS], nscan; // loops of the current function that search, see llvm_scans.h

  struct {
    uint32_t loop, end, commit, stop; // the second part of a round is what stands from commit to stop
    uint32_t outer;                   // the label at the head of the loop around it, or NONE
  } pair[MAX_PAIRS];            // loops of the current function that run two rounds at a time, see llvm_pairs.h

  uint32_t npair;
  uint32_t twin[MAX_TWINS], ntwin; // where two statements start that go together, see llvm_twins.h
  uint8_t mask; // the nest that is printed: type of the elements of masks
  uint8_t lanes; // how many rounds it runs at a time
  bool word;    // and whether they are whole numbers
  Used used;
  uint8_t *seen; // by function: SEEN_* bits
  Txt data;      // constants
  Item *item;    // hash table of the texts in it
  uint32_t nitem, itemcap;
} Em;

enum {
  SEEN_NEAR = 1, // called by a function of this part
  SEEN_FAR = 2,  // called by a copy
  SEEN_DONE = 4, // defined or declared
  SEEN_LINES = 8 // its line table is mentioned
};

// ================================================================ printing
// P("  br i1 ", cond, ", label %", n, "\n") appends its arguments by type: strings, numbers, values,
// TY(t) for a type name, TV(v) for "type value", names. Callers reserve room first.
typedef struct {
  uint8_t ty;
} TyArg;

typedef struct {
  Val v;
} TvArg;

typedef struct { // a vector of the nest that is printed, with elements of this type (llvm_lanes.h)
  uint8_t ty;
} VtArg;

#define TY(t) ((TyArg){(uint8_t)(t)})
#define TV(v) ((TvArg){v})

static inline void p_str(Em *e, const char *s) { put(&e->t, s, __builtin_strlen(s)); }

static inline void p_u32(Em *e, uint32_t v) { put_u(&e->t, v); }

static inline void p_u64(Em *e, uint64_t v) { put_u(&e->t, v); }

static inline void p_i64(Em *e, int64_t v) { put_i(&e->t, v); }

static inline void p_ty(Em *e, TyArg a) {
  memcpy(e->t.p, LT[a.ty], 8);
  e->t.p += LTLEN[a.ty];
}

static inline void p_name(Em *e, const Name *n) { put(&e->t, n->text, n->len); }

static inline void p_vt(Em *e, VtArg a) {
  p_str(e, "<"), p_u32(e, e->lanes), p_str(e, " x "), p_ty(e, TY(a.ty)), p_str(e, ">");
}

static void p_val(Em *e, Val o);

static inline void p_tval(Em *e, TvArg a) {
  p_ty(e, TY(a.v.ty));
  *e->t.p++ = ' ';
  p_val(e, a.v);
}

#define P1(x)              \
  _Generic((x),            \
      char *: p_str,       \
      const char *: p_str, \
      uint32_t: p_u32,     \
      uint64_t: p_u64,     \
      int64_t: p_i64,      \
      Val: p_val,          \
      TyArg: p_ty,         \
      TvArg: p_tval,       \
      VtArg: p_vt,         \
      const Name *: p_name)(e, x)
#define P_1(a) P1(a)
#define P_2(a, ...) P1(a), P_1(__VA_ARGS__)
#define P_3(a, ...) P1(a), P_2(__VA_ARGS__)
#define P_4(a, ...) P1(a), P_3(__VA_ARGS__)
#define P_5(a, ...) P1(a), P_4(__VA_ARGS__)
#define P_6(a, ...) P1(a), P_5(__VA_ARGS__)
#define P_7(a, ...) P1(a), P_6(__VA_ARGS__)
#define P_8(a, ...) P1(a), P_7(__VA_ARGS__)
#define P_9(a, ...) P1(a), P_8(__VA_ARGS__)
#define P_10(a, ...) P1(a), P_9(__VA_ARGS__)
#define P_11(a, ...) P1(a), P_10(__VA_ARGS__)
#define P_12(a, ...) P1(a), P_11(__VA_ARGS__)
#define P_13(a, ...) P1(a), P_12(__VA_ARGS__)
#define P_14(a, ...) P1(a), P_13(__VA_ARGS__)
#define P_15(a, ...) P1(a), P_14(__VA_ARGS__)
#define P_16(a, ...) P1(a), P_15(__VA_ARGS__)
#define P_N(_1, _2, _3, _4, _5, _6, _7, _8, _9, _10, _11, _12, _13, _14, _15, _16, M, ...) M
#define P(...)                                                                                             \
  (P_N(__VA_ARGS__, P_16, P_15, P_14, P_13, P_12, P_11, P_10, P_9, P_8, P_7, P_6, P_5, P_4, P_3, P_2, P_1, \
       0)(__VA_ARGS__))

static void p_val(Em *e, Val o) {
  switch (o.k) {
  case V_SSA: P("%", o.v); break;
  case V_INT:
    if (o.ty == T_BOOL)
      P(o.v & 1 ? "true" : "false");
    else if (o.ty != T_PTR)
      P((int64_t)canon(o.v, o.ty == T_U64 ? T_I64 : o.ty));
    else if (o.v)
      P("inttoptr (i64 ", (int64_t)o.v, " to ptr)");
    else
      P("null");
    break;
  case V_FLT: {
    uint64_t u = o.v;
    if (o.ty == T_F32) { // LLVM writes a float as the double with the same value
      double d;
      memcpy(&d, &u, 8);
      d = (double)(float)d;
      memcpy(&u, &d, 8);
    }
    P("0x");
    for (int i = 60; i >= 0; i -= 4) *e->t.p++ = "0123456789ABCDEF"[u >> i & 15];
    break;
  }
  case V_DATA:
    if (o.v)
      P("getelementptr inbounds (i8, ptr @constants, i64 ", o.v, ")");
    else
      P("@constants");
    break;
  case V_FN: P((const Name *)&e->mod->name[o.v]); break;
  }
}

// Fixed metadata numbers.
#define MD_HEAP "!2"    // TBAA: memory of the program
#define MD_RT "!4"      // TBAA: free-list heads and allocator internals
#define MD_NEVER "!5"   // branch weights: the first target is a trap
#define MD_ALWAYS "!6"  // the second target is a trap
#define MD_BOOL "!7"    // a stored bool is 0 or 1
#define MD_RARE "!10"   // the first target is rarely taken
#define MD_OFTEN "!11"  // the first target is usually taken
#define MD_LENGTH "!14" // from 0 to HUZ_LENGTH_MAX
#define LENGTH "i64 0, i64 140737488355329"
_Static_assert(HUZ_LENGTH_MAX == 140737488355328, "LENGTH in llvm.c");

enum { MD_FIRST = 18 }; // the first number that functions may use

static const char MD_FIXED[] = "!0 = !{!\"huz\"}\n"
                               "!1 = !{!\"heap\", !0, i64 0}\n!2 = !{!1, !1, i64 0}\n"
                               "!3 = !{!\"rt\", !0, i64 0}\n!4 = !{!3, !3, i64 0}\n"
                               "!5 = !{!\"branch_weights\", i32 1, i32 1048575}\n"
                               "!6 = !{!\"branch_weights\", i32 1048575, i32 1}\n"
                               "!7 = !{i8 0, i8 2}\n"
                               "!8 = !{!\"llvm.loop.unroll.disable\"}\n"
                               "!9 = !{!\"llvm.loop.vectorize.enable\", i1 false}\n"
                               "!10 = !{!\"branch_weights\", i32 1, i32 2000}\n"
                               "!11 = !{!\"branch_weights\", i32 2000, i32 1}\n"
                               "!12 = distinct !{!12}\n" // the domain of all alias scopes
                               "!13 = !{}\n"
                               "!14 = !{" LENGTH "}\n"
                               "!15 = !{!\"llvm.loop.unroll.count\", i32 4}\n"
                               "!16 = !{!\"llvm.loop.interleave.count\", i32 2}\n"
                               "!17 = !{!\"llvm.loop.unroll.enable\"}\n";

// ================================================================ analysis
static bool ends_block(const Ins *n) {
  switch (n->op) {
  case IR_JMP:
  case IR_JCC:
  case IR_JNZ:
  case IR_JZ:
  case IR_SWITCH:
  case IR_RET:
  case IR_TRAP: return true;
  case IR_RT: return rt_never_returns(n->a);
  default: return false;
  }
}

// The k-th successor of block b, or NONE.
static inline uint32_t succ(const Em *e, uint32_t b, uint32_t k) {
  const Ins *n = &e->f->code[e->blk[b].end - 1];
  uint32_t fall = b + 1 < e->nb ? b + 1 : NONE;
  switch (n->op) {
  case IR_JMP: return k ? NONE : e->lab[n->a];
  case IR_JCC:
  case IR_JNZ:
  case IR_JZ: return k == 0 ? e->lab[n->c] : k == 1 ? fall : NONE;
  case IR_SWITCH: return k < n->c ? e->lab[e->f->extra[n->b + k]] : NONE;
  case IR_RET:
  case IR_TRAP: return NONE;
  case IR_RT: return k || rt_never_returns(n->a) ? NONE : fall;
  default: return k ? NONE : fall;
  }
}

static void split_blocks(Em *e) {
  const IrFunc *f = e->f;
  uint32_t nb = 0;
  bool open = false;
  for (uint32_t i = 0; i < f->ncode; i++) {
    const Ins *n = &f->code[i];
    if (n->op == IR_LABEL || !open) {
      if (nb) e->blk[nb - 1].end = i;
      if (n->op == IR_LABEL) e->lab[n->a] = nb;
      e->blk[nb++] = (Blk){.start = i, .label = n->op == IR_LABEL ? n->a : NONE};
      open = true;
    }
    if (n->op == IR_LOOP && n->a == 1) e->blk[nb - 1].cold = true;
    if (ends_block(n)) open = false;
  }
  if (nb) e->blk[nb - 1].end = f->ncode;
  e->nb = nb;
}

// Number the reachable blocks in reverse postorder and find their dominators.
static void find_dominators(Em *e) {
  Blk *blk = e->blk;
  uint32_t left = e->nb, sp = 0, *st = e->stack; // st holds pairs: block, its next successor
  blk[0].order = 1;                              // any non-zero value marks a visited block
  st[sp++] = 0, st[sp++] = 0;
  while (sp) {
    uint32_t b = st[sp - 2], s = succ(e, b, st[sp - 1]);
    if (s == NONE) {
      e->order[--left] = b;
      sp -= 2;
      continue;
    }
    st[sp - 1]++;
    blk[s].npred++;
    if (!blk[s].order) {
      blk[s].order = 1;
      st[sp++] = s, st[sp++] = 0;
    }
  }
  const uint32_t *order = e->order + left;
  uint32_t n = e->nb - left;
  for (uint32_t i = 0; i < n; i++) blk[order[i]].order = i + 1, blk[order[i]].idom = NONE;
  blk[0].idom = 0;
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t i = 0; i < n; i++) {
      uint32_t b = order[i], s;
      for (uint32_t k = 0; (s = succ(e, b, k)) != NONE; k++) {
        uint32_t x = blk[s].idom, y = b;
        if (x == NONE) {
          blk[s].idom = b;
          changed = true;
          continue;
        }
        while (x != y) {
          while (blk[x].order > blk[y].order) x = blk[x].idom;
          while (blk[y].order > blk[x].order) y = blk[y].idom;
        }
        if (x != blk[s].idom) blk[s].idom = x, changed = true;
      }
    }
  }
  // Turn the tree into nested intervals so that "a dominates b" is one comparison.
  for (uint32_t i = 0; i < n; i++) blk[order[i]].size = 1;
  for (uint32_t i = n; i-- > 1;) blk[blk[order[i]].idom].size += blk[order[i]].size;
  uint32_t *cursor = e->stack;
  blk[0].pre = 0, cursor[0] = 1;
  for (uint32_t i = 1; i < n; i++) {
    uint32_t b = order[i], d = blk[b].idom;
    blk[b].pre = cursor[d], cursor[d] += blk[b].size, cursor[b] = blk[b].pre + 1;
  }
}

static inline bool dominates(const Em *e, uint32_t a, uint32_t b) {
  return e->blk[b].pre - e->blk[a].pre < e->blk[a].size;
}

static inline void saw_use(Em *e, uint32_t v, uint32_t b) {
  uint32_t d = e->defblk[v];
  if (d != b && (d == NONE || !dominates(e, d, b))) e->slot[v] = 1;
}

static inline void saw_def(Em *e, uint32_t v, uint32_t b) {
  if (e->defblk[v] != NONE)
    e->slot[v] = 1;
  else
    e->defblk[v] = b;
}

// Decide which vregs can be LLVM values, and count the accesses of each alias class.
static void find_slots(Em *e, uint32_t *classes) {
  const IrFunc *f = e->f;
  for (uint32_t i = 0; i < f->nparams; i++) saw_def(e, f->params[i], 0);
  for (uint32_t b = 0; b < e->nb; b++) {
    if (!e->blk[b].order) continue;
    for (uint32_t i = e->blk[b].start; i < e->blk[b].end; i++) {
      const Ins *n = &f->code[i];
      uint32_t o = OPND[n->op];
      if (o & UA) saw_use(e, n->a, b);
      if (o & UB && !(n->fl & F_IMM)) saw_use(e, n->b, b);
      if (o & UC) saw_use(e, n->c, b);
      if (o & DD) saw_def(e, n->dst, b);
      if (o & DA) saw_def(e, n->a, b);
      if (o & DB) saw_def(e, n->b, b);
      if (o & DC) saw_def(e, n->c, b);
      switch (n->op) {
      case IR_LD:
      case IR_ST:
      case IR_LDX:
      case IR_STX:
      case IR_GROW: classes[n->x]++; break;
      case IR_CALL:
      case IR_RT: {
        const uint32_t *x = f->extra + n->b, na = n->c & 0xffff, nr = n->c >> 16;
        for (uint32_t k = 0; k < na; k++) saw_use(e, x[k], b);
        for (uint32_t k = 0; k < nr; k++) saw_def(e, x[na + k], b);
        break;
      }
      case IR_RET:
        for (uint32_t k = 0; k < n->c; k++) saw_use(e, f->extra[n->b + k], b);
        break;
      default: break;
      }
    }
  }
}

static void reserve_tables(Em *e, const IrFunc *f) {
  if (f->nvreg > e->vcap) {
    e->vcap = f->nvreg + f->nvreg / 2 + 64;
    e->val = xrealloc(e->val, e->vcap * sizeof *e->val);
    e->stamp = xrealloc(e->stamp, e->vcap * sizeof *e->stamp);
    e->slot = xrealloc(e->slot, e->vcap * sizeof *e->slot);
    e->defblk = xrealloc(e->defblk, e->vcap * sizeof *e->defblk);
    e->is = xrealloc(e->is, e->vcap);
  }
  if (f->ncode + 2 > e->bcap) {
    e->bcap = f->ncode + f->ncode / 2 + 64;
    e->blk = xrealloc(e->blk, e->bcap * sizeof *e->blk);
    e->order = xrealloc(e->order, e->bcap * sizeof *e->order);
    e->stack = xrealloc(e->stack, e->bcap * 2 * sizeof *e->stack);
  }
  if (f->nlabels > e->lcap) {
    e->lcap = f->nlabels + f->nlabels / 2 + 64;
    e->lab = xrealloc(e->lab, e->lcap * sizeof *e->lab);
    e->labmd = xrealloc(e->labmd, e->lcap * sizeof *e->labmd);
  }
}

// ================================================================ emission: constants
// The offset of n bytes in the data of this part, added if they are not there yet.
static uint32_t data_item(Em *e, const uint8_t *p, uint32_t n, uint32_t align) {
  if ((e->nitem + 1) * 2 > e->itemcap) {
    uint32_t cap = e->itemcap ? e->itemcap * 2 : 64;
    Item *bigger = xzalloc(cap * sizeof *bigger);
    for (uint32_t i = 0; i < e->itemcap; i++) {
      if (!e->item[i].n) continue;
      uint32_t k = e->item[i].hash & (cap - 1);
      while (bigger[k].n) k = (k + 1) & (cap - 1);
      bigger[k] = e->item[i];
    }
    free(e->item);
    e->item = bigger, e->itemcap = cap;
  }
  uint64_t h = hash_bytes(p, n) + align;
  uint32_t k = h & (e->itemcap - 1);
  for (; e->item[k].n; k = (k + 1) & (e->itemcap - 1))
    if (e->item[k].hash == h && e->item[k].n == n && !memcmp(e->data.base + e->item[k].at, p, n)) return e->item[k].at;
  room(&e->data, (size_t)n + align + 32);
  while ((size_t)(e->data.p - e->data.base) & (align - 1)) *e->data.p++ = 0;
  uint32_t at = (uint32_t)(e->data.p - e->data.base);
  put(&e->data, (const char *)p, n);
  e->item[k] = (Item){h, at, n};
  e->nitem++;
  return at;
}

static void put_bytes(Em *e, const char *name, const char *bytes, size_t n) {
  room(&e->t, 128 + n * 3);
  P(name, " constant [", (uint64_t)n, " x i8] c\"");
  char *p = e->t.p;
  for (size_t i = 0; i < n; i++) {
    uint8_t c = (uint8_t)bytes[i];
    if (c >= 32 && c < 127 && c != '"' && c != '\\') {
      *p++ = (char)c;
    } else {
      *p++ = '\\';
      *p++ = "0123456789ABCDEF"[c >> 4];
      *p++ = "0123456789ABCDEF"[c & 15];
    }
  }
  e->t.p = p;
  P("\", align 16\n");
}

static void put_data(Em *e) {
  if (!e->nitem) return;
  room(&e->data, 16);
  memset(e->data.p, 0, 16); // compiled code may read a little past the end of a text
  put_bytes(e, "@constants = private unnamed_addr", e->data.base, (size_t)(e->data.p - e->data.base) + 16);
}

static void mention(Em *e, uint32_t fi) { e->seen[fi] |= e->copying ? SEEN_FAR : SEEN_NEAR; }

// ================================================================ emission: line numbers
// The line on which the check_fail call at code[i] reports: a constant, set just before the call.
static uint32_t fail_line(const IrFunc *f, uint32_t i) {
  uint32_t v = f->extra[f->code[i].b + 2];
  for (uint32_t k = i; k-- > 0 && f->code[k].op != IR_LABEL;) {
    const Ins *n = &f->code[k];
    if (OPND[n->op] & DD && n->dst == v) return n->op == IR_ICONST && !n->c ? n->b : NONE;
  }
  return NONE;
}

static bool may_fail(const Ins *n) {
  switch (n->op) {
  case IR_ADD:
  case IR_SUB:
  case IR_MUL:
  case IR_DIV:
  case IR_REM:
  case IR_NEG:
  case IR_SHL:
  case IR_SHR:
  case IR_CAST:
  case IR_BOUND:
  case IR_TRAPIF:
  case IR_TRAP: return true;
  default: return false;
  }
}

// The first of n sorted numbers that is not below v.
static uint32_t lower_bound(const uint32_t *p, uint32_t n, uint32_t v) {
  uint32_t lo = 0;
  while (n) {
    uint32_t half = n / 2;
    if (p[lo + half] < v)
      lo += half + 1, n -= half + 1;
    else
      n = half;
  }
  return lo;
}

// Collect the lines of every function, sorted and without repeats.
static void collect_lines(Mod *mod) {
  const IrModule *m = mod->m;
  uint32_t n = 0, cap = 0;
  mod->line_at = xzalloc((m->nfuncs + 1ull) * sizeof *mod->line_at);
  for (uint32_t i = 0; i < m->nfuncs; i++) {
    const IrFunc *f = mod->flat[i] ? mod->flat[i] : m->funcs[i];
    uint32_t from = mod->line_at[i] = n;
    for (uint32_t k = 0; mod->reach[i] && k < f->ncode; k++) {
      const Ins *c = &f->code[k];
      uint32_t line = may_fail(c) ? c->line : c->op == IR_RT && c->a == RT_check_fail ? fail_line(f, k) : NONE;
      if (line == NONE || (n > from && mod->line[n - 1] == line)) continue;
      uint32_t at = from + lower_bound(mod->line + from, n - from, line);
      if (at < n && mod->line[at] == line) continue;
      if (n == cap) mod->line = xrealloc(mod->line, (cap = cap * 2 + 256) * sizeof *mod->line);
      memmove(mod->line + at + 1, mod->line + at, (n - at) * sizeof *mod->line);
      mod->line[at] = line;
      n++;
    }
  }
  mod->line_at[m->nfuncs] = n;
}

// The name of a function's line table: huz:NAME, while the function itself is huz.NAME.
static void put_table_name(Em *e, uint32_t fi) {
  const Name *name = &e->mod->name[fi];
  P("@\"huz:");
  put(&e->t, name->text + 6, name->len - 6);
}

// The address of a line number of the current function in its table.
static void put_line(Em *e, uint32_t line) {
  const uint32_t *from = e->mod->line + e->mod->line_at[e->fi];
  uint32_t k = lower_bound(from, e->mod->line_at[e->fi + 1] - e->mod->line_at[e->fi], line);
  if (k) P("getelementptr inbounds (i32, ptr ");
  put_table_name(e, e->fi);
  if (k) P(", i64 ", k, ")");
  e->seen[e->fi] |= SEEN_LINES;
}

// ================================================================ emission: operands
static inline uint32_t ssa(Em *e) {
  uint32_t n = e->next++;
  P("  %", n, " = ");
  return n;
}

static Val conv(Em *e, const char *op, Val a, int ty) {
  uint32_t r = ssa(e);
  if (UNLIKELY(e->mod->old) && !strncmp(op, "trunc", 5)) op = "trunc";
  P(op, " ", TV(a), " to ", TY(ty), "\n");
  return v_ssa(r, ty);
}

static Val bin(Em *e, const char *op, Val a, Val b) {
  uint32_t r = ssa(e);
  P(op, " ", TV(a), ", ", b, "\n");
  return v_ssa(r, a.ty);
}

// The canonical 64-bit pattern of a value, and back.
static Val to64(Em *e, Val a) {
  if (a.k == V_INT) return a.ty = ty_is_signed(a.ty) ? T_I64 : T_U64, a;
  if (a.k == V_FLT) {
    if (a.ty == T_F64) return v_int((int64_t)a.v, T_U64);
    double d;
    memcpy(&d, &a.v, 8);
    float s = (float)d;
    uint32_t u;
    memcpy(&u, &s, 4);
    return v_int(u, T_U64);
  }
  switch (a.ty) {
  case T_I64:
  case T_U64: return a;
  case T_I32:
  case T_I16:
  case T_I8: return conv(e, "sext", a, T_I64);
  case T_U32:
  case T_U16:
  case T_U8:
  case T_BOOL: return conv(e, "zext", a, T_U64);
  case T_PTR: return conv(e, "ptrtoint", a, T_U64);
  case T_F64: return conv(e, "bitcast", a, T_U64);
  default: return conv(e, "zext", conv(e, "bitcast", a, T_U32), T_U64);
  }
}

static Val from64(Em *e, Val a, int ty) {
  if (a.k == V_INT && !ty_is_float(ty)) return v_int((int64_t)canon(a.v, ty), ty);
  switch (ty) {
  case T_I64:
  case T_U64: return a.ty = (uint8_t)ty, a;
  case T_PTR: return conv(e, "inttoptr", a, T_PTR);
  case T_F64: return a.k == V_INT ? (Val){a.v, V_FLT, T_F64} : conv(e, "bitcast", a, T_F64);
  case T_F32: return conv(e, "bitcast", conv(e, "trunc", a, T_U32), T_F32);
  default: return conv(e, "trunc", a, ty);
  }
}

// Reinterpret through the canonical 64-bit form. Free when both types map to one LLVM type.
static inline Val as(Em *e, Val a, int ty) {
  if (LIKELY(CLS[a.ty] == CLS[ty])) return a.ty = (uint8_t)ty, a;
  return from64(e, to64(e, a), ty);
}

static Val use(Em *e, uint32_t v) {
  uint32_t s = e->slot[v];
  if (s && e->stamp[v] != e->epoch) {
    int ty = e->f->vty[v];
    uint32_t r = ssa(e);
    P("load ", TY(ty), ", ptr %", s - 1, "\n");
    e->val[v] = v_ssa(r, ty);
    e->stamp[v] = e->epoch;
  }
  return e->val[v];
}

static inline Val use_as(Em *e, uint32_t v, int ty) { return as(e, use(e, v), ty); }

static inline Val use64(Em *e, uint32_t v) { return to64(e, use(e, v)); }

static inline Val imm(const Ins *n, int ty) { return v_int((int32_t)n->b, ty); }

static void def(Em *e, uint32_t v, Val a) {
  a = as(e, a, e->f->vty[v]);
  uint32_t s = e->slot[v];
  if (s) {
    P("  store ", TV(a), ", ptr %", s - 1, "\n");
    e->stamp[v] = e->epoch;
  }
  e->val[v] = a;
}

// ================================================================ emission: control flow
static uint32_t trap_block(Em *e, uint32_t kind, uint32_t line) {
  for (uint32_t i = e->ntrap, k = 0; i-- > 0 && k < 8; k++) // neighbours usually share a line
    if (e->trap[i].kind == kind && e->trap[i].line == line) return i;
  if (e->ntrap == e->trapcap) {
    e->trapcap = e->trapcap ? e->trapcap * 2 : 64;
    e->trap = xrealloc(e->trap, e->trapcap * sizeof *e->trap);
  }
  e->trap[e->ntrap] = (TrapSite){kind, line};
  return e->ntrap++;
}

// Trap when cond equals bad, else go on in a new block. whole: LLVM must not make two jumps out of one `and`.
static void check_(Em *e, Val cond, bool bad, uint32_t kind, uint32_t line, bool whole) {
  if (cond.k == V_INT && (cond.v & 1) != bad) return;
  if (e->bail != NONE) {
    uint32_t go = e->next++;
    if (bad)
      P("  br i1 ", cond, ", label %Q", e->bail, ".bail, label %", go, ", !prof " MD_NEVER "\n");
    else
      P("  br i1 ", cond, ", label %", go, ", label %Q", e->bail, ".bail, !prof " MD_ALWAYS "\n");
    P(go, ":\n");
    return;
  }
  uint32_t id = trap_block(e, kind, line), go = e->next++;
  if (bad)
    P("  br i1 ", cond, ", label %T", id, ", label %", go, ", !prof " MD_NEVER,
      whole ? ", !unpredictable !13\n" : "\n");
  else
    P("  br i1 ", cond, ", label %", go, ", label %T", id, ", !prof " MD_ALWAYS "\n");
  P(go, ":\n");
}

static void check(Em *e, Val cond, bool bad, uint32_t kind, uint32_t line) { check_(e, cond, bad, kind, line, false); }

// Does the loop that starts at instruction i write all of a record of four 8-byte fields in each round, and has
// no loop in it? LLVM runs such a loop in vectors of two and takes the instructions for four mixed fields (ld4,
// st4) to be as cheap as four plain ones. This is a property of the processor, not of the code: on Apple's they
// cost about twice as much, and two lanes of 64 bits on four vector units are no more than its many scalar units
// do anyway. Measured on an M5: a moving particle that is copied out, changed and written back takes 4.7 cycles
// with vectors and 3.5 without. Of ten such loops, with integers and floats, vectors made the worst 2.6 times
// slower and none more than 10% faster. Only many float operations per record make up for it. Records of two or
// three fields, or of smaller ones, gain from vectors and stay as they are.
static bool writes_whole_records(const IrFunc *f, uint32_t i) {
  enum { ENOUGH = 16 };

  uint32_t record = 0, fields = 0, floats = 0;
  bool whole = false;
  for (i++; i < f->ncode && f->code[i].op != IR_ENDLOOP; i++) {
    const Ins *n = &f->code[i];
    if (n->op == IR_LOOP || n->op == IR_FDIV || n->op == IR_FSQRT) return false;
    if (n->op == IR_LEA && n->c == 32) record = n->dst, fields = 0;
    if (n->op == IR_ST && n->a == record && record && ty_size(n->ty) == 8 && n->c < 32 && n->c % 8 == 0)
      fields |= 1u << n->c / 8;
    if (fields == 15) whole = true;
    floats += n->op >= IR_FADD && n->op <= IR_FTRUNC;
  }
  return whole && floats <= ENOUGH;
}

// Does the loop that starts at instruction i, without a loop in it, read from places that depend on what it has read,
// as in text[i] = digits[data[i] >> 2]? The vectors of x86-64 have an instruction for that, but it reads one element
// after the other and is slower than plain code on most processors. LLVM thinks well of it. Measured with base64: 74 ms
// without vectors and 99 ms with them on an Intel Xeon 8573C, 58 and 67 on an AMD EPYC 9V74.
static bool looks_up(const IrFunc *f, uint32_t i) {
  enum { OUTSIDE, INSIDE, SAME, READ }; // where a value comes from; SAME: inside, but it is the same in every round

  uint32_t end = i + 1, loads = 0;
  if (!for_x64()) return false; // others have no such instruction
  for (; f->code[end].op != IR_ENDLOOP; end++) {
    if (f->code[end].op == IR_LOOP) return false;
    loads += f->code[end].op == IR_LD || f->code[end].op == IR_LDX;
  }
  if (loads < 2) return false;
  uint8_t *from = xzalloc(f->nvreg);
  bool found = false;
  for (uint32_t k = i + 1; k < end; k++)
    if (OPND[f->code[k].op] & DD) from[f->code[k].dst] = INSIDE;
  for (uint32_t k = i + 1; k < end && !found; k++) {
    const Ins *n = &f->code[k];
    const uint32_t o = OPND[n->op];
    const uint8_t a = o & UA ? from[n->a] : OUTSIDE, b = o & UB && !(n->fl & F_IMM) ? from[n->b] : OUTSIDE,
                  c = o & UC ? from[n->c] : OUTSIDE;
    const bool load = n->op == IR_LD || n->op == IR_LDX, varies = a == INSIDE || b == INSIDE || c == INSIDE;
    if (load && (a == READ || b == READ)) found = true;
    if (o & DD) from[n->dst] = a == READ || b == READ || c == READ || (load && varies) ? READ : varies ? INSIDE : SAME;
  }
  free(from);
  return found;
}

// Metadata with what LLVM shall do with one loop; returns its number.
static uint32_t loop_rules(Em *e, const char *rules) {
  const uint32_t id = e->nmd++;
  Txt body = e->t;
  room(&e->md, 128);
  e->t = e->md;
  P("!", id, " = distinct !{!", id, rules, "}\n");
  e->md = e->t;
  e->t = body;
  return id;
}

// Is l the head of a loop around one that runs two rounds at a time (llvm_pairs.h)? The loop inside has grown.
// With a few rounds that LLVM can count, it laid the loop around it out flat before, and shall do so again: then
// the list elements of the rounds stay in registers.
static bool around_pair(const Em *e, uint32_t l) {
  for (uint32_t q = 0; q < e->npair; q++)
    if (e->pair[q].outer == l) return true;
  return false;
}

// For the back edge of a loop that LLVM should leave as it is. Of a cold one it should not even make copies.
static void put_latch(Em *e, uint32_t l) {
  if (!e->labmd[l])
    e->labmd[l] = loop_rules(e, e->cold_loops        ? ", !8, !9"
                                : around_pair(e, l) ? ", !17"
                                : e->tiny           ? ", !15, !9"
                                : e->whole          ? ", !9"
                                                    : ", !16");
  P(", !llvm.loop !", e->labmd[l]);
}

static void jump(Em *e, uint32_t l) {
  P("  br label %", e->prefix, l);
  if ((e->cold_loops || e->whole || e->tiny || e->streams || around_pair(e, l)) && e->lab[l] <= e->cur) put_latch(e, l);
  P("\n");
  e->open = false;
}

// if (cond == want) goto label c of n, else fall into the next block
static void branch(Em *e, const Ins *n, Val cond, bool want) {
  uint32_t b = e->cur + 1, next = b < e->nb ? e->blk[b].label : NONE;
  uint32_t go = next == NONE ? e->next++ : next;
  int likely = n->fl & F_LIKELY ? 1 : n->fl & F_UNLIKELY ? -1 : 0;
  if (!likely && b < e->nb) likely = e->blk[b].cold - e->blk[e->lab[n->c]].cold; // away from cold copies
  const char *prefix = e->prefix, *other = next == NONE ? "" : prefix;
  if (want)
    P("  br i1 ", cond, ", label %", prefix, n->c, ", label %", other, go);
  else
    P("  br i1 ", cond, ", label %", other, go, ", label %", prefix, n->c);
  if (likely) P((likely > 0) == want ? ", !prof " MD_OFTEN : ", !prof " MD_RARE);
  if ((e->cold_loops || e->whole || e->tiny || e->streams || around_pair(e, n->c)) && e->lab[n->c] <= e->cur)
    put_latch(e, n->c);
  P("\n");
  e->open = next == NONE;
  if (e->open) P(go, ":\n");
}

// ================================================================ emission: arithmetic
static const char *const ICC[2][6] = {{"eq", "ne", "ult", "ule", "ugt", "uge"},
                                      {"eq", "ne", "slt", "sle", "sgt", "sge"}};
static const char *const FCC[6] = {"oeq", "une", "olt", "ole", "ogt", "oge"};

static Val icmp(Em *e, const char *cc, Val a, Val b) {
  uint32_t r = ssa(e);
  P("icmp ", cc, " ", TV(a), ", ", b, "\n");
  return v_ssa(r, T_BOOL);
}

static Val fcmp(Em *e, const char *cc, Val a, Val b) {
  uint32_t r = ssa(e);
  P("fcmp ", cc, " ", TV(a), ", ", b, "\n");
  return v_ssa(r, T_BOOL);
}

static inline bool imm_fits(const Ins *n, int ty) {
  uint64_t v = (uint64_t)(int64_t)(int32_t)n->b;
  return BITS[ty] == 64 || canon(v, ty) == v;
}

static Val compare(Em *e, const Ins *n) {
  int ty = n->ty;
  Val a = use_as(e, n->a, ty);
  if (ty_is_float(ty)) return fcmp(e, FCC[n->x], a, use_as(e, n->b, ty));
  const char *cc = ICC[ty_is_signed(ty)][n->x];
  if (!(n->fl & F_IMM)) return icmp(e, cc, a, use_as(e, n->b, ty));
  if (imm_fits(n, ty)) return icmp(e, cc, a, imm(n, ty));
  return icmp(e, cc, to64(e, a), imm(n, T_I64)); // an immediate outside a narrow type
}

// Does the signed 64-bit integer w fail to fit the narrow type ty?
static Val misfit(Em *e, Val w, int ty) {
  if (ty_is_signed(ty)) return icmp(e, "ne", w, conv(e, "sext", conv(e, "trunc", w, ty), T_I64));
  return icmp(e, "ugt", w, v_int((int64_t)canon(~0ull, ty), T_I64)); // a negative w is huge when unsigned
}

// a <op> b with the LLVM overflow intrinsic. Returns the result; *over is the overflow bit.
static Val with_overflow(Em *e, int op, Val a, Val b, Val *over) {
  int ty = a.ty, k = op + (ty_is_signed(ty) ? OV_SADD : OV_UADD);
  e->used.ovf[k][width_ix(ty)] = true;
  uint32_t r = ssa(e);
  e->next += 2;
  P("call { ", TY(ty), ", i1 } @llvm.", OVF[k], ".with.overflow.", TY(ty), "(", TV(a), ", ", TV(b), ")\n");
  P("  %", r + 1, " = extractvalue { ", TY(ty), ", i1 } %", r, ", 0\n");
  P("  %", r + 2, " = extractvalue { ", TY(ty), ", i1 } %", r, ", 1\n");
  *over = v_ssa(r + 2, T_BOOL);
  return v_ssa(r + 1, ty);
}

enum { M_TRAP, M_SAFE, M_WRAP, M_FLAG };

// A counter that goes up or down by one, with a check. If it starts at a constant and the loop has a second way
// out that asks for its end or something else, then clang 21 believes that this second test gives the same
// answer in every round (IndVarSimplify, getLoopInvariantExitCondDuringFirstIterations: "samesign" mixes up
// signed and unsigned order), and the loop never ends. LLVM 23 gets it right. So the check must not tell LLVM
// how often the loop can run: it looks at a copy whose origin LLVM does not know.
static bool misleads(const Em *e, const Ins *n) {
  if (n->dst != n->a || !(n->fl & F_IMM) || !ty_is_signed(n->ty) || ((int32_t)n->b != 1 && (int32_t)n->b != -1))
    return false;
  if (e->bail != NONE) return true; // n is a copy
  const Ins *code = e->f->code, *from = n, *to = n;
  uint32_t depth = 0;
  for (; from >= code && (depth || from->op != IR_LOOP); from--)
    depth += from->op == IR_ENDLOOP, depth -= from->op == IR_LOOP;
  if (from < code) return false; // not in a loop
  for (depth = 0; depth || to->op != IR_ENDLOOP; to++) depth += to->op == IR_LOOP, depth -= to->op == IR_ENDLOOP;
  for (const Ins *k = from; k < to; k++) { // does the loop use the counter for anything but counting?
    uint32_t o = OPND[k->op];
    if (k != n &&
        ((o & UA && k->a == n->dst) || (o & UB && !(k->fl & F_IMM) && k->b == n->dst) || (o & UC && k->c == n->dst)))
      return true;
  }
  return false;
}

static Val hidden(Em *e, Val a) {
  if (a.k != V_SSA) return a;
  uint32_t r = ssa(e);
  P("call ", TY(a.ty), " asm \"\", \"=r,0\"(", TV(a), ")\n");
  return v_ssa(r, a.ty);
}

static void arith(Em *e, const Ins *n, int op, int mode) {
  static const char *const PLAIN[3] = {"add", "sub", "mul"};
  static const char *const EXACT[2][3] = {{"add nuw", "sub nuw", "mul nuw"}, {"add nsw", "sub nsw", "mul nsw"}};
  int ty = n->ty == T_PTR ? T_U64 : n->ty;
  Val a = use_as(e, n->a, ty), r, over = v_int(0, T_BOOL);
  if (n->fl & F_IMM && !imm_fits(n, ty)) { // 64 bits hold every result of a narrow type
    Val w = bin(e, PLAIN[op], to64(e, a), imm(n, T_I64));
    if (mode == M_TRAP || mode == M_FLAG) over = misfit(e, w, ty);
    r = conv(e, "trunc", w, ty);
  } else {
    Val b = n->fl & F_IMM ? imm(n, ty) : use_as(e, n->b, ty);
    if (mode == M_WRAP)
      r = bin(e, PLAIN[op], a, b);
    else if (mode == M_SAFE)
      r = bin(e, EXACT[ty_is_signed(ty)][op], a, b);
    else if (mode == M_TRAP && misleads(e, n))
      with_overflow(e, op, hidden(e, a), b, &over), r = bin(e, PLAIN[op], a, b);
    else
      r = with_overflow(e, op, a, b, &over);
  }
  if (mode == M_TRAP) check(e, over, true, TRAP_OVERFLOW, n->line);
  if (mode == M_FLAG) def(e, n->c, bin(e, "or", use_as(e, n->c, T_BOOL), over));
  def(e, n->dst, r);
}

static void divide(Em *e, const Ins *n) {
  int ty = n->ty == T_PTR ? T_U64 : n->ty;
  bool sg = ty_is_signed(ty), safe = n->fl & F_SAFE, wide = n->fl & F_IMM && !imm_fits(n, ty);
  Val a = use_as(e, n->a, ty), b = n->fl & F_IMM ? imm(n, ty) : use_as(e, n->b, ty);
  if (wide) a = to64(e, a), a.ty = b.ty = T_I64, sg = true; // never zero, never MIN / -1 in 64 bits
  if (!safe && !wide) {
    if (b.k != V_INT)
      check(e, icmp(e, "eq", b, v_int(0, ty)), true, TRAP_DIVZERO, n->line);
    else
      check(e, v_int(b.v == 0, T_BOOL), true, TRAP_DIVZERO, n->line);
    if (sg && (b.k != V_INT || (int64_t)b.v == -1)) {
      Val min = icmp(e, "eq", a, v_int((int64_t)canon(1ull << (BITS[ty] - 1), ty), ty));
      if (b.k != V_INT) min = bin(e, "and", min, icmp(e, "eq", b, v_int(-1, ty)));
      check(e, min, true, TRAP_OVERFLOW, n->line);
    }
  }
  if (wide && !safe) check(e, misfit(e, bin(e, "sdiv", a, b), ty), true, TRAP_OVERFLOW, n->line);
  Val r = bin(e, n->op == IR_DIV ? (sg ? "sdiv" : "udiv") : (sg ? "srem" : "urem"), a, b);
  def(e, n->dst, wide ? conv(e, "trunc", r, ty) : r);
}

static void shift(Em *e, const Ins *n) {
  int ty = n->ty == T_PTR ? T_U64 : n->ty, bits = BITS[ty];
  Val a = use_as(e, n->a, ty), b = n->fl & F_IMM ? imm(n, T_I64) : use(e, n->b);
  if (CLS[b.ty] > 3) b = to64(e, b); // a count is an integer; anything else goes through 64 bits
  if (b.k == V_INT) {
    bool bad = b.v >= (uint64_t)bits;
    check(e, v_int(bad, T_BOOL), true, TRAP_SHIFT, n->line);
    b = v_int(bad ? 0 : (int64_t)b.v, ty);
  } else {
    if (!(n->fl & F_SAFE)) check(e, icmp(e, "uge", b, v_int(bits, b.ty)), true, TRAP_SHIFT, n->line);
    if (BITS[b.ty] != bits) b = conv(e, BITS[b.ty] > bits ? "trunc" : "zext", b, ty);
  }
  def(e, n->dst, bin(e, n->op == IR_SHL ? "shl" : ty_is_signed(ty) ? "ashr" : "lshr", a, b));
}

// Negation. LLVM makes one instruction, fnmadd, of -(a * b + c); where the sum is zero that gives +0
// instead of -0. It also takes an fneg to such a sum: out of loops, through products and choices, and
// to an equal one before it. So where the operand may be such a sum something keeps the two apart: a
// fence, which is no instruction, but stops LLVM from making a loop work on vectors; or, in loops where
// that matters, the subtraction from a -0.0 that LLVM does not know.
static void find_sums(Em *e) {
  const IrFunc *f = e->f;
  uint8_t *is = e->is;
  for (uint32_t i = 0; i < f->nparams; i++) is[f->params[i]] |= IS_SUM;
  for (bool more = true; more;) {
    more = false;
    for (uint32_t i = 0; i < f->ncode; i++) {
      const Ins *n = &f->code[i];
      if (n->op == IR_CALL || n->op == IR_RT)
        for (uint32_t k = 0, na = n->c & 0xffff; k < n->c >> 16; k++) is[f->extra[n->b + na + k]] |= IS_SUM;
      if (!(OPND[n->op] & DD) || !ty_is_float(f->vty[n->dst])) continue;
      uint8_t to = IS_SUM;
      switch (n->op) {
      case IR_FCONST:
      case IR_FNEG:
      case IR_FABS:
      case IR_FSQRT:
      case IR_FFLOOR:
      case IR_FCEIL:
      case IR_FTRUNC: to = 0; break;
      case IR_FADD:
      case IR_FSUB: to = n->fl & F_RELAX ? IS_SUM : 0; break;
      case IR_LD:
      case IR_LDX: to = IS_LOADED; break;
      case IR_MOV: to = is[n->a]; break;
      case IR_FMUL:
      case IR_FDIV: to = is[n->a] | is[n->b]; break;
      case IR_SEL: to = is[n->b] | is[n->c]; break;
      case IR_CAST: to = ty_is_float(n->x) ? is[n->a] : 0; break;
      default: break;
      }
      if (to & ~is[n->dst]) is[n->dst] |= to, more = true;
    }
  }
}

static inline const char *relax(const Ins *n) { return n->fl & F_RELAX ? " reassoc nsz contract " : " "; }

static Val negated(Em *e, const Ins *n, uint32_t v, uint8_t kinds) { // kinds: IS_* for which it has to be kept apart
  Val a = use_as(e, v, n->ty);
  bool single = n->ty == T_F32, apart = e->mod->fuses && !(n->fl & F_RELAX) && e->is[v] & kinds;
  uint32_t r = ssa(e);
  if (apart && e->counts) {
    e->used.minus0[single] = true;
    P("load ", TY(n->ty), ", ptr @minus0.", FW[single], ", align ", single ? 4u : 8u, ", !invariant.load !13\n");
    uint32_t d = ssa(e);
    P("fsub ", TV(v_ssa(r, n->ty)), ", ", a, "\n");
    return v_ssa(d, n->ty);
  }
  if (apart) {
    e->used.fence[single] = true;
    P("call ", TY(n->ty), " @llvm.arithmetic.fence.", FW[single], "(", TV(a), ")\n");
    a = v_ssa(r, n->ty), r = ssa(e);
  }
  P("fneg", relax(n), TV(a), "\n");
  return v_ssa(r, n->ty);
}

static bool is_float(Val a, double x) { // that constant, with its sign
  uint64_t u;
  memcpy(&u, &x, 8);
  return a.k == V_FLT && a.v == u;
}

static void fbin(Em *e, const Ins *n, const char *op) {
  Val a = use_as(e, n->a, n->ty), b = use_as(e, n->b, n->ty);
  // LLVM would make an fneg of these.
  bool left = n->op == IR_FMUL ? is_float(a, -1) : n->op == IR_FSUB && is_float(a, -0.0);
  bool right = (n->op == IR_FMUL || n->op == IR_FDIV) && is_float(b, -1);
  if (left || right) return def(e, n->dst, negated(e, n, left ? n->b : n->a, IS_SUM | IS_LOADED));
  uint32_t r = ssa(e);
  P(op, relax(n), TV(a), ", ", b, "\n");
  def(e, n->dst, v_ssa(r, n->ty));
}

static void fun1(Em *e, const Ins *n, int k) {
  Val a = use_as(e, n->a, n->ty);
  bool single = n->ty == T_F32;
  e->used.fun1[k][single] = true;
  uint32_t r = ssa(e);
  P("call", relax(n), TY(n->ty), " @llvm.", FUN1[k], ".", FW[single], "(", TV(a), ")\n");
  def(e, n->dst, v_ssa(r, n->ty));
}

// a * b + c, or c - a * b. In relaxed form this may become a vectorised sum, which LLVM recognises
// only in fmuladd; arm64 fuses that just the same.
static void fused(Em *e, const Ins *n) {
  bool rx = n->fl & F_RELAX, single = n->ty == T_F32;
  uint32_t x = n->a, y = n->b;
  if (n->op == IR_FMS && e->mod->fuses && e->is[x] > e->is[y]) x = n->b, y = n->a; // the factor to negate
  // On vectors nothing goes wrong, so a loop may keep its fmls where the factors are just loaded.
  uint8_t kinds = e->counts ? IS_SUM : IS_SUM | IS_LOADED;
  Val a = n->op == IR_FMS ? negated(e, n, x, kinds) : use_as(e, x, n->ty), b = use_as(e, y, n->ty),
      c = use_as(e, n->c, n->ty);
  e->used.fuse[rx][single] = true;
  uint32_t r = ssa(e);
  P("call", relax(n), TY(n->ty), " @llvm.", FUSE[rx], ".", FW[single], "(", TV(a), ", ", TV(b), ", ", TV(c), ")\n");
  def(e, n->dst, v_ssa(r, n->ty));
}

static void count_bits(Em *e, const Ins *n, int k) {
  Val a = use_as(e, n->a, n->ty);
  if (n->ty == T_BOOL) { // one bit: false has one leading and one trailing zero
    if (k < 2) a = bin(e, "xor", a, v_int(1, T_BOOL));
    def(e, n->dst, conv(e, "zext", a, T_I64));
    return;
  }
  static const uint8_t UNSIGNED[4] = {T_U64, T_U32, T_U16, T_U8};
  int ty = CLS[n->ty] < 4 ? UNSIGNED[CLS[n->ty]] : T_U64; // a count is never negative
  a = as(e, a, ty);
  e->used.bitop[k][width_ix(ty)] = true;
  uint32_t r = ssa(e);
  P("call ", TY(ty), " @llvm.", BITOP[k], ".", TY(ty), "(", TV(a), k < 2 ? ", i1 false)\n" : ")\n");
  def(e, n->dst, to64(e, v_ssa(r, ty)));
}

static void cast(Em *e, const Ins *n) {
  int from = n->x == T_PTR ? T_U64 : n->x, to = n->ty == T_PTR ? T_U64 : n->ty;
  int fb = BITS[from], tb = BITS[to];
  bool fs = ty_is_signed(from), ts = ty_is_signed(to), safe = n->fl & F_SAFE, wrap = n->fl & F_WRAP && !safe;
  Val a = use_as(e, n->a, from);
  if (ty_is_float(to)) {
    if (!ty_is_float(from))
      a = conv(e, fs ? "sitofp" : "uitofp", a, to);
    else if (from != to)
      a = conv(e, to == T_F64 ? "fpext" : "fptrunc", a, to);
  } else if (ty_is_float(from)) {
    int it = to == T_BOOL ? T_U8 : to;
    if (wrap) {
      bool single = from == T_F32;
      e->used.sat[!ts][width_ix(it)][single] = true;
      uint32_t r = ssa(e);
      P("call ", TY(it), " @llvm.", SAT[!ts], ".sat.", TY(it), ".", FW[single], "(", TV(a), ")\n");
      a = v_ssa(r, it);
      if (to == T_BOOL) a = icmp(e, "ne", a, v_int(0, T_U8));
    } else {
      if (!safe) { // the value rounded toward zero must fit, so the limits lie one step outside the range
        double hi = ts ? (double)(1ull << (tb - 1)) : tb == 64 ? 0x1p64 : (double)(1ull << tb);
        bool below = !ts || tb < (from == T_F32 ? 24 : 53); // MIN - 1 exists in the source type
        Val lo = fcmp(e, below ? "ogt" : "oge", a, v_f64(!ts ? -1.0 : below ? -hi - 1 : -hi, from));
        check(e, bin(e, "and", lo, fcmp(e, "olt", a, v_f64(hi, from))), false, TRAP_CAST, n->line);
      }
      a = conv(e, ts ? "fptosi" : "fptoui", a, it);
      if (to == T_BOOL) a = conv(e, "trunc", a, T_BOOL);
    }
  } else {
    if (!safe && !wrap) {
      if (fs && ts && tb < fb) {
        check(e, icmp(e, "ne", a, conv(e, "sext", conv(e, "trunc", a, to), from)), true, TRAP_CAST, n->line);
      } else if (fs && !ts && tb >= fb) {
        check(e, icmp(e, "slt", a, v_int(0, from)), true, TRAP_CAST, n->line);
      } else if (fs != ts || !fs) { // read as unsigned, a negative value is above every limit
        if (ts ? tb <= fb : tb < fb) {
          uint64_t max = ts ? (1ull << (tb - 1)) - 1 : (1ull << tb) - 1;
          check(e, icmp(e, "ugt", a, v_int((int64_t)max, from)), true, TRAP_CAST, n->line);
        }
      }
    }
    if (a.k == V_INT)
      a.v = canon(a.v, to);
    else if (tb < fb)
      a = conv(e, wrap ? "trunc" : !ts ? "trunc nuw" : fs ? "trunc nsw" : "trunc nuw nsw", a, to);
    else if (tb > fb)
      a = conv(e, !fs ? "zext" : ts || wrap ? "sext" : "zext nneg", a, to);
    a.ty = (uint8_t)to;
  }
  def(e, n->dst, a);
}

// ================================================================ emission: memory
// The contract says nothing about alignment, so accesses claim none. On arm64 that costs nothing.
static Val address(Em *e, Val base, int64_t off) {
  if (!off) return base;
  if (base.k == V_DATA && off > 0) return base.v += (uint64_t)off, base;
  uint32_t r = ssa(e);
  P("getelementptr inbounds i8, ptr ", base, ", i64 ", off, "\n");
  return v_ssa(r, T_PTR);
}

// a + b * scale. The index b is an integer of any type in its canonical form.
// An address that is only asked for early may lie anywhere, so LLVM is not told that it stays inside the list.
static Val element(Em *e, const Ins *n, int64_t scale) {
  Val base = use_as(e, n->a, T_PTR), ix = n->fl & F_IMM ? imm(n, T_I64) : use64(e, n->b);
  const bool hint = n->op == IR_LEA && e->is[n->dst] & IS_HINT;
  if (ix.k == V_INT && !hint) return address(e, base, (int64_t)(ix.v * (uint64_t)scale));
  if (scale <= 0) ix = bin(e, "mul", ix, v_int(scale, T_I64)), scale = 1;
  uint32_t r = ssa(e);
  P("getelementptr ", hint ? "" : "inbounds ", "[", (uint64_t)scale, " x i8], ptr ", base, ", i64 ", ix, "\n");
  return v_ssa(r, T_PTR);
}

static void put_alias(Em *e, uint32_t x) {
  if (e->cls[x]) P(", !alias.scope !", e->cls[x], ", !noalias !", e->cls[x] + 1);
}

static Val load(Em *e, Val p, int ty, uint32_t cls, bool length) {
  uint32_t r = ssa(e);
  P("load ", TY(ty == T_BOOL ? T_U8 : ty), ", ptr ", p, ", align 1, !tbaa " MD_HEAP);
  put_alias(e, cls);
  P(ty == T_BOOL ? ", !range " MD_BOOL "\n" : length ? ", !range " MD_LENGTH "\n" : "\n");
  return ty == T_BOOL ? conv(e, "trunc nuw", v_ssa(r, T_U8), T_BOOL) : v_ssa(r, ty);
}

static void store(Em *e, Val p, Val a, uint32_t cls) {
  if (a.ty == T_BOOL) a = a.k == V_INT ? v_int((int64_t)a.v, T_U8) : conv(e, "zext", a, T_U8);
  P("  store ", TV(a), ", ptr ", p, ", align 1, !tbaa " MD_HEAP);
  put_alias(e, cls);
  P("\n");
}

// Free lists. The link inside a free block carries no TBAA tag, because the block was, or is about to
// be, program memory. The list heads do: no program access can touch them.
#define HEAD(bytes)                                                                                         \
  "ptr getelementptr inbounds (i8, ptr @huz_ctx, i64 ", (uint32_t)(HUZ_OFF_FREE + ((bytes) + 15) / 16 * 8), \
      "), align 8, !tbaa " MD_RT "\n"

static void new_block(Em *e, const Ins *n) {
  if (n->c - 1 >= HUZ_SMALL_MAX) { // not a size class: never emitted, but harmless
    uint32_t r = ssa(e);
    P("call ptr @huz_alloc(i64 ", n->c, "), !tbaa " MD_RT "\n");
    e->used.rt[RT_alloc] = true;
    def(e, n->dst, v_ssa(r, T_PTR));
    return;
  }
  uint32_t head = ssa(e);
  P("load ptr, ", HEAD(n->c));
  Val none = icmp(e, "eq", v_ssa(head, T_PTR), v_int(0, T_PTR));
  uint32_t slow = e->next, call = slow + 1, fast = slow + 2, link = slow + 3, done = slow + 4, r = slow + 5;
  e->next += 6;
  P("  br i1 ", none, ", label %", slow, ", label %", fast, ", !prof " MD_RARE "\n");
  P(slow, ":\n  %", call, " = call ptr @huz_alloc(i64 ", n->c, "), !tbaa " MD_RT "\n  br label %", done, "\n");
  P(fast, ":\n  %", link, " = load ptr, ptr %", head, ", align 8\n");
  P("  store ptr %", link, ", ", HEAD(n->c));
  P("  br label %", done, "\n", done, ":\n");
  P("  %", r, " = phi ptr [ %", call, ", %", slow, " ], [ %", head, ", %", fast, " ]\n");
  e->used.rt[RT_alloc] = true;
  def(e, n->dst, v_ssa(r, T_PTR));
}

static void del_block(Em *e, const Ins *n) {
  Val p = use_as(e, n->a, T_PTR);
  if (n->c - 1 >= HUZ_SMALL_MAX) {
    P("  call void @huz_free(", TV(p), ", i64 ", n->c, ")\n");
    e->used.rt[RT_free] = true;
    return;
  }
  // The next owner of this memory reaches it by another address and as another class, so LLVM would see
  // no reason to keep an old access to the block in front of a new one. This line, which becomes no
  // instruction, says that the whole block changes here.
  P("  call void asm \"\", \"=*m\"(ptr elementtype([", (n->c + 15) / 16 * 16, " x i8]) ", p,
    ") nounwind willreturn memory(argmem: readwrite), !tbaa " MD_HEAP "\n");
  uint32_t head = ssa(e);
  P("load ptr, ", HEAD(n->c));
  P("  store ptr %", head, ", ptr ", p, ", align 8\n");
  P("  store ptr ", p, ", ", HEAD(n->c));
}

// The same for a block of any size: a function that is always inlined, because most blocks are small.
static void put_free_at(Em *e) {
  const uint32_t most = HUZ_SMALL_MAX;
  P("define internal void @free.at(ptr nocapture %p, i64 %n) alwaysinline nounwind {\n");
  P("  %m = add i64 %n, -1\n  %small = icmp ult i64 %m, ", most,
    "\n  br i1 %small, label %S, label %B, !prof " MD_OFTEN "\nS:\n");
  P("  call void asm \"\", \"=*m\"(ptr elementtype([", most,
    " x i8]) %p) nounwind willreturn memory(argmem: readwrite), !tbaa " MD_HEAP "\n");
  P("  %a = add nuw nsw i64 %n, 15\n  %k = lshr i64 %a, 4\n");
  P("  %h = getelementptr inbounds ptr, ptr getelementptr inbounds (i8, ptr @huz_ctx, i64 ", (uint32_t)HUZ_OFF_FREE,
    "), i64 %k\n");
  P("  %o = load ptr, ptr %h, align 8, !tbaa " MD_RT "\n  store ptr %o, ptr %p, align 8\n");
  P("  store ptr %p, ptr %h, align 8, !tbaa " MD_RT
    "\n  ret void\nB:\n  call void @huz_free(ptr %p, i64 %n)\n  ret void\n}\n");
}

// Are two texts equal, one of which has the known length %k, at most SAME_MAX? That is every comparison with a
// short literal. For such a size LLVM makes a few loads and comparisons out of memcmp, and none of the loads
// from a text that is a constant. Counting the words of a list that are one of two keywords: 19 instead of 26
// million cycles. Above 32 bytes huz_str_eq is as fast.
enum { SAME_MAX = 32 };

static void put_same_at(Em *e) {
  P("define internal i64 @same.at(ptr nocapture readonly %a, i64 %n, ptr nocapture readonly %b, i64 %m, i64 %k) "
    "alwaysinline nounwind {\n");
  P("  %l = icmp eq i64 %n, %m\n  br i1 %l, label %C, label %D\nC:\n  %x = call i32 @memcmp(ptr %a, ptr %b, i64 %k)\n");
  P("  %y = icmp eq i32 %x, 0\n  %z = zext i1 %y to i64\n  ret i64 %z\nD:\n  ret i64 0\n}\n");
  P("declare i32 @memcmp(ptr nocapture, ptr nocapture, i64) nounwind willreturn nosync nofree memory(argmem: read)\n");
}

static void grow(Em *e, const Ins *n) {
  Val p = use_as(e, n->a, T_PTR), cap = use_as(e, n->b, T_I64), len = use_as(e, n->c, T_I64);
  Val full = icmp(e, "sge", len, cap);
  uint32_t slow = e->next, r = slow + 1;
  e->next += 4;
  P("  br i1 ", full, ", label %", slow, ", label %D", slow, ", !prof " MD_NEVER "\n", slow, ":\n");
  P("  %", r, " = call { ptr, i64 } @huz_grow(", TV(p), ", ", TV(cap), ", ", TV(len), ", i64 ", n->dst, ")");
  put_alias(e, n->x); // the class of the list, if the front end gives one
  P("\n  %", r + 1, " = extractvalue { ptr, i64 } %", r, ", 0\n");
  P("  %", r + 2, " = extractvalue { ptr, i64 } %", r, ", 1\n");
  def(e, n->a, v_ssa(r + 1, T_PTR));
  def(e, n->b, v_ssa(r + 2, T_I64));
  P("  br label %D", slow, "\nD", slow, ":\n");
  e->stamp[n->a] = e->stamp[n->b] = 0; // the values differ by path: read the slots again
  e->used.rt[RT_grow] = true;
}

// ================================================================ emission: calls
static void put_result_ty(Em *e, const uint8_t *ty, uint32_t n) {
  if (n == 0) P("void");
  if (n == 1) P(TY(ty[0]));
  if (n < 2) return;
  for (uint32_t i = 0; i < n; i++) P(i ? ", " : "{ ", TY(ty[i]));
  P(" }");
}

// kept[i]: result i is argument kept[i] - 1 as it went in (see find_kept), so nothing is taken out of the result
static void define_results(Em *e, uint32_t r, const uint8_t *ty, uint32_t n, const uint32_t *dst, uint32_t ndst,
                           const uint8_t *kept, const Val *arg) {
  if (ndst > n) ndst = n;
  if (n == 1 && ndst) def(e, dst[0], kept && kept[0] ? arg[kept[0] - 1] : v_ssa(r, ty[0]));
  for (uint32_t i = 0; n > 1 && i < ndst; i++) {
    if (kept && kept[i]) {
      def(e, dst[i], arg[kept[i] - 1]);
      continue;
    }
    room(&e->t, 512 + n * 12);
    uint32_t x = ssa(e);
    P("extractvalue ");
    put_result_ty(e, ty, n);
    P(" %", r, ", ", i, "\n");
    def(e, dst[i], v_ssa(x, ty[i]));
  }
}

static void put_args(Em *e, const Val *arg, uint32_t n) {
  for (uint32_t i = 0; i < n; i++) P(i ? ", " : "(", TV(arg[i]));
  P(n ? ")" : "()");
}

// The name of copy number k of a function that calls itself; copy 0 is the function.
static void put_level_name(Em *e, const Name *name, uint32_t k) {
  P(name);
  if (k) e->t.p--, P("~", k, "\""); // inside the quotes
}

static void call(Em *e, const Ins *n) {
  const IrFunc *g = e->mod->m->funcs[n->a];
  const Name *name = &e->mod->name[n->a];
  const uint32_t *x = e->f->extra + n->b, na = n->c & 0xffff, nr = n->c >> 16;
  Val few[16], *arg = na <= 16 ? few : xrealloc(NULL, na * sizeof *arg);
  for (uint32_t i = 0; i < na; i++) {
    room(&e->t, 512);
    arg[i] = use_as(e, x[i], g->vty[g->params[i]]);
  }
  room(&e->t, 1024 + name->len + na * 96 + g->nrets * 12);
  uint32_t r = 0;
  if (g->nrets)
    r = ssa(e);
  else
    P("  ");
  P(e->mod->addr_taken[n->a] ? "call " : "call fastcc ");
  const bool length = nr == 1 && e->is[x[na]] & IS_LENGTH;
  if (length && !e->mod->old) P("range(i64 0, 140737488355329) ");
  put_result_ty(e, g->rets, g->nrets);
  P(" ");
  put_level_name(e, name, n->a == e->fi && e->level < e->levels ? e->level + 1 : 0);
  put_args(e, arg, na);
  P(length && e->mod->old ? ", !range " MD_LENGTH "\n" : "\n");
  mention(e, n->a);
  define_results(e, r, g->rets, g->nrets, x + na, nr, enabled(e->mod, OPT_kept) ? e->mod->kept[n->a] : NULL, arg);
  if (arg != few) free(arg);
}

static uint32_t rt_types(const char *sig, uint8_t *ty) {
  uint32_t n = 0;
  for (; sig[n]; n++) ty[n] = sig[n] == 'p' ? T_PTR : sig[n] == 'd' ? T_F64 : T_I64;
  return n;
}

static void rt_call(Em *e, const Ins *n) {
  uint32_t id = n->a, na = n->c & 0xffff, nr = n->c >> 16;
  const uint32_t *x = e->f->extra + n->b;
  uint8_t at[RT_ARGS], rt[2];
  uint32_t want = rt_types(RT_ARG[id], at), nres = rt_types(RT_RES[id], rt);
  Val arg[RT_ARGS];
  for (uint32_t i = 0; i < want; i++) {
    arg[i] = i < na ? use(e, x[i]) : v_int(0, at[i]);
    if (at[i] == T_F64 && arg[i].ty == T_F32) arg[i] = conv(e, "fpext", arg[i], T_F64);
    arg[i] = at[i] == T_I64 ? to64(e, arg[i]) : as(e, arg[i], at[i]);
  }
  if (id == RT_copy || id == RT_move || id == RT_fill) {
    if (id == RT_fill) arg[1] = from64(e, arg[1], T_U8);
    e->used.mem[id == RT_copy ? MEM_COPY : id == RT_move ? MEM_MOVE : MEM_FILL] = true;
    P(id == RT_copy   ? "  call void @llvm.memcpy.p0.p0.i64("
      : id == RT_move ? "  call void @llvm.memmove.p0.p0.i64("
                      : "  call void @llvm.memset.p0.i64(");
    P(TV(arg[0]), ", ", TV(arg[1]), ", ", TV(arg[2]), ", i1 false), !tbaa " MD_HEAP "\n");
    return;
  }
  if (id == RT_str_eq) {
    Val k = arg[1].k == V_INT ? arg[1] : arg[3];
    if (k.k == V_INT && k.v <= SAME_MAX && nr) {
      uint32_t r = ssa(e);
      P("call i64 @same.at(", TV(arg[0]), ", ", TV(arg[1]), ", ", TV(arg[2]), ", ", TV(arg[3]), ", ", TV(k), ")\n");
      e->used.same = true;
      def(e, x[na], v_ssa(r, T_I64));
      return;
    }
  }
  e->used.rt[id] = true;
  uint32_t line = id == RT_check_fail && na == 3 ? fail_line(e->f, (uint32_t)(n - e->f->code)) : NONE, r = 0;
  if (line != NONE) {
    room(&e->t, 512 + e->mod->name[e->fi].len);
    P("  call void @fail.at(", TV(arg[0]), ", ", TV(arg[1]), ", ptr ");
    put_line(e, line);
    P(")\n  unreachable\n");
    e->used.fails = true;
    e->open = false;
    return;
  }
  if (nres)
    r = ssa(e);
  else
    P("  ");
  P("call ");
  put_result_ty(e, rt, nres);
  if (id == RT_free)
    P(" @free.at"), e->used.frees = true;
  else
    P(" @huz_", RT_NAME[id]);
  put_args(e, arg, want);
  // Allocating touches allocator state but never memory that the program owns.
  P(id == RT_alloc || id == RT_zalloc ? ", !tbaa " MD_RT "\n" : "\n");
  if (rt_never_returns(id)) {
    P("  unreachable\n");
    e->open = false;
    return;
  }
  define_results(e, r, rt, nres, x + na, nr, NULL, NULL);
}

static void ret(Em *e, const Ins *n) {
  const IrFunc *f = e->f;
  const uint32_t *x = f->extra + n->b, nr = f->nrets;
  e->open = false;
  if (nr == 0) {
    P("  ret void\n");
  } else if (nr == 1) {
    Val a = use_as(e, x[0], f->rets[0]);
    P("  ret ", TV(a), "\n");
  } else {
    Val sum = {0};
    for (uint32_t i = 0; i < nr; i++) {
      room(&e->t, 1024 + nr * 12);
      Val a = use_as(e, x[i], f->rets[i]);
      uint32_t r = ssa(e);
      P("insertvalue ");
      put_result_ty(e, f->rets, nr);
      if (i)
        P(" ", sum);
      else
        P(" poison");
      P(", ", TV(a), ", ", i, "\n");
      sum = v_ssa(r, 0);
    }
    P("  ret ");
    put_result_ty(e, f->rets, nr);
    P(" ", sum, "\n");
  }
}

// ================================================================ emission: one instruction
static void emit_ins(Em *e, const Ins *n) {
  int ty = n->ty, ity = ty == T_PTR ? T_U64 : ty; // ity: for ops that want an integer
  room(&e->t, 2048);
  switch (n->op) {
  case IR_ICONST: def(e, n->dst, v_int((int64_t)canon((uint64_t)n->c << 32 | n->b, ty), ty)); break;
  case IR_FCONST: def(e, n->dst, (Val){(uint64_t)n->c << 32 | n->b, V_FLT, (uint8_t)ty}); break;
  case IR_DATA: { // without a length, everything has to come along
    const IrModule *m = e->mod->m;
    bool known = n->c && (uint64_t)n->b + n->c <= m->ndata;
    uint32_t at = known ? data_item(e, m->data + n->b, n->c, n->x == 16 ? 16 : 1)
                        : data_item(e, m->data, (uint32_t)m->ndata, 16) + n->b;
    def(e, n->dst, (Val){at, V_DATA, T_PTR});
    break;
  }
  case IR_FNADDR:
    mention(e, n->a);
    def(e, n->dst, (Val){n->a, V_FN, T_PTR});
    break;
  case IR_MOV: def(e, n->dst, use_as(e, n->a, ty)); break;
  case IR_BITS: def(e, n->dst, from64(e, to64(e, use_as(e, n->a, n->x)), ty)); break;
  case IR_ADD:
  case IR_SUB:
  case IR_MUL: arith(e, n, n->op - IR_ADD, n->fl & F_SAFE ? M_SAFE : M_TRAP); break;
  case IR_ADDW:
  case IR_SUBW:
  case IR_MULW: arith(e, n, n->op - IR_ADDW, M_WRAP); break;
  case IR_ADDF:
  case IR_SUBF:
  case IR_MULF: arith(e, n, n->op - IR_ADDF, M_FLAG); break;
  case IR_DIV:
  case IR_REM: divide(e, n); break;
  case IR_MULHI: {
    Val a = use64(e, n->a), b = n->fl & F_IMM ? imm(n, T_U64) : use64(e, n->b);
    uint32_t r = e->next;
    e->next += 5;
    P("  %", r, " = zext ", TV(a), " to i128\n  %", r + 1, " = zext ", TV(b), " to i128\n");
    P("  %", r + 2, " = mul nuw i128 %", r, ", %", r + 1, "\n  %", r + 3, " = lshr i128 %", r + 2, ", 64\n");
    P("  %", r + 4, e->mod->old ? " = trunc i128 %" : " = trunc nuw i128 %", r + 3, " to i64\n");
    def(e, n->dst, v_ssa(r + 4, T_U64));
    break;
  }
  case IR_CLZ: count_bits(e, n, 0); break;
  case IR_CTZ: count_bits(e, n, 1); break;
  case IR_MATCH: {
    Val a = use_as(e, n->a, T_U64), b = conv(e, "trunc", use_as(e, n->b, T_U64), T_U8);
    Val v = v_ssa(ssa(e), T_U64);
    P("bitcast ", TV(a), " to <8 x i8>\n");
    Val one = v_ssa(ssa(e), T_U64);
    P("insertelement <8 x i8> poison, ", TV(b), ", i64 0\n");
    Val all = v_ssa(ssa(e), T_U64);
    P("shufflevector <8 x i8> ", one, ", <8 x i8> poison, <8 x i32> zeroinitializer\n");
    Val eq = v_ssa(ssa(e), T_U64);
    P("icmp eq <8 x i8> ", v, ", ", all, "\n");
    Val m = v_ssa(ssa(e), T_U64);
    P("sext <8 x i1> ", eq, " to <8 x i8>\n");
    Val r = v_ssa(ssa(e), T_U64);
    P("bitcast <8 x i8> ", m, " to i64\n");
    def(e, n->dst, r);
    break;
  }
  case IR_POPCNT: count_bits(e, n, 2); break;
  case IR_NEG: {
    Val a = use_as(e, n->a, ity), zero = v_int(0, ity), over;
    if (n->fl & F_SAFE) {
      def(e, n->dst, bin(e, ty_is_signed(ity) ? "sub nsw" : "sub nuw", zero, a));
    } else if (ty_is_signed(ity)) {
      Val r = with_overflow(e, OV_SSUB, zero, a, &over);
      check(e, over, true, TRAP_OVERFLOW, n->line);
      def(e, n->dst, r);
    } else {
      check(e, icmp(e, "ne", a, zero), true, TRAP_OVERFLOW, n->line);
      def(e, n->dst, zero);
    }
    break;
  }
  case IR_AND:
  case IR_OR:
  case IR_XOR: {
    Val a = use_as(e, n->a, ity);
    Val b = n->fl & F_IMM ? v_int((int64_t)canon((uint64_t)(int64_t)(int32_t)n->b, ity), ity) : use_as(e, n->b, ity);
    def(e, n->dst, bin(e, n->op == IR_AND ? "and" : n->op == IR_OR ? "or" : "xor", a, b));
    break;
  }
  case IR_NOT: def(e, n->dst, bin(e, "xor", use_as(e, n->a, ity), v_int((int64_t)canon(~0ull, ity), ity))); break;
  case IR_SHL:
  case IR_SHR: shift(e, n); break;
  case IR_FADD: fbin(e, n, "fadd"); break;
  case IR_FSUB: fbin(e, n, "fsub"); break;
  case IR_FMUL: fbin(e, n, "fmul"); break;
  case IR_FDIV: fbin(e, n, "fdiv"); break;
  case IR_FMA:
  case IR_FMS: fused(e, n); break;
  case IR_FNEG: def(e, n->dst, negated(e, n, n->a, IS_SUM | IS_LOADED)); break;
  case IR_FABS: fun1(e, n, 0); break;
  case IR_FSQRT: fun1(e, n, 1); break;
  case IR_FFLOOR: fun1(e, n, 2); break;
  case IR_FCEIL: fun1(e, n, 3); break;
  case IR_FTRUNC: fun1(e, n, 4); break;
  case IR_CMP: def(e, n->dst, compare(e, n)); break;
  case IR_SEL: {
    Val c = use_as(e, n->a, T_BOOL), a = use_as(e, n->b, ty), b = use_as(e, n->c, ty);
    uint32_t r = ssa(e);
    P("select ", TV(c), ", ", TV(a), ", ", TV(b), "\n");
    def(e, n->dst, v_ssa(r, ty));
    break;
  }
  case IR_CAST: cast(e, n); break;
  case IR_LD:
    def(e, n->dst, load(e, address(e, use_as(e, n->a, T_PTR), (int32_t)n->c), ty, n->x, e->is[n->dst] & IS_LENGTH));
    break;
  case IR_LDX: def(e, n->dst, load(e, element(e, n, ty_size(ty)), ty, n->x, e->is[n->dst] & IS_LENGTH)); break;
  case IR_ST: {
    Val a = use_as(e, n->b, ty);
    store(e, address(e, use_as(e, n->a, T_PTR), (int32_t)n->c), a, n->x);
    break;
  }
  case IR_STX: {
    Val a = use_as(e, n->c, ty);
    store(e, element(e, n, ty_size(ty)), a, n->x);
    break;
  }
  case IR_LEA: def(e, n->dst, element(e, n, (int32_t)n->c)); break;
  case IR_BOUND: {
    Val a = use64(e, n->a), b = n->fl & F_IMM ? imm(n, T_U64) : use64(e, n->b);
    check(e, icmp(e, "ult", a, b), false, TRAP_BOUNDS, n->line);
    break;
  }
  case IR_TRAPIF: check_(e, use_as(e, n->a, T_BOOL), true, n->c, n->line, n->fl & F_UNLIKELY); break; // see choose.h
  case IR_TRAP: {
    uint32_t id = trap_block(e, n->c, n->line);
    P("  br label %T", id, "\n");
    e->open = false;
    break;
  }
  case IR_PREFETCH: { // never faults, so the address may lie anywhere: not inbounds
    Val p = use_as(e, n->a, T_PTR);
    uint32_t at = ssa(e);
    P("getelementptr i8, ptr ", p, ", i64 ", (int64_t)(int32_t)n->c, "\n");
    P("  call void @llvm.prefetch.p0(ptr %", at, ", i32 0, i32 3, i32 1)\n");
    e->used.prefetch = true;
    break;
  }
  case IR_GROW: grow(e, n); break;
  case IR_NEW: new_block(e, n); break;
  case IR_DEL: del_block(e, n); break;
  case IR_CALL: call(e, n); break;
  case IR_RT: rt_call(e, n); break;
  case IR_JMP: jump(e, n->a); break;
  case IR_JCC: branch(e, n, compare(e, n), !(n->fl & F_NOT)); break;
  case IR_JNZ:
  case IR_JZ: {
    Val a = use(e, n->a);
    if (a.ty != T_BOOL) a = icmp(e, "ne", a, v_int(0, a.ty));
    branch(e, n, a, n->op == IR_JNZ);
    break;
  }
  case IR_SWITCH: {
    Val a = use64(e, n->a);
    P("  switch ", TV(a), ", label %U [");
    for (uint32_t k = 0; k < n->c; k++) {
      room(&e->t, 128);
      P(" i64 ", k, ", label %L", e->f->extra[n->b + k]);
    }
    P(" ]\n");
    e->switches = true;
    e->open = false;
    break;
  }
  case IR_RET: ret(e, n); break;
  case IR_NOP: // from llvm_jam.h, llvm_chains.h, llvm_lines.h and llvm_picks.h
    if (n->a == 4 && !n->x) { // the counter b has not reached the end c: the loop behind has a round to make
      const Val known = icmp(e, n->fl & F_NOT ? "sgt" : "slt", use(e, n->b), use(e, n->c));
      P("  call void @llvm.assume(i1 ", known, ")\n");
      e->used.assume = true;
    } else if (n->a == 6 && !n->x) { // llvm_picks.h: what stands behind this is not to be run before its jump
      P("  call void asm sideeffect \"\", \"\"() nounwind willreturn memory(inaccessiblemem: readwrite)\n");
    } else if (n->a && !n->x)
      P(n->a == 1   ? "  ; four rounds of a loop at once\n"
        : n->a == 2 ? "  ; a chain in parts\n"
        : n->a == 3 ? "  ; four rows of a nest\n"
                    : "  ; a choice between two neighbours without a jump\n");
    break;
  default: break; // LABEL, LOOP, ENDLOOP: emit_func handles them
  }
}

// ================================================================ emission: the frame of a function
static void put_signature(Em *e, uint32_t fi, const char *kind, uint32_t level) {
  const IrFunc *f = e->mod->m->funcs[fi];
  const Name *name = &e->mod->name[fi];
  room(&e->t, 512 + name->len + f->nparams * 64 + f->nrets * 12);
  P(kind, e->mod->addr_taken[fi] ? "" : "fastcc ", f->nrets ? "noundef " : "");
  put_result_ty(e, f->rets, f->nrets);
  P(" ");
  put_level_name(e, name, level);
  P("(");
  for (uint32_t i = 0, k = 0; i < f->nparams; i++) {
    uint32_t v = f->params[i];
    while (k < f->nlens && f->lens[k] < v) k++; // both go up
    P(i ? ", " : "", TY(f->vty[v]), " noundef",
      k < f->nlens && f->lens[k] == v && !e->mod->old ? " range(i64 0, 140737488355329)" : "");
  }
  P(")");
}

// Give the alias classes of this function a scope each, and the lists that their accesses refer to.
static void alias_metadata(Em *e, const uint32_t *classes) {
  enum { MAX = 48 }; // the lists grow with the square of this

  uint32_t used[MAX], n = 0;
  memset(e->cls, 0, sizeof e->cls);
  for (uint32_t c = 1; c < 256 && n < MAX; c++)
    if (classes[c]) used[n++] = c;
  if (n < 2) return;
  uint32_t first = e->nmd;
  e->nmd += n * 3;
  room(&e->md, n * (n * 14 + 128));
  Txt body = e->t;
  e->t = e->md;
  for (uint32_t i = 0; i < n; i++) {
    uint32_t scope = first + i * 3;
    e->cls[used[i]] = scope + 1;
    P("!", scope, " = distinct !{!", scope, ", !12}\n!", scope + 1, " = !{!", scope, "}\n!", scope + 2, " = !{");
    for (uint32_t k = 0, any = 0; k < n; k++)
      if (k != i) P(any++ ? ", !" : "!", first + k * 3);
    P("}\n");
  }
  e->md = e->t;
  e->t = body;
}

// ================================================================ nests
#include "llvm_inline.h"
#include "llvm_lanes.h"
#include "llvm_jam.h"
#include "llvm_chains.h"
#include "llvm_lines.h"
#include "llvm_ends.h"
#include "llvm_vectors.h"
#include "llvm_scans.h"
#include "llvm_bytes.h"
#include "llvm_picks.h"
#include "llvm_twins.h"
#include "llvm_pairs.h"

// Might LLVM make this loop work on vectors: it holds no other loop, and only its counter ends it?
static bool only_counts(const Em *e, uint32_t loop) {
  const Ins *c = e->f->code;
  uint32_t end = loop_end(e->f, loop);
  if (end - loop < 4 || c[end - 1].op != IR_JCC || c[end - 2].op != IR_ADD || c[end - 2].dst != c[end - 1].a)
    return false;
  for (uint32_t i = loop + 1; i < end; i++) {
    uint32_t to = target(&c[i]), at = to == NONE ? i : e->blk[e->lab[to]].start;
    if (c[i].op == IR_LOOP || at < loop || at > end) return false;
  }
  return true;
}

// On Apple's processors LLVM makes four copies of a short loop on vectors that writes to one list, however many
// places it reads. With three to five of those it is slower than with two copies as soon as the lists do not fit
// into the first cache: jacobi takes 49 ms instead of 56 on an M5 and 135 instead of 196 on an M1. The same loop in
// C, with clang told how many copies to make: 55, 50, 56 and 61 ms with 1, 2, 4 and 8. With two places to read, as
// in lu, four copies are as fast or faster. Processors of AMD and Intel do not care (Zen 3 and 4, Xeon 8573C), and
// on ARM's Neoverse N2 jacobi is 4% faster with four copies than with two.
static bool reads_streams(const Em *e, uint32_t loop) {
  if (!for_apple() || !only_counts(e, loop)) return false;
  const Ins *c = e->f->code;
  uint32_t end = loop_end(e->f, loop), loads = 0, stores = 0;
  for (uint32_t i = loop + 1; i < end; i++) {
    if (c[i].op == IR_CALL || c[i].op == IR_RT) return false;
    loads += c[i].op == IR_LD || c[i].op == IR_LDX, stores += c[i].op == IR_ST || c[i].op == IR_STX;
  }
  return stores == 1 && loads >= 3 && loads <= 5;
}

// A loop of a few instructions that writes or reads places all over a list, such as xs[(i * 7) & 4095] = i. The
// processor takes one round of a loop per cycle at most, and such a round fills less than half of a cycle. Vectors
// do not help, because every lane has a place of its own. Four rounds between two tests of the end take half as long.
static bool jumps_about(const Em *e, uint32_t loop) {
  enum { TINY = 14 };

  const Ins *c = e->f->code;
  uint32_t end = loop_end(e->f, loop), wild[TINY], nwild = 0;
  if (end - loop > TINY || !only_counts(e, loop)) return false;
  bool found = false;
  for (uint32_t i = loop + 1; i + 1 < end; i++) {
    const Ins *n = &c[i];
    uint32_t o = OPND[n->op];
    bool a = false, b = false, far = false;
    for (uint32_t k = 0; k < nwild; k++)
      a |= o & UA && n->a == wild[k], b |= o & UB && !(n->fl & F_IMM) && n->b == wild[k];
    switch (n->op) {
    case IR_LABEL:
    case IR_NOP:
    case IR_ICONST:
    case IR_FCONST:
    case IR_CMP:
    case IR_SEL: break;
    case IR_FADD:
    case IR_FSUB:
    case IR_FMUL:
    case IR_FMA:
    case IR_FMS: break;
    case IR_ADD:
    case IR_SUB:
    case IR_MUL:
    case IR_SHL:
    case IR_CAST:
      if (!(n->fl & (F_SAFE | F_WRAP)) && n->op != IR_CAST) return false; // a check, which leaves the loop
      if (n->op == IR_CAST && !(n->fl & (F_SAFE | F_WRAP)) && !ty_is_float(n->ty) && !ty_is_float(n->x)) return false;
      far = a || b;
      break;
    case IR_ADDW:
    case IR_SUBW:
    case IR_MULW:
    case IR_MOV:
    case IR_LEA: far = a || b; break;
    case IR_AND:
    case IR_OR:
    case IR_XOR: far = true; break;
    case IR_SHR:
      if (!(n->fl & F_SAFE)) return false;
      far = true;
      break;
    case IR_LD: found |= a, far = true; break;
    case IR_LDX: found |= a || b, far = true; break;
    case IR_ST: found |= a; break;
    case IR_STX: found |= a || b; break;
    default: return false;
    }
    if (far && o & DD) wild[nwild++] = n->dst;
  }
  return found;
}

// ================================================================ emission: one function
// The instructions from .. to - 1, with their labels.
static void emit_code(Em *e, uint32_t from, uint32_t to) {
  const IrFunc *f = e->f;
  uint32_t b = 0;
  while (b < e->nb && e->blk[b].end <= from) b++;
  uint64_t cold_bits = 0; // per nesting level of the 64 innermost loops: is it a cold copy?
  for (; b < e->nb && e->blk[b].start < to; b++) {
    const Blk *k = &e->blk[b];
    room(&e->t, 128);
    if (k->order && k->label != NONE && k->start >= from) {
      if (e->open) P("  br label %", e->prefix, k->label, "\n");
      P(e->prefix, k->label, ":\n");
      e->open = true;
      // What is known about slots survives only when the block before is the only way in.
      if (!(b && k->npred == 1 && e->blk[b - 1].order && (succ(e, b - 1, 0) == b || succ(e, b - 1, 1) == b)))
        e->epoch++;
    }
    for (uint32_t i = k->start < from ? from : k->start; i < k->end && i < to; i++) {
      const Ins *n = &f->code[i];
      e->cur = b;
      if (e->ntwin) {
        const uint32_t next = try_twin(e, k->start, i, k->end < to ? k->end : to);
        if (next) {
          i = next - 1;
          continue;
        }
      }
      if (n->op == IR_LOOP) {
        cold_bits = cold_bits << 1 | (n->a == 1), e->cold_loops += n->a == 1;
        e->whole = (enabled(e->mod, OPT_whole) && writes_whole_records(f, i)) ||
                   (enabled(e->mod, OPT_tables) && looks_up(f, i)) || n->a == 2;
        e->counts = e->mod->fuses && only_counts(e, i);
        e->tiny = !e->cold_loops && enabled(e->mod, OPT_tiny) && jumps_about(e, i);
        e->streams = !e->cold_loops && !e->whole && !e->tiny && enabled(e->mod, OPT_streams) && reads_streams(e, i);
        for (uint32_t q = 0; q < e->nnest; q++)
          if (e->nest[q]->loop == i) put_nest(e, e->nest[q]);
        for (uint32_t q = 0; q < e->nvloop && e->prefix[0] == 'L'; q++)
          if (e->vloop[q].loop == i) put_vectors(e, q);
        for (uint32_t q = 0; q < e->nscan && e->prefix[0] == 'L'; q++)
          if (e->scan[q] == i) put_scan(e, i);
        if (e->prefix[0] == 'L' && enabled(e->mod, OPT_bytes)) put_byte_loop(e, i);
        for (uint32_t q = 0; q < e->npair && e->prefix[0] == 'L'; q++)
          if (e->pair[q].loop == i) put_pair(e, q);
      } else if (n->op == IR_ENDLOOP) {
        e->whole = e->tiny = e->streams = false, e->cold_loops -= cold_bits & 1, cold_bits >>= 1, e->counts = false;
        for (uint32_t q = 0; q < e->nnest; q++)
          if (e->nest[q]->end == i) end_nest(e, e->nest[q]);
        for (uint32_t q = 0; q < e->nvloop && e->prefix[0] == 'L'; q++)
          if (e->vloop[q].end == i) end_vectors(e, q);
        for (uint32_t q = 0; q < e->npair && e->prefix[0] == 'L'; q++)
          if (e->pair[q].end == i) end_pair(e, q);
      } else if (k->order) {
        emit_ins(e, n);
        for (uint32_t q = 0; q < e->nscan && e->prefix[0] == 'L'; q++)
          if (e->scan[q] + 3 == i) put_long_scan(e, e->scan[q]); // behind the step of a search
      }
    }
  }
}

static void analyse(Em *e, const IrFunc *f, uint32_t classes[256]) {
  e->f = f;
  reserve_tables(e, f);
  memset(e->slot, 0, f->nvreg * sizeof *e->slot);
  memset(e->defblk, 0xff, f->nvreg * sizeof *e->defblk);
  memset(e->stamp, 0, f->nvreg * sizeof *e->stamp);
  if (f->nlabels) memset(e->labmd, 0, f->nlabels * sizeof *e->labmd);
  memset(classes, 0, 256 * sizeof *classes);
  split_blocks(e);
  if (!e->nb) return;
  find_dominators(e);
  find_slots(e, classes);
}

// LLVM inlines what it finds small, and it counts the checks. So a function of a few lines may stay a call where the
// same function in C would not.
static bool looks_large(const Em *e, const IrFunc *f) {
  return enabled(e->mod, OPT_small) && f->ncode <= 40 && !(f->flags & (FN_NOINLINE | FN_COLD));
}

static void emit_func(Em *e, uint32_t fi, const char *linkage, uint32_t level, uint32_t levels) {
  const IrFunc *whole = e->mod->m->funcs[fi], *flat = e->mod->flat[fi], *f = flat ? flat : whole;
  uint32_t classes[256];
  e->fi = fi, e->level = level, e->levels = levels;
  analyse(e, f, classes);
  e->nnest = 0;
  if (enabled(e->mod, OPT_lanes)) find_nests(e);
  IrFunc *jammed = enabled(e->mod, OPT_jam) ? jam_loops(e, f) : NULL;
  if (jammed) { // the same nests are found again, at other places
    while (e->nnest) free_nest(e->nest[--e->nnest]);
    analyse(e, f = jammed, classes);
    if (enabled(e->mod, OPT_lanes)) find_nests(e);
  } else if (flat && !e->nnest && !e->mod->ordered[fi]) {
    analyse(e, f = whole, classes); // it was not worth it
  }
  IrFunc *cut = enabled(e->mod, OPT_chains) ? cut_chains(e, f) : NULL;
  if (cut) {
    while (e->nnest) free_nest(e->nest[--e->nnest]);
    analyse(e, f = cut, classes);
    if (enabled(e->mod, OPT_lanes)) find_nests(e);
  }
  IrFunc *lined = enabled(e->mod, OPT_lines) ? line_up(e, f) : NULL;
  if (lined) {
    while (e->nnest) free_nest(e->nest[--e->nnest]);
    analyse(e, f = lined, classes);
    if (enabled(e->mod, OPT_lanes)) find_nests(e);
  }
  IrFunc *picked = e->mod->pick_small && enabled(e->mod, OPT_picks) ? pick_steps(e, f) : NULL;
  if (picked) {
    while (e->nnest) free_nest(e->nest[--e->nnest]);
    analyse(e, f = picked, classes);
    if (enabled(e->mod, OPT_lanes)) find_nests(e);
  }
  e->nvloop = 0;
  if (enabled(e->mod, OPT_vectors)) find_vectors(e);
  e->nscan = 0;
  if (enabled(e->mod, OPT_scans)) find_scans(e);
  e->npair = 0;
  if (e->mod->pairs && enabled(e->mod, OPT_pairs)) find_pairs(e);
  e->ntwin = 0;
  if (e->mod->twins && enabled(e->mod, OPT_twins)) find_twins(e);
  memset(e->is, 0, f->nvreg);
  for (uint32_t k = 0; k < f->nlens; k++) e->is[f->lens[k]] = IS_LENGTH;
  for (uint32_t i = 0; i < f->ncode; i++)
    if (f->code[i].op == IR_PREFETCH) e->is[f->code[i].a] |= IS_HINT;
  if (e->mod->fuses) find_sums(e);
  alias_metadata(e, classes);

  put_signature(e, fi, linkage, level);
  P(level                                           ? " alwaysinline"
    : f->flags & FN_INLINE || looks_large(e, whole) ? " inlinehint"
                                                    : "",
    f->flags & FN_NOINLINE ? " noinline" : "", f->flags & FN_COLD ? " cold" : "", " #0 {\ne:\n");
  e->next = f->nparams;
  e->epoch = 1;
  e->ntrap = e->cold_loops = 0, e->whole = e->tiny = e->streams = false;
  e->counts = false;
  e->switches = false;
  for (uint32_t v = 1; v < f->nvreg; v++) {
    if (!e->slot[v]) continue;
    room(&e->t, 64);
    e->slot[v] = ssa(e) + 1;
    P("alloca ", TY(f->vty[v]), "\n");
  }
  for (uint32_t i = 0; i < f->nparams; i++) {
    room(&e->t, 128);
    def(e, f->params[i], v_ssa(i, f->vty[f->params[i]]));
    if (!e->mod->old || !(e->is[f->params[i]] & IS_LENGTH)) continue;
    const uint32_t c = ssa(e);
    P("icmp ult i64 %", i, ", 140737488355329\n  call void @llvm.assume(i1 %", c, ")\n");
    e->used.assume = true;
  }

  // What the alias classes say holds for one call of this function. LLVM has to know that: when it copies the
  // function into a loop of its caller and unrolls that loop, two rounds may have passed the same lists the other
  // way round. With the scopes declared here it makes new ones for each copy.
  for (uint32_t c = 1; c < 256; c++) {
    if (!e->cls[c]) continue;
    room(&e->t, 96);
    P("  call void @llvm.experimental.noalias.scope.decl(metadata !", e->cls[c], ")\n");
    e->used.scopes = true;
  }
  put_nest_slots(e);
  put_vector_slots(e);
  e->open = true;
  e->bail = NONE;
  strcpy(e->prefix, "L");
  emit_code(e, 0, f->ncode);
  while (e->nnest) free_nest(e->nest[--e->nnest]);
  free_copy(jammed), free_copy(cut), free_copy(lined), free_copy(picked);
  e->f = whole;
  room(&e->t, 128);
  if (e->open) P("  unreachable\n");
  if (e->switches) P("U:\n  unreachable\n");
  for (uint32_t i = 0; i < e->ntrap; i++) {
    room(&e->t, 192 + e->mod->name[fi].len);
    P("T", i, ":\n  call void @trap.at(i64 ", e->trap[i].kind, ", ptr ");
    put_line(e, e->trap[i].line);
    P(")\n  unreachable\n");
    e->used.rt[RT_trap] = e->used.traps = true;
  }
  P("}\n");
}

// ================================================================ emission: the module
static void put_declarations(Em *e) {
  const Used *u = &e->used;
  static const uint8_t W[4] = {T_I64, T_I32, T_I16, T_I8};
  room(&e->t, 1 << 15);
  for (int w = 0; w < 4; w++) {
    TyArg t = TY(W[w]);
    for (int k = 0; k < 6; k++) {
      if (u->ovf[k][w]) P("declare { ", t, ", i1 } @llvm.", OVF[k], ".with.overflow.", t, "(", t, ", ", t, ")\n");
      for (uint32_t n = 8; n <= 16; n += 4)
        if (u->lanes_ovf[k][w] >> (n - 8) / 4 & 1)
          P("declare { <", n, " x ", t, ">, <", n, " x i1> } @llvm.", OVF[k], ".with.overflow.v", n, t),
              P("(<", n, " x ", t, ">, <", n, " x ", t, ">)\n");
    }
    for (int k = 0; k < 3; k++)
      if (u->bitop[k][w]) P("declare ", t, " @llvm.", BITOP[k], ".", t, "(", t, k < 2 ? ", i1 immarg)\n" : ")\n");
    for (int k = 0; k < 4; k++)
      if (u->sat[k >> 1][w][k & 1])
        P("declare ", t, " @llvm.", SAT[k >> 1], ".sat.", t, ".", FW[k & 1], "(", TY(T_F64 + (k & 1)), ")\n");
  }
  for (uint32_t k = 0; k < 2; k++) // a search on vectors counts the bits of a mask
    for (uint32_t w = 2; w <= 64; w *= 2) {
      bool need = false, have = w >= 8 && u->bitop[k][w == 8 ? 3 : w == 16 ? 2 : w == 32 ? 1 : 0];
      for (uint32_t s = 0; s < u->nscans; s++) need |= u->scans[s].lanes == w && u->scans[s].up == (k == 1);
      if (need && !have) P("declare i", w, " @llvm.", BITOP[k], ".i", w, "(i", w, ", i1 immarg)\n");
    }
  put_scan_functions(e);
  for (int s = 0; s < 2; s++) {
    TyArg t = TY(T_F64 + s);
    for (int k = 0; k < 5; k++) {
      if (u->fun1[k][s]) P("declare ", t, " @llvm.", FUN1[k], ".", FW[s], "(", t, ")\n");
      for (uint32_t n = 8; n <= 16; n += 4)
        if (u->lanes_fun1[k][s] >> (n - 8) / 4 & 1)
          P("declare <", n, " x ", t, "> @llvm.", FUN1[k], ".v", n, FW[s], "(<", n, " x ", t, ">)\n");
      if (k < 2 && u->two_fun1[k][s]) P("declare <2 x ", t, "> @llvm.", FUN1[k], ".v2", FW[s], "(<2 x ", t, ">)\n");
    }
    if (u->two_fuse[s])
      P("declare <2 x ", t, "> @llvm.", FUSE[0], ".v2", FW[s], "(<2 x ", t, ">, <2 x ", t, ">, <2 x ", t, ">)\n");
    for (int k = 0; k < 2; k++) {
      if (u->fuse[k][s]) P("declare ", t, " @llvm.", FUSE[k], ".", FW[s], "(", t, ", ", t, ", ", t, ")\n");
      for (uint32_t n = 8; n <= 16; n += 4)
        if (u->lanes_fuse[k][s] >> (n - 8) / 4 & 1)
          P("declare <", n, " x ", t, "> @llvm.", FUSE[k], ".v", n, FW[s]),
              P("(<", n, " x ", t, ">, <", n, " x ", t, ">, <", n, " x ", t, ">)\n");
    }
  }
  if (u->minus0[0]) P("@minus0.f64 = private externally_initialized constant double -0.0, align 8\n");
  if (u->minus0[1]) P("@minus0.f32 = private externally_initialized constant float -0.0, align 4\n");
  if (u->fence[0]) P("declare double @llvm.arithmetic.fence.f64(double)\n");
  if (u->fence[1]) P("declare float @llvm.arithmetic.fence.f32(float)\n");
  if (u->assume) P("declare void @llvm.assume(i1)\n");
  if (u->scopes) P("declare void @llvm.experimental.noalias.scope.decl(metadata)\n");
  for (uint32_t n = 8; n <= 16; n += 4)
    if (u->lanes_any >> (n - 8) / 4 & 1) P("declare i64 @llvm.vector.reduce.or.v", n, "i64(<", n, " x i64>)\n");
  for (int k = 0; k < 8 * 16; k++) {
    const uint32_t lanes = 8u << k % 16 / 4;
    TyArg t = TY(W[k % 4]);
    if (!(u->reduce[k / 16] >> k % 16 & 1) || (k == VL_OR * 16 && u->lanes_any & 1) || (k == VL_OR * 16 + 4 && u->lanes_any & 4))
      continue;
    P("declare ", t, " @llvm.vector.reduce.", VL_SUM[k / 16], ".v", lanes, t, "(<", lanes, " x ", t, ">)\n");
  }
  for (int k = 0; k < 2 * 16; k++) {
    const uint32_t lanes = 8u << k % 16 / 4;
    TyArg t = TY(W[k % 4]);
    if (!(u->stop[k / 16] >> k % 16 & 1)) continue;
    P("declare <", lanes, " x ", t, "> @llvm.", k < 16 ? "sadd" : "ssub", ".sat.v", lanes, t);
    P("(<", lanes, " x ", t, ">, <", lanes, " x ", t, ">)\n");
  }
  if (u->mem[MEM_COPY]) P("declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1 immarg)\n");
  if (u->mem[MEM_MOVE]) P("declare void @llvm.memmove.p0.p0.i64(ptr, ptr, i64, i1 immarg)\n");
  if (u->mem[MEM_FILL]) P("declare void @llvm.memset.p0.i64(ptr, i8, i64, i1 immarg)\n");
  if (u->prefetch) P("declare void @llvm.prefetch.p0(ptr, i32 immarg, i32 immarg, i32 immarg)\n");
  if (for_x64() && u->tbl & 1) P("declare <32 x i8> @llvm.x86.avx2.pshuf.b(<32 x i8>, <32 x i8>)\n");
  if (for_x64() && u->tbl & 2) P("declare <32 x i8> @llvm.uadd.sat.v32i8(<32 x i8>, <32 x i8>)\n");
  for (uint32_t k = 1; k <= 4; k++) {
    if (!for_arm64() || !(u->tbl >> (k - 1) & 1)) continue;
    P("declare <16 x i8> @llvm.aarch64.neon.tbl", k, ".v16i8(");
    for (uint32_t t = 0; t < k; t++) P("<16 x i8>, ");
    P("<16 x i8>)\n");
  }
  bool merge = enabled(e->mod, OPT_merge);
  if (u->traps) {
    P("define internal void @trap.at(i64 %0, ptr nocapture readonly %1)", merge ? " memory(none)" : "", " #1 {\n");
    P("  %3 = load i32, ptr %1, align 4, !invariant.load !13\n  %4 = zext i32 %3 to i64\n");
    P("  call void @huz_trap(i64 %0, i64 %4)\n  unreachable\n}\n");
  }
  if (u->fails) {
    P("define internal void @fail.at(ptr nocapture readonly %0, i64 %1, ptr nocapture readonly %2)",
      merge ? " memory(argmem: read)" : "", " #1 {\n");
    P("  %4 = load i32, ptr %2, align 4, !invariant.load !13\n  %5 = zext i32 %4 to i64\n");
    P("  call void @huz_check_fail(ptr %0, i64 %1, i64 %5)\n  unreachable\n}\n");
  }
  if (u->frees) put_free_at(e);
  if (u->same) put_same_at(e);
  for (uint32_t id = 0; id < RT_COUNT; id++) {
    if (!u->rt[id]) continue;
    uint8_t at[RT_ARGS], rt[2];
    uint32_t na = rt_types(RT_ARG[id], at), nr = rt_types(RT_RES[id], rt);
    const char *attr = RT_ATTR[id] ? RT_ATTR[id] : "nounwind";
    if ((id == RT_trap || id == RT_check_fail) && !merge) attr = "cold noreturn nounwind";
    P(id == RT_alloc || id == RT_zalloc || id == RT_dup || id == RT_items ? "declare noalias noundef nonnull align 16 "
                                                                          : "declare ");
    put_result_ty(e, rt, nr);
    P(" @huz_", RT_NAME[id], "(");
    // Functions whose memory effects are listed never keep a pointer they are given.
    for (uint32_t i = 0; i < na; i++)
      P(i ? ", " : "", TY(at[i]), at[i] == T_PTR && RT_ATTR[id] && id != RT_grow ? " nocapture" : "");
    P(") ", attr, "\n");
  }
}

// Small functions of other parts are repeated for inlining. near: a function of the part itself calls
// it, and not only such a copy.
static bool worth_copying(const IrFunc *f, bool near) {
  if (f->flags & (FN_NOINLINE | FN_COLD)) return false;
  return f->ncode <= (f->flags & FN_INLINE ? 200 : near ? 24 : 10);
}

// On ARM servers the instructions of the very processor are used, but in the order that suits most of them. LLVM's order
// for the Neoverse N2 made nbody 24% and dijkstra 22% slower (clang 18), and none of 21 programs more than 3% faster.
// Clang ignores -mtune for code that is LLVM's already.
static const char *tuning(void) { return for_arm64() && !for_apple() ? " \"tune-cpu\"=\"generic\"" : ""; }

static void emit_module(Em *e) {
  const Mod *mod = e->mod;
  const IrModule *m = mod->m;
  e->nmd = MD_FIRST;
  e->seen = xzalloc(m->nfuncs);
  room(&e->t, 1024);
  if (mod->layout[0]) P("target datalayout = \"", mod->layout, "\"\n");
  P("target triple = \"", mod->triple, "\"\n");
  P("@huz_ctx = external hidden global [", (uint32_t)HUZ_OFF_MORE, " x i8], align 8\n");
  for (uint32_t k = 0; k < mod->n; k++) {
    uint32_t i = mod->order[k];
    if (mod->part[i] != e->part) continue;
    e->seen[i] = SEEN_NEAR | SEEN_DONE;
    emit_func(e, i, mod->shared[i] ? "define hidden " : "define internal ", 0, mod->levels[i]);
    for (uint32_t l = 1; l <= mod->levels[i]; l++) emit_func(e, i, "define internal ", l, mod->levels[i]);
  }
  e->copying = true;
  for (bool more = mod->nparts > 1; more;) {
    more = false;
    for (uint32_t k = 0; k < mod->n; k++) {
      uint32_t i = mod->order[k];
      if (!(e->seen[i] & (SEEN_NEAR | SEEN_FAR)) || e->seen[i] & SEEN_DONE) continue;
      e->seen[i] |= SEEN_DONE;
      if (worth_copying(m->funcs[i], e->seen[i] & SEEN_NEAR)) {
        emit_func(e, i, "define available_externally hidden ", 0, 0);
        more = true;
      } else {
        put_signature(e, i, "declare hidden ", 0);
        P(" #0\n");
      }
    }
  }
  room(&e->t, 1024);
  if (mod->part[m->entry] == e->part) {
    P("define void @huz_main() #0 {\n  call ", mod->addr_taken[m->entry] ? "" : "fastcc ", "void ");
    P((const Name *)&mod->name[m->entry], "()\n  ret void\n}\n");
  }
  put_declarations(e);
  put_data(e);
  for (uint32_t k = 0; k < mod->n; k++) {
    uint32_t i = mod->order[k];
    if (!(e->seen[i] & SEEN_LINES)) continue;
    room(&e->t, 128 + mod->name[i].len);
    put_table_name(e, i);
    P(" = external hidden constant [", mod->line_at[i + 1] - mod->line_at[i], " x i32], align 4\n");
  }
  size_t n = (size_t)(e->md.p - e->md.base);
  room(&e->t, 256 + sizeof MD_FIXED + n);
  P("attributes #0 = { nounwind", tuning(), " }\nattributes #1 = { cold noinline noreturn nounwind }\n");
  P(MD_FIXED);
  put(&e->t, e->md.base, n);
}

static void em_free(Em *e) {
  free(e->t.base), free(e->md.base);
  free(e->val), free(e->stamp), free(e->slot), free(e->defblk), free(e->is);
  free(e->blk), free(e->order), free(e->stack);
  free(e->lab), free(e->labmd), free(e->trap), free(e->seen);
  free(e->data.base), free(e->item);
}

// ================================================================ bytes

// ================================================================ tools
// /usr/bin/clang is a shim that asks xcode-select where the real one is, and the real driver works
// out the machine's flags again on every run. We ask both once and remember the answers in $TMPDIR.
typedef struct {
  char clang[PATH_MAX], sdk[PATH_MAX];
  char triple[64], layout[256];
  char flags[16 << 10]; // machine flags for clang -cc1, one per line. For x86-64 clang names 130 features and more
  char old[8];          // "old": see Mod.old
} Tools;

static const char *trim(Bytes *b) { // as a string without the final newline
  while (b->n && (b->p[b->n - 1] == '\n' || b->p[b->n - 1] == '\r')) b->n--;
  bytes_add(b, "", 1);
  return (const char *)b->p;
}

// The driver's -### output is one shell-quoted line per command. Take the machine flags from the
// -cc1 line: they are what the driver itself would use for this CPU.
static bool parse_driver_line(char *s, Tools *t) {
  s = strstr(s, "\"-cc1\"");
  if (!s) return false;
  size_t n = 0;
  char word[256], want[32] = "";
  while (*s && *s != '\n') {
    if (*s != '"') {
      s++;
      continue;
    }
    size_t k = 0;
    for (s++; *s && *s != '"'; s++) {
      if (*s == '\\' && s[1]) s++;
      if (k < sizeof word - 1) word[k++] = *s;
    }
    if (*s) s++;
    word[k] = 0;
    if (*want) {
      if (!strcmp(want, "-triple"))
        snprintf(t->triple, sizeof t->triple, "%s", word);
      else
        n += (size_t)snprintf(t->flags + n, sizeof t->flags - n, "%s\n%s\n", want, word);
      if (n >= sizeof t->flags) return false;
      *want = 0;
    } else {
      static const char *const KEEP[] = {"-triple",         "-target-cpu", "-tune-cpu",
                                         "-target-feature", "-target-abi", "-mllvm"};
      for (size_t i = 0; i < sizeof KEEP / sizeof *KEEP; i++)
        if (!strcmp(word, KEEP[i])) snprintf(want, sizeof want, "%s", word);
    }
  }
  return *t->triple && n;
}

// Apple's clang moves "cold" code into functions of its own and compiles those for size. Everything from
// which a cold call is always reached counts as cold, and that is often the hot loop itself: one that
// ends with huz_grow or huz_trap. Only -cc1 of Apple's clang knows the flag against it.
static const char WHOLE[] = "-fno-split-cold-code";
#ifdef _WIN32
#define NO_FILE "NUL"
#else
#define NO_FILE "/dev/null"
#endif

// Does linker.c put the program together? It does so for every target that --target names. For this system link_elf.h or
// link_macho.h is quicker, but the latter knows Apple's own processors only.
static bool elsewhere(void) {
#if defined __APPLE__ && !defined __aarch64__
  return true;
#else
  return target_is_named();
#endif
}

// What clang's driver has to know about the target: for which system (on Windows, too, where the objects are ELF files,
// see link_elf.h) and for which processor. Gives how many words these are: at most 7.
static int put_target(const char **argv, bool native) {
  int n = 0;
  if (elsewhere() || g_target->system == SYS_WINDOWS) argv[n++] = "-target", argv[n++] = g_target->triple;
  if (native) argv[n++] = for_x64() ? "-march=native" : "-mcpu=native";
  for (int i = 0; !native && g_target->cpu[i]; i++) argv[n++] = g_target->cpu[i];
  return n;
}

// Where is clang? On macOS this is a small program that knows where the real one is.
static bool find_clang(char *path, size_t cap) {
  const char *forced = getenv("HUZ_CLANG");
  if (forced) return (size_t)snprintf(path, cap, "%s", forced) < cap;
#ifdef __APPLE__
  if (for_arm64() || for_x64()) return (size_t)snprintf(path, cap, "/usr/bin/clang") < cap;
  // Apple's own does not know other processors. Homebrew's knows all of them, but is in no folder of PATH.
  static const char *const BREW[] = {"/opt/homebrew/opt/llvm", "/usr/local/opt/llvm"};
  for (size_t i = 0; i < sizeof BREW / sizeof *BREW; i++)
    for (int version = 30; version >= 16; version--) {
      const int n = snprintf(path, cap, version == 30 ? "%s/bin/clang" : "%s@%d/bin/clang", BREW[i], version);
      if ((size_t)n < cap && os_is_program(path)) return true;
    }
  return false;
#else
  // The newest one in the folders of PATH; some systems only have names with a version.
  static const char *const NAME[] = {"clang",    "clang-23", "clang-22", "clang-21", "clang-20",
                                     "clang-19", "clang-18", "clang-17", "clang-16"};
  const char *folders = getenv("PATH");
  for (size_t i = 0; i < sizeof NAME / sizeof *NAME; i++)
    for (const char *s = folders ? folders : "/usr/local/bin:/usr/bin:/bin", *end; *s; s = *end ? end + 1 : end) {
      end = s + strcspn(s, PATH_SEPARATORS);
      if (end > s && (size_t)snprintf(path, cap, "%.*s/%s" PROGRAM_ENDING, (int)(end - s), s, NAME[i]) < cap &&
          os_is_program(path))
        return true;
    }
#ifdef _WIN32 // the installer of LLVM does not add its folder to PATH unless it is told to
  const char *programs = getenv("ProgramFiles");
  return programs && (size_t)snprintf(path, cap, "%s\\LLVM\\bin\\clang.exe", programs) < cap && os_is_program(path);
#else
  return false;
#endif
#endif
}

#ifdef __APPLE__
static bool ask(char *const argv[], char *to, size_t cap) {
  Bytes out = {0}, err = {0};
  bool ok = os_run(argv, NULL, 0, &out, &err);
  const char *s = trim(&out);
  if (ok) ok = *s && (size_t)snprintf(to, cap, "%s", s) < cap;
  free(out.p), free(err.p);
  return ok;
}
#endif

// The machine flags for the target. False if clang does not know it, and then *msg says why.
static bool ask_driver(Tools *t, bool native, Bytes *msg) {
  static const char *const PROBE[] = {"-###", "-O3", "-x", "ir", "-c", NO_FILE, "-o", NO_FILE, NULL};
  const char *argv[16] = {t->clang};
  memcpy(argv + 1 + put_target(argv + 1, native), PROBE, sizeof PROBE);
  Bytes out = {0};
  msg->n = 0;
  const bool ok = os_run((char **)argv, NULL, 0, &out, msg);
  trim(msg);
  free(out.p);
  return ok && parse_driver_line((char *)msg->p, t);
}

static bool discover(Tools *t, bool native, char *err, size_t errcap) {
#ifdef __APPLE__
  if (!find_clang(t->clang, sizeof t->clang)) {
    snprintf(err, errcap, "programs for %s need a clang that knows its processor; install it with: brew install llvm",
             g_target->name);
    return false;
  }
  if (!strcmp(t->clang, "/usr/bin/clang") &&
      !ask((char *[]){"/usr/bin/xcrun", "-f", "clang", NULL}, t->clang, sizeof t->clang)) {
    snprintf(err, errcap, "huz build -O needs clang; install the command line tools with: xcode-select --install");
    return false;
  }
  if (!ask((char *[]){"/usr/bin/xcrun", "--show-sdk-path", NULL}, t->sdk, sizeof t->sdk)) t->sdk[0] = 0;
#else
  if (!find_clang(t->clang, sizeof t->clang)) {
    snprintf(err, errcap,
             "%s%s needs clang 16 or newer; "
#ifdef _WIN32
             "install it with: winget install LLVM.LLVM",
#else
             "install it with your package manager, for example: sudo apt install clang",
#endif
             target_is_instant() ? "huz build -O" : "huz build --target ", target_is_instant() ? "" : g_target->name);
    return false;
  }
#endif
  // Windows on ARM imitates an Intel processor for a huz that was built for one. Its clang cannot describe that one.
  Bytes out = {0}, msg = {0};
  bool ok = (native && ask_driver(t, true, &msg)) || ask_driver(t, false, &msg);
  if (!ok) snprintf(err, errcap, "%s cannot make programs for %s: %.300s", t->clang, g_target->name, (char *)msg.p);
  out.n = msg.n = 0;
  size_t n = strlen(t->flags);
  if (ok && n + sizeof WHOLE + 1 < sizeof t->flags &&
      os_run((char *[]){t->clang, "-cc1", "-triple", t->triple, (char *)WHOLE, "-emit-obj", "-x", "ir", NO_FILE, "-o",
                        NO_FILE, NULL},
             NULL, 0, &out, &msg))
    snprintf(t->flags + n, sizeof t->flags - n, "%s\n", WHOLE);
  out.n = msg.n = 0;
  static const char NEW[] = "define i8 @f(i64 range(i64 0, 9) %0) {\n  %2 = trunc nuw i64 %0 to i8\n  ret i8 %2\n}\n",
                    OLD[] = "define i64 @f(ptr nocapture %0) {\n  ret i64 0\n}\n";
  char *const probe[] = {t->clang, "-cc1", "-triple", t->triple, "-emit-obj", "-x", "ir", "-", "-o", "-", NULL};
  strcpy(t->old, ok && os_run(probe, NEW, sizeof NEW - 1, &out, &msg) ? "new" : "old");
  out.n = msg.n = 0;
  if (ok && *t->old == 'o' && !os_run(probe, OLD, sizeof OLD - 1, &out, &msg)) {
    snprintf(err, errcap, "%s is too old for huz build -O, which needs clang 16 or newer", t->clang);
    ok = false;
  }
  out.n = msg.n = 0;
  t->layout[0] = 0; // optional: without it clang fills in its own
  if (ok && os_run((char *[]){t->clang, "-target", t->triple, "-S", "-emit-llvm", "-x", "c", NO_FILE, "-o", "-", NULL},
                   NULL, 0, &out, &msg)) {
    const char *a = strstr(trim(&out), "target datalayout = \"");
    if (a) sscanf(a, "target datalayout = \"%255[^\"]\"", t->layout);
  }
  free(out.p), free(msg.p);
  return ok;
}

uint64_t llvm_clang_id(void) {
  char path[PATH_MAX];
  uint64_t state[3] = {0};
  if (find_clang(path, sizeof path)) os_file_state(path, state);
  return hash_bytes(state, sizeof state);
}

static bool load_tools(Tools *t, bool native, char *err, size_t errcap) {
  memset(t, 0, sizeof *t);
  uint64_t state[3] = {0};
  char path[PATH_MAX], text[sizeof *t + 64];
  if (find_clang(path, sizeof path)) os_file_state(path, state);
  snprintf(path, sizeof path, "%s/huz-clang-7-%u-%llx-%llx-%s-%s", os_temp_folder(), os_user(),
           (unsigned long long)state[0], (unsigned long long)state[2], g_target->name,
           native ? "native" : target_is_named() ? "named" : "portable");
  int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (fd >= 0) {
    // Only trust a file that nobody else can have written: it names a program that we will run.
    ssize_t n = os_is_mine(fd) ? read(fd, text, sizeof text - 1) : 0;
    close(fd);
    if (n > 0) {
      text[n] = 0;
      char *field[6] = {t->clang, t->sdk, t->triple, t->layout, t->old, t->flags}, *s = text;
      size_t cap[6] = {sizeof t->clang,  sizeof t->sdk, sizeof t->triple,
                       sizeof t->layout, sizeof t->old, sizeof t->flags};
      int i = 0;
      for (; i < 6; i++) {
        char *end = i < 5 ? strchr(s, '\n') : strstr(s, "\nend");
        if (!end || (size_t)(end - s) >= cap[i] - 1) break;
        memcpy(field[i], s, (size_t)(end - s));
        field[i][end - s] = 0;
        s = end + 1;
      }
      if (i == 6 && os_is_program(t->clang)) return true;
      memset(t, 0, sizeof *t);
    }
  }
  if (!discover(t, native, err, errcap)) return false;
  int n = snprintf(text, sizeof text, "%s\n%s\n%s\n%s\n%s\n%s\nend\n", t->clang, t->sdk, t->triple, t->layout, t->old,
                   t->flags);
  char fresh[PATH_MAX + 16];
  snprintf(fresh, sizeof fresh, "%s.%d", path, getpid());
  fd = open(fresh, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd >= 0) {
    bool ok = write(fd, text, (size_t)n) == n;
    close(fd);
    if (!ok || !os_replace(fresh, path)) unlink(fresh);
  }
  return true;
}

// ================================================================ cache
// Object files by the hash of what they were made from: after an edit, clang runs only for the parts
// that changed. HUZ_CACHE names the folder; if it is empty there is no cache.
enum { CACHE_LIMIT = 64 << 20, HASH = 32 };

typedef struct {
  char dir[PATH_MAX - 128]; // empty: no cache
  _Atomic uint64_t added;   // bytes written
} Cache;

static void cache_open(Cache *c) {
  if (!cache_folder(c->dir, sizeof c->dir)) c->dir[0] = 0;
}

static void cache_path(const Cache *c, const uint8_t key[HASH], char path[PATH_MAX]) {
  char *p = path + snprintf(path, PATH_MAX, "%s/", c->dir);
  for (int i = 0; i < HASH; i++) p += sprintf(p, "%02x", key[i]);
  memcpy(p, ".o", 3);
}

// An entry is the object followed by the object's own hash, so that a damaged file is noticed.
static bool cache_get(const Cache *c, const uint8_t key[HASH], Bytes *obj) {
  char path[PATH_MAX];
  cache_path(c, key, path);
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  struct stat st;
  uint8_t h[HASH];
  bool ok = fstat(fd, &st) == 0 && st.st_size > HASH && st.st_size < 1 << 30;
  if (ok) {
    size_t n = (size_t)st.st_size;
    bytes_room(obj, n);
    ok = read(fd, obj->p, n) == (ssize_t)n;
    obj->n = n - HASH;
    if (ok) sha256(obj->p, obj->n, h), ok = !memcmp(h, obj->p + obj->n, HASH);
  }
  if (ok)
    os_touch(fd); // the entries that were not used for the longest time are deleted first
  else
    obj->n = 0;
  close(fd);
  return ok;
}

static void cache_put(Cache *c, const uint8_t key[HASH], const Bytes *obj, uint32_t part) {
  char path[PATH_MAX], tmp[PATH_MAX + 32];
  uint8_t h[HASH];
  cache_path(c, key, path);
  snprintf(tmp, sizeof tmp, "%s.%d-%u", path, getpid(), part);
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0) return;
  sha256(obj->p, obj->n, h);
  bool ok = write(fd, obj->p, obj->n) == (ssize_t)obj->n && write(fd, h, HASH) == HASH;
  ok = close(fd) == 0 && ok;
  if (ok && os_replace(tmp, path))
    c->added += obj->n + HASH;
  else
    unlink(tmp); // the disk may be full: go on without
}

typedef struct {
  int64_t used;
  uint64_t size;
  char name[112];
} Entry;

typedef struct {
  Entry *list;
  size_t n, cap;
  uint64_t total;
} Entries;

static void cache_count(void *to, const char *name, uint64_t size, int64_t used) {
  Entries *e = to;
  const size_t len = strlen(name); // only files that this cache has made
  if (strspn(name, "0123456789abcdef") != 2 * HASH || memcmp(name + 2 * HASH, ".o", 2) || len >= sizeof e->list->name)
    return;
  if (e->n == e->cap) e->list = xrealloc(e->list, (e->cap = e->cap * 2 + 256) * sizeof *e->list);
  e->list[e->n].used = used, e->list[e->n].size = size;
  memcpy(e->list[e->n++].name, name, len + 1);
  e->total += size;
}

static int older(const void *a, const void *b) {
  const Entry *x = a, *y = b;
  return x->used != y->used ? (x->used > y->used) - (x->used < y->used) : strcmp(x->name, y->name);
}

// The file "total" counts the bytes in the folder. Only when they pass the limit is the folder read.
static void cache_trim(const Cache *c) {
  char path[PATH_MAX];
  uint64_t total = 0;
  if (!c->added) return;
  snprintf(path, sizeof path, "%s/total", c->dir);
  int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (fd < 0) return;
  os_lock(fd);
  bool known = read(fd, &total, sizeof total) == sizeof total;
  total += c->added;
  if (!known || total > CACHE_LIMIT) {
    Entries e = {0};
    os_each_file(c->dir, cache_count, &e);
    total = e.total;
    if (total > CACHE_LIMIT) { // make room for a while
      qsort(e.list, e.n, sizeof *e.list, older);
      for (size_t i = 0; i < e.n && total > CACHE_LIMIT / 4 * 3; i++) {
        snprintf(path, sizeof path, "%s/%s", c->dir, e.list[i].name);
        if (unlink(path) == 0) total -= e.list[i].size;
      }
    }
    free(e.list);
    snprintf(path, sizeof path, "%s/total", c->dir);
  }
  bool written = os_write_at(fd, &total, sizeof total, 0);
  close(fd); // and unlock
  if (!written) unlink(path);
}

// ================================================================ compiling
typedef struct {
  Em em;
  Bytes obj, msg; // the object file, what clang said
  bool ok;
} Job;

typedef struct {
  const Tools *tools;
  const LlvmOptions *opt;
  char **argv, *flags, level[4]; // the command; it points into flags
  uint8_t how[HASH];             // hash of clang and its flags
  Cache cache;
  Mod mod;
  Job *job;
  uint32_t *rank; // the parts, the largest first
  _Atomic uint32_t next;
} Pool;

// Only the system linker and link_macho.h, which puts programs for the Mac that it runs on together, want objects of
// another kind.
#ifdef __APPLE__
#define OBJECTS_ARE_ELF elsewhere()
#else
#define OBJECTS_ARE_ELF true
#endif

// clang -cc1 is the compiler behind the driver; calling it directly saves the driver's own time.
static void set_command(Pool *p) {
  const Tools *t = p->tools;
  size_t n = 0, lines = 0;
  for (const char *c = t->flags; *c; c++) lines += *c == '\n';
  static const char *const FIXED[] = {
      "-cc1",
      "-emit-obj",
      "-disable-free",
      "-discard-value-names",
      "-mrelocation-model",
      "pic",
      "-pic-level",
      "2",
      "-x",
      "ir",
      "-",
      "-o",
      "-",
      "-w",
      // After unrolling, loop strength reduction expands chains such as x = (x * k + i) % m again and
      // again: 8 levels of zero and sign extensions, formulas with thousands of terms. That was more
      // than half of all the time. With these limits a program of 206 functions takes 420 ms in one
      // clang instead of 910, and no benchmark program gets different machine code.
      "-mllvm",
      "-scalar-evolution-max-cast-depth=3",
      "-mllvm",
      "-scalar-evolution-huge-expr-threshold=32",
      // Moving repeated instructions out into functions of their own helps size, not speed.
      "-mllvm",
      "-enable-machine-outliner=never",
  };
  enum { COUNT = sizeof FIXED / sizeof *FIXED };

  p->argv = xzalloc((COUNT + lines + 16) * sizeof *p->argv);
  p->argv[n++] = (char *)t->clang;
  for (size_t i = 0; i < COUNT; i++) p->argv[n++] = (char *)FIXED[i];
  // A loop whose number of steps is not known gets no copies of its body: most such loops are short,
  // and then the test for the rest costs more than the copies save. Not so on Intel's processors, where
  // fannkuch takes 150 ms with copies and 176 without; on AMD's it makes no difference.
  if (!for_x64()) p->argv[n++] = "-mllvm", p->argv[n++] = "-unroll-runtime=false";
  if (OBJECTS_ARE_ELF) p->argv[n++] = "-ffunction-sections"; // so that the linker can put each one where it wants
  snprintf(p->level, sizeof p->level, "-O%d", p->opt->opt);
  p->argv[n++] = "-triple", p->argv[n++] = (char *)t->triple, p->argv[n++] = p->level;
  if (p->opt->opt > 1) p->argv[n++] = "-vectorize-loops", p->argv[n++] = "-vectorize-slp";
  if (!getenv("HUZ_LLVM_VERIFY")) p->argv[n++] = "-disable-llvm-verifier";
  p->flags = xrealloc(NULL, sizeof t->flags);
  strcpy(p->flags, t->flags);
  bool zen = false, n2 = false;
  for (char *w = p->flags; *w;) { // one in each line
    char *end = w + strcspn(w, "\n");
    if (end > w) p->argv[n++] = w;
    zen |= !strncmp(w, "znver", 5) && w[5] >= '3';
    n2 |= end - w == 11 && !strncmp(w, "neoverse-n2", 11);
    w = *end ? end + 1 : end;
    *end = 0;
  }
  // For AMD's Zen 3 and newer LLVM copies the bodies of loops until they have 108 instructions and more, for Intel's
  // processors 72. Choosing addresses for the long ones takes ten times as long and a third of all the time.
  if (zen) p->argv[n++] = "-mllvm", p->argv[n++] = "-unroll-partial-threshold=72";
  // On AMD's Zen 5 a small loop that lies across two 64-byte lines of memory is slow. The loop that lets an entry
  // sink into a heap is 53 bytes long: where it crossed a line, the whole dijkstra program took 66 to 68 ms, and 61
  // to 63 where it did not, on Windows and on Linux, built by huz or by clang from C (15 builds on each of four
  // machines, no exception). So the innermost loops start at a line there. On Zen 3, Zen 4 and Intel's processors
  // the same crossing costs nothing or up to 2%.
  if (!target_is_named() && cpu_is_zen5()) p->argv[n++] = "-mllvm", p->argv[n++] = "-x86-experimental-pref-innermost-loop-alignment=6";
  // For ARM's Neoverse N2 LLVM makes at most two copies of a loop on vectors. With four, lu is 6% faster and jacobi
  // 3% (clang 18), and none of the other benchmark programs is slower.
  if (n2) p->argv[n++] = "-mllvm", p->argv[n++] = "-force-target-max-vector-interleave=4";

  uint64_t state[3];
  os_file_state(t->clang, state);
  Sha c;
  sha_start(&c);
  sha_add(&c, state, 16);
  for (size_t i = 0; i < n; i++) sha_add(&c, p->argv[i], strlen(p->argv[i]) + 1);
  sha_end(&c, p->how);
}

static bool compile_text(const Pool *p, const char *text, size_t n, Bytes *obj, Bytes *msg) {
  if (os_run(p->argv, text, n, obj, msg) && obj->n) return true;
  // Perhaps this clang wants other -cc1 flags: the driver's interface is the stable one. But it takes twice as long and
  // knows less about huz's code, so the tests do not accept it.
  if (getenv("HUZ_LLVM_VERIFY")) return false;
  if (p->opt->verbose)
    fprintf(stderr, "huz: clang -cc1 failed: %.*s\n", msg->n > 200 ? 200 : (int)msg->n, (char *)msg->p);
  const char *const rest[] = {p->level, "-w", "-x", "ir", "-c", "-", "-o", "-",
                              strstr(p->tools->flags, WHOLE) ? "-Xclang" : NULL, WHOLE, NULL};
  const char *drv[24] = {p->tools->clang};
  memcpy(drv + 1 + put_target(drv + 1, !p->opt->portable), rest, sizeof rest);
  Bytes said = {0};
  obj->n = 0;
  bool ok = os_run((char **)drv, text, n, obj, &said) && obj->n;
  if (said.n)
    free(msg->p), *msg = said;
  else
    free(said.p);
  return ok;
}

static void compile_part(Pool *p, uint32_t k) {
  Job *j = &p->job[k];
  double t0 = now_ms();
  j->em.mod = &p->mod, j->em.part = k;
  emit_module(&j->em);
  double t1 = now_ms();
  const char *text = j->em.t.base;
  size_t n = (size_t)(j->em.t.p - text);
  uint8_t key[HASH];
  bool cached = false;
  if (p->cache.dir[0]) {
    Sha c;
    sha_start(&c);
    sha_add(&c, p->how, HASH);
    sha_add(&c, text, n);
    sha_end(&c, key);
    j->ok = cached = cache_get(&p->cache, key, &j->obj);
  }
  if (!cached) {
    j->ok = compile_text(p, text, n, &j->obj, &j->msg);
    if (j->ok && p->cache.dir[0]) cache_put(&p->cache, key, &j->obj, k);
  }
  if (p->opt->verbose)
    fprintf(stderr, "huz: part %u: about %u instructions, %zu KB of LLVM code in %.1f ms, %s %.1f ms\n", k,
            p->mod.weight[k], n >> 10, t1 - t0, cached ? "from the cache in" : "compiled in", now_ms() - t1);
}

static void *compile_parts(void *arg) {
  Pool *p = arg;
  for (uint32_t k; (k = p->next++) < p->mod.nparts;) compile_part(p, p->rank[k]);
  return NULL;
}

static void compile_all(Pool *p) {
  enum { MOST = 64 };

  const char *jobs = getenv("HUZ_JOBS");
  uint32_t n = jobs ? (uint32_t)atoi(jobs) : os_cores();
  if (n > MOST) n = MOST;
  if (n > p->mod.nparts) n = p->mod.nparts;
  pthread_t thread[MOST];
  bool started[MOST] = {false};
  for (uint32_t i = 1; i < n; i++) started[i] = pthread_create(&thread[i], NULL, compile_parts, p) == 0;
  compile_parts(p);
  for (uint32_t i = 1; i < n; i++)
    if (started[i]) pthread_join(thread[i], NULL);
  cache_trim(&p->cache);
}

// ================================================================ linking
#include "link.h"
#ifndef __APPLE__
#include "link_elf.h"
#elif defined __aarch64__
#include "link_macho.h"
#else
#define put_together build_elsewhere
#endif

// ================================================================ elsewhere
// The runtime for a system that this compiler has no finished one for (runtime.c): clang compiles its source, which
// takes up to a second and happens once, since the object is kept in the cache like every other one.
static bool build_runtime(Pool *p, Bytes *obj, char *err, size_t errcap) {
  static const char *const FLAGS[] = {
      "-std=gnu17", "-O3", "-w", "-nostdlibinc", // it needs no header that does not belong to clang
      "-DHUZ_LINKED", "-DHUZ_CALLS_BY_NAME",
#ifdef HUZ_RT_DEBUG
      "-DHUZ_RT_DEBUG", "-DHUZ_SMALL_MAX=0",
#endif
      "-fPIE", "-fvisibility=hidden", "-fno-math-errno", "-fno-stack-protector", "-fno-asynchronous-unwind-tables",
      "-ffunction-sections", "-fdata-sections", // what a program does not use is left out of it
      "-x", "c", "-c", "-", "-o", "-", NULL};
  if (g_target->finished && !getenv("HUZ_LLVM_RUNTIME") && runtime_object(g_target->finished, obj)) return true;
  const char *argv[64] = {p->tools->clang};
  int n = 1 + put_target(argv + 1, false);
  for (int i = 0; g_target->runtime[i]; i++) argv[n++] = g_target->runtime[i];
  memcpy(argv + n, FLAGS, sizeof FLAGS);
  const Bytes text = runtime_text();
  uint8_t key[HASH];
  Sha c;
  sha_start(&c);
  sha_add(&c, p->how, HASH);
  for (int i = 1; argv[i]; i++) sha_add(&c, argv[i], strlen(argv[i]) + 1);
  sha_add(&c, text.p, text.n);
  sha_end(&c, key);
  bool ok = p->cache.dir[0] && cache_get(&p->cache, key, obj);
  if (!ok) {
    const double t = now_ms();
    Bytes msg = {0};
    ok = os_run((char **)argv, text.p, text.n, obj, &msg) && obj->n;
    if (!ok)
      snprintf(err, errcap, "clang cannot compile huz's runtime for %s: %.*s", g_target->name, (int)msg.n, (char *)msg.p);
    if (ok && p->cache.dir[0]) cache_put(&p->cache, key, obj, NONE), cache_trim(&p->cache);
    if (ok && p->opt->verbose)
      fprintf(stderr, "huz: runtime for %s compiled in %.1f ms\n", g_target->name, now_ms() - t);
    free(msg.p);
  }
  free(text.p);
  return ok;
}

static bool build_elsewhere(Pool *p, const char *path, char *err, size_t errcap) {
  const Mod *mod = &p->mod;
  Bytes runtime = {0}, exe = {0};
  if (!build_runtime(p, &runtime, err, errcap)) return free(runtime.p), false;
  const double t = now_ms();
  link_keep(&runtime, "huz_ctx", NULL, 0); // the table of functions is for instant builds: this program calls by name
  const Bytes **obj = xzalloc((mod->nparts + 1ull) * sizeof *obj);
  for (uint32_t k = 0; k < mod->nparts; k++) obj[k] = &p->job[k].obj;
  obj[mod->nparts] = &runtime;
  // The line tables and the names of the files are not in the parts, see the top of this file.
  LinkTable *table = xzalloc((mod->n + 1ull) * sizeof *table);
  uint32_t n = 0;
  char *names = xrealloc(NULL, mod->symbols_size + mod->n * 8ull), *to = names;
  table[n++] = (LinkTable){"huz_files", mod->m->data, file_names_size(mod->m) + 1, 1, false};
  for (uint32_t k = 0; k < mod->n; k++) {
    const uint32_t f = mod->order[k], lines = mod->line_at[f + 1] - mod->line_at[f];
    if (!lines) continue;
    table[n++] = (LinkTable){to, mod->line + mod->line_at[f], lines * sizeof *mod->line, 4, false};
    to += sprintf(to, "huz:%s", mod->symbol[f]) + 1;
  }
  const LinkInput in = {.id = os_file_name(path), .obj = obj, .nobj = mod->nparts + 1,
                        .nplaced = enabled(mod, OPT_place) ? mod->nparts : 0, .table = table, .ntable = n};
  const bool ok = link_program(&in, &exe, err, errcap) && write_exe(path, &exe, err, errcap);
  if (ok && p->opt->verbose) fprintf(stderr, "huz: linked for %s in %.1f ms\n", g_target->name, now_ms() - t);
  free(obj), free(table), free(names), free(runtime.p), free(exe.p);
  return ok;
}

// ================================================================ parts
// Names get a prefix, so that no function of the program is mistaken for one of the C library, and a
// number if an earlier function has the same name.
static void make_names(Mod *mod) {
  const IrModule *m = mod->m;
  size_t total = 16, mask = 63;
  for (uint32_t k = 0; k < mod->n; k++) total += strlen(m->funcs[mod->order[k]]->name) + 16;
  while (mask < mod->n * 2ull) mask = mask * 2 + 1;
  const char **seen = xzalloc((mask + 1) * sizeof *seen);
  char *p = mod->symbol_arena = xrealloc(NULL, total), *q = mod->name_arena = xrealloc(NULL, total * 3);
  for (uint32_t k = 0; k < mod->n; k++) {
    uint32_t i = mod->order[k];
    size_t n = strlen(m->funcs[i]->name), at;
    char *name = memcpy(p, m->funcs[i]->name, n + 1);
    for (uint32_t copy = 2;; copy++) {
      at = hash_bytes(name, strlen(name)) & mask;
      while (seen[at] && strcmp(seen[at], name)) at = (at + 1) & mask;
      if (!seen[at]) break;
      sprintf(name + n, "#%u", copy);
    }
    mod->symbol[i] = seen[at] = name;
    p = name + strlen(name) + 1;

    mod->name[i].text = q;
    memcpy(q, "@\"huz.", 6), q += 6;
    for (const char *s = name; *s; s++) {
      uint8_t c = (uint8_t)*s;
      if (c >= 32 && c < 127 && c != '"' && c != '\\')
        *q++ = (char)c;
      else
        q += sprintf(q, "\\%02X", c);
    }
    *q++ = '"';
    mod->name[i].len = (uint32_t)(q - mod->name[i].text);
  }
  mod->symbols_size = (size_t)(p - mod->symbol_arena);
  free(seen);
}

// A function that calls itself spends much of its time on calls. Inlining copies of it into itself saves
// most of them, and if the function is pure LLVM also finds the calls that compute the same thing.
// Returns the number of levels that fit the budget; tail calls become loops anyway.
// x86-64 has half as many registers. There, a copy in a loop costs more than its call: what both loops need no longer
// fits. (queens on an AMD EPYC 7763: 184 ms without copies, 204 ms with them. On an Apple M5 they save 2%.)
static uint32_t recursion_levels(const IrFunc *f, uint32_t fi) {
  enum { BUDGET = 170, MOST = 3 };

  uint32_t calls = 0, tail = 0, levels = 0, loops = 0;
  if (f->flags & (FN_NOINLINE | FN_COLD) || f->ncode > BUDGET / 2) return 0;
  for (uint32_t i = 0; i < f->ncode; i++) {
    const Ins *n = &f->code[i], *r = n + 1;
    loops += n->op == IR_LOOP, loops -= n->op == IR_ENDLOOP;
    if (n->op != IR_CALL || n->a != fi) continue;
    if (loops && for_x64()) return 0;
    calls++;
    tail += i + 1 < f->ncode && r->op == IR_RET && r->c == n->c >> 16 &&
            !memcmp(&f->extra[r->b], &f->extra[n->b + (n->c & 0xffff)], r->c * 4);
  }
  if (calls == tail) return 0;
  for (uint32_t total = f->ncode, layer = total; levels < MOST; levels++) {
    layer *= calls, total += layer;
    if (total > BUDGET) break;
  }
  return levels;
}

// f(n - 2) + f(n - 1): the copies of f in f only share their calls if f(n - 1) comes first. The other way
// round f(n - 3) belongs to both, but the first one is made only if n - 2 is large enough, and then LLVM
// does not see that the second is the same. So the calls of one block that differ in nothing but the step
// go in the order of their steps: 1, 2, 3.
// Nobody can tell the order: the function only computes, has no loops, and whatever can fail in it fails
// with the same message at the same place. (Which of two calls runs out of stack first depends on the
// build anyway.)
typedef struct {
  uint32_t at, def, base, arg;
  int64_t step;
} SelfCall; // def: the instruction that computes argument number arg

static bool self_call(const IrFunc *f, uint32_t at, uint32_t from, const uint32_t *written, uint32_t arg, SelfCall *s) {
  const uint32_t v = f->extra[f->code[at].b + arg];
  for (uint32_t i = from; i < at; i++) {
    const Ins *d = &f->code[i];
    if (!(OPND[d->op] & DD) || d->dst != v) continue;
    if ((d->op != IR_SUB && d->op != IR_ADD) || (d->fl & (F_IMM | F_SAFE)) != (F_IMM | F_SAFE) || written[v] != 1 ||
        written[d->a])
      return false;
    const int64_t by = (int32_t)d->b;
    *s = (SelfCall){.at = at, .def = i, .base = d->a, .arg = arg, .step = d->op == IR_SUB ? -by : by};
    return by > 0;
  }
  return false;
}

static bool same_but_step(const IrFunc *f, const SelfCall *s, const SelfCall *t, const uint32_t *written) {
  const uint32_t *x = &f->extra[f->code[s->at].b], *y = &f->extra[f->code[t->at].b];
  for (uint32_t a = 0; a < f->nparams; a++)
    if (a != s->arg && (x[a] != y[a] || written[x[a]])) return false;
  return s->base == t->base && (s->step < 0) == (t->step < 0);
}

static IrFunc *order_calls(const IrFunc *f, uint32_t fi) {
  enum { MOST = 8 };

  uint32_t *written = xzalloc((f->nvreg + 1ull) * sizeof *written), *read = xzalloc((f->nvreg + 1ull) * sizeof *read),
           v[32], ncalls = 0, fails = 0, line = 0;
  bool ok = f->nparams > 0, moved = false;
  for (uint32_t i = 0; ok && i < f->ncode; i++) {
    const Ins *n = &f->code[i];
    const bool call = n->op == IR_CALL && n->a == fi;
    ncalls += call;
    ok = n->op != IR_LOOP && (call || n->op == IR_RET || only_computes(n));
    if (has_check(n) || n->op == IR_TRAP || n->op == IR_RT) {
      const uint32_t kind = n->op == IR_TRAPIF || n->op == IR_TRAP                                     ? n->c
                            : n->op == IR_BOUND                                                        ? TRAP_BOUNDS
                            : n->op == IR_ADD || n->op == IR_SUB || n->op == IR_MUL || n->op == IR_NEG ? TRAP_OVERFLOW
                                                                                                       : 0;
      if (!kind || (fails && (kind != fails || line != n->line))) ok = false; // 0: it has several messages, or a text
      fails = kind, line = n->line;
    }
    uint32_t k = ok ? writes(f, n, v, 32) : 0;
    ok = ok && k <= 32;
    while (ok && k-- > 0) written[v[k]]++;
    k = ok ? reads(f, n, v, 32) : 0;
    ok = ok && k <= 32;
    while (ok && k-- > 0) read[v[k]]++;
  }
  // first[i]: 1 + the first instruction of those that now stand where i stood; next[]: the one behind it.
  uint32_t *first = xzalloc(f->ncode * sizeof *first), *next = xzalloc(f->ncode * sizeof *next);
  uint8_t *gone = xzalloc(f->ncode);
  for (uint32_t i = 0, from = 0; ok && ncalls > 1 && i < f->ncode; i++) {
    const Ins *n = &f->code[i];
    if (n->op == IR_LABEL || is_branch(n) || n->op == IR_JMP) from = i + 1;
    if (gone[i] || n->op != IR_CALL) continue;
    SelfCall s[MOST];
    uint32_t k = 0;
    for (uint32_t arg = 0; k < 2 && arg < f->nparams; arg++) {
      k = 0;
      for (uint32_t j = i; j < f->ncode && k < MOST; j++) {
        const Ins *m = &f->code[j];
        if (m->op == IR_LABEL || is_branch(m) || m->op == IR_JMP || m->op == IR_RET) break;
        bool fits = m->op == IR_CALL && !gone[j] && self_call(f, j, from, written, arg, &s[k]) &&
                    (!k || same_but_step(f, &s[0], &s[k], written));
        for (uint32_t r = 0; fits && r < f->nrets; r++) fits = written[f->extra[m->b + f->nparams + r]] == 1;
        k += fits;
        if (!k) break;
      }
    }
    if (k < 2) continue;
    for (uint32_t a = 1; a < k; a++) {
      const SelfCall t = s[a];
      uint32_t b = a;
      for (; b > 0 && llabs(s[b - 1].step) > llabs(t.step); b--) s[b] = s[b - 1];
      s[b] = t;
    }
    uint32_t *to = &first[i], last = 0;
    for (uint32_t a = 0; a < k; a++) {
      const uint32_t def = s[a].def, x = f->code[def].dst;
      if (!gone[def] && (def > i || read[x] == 1)) { // else somebody else needs it where it is
        *to = def + 1, to = &next[def], gone[def] = 1;
        moved |= def < last, last = def;
      }
      *to = s[a].at + 1, to = &next[s[a].at], gone[s[a].at] = 1;
      moved |= s[a].at < last, last = s[a].at;
    }
  }
  Copy *c = NULL;
  if (moved) {
    c = xzalloc(sizeof *c);
    c->f = *f;
    c->f.code = NULL, c->f.ncode = 0;
    c->f.extra = xrealloc(NULL, (f->nextra + 1ull) * sizeof *f->extra),
    memcpy(c->f.extra, f->extra, f->nextra * sizeof *f->extra);
    c->f.vty = xrealloc(NULL, f->nvreg + 1ull), memcpy(c->f.vty, f->vty, f->nvreg);
    for (uint32_t i = 0; i < f->ncode; i++) {
      for (uint32_t k = first[i]; k; k = next[k - 1]) copy_ins(c, f->code[k - 1]);
      if (!gone[i]) copy_ins(c, f->code[i]);
    }
  }
  free(gone), free(first), free(next), free(read), free(written);
  return c ? &c->f : NULL;
}

// Where to cut a large program. Only the functions themselves decide, never the number of jobs or of
// cores: that would change the program. And a change of one function must not move the cuts behind it,
// or the cache would be of no use: a hash of the function's name tells whether a part ends there. Large
// functions end a part more often, so parts differ less in size.
enum { WHOLE_MAX = 2000, PART_MIN = 250, PART_MEAN = 400, PART_MAX = 1000 };

static uint32_t weigh(const IrFunc *f) { // in steps, so that small changes do not count
  uint32_t w = 16;
  while (w < f->ncode) w += w / 2;
  return w;
}

static void cut(Mod *mod) {
  const IrModule *m = mod->m;
  uint64_t total = 0, sum = 0;
  uint32_t part = 0, w = 0;
  for (uint32_t k = 0; k < mod->n; k++) total += m->funcs[mod->order[k]]->ncode;
  mod->weight = xzalloc((mod->n + 1ull) * sizeof *mod->weight);
  const char *forced = getenv("HUZ_LLVM_PARTS"); // for tests
  uint64_t want = forced ? strtoul(forced, NULL, 10) : 0;
  for (uint32_t k = 0; k < mod->n; k++) {
    uint32_t i = mod->order[k];
    const IrFunc *f = m->funcs[i];
    mod->part[i] = part;
    mod->weight[part] += f->ncode;
    sum += f->ncode, w += weigh(f);
    bool end = want ? sum * want / (total + 1) > part
                    : w >= PART_MAX ||
                          (w >= PART_MIN && hash_bytes(mod->symbol[i], strlen(mod->symbol[i])) % PART_MEAN < weigh(f));
    if (end && k + 1 < mod->n && (want || total > WHOLE_MAX)) part++, w = 0;
  }
  mod->nparts = part + 1;
}

// ---------------------------------------------------------------- what comes back as it went in
// quicksort(a!, from, to) changes numbers in the list, not the list: where it lies, how long it is and how much
// room it has come back as they went in. A caller that knows this goes on with its own values and takes nothing out
// of the result. LLVM then sees that the length is the same behind the call (an index that was tested against it
// need not be tested again), and it drops results that nobody reads and arguments that were only handed on for
// them. That frees registers: Windows passes four arguments in registers, and a list alone takes three.
// kept[f][k] - 1 is the parameter that result k of function f always is, 0 if it may be something else.
static void find_kept(Mod *mod) {
  const IrModule *m = mod->m;
  mod->kept = xzalloc(m->nfuncs * sizeof *mod->kept);
  for (uint32_t x = 0; x < mod->n; x++) { // every `ret` gives the same parameter back ...
    const IrFunc *f = m->funcs[mod->order[x]];
    if (!f->nrets || f->nparams > 254) continue;
    uint8_t *kept = mod->kept[mod->order[x]] = xzalloc(f->nrets);
    bool first = true;
    for (uint32_t i = 0; i < f->ncode; i++) {
      const Ins *n = &f->code[i];
      if (n->op != IR_RET) continue;
      for (uint32_t k = 0; k < f->nrets; k++) {
        uint32_t p = 0, v = k < n->c ? f->extra[n->b + k] : 0;
        while (p < f->nparams && f->params[p] != v) p++;
        const uint8_t now = p < f->nparams && f->vty[v] == f->rets[k] ? (uint8_t)(p + 1) : 0;
        kept[k] = first || kept[k] == now ? now : 0;
      }
      first = false;
    }
  }
  for (bool more = true; more;) { // ... and nothing writes it but a call that gives it back itself
    more = false;
    for (uint32_t x = 0; x < mod->n; x++) {
      const IrFunc *f = m->funcs[mod->order[x]];
      uint8_t *kept = mod->kept[mod->order[x]];
      for (uint32_t i = 0; kept && i < f->ncode; i++) {
        const Ins *n = &f->code[i];
        const uint8_t *theirs = n->op == IR_CALL ? mod->kept[n->a] : NULL;
        uint32_t v[64], na = n->c & 0xffff, nw = n->op == IR_CALL ? n->c >> 16 : writes(f, n, v, 64);
        for (uint32_t k = 0; k < f->nrets; k++) {
          if (!kept[k]) continue;
          const uint32_t mine = f->params[kept[k] - 1];
          bool fine = n->op == IR_CALL || nw <= 64;
          for (uint32_t j = 0; fine && j < nw; j++)
            if (n->op != IR_CALL)
              fine = v[j] != mine;
            else if (f->extra[n->b + na + j] == mine)
              fine = theirs && j < m->funcs[n->a]->nrets && theirs[j] && f->extra[n->b + theirs[j] - 1] == mine;
          if (!fine) kept[k] = 0, more = true;
        }
      }
    }
  }
}

static void prepare(Mod *mod, const IrModule *m) {
  mod->off = switched_off();
  const bool again = for_x64() || getenv("HUZ_LLVM_ENDS") != NULL; // see end_after. For tests: on every processor
  if (enabled(mod, OPT_ends) && (mod->ends = split_ends(m, enabled(mod, OPT_unroll), again))) m = &mod->ends->m;
  uint32_t nf = m->nfuncs, sp = 0;
  mod->m = m, mod->any_nest = getenv("HUZ_LLVM_NESTS") != NULL;
  mod->line_least = getenv("HUZ_LLVM_LINES") ? (uint32_t)atoi(getenv("HUZ_LLVM_LINES")) : LINE_LEAST; // for tests
  mod->pick_small = for_x64() ? PICK_X86 : mod->n2 ? PICK_N2 : PICK_ARM;
  mod->pick_small_f = for_x64() ? PICK_X86 : for_apple() ? PICK_ARM : PICK_N2;
  // The fence keeps the old jump a jump (see pick_steps): for whole numbers on ARM. Where a long list had a jump
  // before, it keeps the code that it had.
  mod->pick_fence = !for_x64(), mod->pick_fence_f = false;
  mod->pairs = for_apple() || getenv("HUZ_LLVM_PAIRS") != NULL; // see llvm_pairs.h. For tests: on every processor
  mod->twins = for_apple() || getenv("HUZ_LLVM_TWINS") != NULL; // see llvm_twins.h
  if (getenv("HUZ_LLVM_PICKS")) { // for tests: the same on every processor
    mod->pick_small = mod->pick_small_f = (uint32_t)strtoul(getenv("HUZ_LLVM_PICKS"), NULL, 10) & INT32_MAX;
    mod->pick_fence = mod->pick_fence_f = true;
  }
  if (mod->any_nest) mod->more_lanes = !strcmp(getenv("HUZ_LLVM_NESTS"), "16") ? 16 : !strcmp(getenv("HUZ_LLVM_NESTS"), "12") ? 12 : 0;
  mod->scan_one = for_arm64() && !for_apple() ? SCAN_ONE_ARM_SERVER : SCAN_ONE;
  mod->scan_bytes = SCAN_BYTES;
  if (getenv("HUZ_LLVM_SCANS")) {
    unsigned one = 0, bytes = 0;
    sscanf(getenv("HUZ_LLVM_SCANS"), "%u,%u", &one, &bytes);
    mod->scan_one = (uint8_t)(one > 32 ? 32 : one), mod->scan_bytes = (uint8_t)(bytes > 64 ? 64 : bytes);
  }
  mod->name = xzalloc(nf * sizeof *mod->name), mod->symbol = xzalloc(nf * sizeof *mod->symbol);
  mod->reach = xzalloc(nf), mod->addr_taken = xzalloc(nf), mod->shared = xzalloc(nf);
  mod->part = xzalloc(nf * sizeof *mod->part), mod->levels = xzalloc(nf);
  mod->plain = xzalloc(nf), mod->flat = xzalloc(nf * sizeof *mod->flat), mod->ordered = xzalloc(nf);
  // Walk the call graph from the entry. The order keeps callers close to what they call, and does not
  // depend on the numbers of the functions.
  uint32_t *order = mod->order = xrealloc(NULL, nf * 2ull * sizeof *order), *stack = order + nf;
  mod->reach[m->entry] = 1;
  stack[sp++] = m->entry;
  while (sp) {
    const IrFunc *f = m->funcs[order[mod->n++] = stack[--sp]];
    if (enabled(mod, OPT_unroll)) mod->levels[order[mod->n - 1]] = (uint8_t)recursion_levels(f, order[mod->n - 1]);
    for (uint32_t i = f->ncode; i-- > 0;) {
      const Ins *k = &f->code[i];
      mod->fuses |= k->op == IR_FMA || k->op == IR_FMS || k->fl & F_RELAX;
      if (k->op != IR_CALL && k->op != IR_FNADDR) continue;
      if (k->op == IR_FNADDR) mod->addr_taken[k->a] = 1;
      if (!mod->reach[k->a]) mod->reach[k->a] = 1, stack[sp++] = k->a;
    }
  }
  find_kept(mod);
  for (uint32_t k = 0; enabled(mod, OPT_order) && k < mod->n; k++) {
    const uint32_t i = order[k];
    if (mod->levels[i]) mod->ordered[i] = (mod->flat[i] = order_calls(m->funcs[i], i)) != NULL;
  }
  for (uint32_t k = 0; (enabled(mod, OPT_lanes) || enabled(mod, OPT_jam)) && k < mod->n; k++)
    if (!mod->flat[order[k]]) mod->flat[order[k]] = inline_in_nests(mod, order[k]);
  make_names(mod);
  collect_lines(mod);
  cut(mod);
  // A function needs a visible symbol if another part calls it, or if a copy in another part does.
  for (bool more = mod->nparts > 1; more;) {
    more = false;
    for (uint32_t i = 0; i < mod->n; i++) {
      uint32_t x = order[i];
      const IrFunc *f = m->funcs[x];
      bool copied = mod->shared[x] && worth_copying(f, true);
      for (uint32_t k = 0; k < f->ncode; k++) {
        if (f->code[k].op != IR_CALL && f->code[k].op != IR_FNADDR) continue;
        uint32_t g = f->code[k].a;
        if (!mod->shared[g] && (copied || mod->part[g] != mod->part[x])) mod->shared[g] = 1, more = true;
      }
    }
  }
}

// ================================================================ the build
static bool write_text(const char *path, uint32_t part, const Txt *t, char *err, size_t errcap) {
  char name[PATH_MAX];
  snprintf(name, sizeof name, part ? "%s.%u" : "%s", path, part);
  FILE *o = fopen(name, "wb");
  size_t n = (size_t)(t->p - t->base);
  bool ok = o && fwrite(t->base, 1, n, o) == n;
  if (o) ok = fclose(o) == 0 && ok;
  if (!ok) snprintf(err, errcap, "cannot write %s: %s", name, strerror(errno));
  return ok;
}

static int by_number(const void *a, const void *b) {
  uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}

// Is this one of the machine flags (a whole line of them)?
static bool has_flag(const char *flags, const char *line) {
  const size_t n = strlen(line);
  for (const char *at = flags; (at = strstr(at, line)) != NULL; at += n)
    if ((at == flags || at[-1] == '\n') && (at[n] == '\n' || !at[n])) return true;
  return false;
}

// Compile all parts. The result is the same for any number of jobs.
static bool pool_run(Pool *p, const IrModule *m, const LlvmOptions *opt, char *err, size_t errcap) {
  Tools *tools = xrealloc(NULL, sizeof *tools);
  p->tools = tools, p->opt = opt;
  if (!load_tools(tools, !opt->portable, err, errcap)) return false;
  p->mod.triple = tools->triple, p->mod.layout = tools->layout, p->mod.old = !strcmp(tools->old, "old");
  p->mod.wide512 = has_flag(tools->flags, "+avx512f"), p->mod.zen4 = has_flag(tools->flags, "znver4");
  p->mod.n2 = has_flag(tools->flags, "neoverse-n2");
  p->mod.tables = for_arm64() || has_flag(tools->flags, "+avx2");
  prepare(&p->mod, m);
  m = p->mod.m; // with the functions that `ends` cut in two
  uint32_t n = p->mod.nparts;
  set_command(p);
  cache_open(&p->cache);
  p->job = xzalloc(n * sizeof *p->job);
  p->rank = xrealloc(NULL, n * sizeof *p->rank);
  uint64_t *key = xrealloc(NULL, n * sizeof *key);
  for (uint32_t k = 0; k < n; k++) key[k] = (uint64_t)(NONE - p->mod.weight[k]) << 32 | k;
  qsort(key, n, sizeof *key, by_number);
  for (uint32_t k = 0; k < n; k++) p->rank[k] = (uint32_t)key[k];
  free(key);
  compile_all(p);
  for (uint32_t k = 0; k < n; k++) {
    const Bytes *msg = &p->job[k].msg;
    if (p->job[k].ok) continue;
    snprintf(err, errcap, "clang failed: %.*s", (int)(msg->n > 600 ? 600 : msg->n), msg->n ? (char *)msg->p : "");
    return false;
  }
  return true;
}

static void pool_free(Pool *p) {
  Mod *m = &p->mod;
  for (uint32_t k = 0; p->job && k < m->nparts; k++)
    em_free(&p->job[k].em), free(p->job[k].obj.p), free(p->job[k].msg.p);
  free(p->job), free(p->rank), free(p->argv), free(p->flags), free((void *)p->tools);
  for (uint32_t i = 0; m->flat && i < m->m->nfuncs; i++) free_copy(m->flat[i]);
  for (uint32_t i = 0; m->kept && i < m->m->nfuncs; i++) free(m->kept[i]);
  free(m->kept);
  free(m->flat), free(m->plain), free(m->ordered);
  free(m->order), free(m->name), free(m->name_arena), free(m->symbol), free(m->symbol_arena), free(m->line),
      free(m->line_at);
  free(m->reach), free(m->addr_taken), free(m->shared), free(m->part), free(m->weight), free(m->levels);
  free_ends(m->ends);
  free(p);
}

bool llvm_build(const IrModule *m, const char *path, const LlvmOptions *o, char *err, size_t errcap) {
  LlvmOptions opt = o ? *o : (LlvmOptions){0};
  if (opt.opt < 1 || opt.opt > 3) opt.opt = 3;
  opt.portable |= target_is_named();
  double t0 = now_ms();
  Pool *p = xzalloc(sizeof *p);
  bool ok = pool_run(p, m, &opt, err, errcap);
  for (uint32_t k = 0; opt.emit_ll && p->job && k < p->mod.nparts; k++)
    if (!write_text(opt.emit_ll, k, &p->job[k].em.t, err, errcap)) ok = false;
  ok = ok && (elsewhere() ? build_elsewhere : put_together)(p, path, err, errcap);
  if (opt.verbose) fprintf(stderr, "huz: optimised build in %.1f ms\n", now_ms() - t0);
  pool_free(p);
  return ok;
}
#endif
