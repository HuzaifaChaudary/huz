// backend.h - how the driver talks to the two back ends.
#pragma once
#include "ir.h"
#include "rt.h"

// Hash of everything that goes into the executable (main.c), or zeros. Both back ends store it in the file (as its
// LC_UUID or build id), so that the next build can see that there is nothing to do.
extern uint8_t g_build_id[16];

// Does the program call a runtime function of HUZ_RT_MORE (rt.h)? Then both back ends give it the larger runtime.
extern _Atomic bool g_more;

// HUZ_NO=name,name turns single optimisations off, to measure and test them. These are the front end's
// own; llvm.c has more.
#define FRONT_SWITCHES(X)                                                                          \
  X(ahead)   /* loops fetch map entries and far-apart elements before they need them */            \
  X(early)   /* loops that step a number to pick their places read those places early */           \
  X(once)    /* index and overflow checks of a loop are made once, before it starts */             \
  X(ranges)  /* checks that can never fail are left out, see ranges.c */                           \
  X(choose)  /* small ifs become choices without a jump, see choose.h (needs ranges) */            \
  X(sums)    /* sums and products of a loop variable are tested once, in front of the loop */      \
  X(callers) /* what all callers of a function pass is known in it, and what it returns in them */ \
  X(holds)   /* what a list holds is what the program stores into it (needs callers) */            \
  X(closer)  /* a range that was set to a round limit is worked out again (needs callers) */       \
  X(words)   /* loops that copy up to 64 bytes become 8-byte moves */                              \
  X(twice)   /* a search in a map is not repeated if nothing has changed since */                  \
  X(parts)   /* for x in text.split(c) and text.lines() finds the parts on the way */              \
  X(inline)  /* instant builds: small functions are compiled into their callers */                 \
  X(tidy)    /* instant builds: values are reused, and what is fixed in a loop is done before it */

enum {

#define X(name) OFF_##name##_,
  FRONT_SWITCHES(X)
#undef X
      OFF_COUNT
};
extern uint32_t g_off; // one bit for each
#define ON(name) (!(g_off >> OFF_##name##_ & 1))

// ranges.c: leaves out checks of f that can never fail, and turns small ifs into choices. The code and the types of the
// registers may be new arrays afterwards, which stay valid until this thread calls it again. llvm: for which back end?
void find_safe(IrFunc *f, bool llvm);
// The same for a whole program whose functions are all there. What they pass to each other counts, too.
void find_safe_all(IrFunc **fs, uint32_t n, uint32_t entry);

// ---------------------------------------------------------------- native code (a64.c for arm64, x64.c for x86-64)
// Instant builds: IR -> machine code, no external tools. The driver compiles functions on several
// threads. Each thread owns one CodeBuf and appends finished functions to it, so nothing is shared.

typedef enum { REL_CALL, REL_DATA, REL_FN } RelKind;

// REL_CALL targets that are not functions but slow paths that native.c puts in every image
#define CALL_NEW 0xfffffffeu
#define CALL_GROW 0xffffffffu

typedef struct {
  uint32_t at;     // byte offset in CodeBuf.code of the first instruction to patch
  uint32_t kind;   // REL_CALL: a call of function `target`, or of one of these two
  uint32_t target; // REL_DATA: the address of module data + `target`; REL_FN: the address of a function
} CodeRel;

typedef struct {
  uint8_t *code;
  uint32_t len, cap;
  CodeRel *rel;
  uint32_t nrel, relcap;
  bool calls[RT_COUNT]; // the functions of the runtime that the code calls
  void *scratch;        // private to the back end: reusable tables, so compiling a function does not allocate
} CodeBuf;

typedef struct {
  uint32_t buf; // index of the CodeBuf that holds the code
  uint32_t off; // byte offset in that buffer
  uint32_t len;
} CodeFn;

// The driver sets this so that small functions can be compiled into their callers: the IR of function fn,
// or NULL if it is not worth it. native_compile calls it on its own thread. The result stays valid and shares
// nothing with the function being compiled. NULL, the default: nothing is inlined.
extern const IrFunc *(*native_callee)(uint32_t buf_index, uint32_t fn);

// Append the machine code of f to b. Thread-safe as long as each thread uses its own b.
// Generated code expects HuzCtx* in x28 (arm64) or r15 (x86-64). On arm64 it never touches x18.
void native_compile(CodeBuf *b, const IrFunc *f, uint32_t buf_index, CodeFn *out);
void native_buf_free(CodeBuf *b);
// The same for the other one of the two processors (other.c).
void other_compile(CodeBuf *b, const IrFunc *f, uint32_t buf_index, CodeFn *out);
void other_buf_free(CodeBuf *b);

// ---------------------------------------------------------------- native images (native.c)
typedef struct {
  CodeBuf *bufs;
  uint32_t nbufs;
  CodeFn *fns; // by function index
  uint32_t nfns;
  uint32_t entry;
  const uint8_t *data; // see IrModule.data
  uint64_t ndata;
} NativeImage;

typedef struct NativeCode NativeCode;
// Copy the image into executable memory of this process and patch it. NULL on failure (see err).
NativeCode *native_load(const NativeImage *img, char *err, size_t errcap);
// Run function `fn` (no parameters, no results) with &huz_ctx in its register.
void native_call(NativeCode *c, uint32_t fn);
void native_unload(NativeCode *c);
// Write a standalone executable. Replaces `path` atomically.
bool native_write_exe(const NativeImage *img, const char *path, char *err, size_t errcap);
// The same for another system: with linker.c and the runtime for it, which is inside this compiler (runtime.c).
bool native_link_exe(const NativeImage *img, const char *path, char *err, size_t errcap);
// Is there a whole executable at `path` that was made from what g_build_id stands for? Both back ends.
bool exe_is_current(const char *path);

// ---------------------------------------------------------------- LLVM (llvm.c)
typedef struct {
  bool portable;       // for every processor that g_target names, not only for this model. Always so for other systems
  int opt;             // 1..3, default 3
  const char *emit_ll; // also write the LLVM IR here, or NULL
  bool verbose;        // print the commands and their time to stderr
} LlvmOptions;

// Another number after clang has changed. Quick: it does not run anything.
uint64_t llvm_clang_id(void);

// Optimised build: IR -> LLVM IR text -> clang -> executable at `path`.
bool llvm_build(const IrModule *m, const char *path, const LlvmOptions *o, char *err, size_t errcap);
