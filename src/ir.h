// ir.h - the contract between the huz front end and its two back ends.
//
// The front end flattens every value (records, lists, strings, optionals, unions) into scalar
// virtual registers before it reaches this IR, so a back end only ever sees integers, pointers and
// floats. The IR is linear: instructions in order, labels inline, control falls through unless an
// instruction says otherwise. It is NOT SSA: a vreg may be assigned many times.
//
// Guarantees the front end gives:
//   * every use of a vreg is reached only by paths that assigned it first
//   * back edges only target a label inside the innermost LOOP/ENDLOOP pair around the jump
//   * a vreg first assigned inside a loop never carries a value into the next iteration, so a
//     vreg is live across a whole loop only if it was assigned before that loop's IR_LOOP
//   * every path ends in IR_RET, IR_TRAP or a call to a runtime function that never returns
//   * registers have the types that the instructions name, except that i64 and u64 stand for each other, and
//     that a comparison or bound test of 64 bits and an index may use a narrower integer
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HUZ_LENGTH_MAX (1ll << 47) // no list or text can be longer: the memory of a process ends there

// ---------------------------------------------------------------- types
// Integers narrower than 64 bits live in 64-bit registers in canonical form: sign-extended for
// signed types, zero-extended for unsigned types and bool. Every op must keep results canonical.
typedef enum { T_I64, T_U64, T_I32, T_U32, T_I16, T_U16, T_I8, T_U8, T_BOOL, T_PTR, T_F64, T_F32, T_COUNT } IrTy;

static inline bool ty_is_float(int t) { return t == T_F64 || t == T_F32; }

static inline bool ty_is_signed(int t) { return t == T_I64 || t == T_I32 || t == T_I16 || t == T_I8; }

static inline int ty_size(int t) {
  static const uint8_t s[T_COUNT] = {8, 8, 4, 4, 2, 2, 1, 1, 1, 8, 8, 4};
  return s[t];
}

// ---------------------------------------------------------------- conditions
// Signedness comes from the operand type. Float comparisons are IEEE: every condition except NE is
// false when an operand is NaN, and NE is true.
typedef enum { CC_EQ, CC_NE, CC_LT, CC_LE, CC_GT, CC_GE } IrCc;

// ---------------------------------------------------------------- flags
enum {
  F_IMM = 1,    // operand b is not a vreg but a signed 32-bit immediate stored in Ins.b
  F_SAFE = 2,   // the check this op would make is proven unnecessary (overflow, zero divisor, shift
                // count, cast range). The result is exact: LLVM may mark it nsw/nuw.
  F_NOT = 4,    // IR_JCC only: jump when the condition is NOT true (matters for NaN)
  F_LIKELY = 8, // IR_JCC/IR_JNZ/IR_JZ: the jump is usually taken
  F_UNLIKELY =
      16,       // IR_JCC/IR_JNZ/IR_JZ: the jump is rarely taken. IR_TRAPIF: two conditions in one; one jump is enough
  F_RELAX = 32, // float op the program wrote in relaxed form: may be reassociated and vectorised
  F_WRAP = 64,  // IR_CAST: wrap/saturate instead of trapping
};

// ---------------------------------------------------------------- instructions
// Notation: "dst = ..." writes vreg dst. ty is Ins.ty, x is Ins.x. Traps report Ins.line.
#define IR_OPS(X)                                                                                       \
  X(NOP)    /* x != 0: here stood BOUND a, b, which cannot fail. 1: nowhere in this round of the    \
                innermost loop, 2: at this place                                                */   \
  X(ICONST) /* dst:ty = 64-bit integer (b = low half, c = high half); also null for T_PTR      */       \
  X(FCONST) /* dst:ty = f64 bit pattern (b = low, c = high); for T_F32 convert the f64 value    */      \
  X(DATA)   /* dst:PTR = address of module data + b; c = the item's bytes, x = its alignment    */      \
  X(FNADDR) /* dst:PTR = address of function a                                                  */      \
  X(MOV)    /* dst:ty = a                                                                       */      \
  X(BITS)   /* dst:ty = the 64 bits of a, which has type x (int/ptr <-> f64/int/ptr)            */      \
  X(ADD)    /* dst:ty = a + b, trap OVERFLOW unless F_SAFE. ints only, b may be F_IMM            */     \
  X(SUB)    /* same for a - b                                                                   */      \
  X(MUL)    /* same for a * b                                                                   */      \
  X(DIV)    /* truncating; trap DIVZERO if b == 0, OVERFLOW for MIN / -1, unless F_SAFE          */     \
  X(REM)    /* sign follows a; same traps as DIV                                                 */     \
  X(ADDW)   /* wrapping a + b (modulo 2^bits of ty, result canonical); b may be F_IMM            */     \
  X(SUBW)                                                                                               \
  X(MULW)                                                                                               \
  X(ADDF) /* flagging: dst:ty = a + b modulo 2^bits (canonical), and BOOL vreg c |= overflowed.   \
                Never traps; b may be F_IMM. Used to test a whole loop's arithmetic up front    */     \
  X(SUBF)                                                                                               \
  X(MULF)                                                                                               \
  X(MULHI)  /* dst:U64 = high 64 bits of the unsigned 128-bit product a * b                     */      \
  X(CLZ)    /* dst:I64 = leading zero bits of a within the width of ty (width if a is 0)        */      \
  X(CTZ)    /* dst:I64 = trailing zero bits, same rule                                          */      \
  X(POPCNT) /* dst:I64 = number of one bits of a within the width of ty                         */      \
  X(MATCH)  /* dst:U64 = all bits set in each of the 8 bytes of a that equals b's lowest byte    */     \
  X(NEG)    /* dst:ty = -a, trap OVERFLOW (MIN, or any nonzero unsigned) unless F_SAFE           */     \
  X(AND)    /* bitwise, ints and bool; b may be F_IMM                                            */     \
  X(OR)                                                                                                 \
  X(XOR)                                                                                                \
  X(NOT)  /* bitwise not for ints, logical not for bool                                        */       \
  X(SHL)  /* bits shifted out are lost; trap SHIFT if b >= bits(ty) unless F_SAFE; F_IMM ok    */       \
  X(SHR)  /* arithmetic for signed ty, logical for unsigned; same trap                         */       \
  X(FADD) /* floats: strict IEEE unless F_RELAX                                                */       \
  X(FSUB)                                                                                               \
  X(FMUL)                                                                                               \
  X(FDIV)                                                                                               \
  X(FMA) /* dst:ty = a * b + c with ONE rounding (fused)                                      */        \
  X(FMS) /* dst:ty = c - a * b with ONE rounding (fused)                                      */        \
  X(FNEG)                                                                                               \
  X(FABS)                                                                                               \
  X(FSQRT)                                                                                              \
  X(FFLOOR)                                                                                             \
  X(FCEIL)                                                                                              \
  X(FTRUNC)                                                                                             \
  X(CMP)      /* dst:BOOL = a <cc x> b, operands have type ty; b may be F_IMM (ints)               */   \
  X(SEL)      /* dst:ty = a ? b : c  (a is BOOL)                                                   */   \
  X(CAST)     /* dst:ty = a converted from type x. int->int and float->int trap CAST when the       \
                value does not fit, unless F_SAFE. With F_WRAP: int->int keeps the low bits,        \
                float->int saturates and NaN gives 0. int->float and float->float never trap    */   \
  X(LD)       /* dst:ty = load [a + (int32)c]                                                      */   \
  X(ST)       /* store ty [a + (int32)c] = b                                                       */   \
  X(LDX)      /* dst:ty = load [a + b * size(ty)], b is an integer vreg or F_IMM                   */   \
  X(STX)      /* store ty [a + b * size(ty)] = c, b is an integer vreg or F_IMM                    */   \
  X(LEA)      /* dst:PTR = a + b * (int32)c, b is an integer vreg or F_IMM                         */   \
  X(BOUND)    /* trap BOUNDS unless (u64)a < (u64)b; b is a vreg or F_IMM                          */   \
  X(TRAPIF)   /* trap with kind c if a (BOOL) is true                                              */   \
  X(TRAP)     /* trap with kind c, does not continue                                               */   \
  X(GROW)     /* if ((i64)c >= (i64)b) { a, b = rt grow(a, b, c, dst) }: a = data pointer vreg      \
                (in/out), b = capacity vreg (in/out), c = length vreg, dst = ELEMENT SIZE in bytes \
                (a plain number, not a vreg). The growing path is rare                          */   \
  X(NEW)      /* dst:PTR = block of c bytes, 1 <= c <= HUZ_SMALL_MAX, contents undefined           */   \
  X(DEL)      /* free block a of c bytes that came from NEW (or alloc of the same size)            */   \
  X(CALL)     /* call function a. extra[b..]: args vregs, then result vregs.                        \
                c = nargs | nresults << 16, x = CALL_*                                           */   \
  X(RT)       /* call runtime function a (RtId in rt.h), same layout as CALL. From CFUN on: a       \
                function of another library, see below                                          */   \
  X(LABEL)    /* label a                                                                           */   \
  X(JMP)      /* goto label a                                                                      */   \
  X(JCC)      /* if (a <cc x> b) goto label c; operands have type ty; b may be F_IMM (ints)        */   \
  X(JNZ)      /* if (a) goto label c, a is BOOL or an integer                                      */   \
  X(JZ)       /* if (!a) goto label c                                                              */   \
  X(SWITCH)   /* goto label extra[b + a]; a is an integer already known to be in 0..c-1            */   \
  X(RET)      /* return extra[b .. b+c]                                                            */   \
  X(LOOP)     /* loop region starts (no code). Properly nested. a = 1 marks the rarely run, fully     \
                checked copy of a loop: do not unroll or vectorise it, treat it as cold. a = 2 (only   \
                made by llvm_lines.h): a few single rounds in front of a loop, do not vectorise  */ \
  X(ENDLOOP)  /* loop region ends (no code)                                                        */   \
  X(PREFETCH) /* hint: [a + (int32)c] is needed soon. Never faults, whatever the address is       */

// Alias classes: LD, ST, LDX and STX carry a number in x. 0 = may touch anything. Two accesses in one
// function with different non-zero numbers never touch the same memory, because huz lists have
// exactly one owner. 255 classes at most.
typedef enum {

#define X(n) IR_##n,
  IR_OPS(X)
#undef X
      IR_OP_COUNT
} IrOp;

typedef struct Ins {
  uint8_t op, ty, x, fl;
  uint32_t dst;
  uint32_t a, b, c;
  uint32_t line; // file index << 22 | line number, 0 = unknown
} Ins;           // 24 bytes

typedef enum {
  TRAP_OVERFLOW = 1,
  TRAP_BOUNDS,
  TRAP_DIVZERO,
  TRAP_SHIFT,
  TRAP_CAST,
  TRAP_NONE,
  TRAP_UNREACHABLE,
  TRAP_NEGLEN,
  TRAP_MEMORY,
  TRAP_STACK,
  TRAP_NULL,
  TRAP_COUNT
} TrapKind;

// ---------------------------------------------------------------- functions of other libraries
// IR_RT with a = CFUN + k calls function k of this table as C does. Its arguments have the types that stand here: the
// registers hold their values, but may be of a wider type. A whole number comes back as the 64 bits of the register in
// which C returns it: only the bits that its type has mean something.
enum { CFUN = 1 << 16, CFUN_ARGS = 64 };

typedef struct {
  const char *lib, *name; // as the program writes them: NUL-terminated
  const char *folder;     // of the source file, if lib is a path; or ""
  bool more;              // in C its parameters end with `...`
  uint8_t nargs, nfixed;  // the arguments behind the first nfixed ones are for `...`, which C passes in another way
  uint8_t result;         // IrTy: T_I64, T_PTR, T_F64, T_F32, or T_COUNT for nothing
  uint8_t arg[CFUN_ARGS]; // IrTy
  _Atomic bool used;      // the program calls it, so it has to be there when the program starts
} CFun;
extern CFun *g_cfuns;
extern uint32_t g_ncfuns;

// ---------------------------------------------------------------- functions and modules
enum { FN_INLINE = 1, FN_NOINLINE = 2, FN_COLD = 4 };

enum { CALL_INLINE = 1, CALL_QUIET = 2 }; // Ins.x of a CALL: the function is an FN_INLINE; it writes no memory

typedef struct IrFunc {
  const char *name; // unique, may hold any printable character
  Ins *code;
  uint32_t ncode;
  uint32_t *extra; // operand lists for CALL, RT, RET, SWITCH
  uint32_t nextra;
  uint8_t *vty;     // IrTy of each vreg; vreg 0 is never used
  uint32_t nvreg;   // valid vregs are 1 .. nvreg-1
  uint32_t *lens;   // vregs in which parameters, loads and results of calls are lengths or capacities of
  uint32_t nlens;   // lists and texts: from 0 to HUZ_LENGTH_MAX
  uint32_t *params; // vregs that receive the arguments
  uint32_t nparams;
  uint8_t *rets; // IrTy of each result
  uint32_t nrets;
  uint32_t nlabels; // labels are 0 .. nlabels-1
  uint32_t flags;   // FN_*
  uint32_t index;   // its number in calls; 0 also stands for unknown
} IrFunc;

typedef struct IrModule {
  IrFunc **funcs;
  uint32_t nfuncs;
  uint32_t entry; // function run by the program: no params, no results
  uint8_t *data;  // read-only data; offset 0 holds the source file names, each NUL-terminated,
  uint64_t ndata; // ended by an empty name
  uint64_t cfuns, cfuns_size; // the list for huz_find_cfuns (rt_extern.h), which is a part of the data; 0: there is none
} IrModule;

const char *ir_op_name(int op);
const char *ir_ty_name(int ty);
void ir_dump_func(const IrFunc *f, void *file /* FILE* */);
void ir_check(const IrFunc *f); // ir_check.c: stops if f breaks a promise made here. Only in checking builds
