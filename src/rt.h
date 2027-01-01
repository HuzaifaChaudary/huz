// rt.h - the huz runtime as compiled code sees it.
//
// Compiled code reaches the runtime through one HuzCtx. The native back end keeps its address in
// x28; the LLVM back end uses the global `huz_ctx`. Every runtime function follows the C ABI.
#pragma once
#include <stdint.h>

// Compiled code calls functions the same way on every system with the same processor, also on Windows, which has its own.
#ifdef _WIN32
#define HUZ_ABI __attribute__((sysv_abi))
#else
#define HUZ_ABI
#endif

#define HUZ_EMPTY 4088    // address of buffers without memory; so close to a page end that nothing reads past it
#ifndef HUZ_SMALL_MAX     // the checking build sets 0: compiled code then calls alloc and free for every block
#define HUZ_SMALL_MAX 512 // blocks up to this size come from the 16-byte size classes
#endif

// X(name, results, arguments). i = any integer or bool in a 64-bit register, p = pointer, d = f64.
// Two results come back as a C struct of two 64-bit words (x0, x1 on arm64).
//
// These are in every program.
#define HUZ_RT_BASE(X)                                                                           \
  X(trap, "", "ii")         /* TrapKind, line. Never returns                                 */  \
  X(check_fail, "", "pii")  /* message, length, line. Never returns                          */  \
  X(alloc, "p", "i")        /* bytes (0 gives a non-null dummy)                              */  \
  X(zalloc, "p", "i")       /* zero-filled                                                   */  \
  X(free, "", "pi")         /* block, the byte size it was allocated with                    */  \
  X(grow, "pi", "piii")     /* ptr, cap, len, elem size -> ptr, cap with room for len + 1    */  \
  X(reserve, "pi", "piiii") /* ptr, cap, len, extra, elem size -> ptr, cap, room len + extra */  \
  X(copy, "", "ppi")        /* dst, src, bytes; must not overlap                             */  \
  X(move, "", "ppi")        /* dst, src, bytes; may overlap                                  */  \
  X(fill, "", "pii")        /* dst, byte value, bytes                                        */  \
  X(out_str, "", "pi")                                                                           \
  X(out_int, "", "i")                                                                            \
  X(out_uint, "", "i")                                                                           \
  X(out_f64, "", "d") /* shortest text that reads back as the same number              */        \
  X(out_f32, "", "d")                                                                            \
  X(out_fix, "", "di") /* value, digits after the point                                 */       \
  X(out_byte, "", "i")                                                                           \
  X(out_bool, "", "i")                                                                           \
  X(fmt_int, "i", "pi") /* write text at p (24 bytes of room), return its length         */      \
  X(fmt_uint, "i", "pi")                                                                         \
  X(fmt_f64, "i", "pd") /* 32 bytes of room                                              */      \
  X(fmt_f32, "i", "pd")                                                                          \
  X(fmt_fix, "i", "pdi") /* 360 bytes of room                                             */     \
  X(str_eq, "i", "pipi")                                                                         \
  X(str_cmp, "i", "pipi") /* -1, 0, 1                                                      */    \
  X(str_hash, "i", "pi")                                                                         \
  X(str_find, "i", "pipi")   /* byte offset or -1                                             */ \
  X(parse_int, "ii", "pi")   /* value, ok                                                     */ \
  X(parse_f64, "ii", "pi")   /* f64 bits, ok                                                  */ \
  X(read_file, "pi", "pi")   /* path -> data, length; null, 0 if it failed                    */ \
  X(write_file, "i", "pipi") /* path, data -> ok                                              */ \
  X(read_in, "pi", "")       /* all of standard input                                         */ \
  X(arg_count, "i", "")                                                                          \
  X(arg, "pi", "i")                                                                              \
  X(clock_ns, "i", "")                                                                           \
  X(exit, "", "i")      /* never returns                                                 */      \
  X(sort_i64, "", "pi") /* ascending, in place                                           */      \
  X(sort_u64, "", "pi")                                                                          \
  X(sort_f64, "", "pi")                                                                          \
  X(sort_narrow, "", "pii") /* numbers of 1, 2 or 4 bytes: list, length, kind, see rt.c       */ \
  X(sort_str, "", "pi")                                                                          \
  X(byte_mask, "i", "pii")  /* text, bytes left, byte -> which of the next 64 are this byte   */ \
  X(append, "pi", "piipi")  /* ptr, cap, len, text, bytes -> ptr, cap with the text added     */ \
  X(dup, "p", "pi")         /* a new block with these bytes                                   */ \
  X(items, "p", "ii")       /* a new block for so many elements of this size                  */ \
  X(parse_uint, "ii", "pi") /* value, ok                                                      */ \
  X(words, "ii", "pi")      /* a text of up to 16 bytes as two words, zeros behind its end    */ \
  X(utf8, "i", "pi")        /* 1 if these bytes are UTF-8                                     */ \
  X(hex, "pi", "pi")        /* two digits for each byte -> a new text                         */ \
  X(unhex, "pi", "pi")      /* digits -> a new block with the bytes; null, 0 if one is wrong  */ \
  X(pack, "i", "pi")        /* a number, 7 bits in each byte, at p -> its 1 to 10 bytes       */ \
  X(unpack, "ii", "pi")     /* the number at the start of n bytes, its bytes; 0 bytes: none   */

// These are only in programs that call one of them: there are two start programs for instant builds and two runtimes for
// build -O, without them and with them (HUZ_MORE in native.mk and llvm.mk, g_more in backend.h). Each list has a file of
// its own, which says what the functions do and is included at the end of rt.c. At most 6 letters for the arguments, and
// HUZ_ABI in front of each definition.
#define HUZ_RT_SYS(X)                                     /* rt_sys.h: what the next ones have in common   */ \
  X(sys_problem, "pi", "") /* why the last thing that failed did so -> text, empty if nothing did */
#define HUZ_RT_PROC(X)                                    /* rt_proc.h: this program and other programs    */ \
  X(os_now, "i", "")                                      /* nanoseconds since the start of 1970           */ \
  X(os_sleep, "", "i")                                    /* milliseconds                                  */ \
  X(os_env, "pi", "pi") X(os_env_at, "pi", "i") X(os_env_set, "i", "pipii")                                 \
  X(os_folder, "pi", "") X(os_enter, "i", "pi") X(os_program, "pi", "") X(os_computer, "pi", "")              \
  X(os_random, "i", "pi") X(os_number, "i", "i") X(os_stopped, "i", "") X(os_flush, "", "")                   \
  X(proc_start, "i", "pii") X(proc_pipe, "i", "i") X(proc_wait, "i", "ii") X(proc_kill, "i", "ii")            \
  X(proc_run, "i", "pipiii") X(proc_taken, "pi", "i")
#define HUZ_RT_FILES(X)                                   /* rt_files.h: files and folders                 */ \
  X(file_open, "i", "pii") X(file_close, "i", "i") X(file_read, "i", "ipiii") X(file_write, "i", "ipii")      \
  X(file_size, "i", "i") X(file_cut, "i", "ii") X(file_sync, "i", "ii") X(file_lock, "i", "iii")              \
  X(file_info, "i", "pipii") X(file_list, "pi", "pi") X(file_target, "pi", "pi") X(file_real, "pi", "pi")     \
  X(file_space, "i", "pi") X(file_mode, "i", "pii") X(file_touch, "i", "pii") X(file_folder, "i", "pi")       \
  X(file_remove, "i", "pii") X(file_rename, "i", "pipi") X(file_copy, "i", "pipi") X(file_link, "i", "pipii")

#define HUZ_RT_MORE(X) HUZ_RT_SYS(X) HUZ_RT_PROC(X) HUZ_RT_FILES(X)

#define HUZ_RT(X) HUZ_RT_BASE(X) HUZ_RT_MORE(X)

typedef enum {

#define X(n, r, a) RT_##n,
  HUZ_RT_BASE(X) RT_MORE, // the first one of HUZ_RT_MORE
  RT_LAST_BASE = RT_MORE - 1,
  HUZ_RT_MORE(X)
#undef X
      RT_COUNT
} RtId;

#define HUZ_FN_SLOTS 96 // fixed, so offsets below never move
#define HUZ_CLASSES 33  // class k holds blocks of 16*k bytes, 1 <= k <= 32

typedef struct HuzCtx {
  void *fn[HUZ_FN_SLOTS];         // offset 0: runtime entry points by RtId
  void *free_small[HUZ_CLASSES];  // offset 768: heads of the free lists; the first 8 bytes of a
                                  // free block point to the next one
  char *bump, *bump_end;          // fresh memory that NEW falls back to
  const char *files;              // module data: NUL-terminated file names, for trap messages
  HUZ_ABI int64_t (*entry)(void); // LLVM builds only
#ifdef HUZ_MORE
  void *more[RT_COUNT - RT_MORE]; // the functions of HUZ_RT_MORE, as in fn
#endif
} HuzCtx;

#define HUZ_OFF_FREE (HUZ_FN_SLOTS * 8) // byte offset of free_small in HuzCtx
#define HUZ_OFF_MORE ((HUZ_FN_SLOTS + HUZ_CLASSES + 4) * 8)
// Where a runtime function stands in HuzCtx, in words
#define HUZ_SLOT(id) ((id) < RT_MORE ? (id) : HUZ_OFF_MORE / 8 + (id) - RT_MORE)

extern HuzCtx huz_ctx;

void huz_rt_init(int argc, char **argv, const char *files);      // fills huz_ctx
void huz_rt_message(const char *text) __attribute__((noreturn)); // to the standard error output, then end
void huz_rt_flush(void);                                         // write buffered output
int huz_rt_leaks(void); // -DHUZ_RT_DEBUG only: report blocks still in use, give the exit code

typedef struct {
  void *p;
  int64_t n;
} HuzPN;

typedef struct {
  int64_t a, b;
} HuzII;

// C prototypes: huz_<name>
HUZ_ABI void huz_trap(int64_t kind, int64_t line) __attribute__((noreturn));
HUZ_ABI void huz_check_fail(const char *p, int64_t n, int64_t line) __attribute__((noreturn));
HUZ_ABI void *huz_alloc(int64_t n);
HUZ_ABI void *huz_zalloc(int64_t n);
HUZ_ABI void huz_free(void *p, int64_t n);
HUZ_ABI HuzPN huz_grow(void *p, int64_t cap, int64_t len, int64_t elem);
HUZ_ABI HuzPN huz_reserve(void *p, int64_t cap, int64_t len, int64_t extra, int64_t elem);
HUZ_ABI void huz_copy(void *d, const void *s, int64_t n);
HUZ_ABI void huz_move(void *d, const void *s, int64_t n);
HUZ_ABI void huz_fill(void *d, int64_t v, int64_t n);
HUZ_ABI void huz_out_str(const char *p, int64_t n);
HUZ_ABI void huz_out_int(int64_t v);
HUZ_ABI void huz_out_uint(uint64_t v);
HUZ_ABI void huz_out_f64(double v);
HUZ_ABI void huz_out_f32(double v);
HUZ_ABI void huz_out_fix(double v, int64_t digits);
HUZ_ABI void huz_out_byte(int64_t v);
HUZ_ABI void huz_out_bool(int64_t v);
HUZ_ABI int64_t huz_fmt_int(char *p, int64_t v);
HUZ_ABI int64_t huz_fmt_uint(char *p, uint64_t v);
HUZ_ABI int64_t huz_fmt_f64(char *p, double v);
HUZ_ABI int64_t huz_fmt_f32(char *p, double v);
HUZ_ABI int64_t huz_fmt_fix(char *p, double v, int64_t digits);
HUZ_ABI int64_t huz_str_eq(const char *a, int64_t n, const char *b, int64_t m);
HUZ_ABI int64_t huz_str_cmp(const char *a, int64_t n, const char *b, int64_t m);
HUZ_ABI int64_t huz_str_hash(const char *p, int64_t n);
HUZ_ABI int64_t huz_str_find(const char *a, int64_t n, const char *b, int64_t m);
HUZ_ABI int64_t huz_byte_mask(const char *p, int64_t n, int64_t c);
HUZ_ABI HuzII huz_parse_int(const char *p, int64_t n);
HUZ_ABI HuzII huz_parse_uint(const char *p, int64_t n);
HUZ_ABI HuzII huz_parse_f64(const char *p, int64_t n);
HUZ_ABI HuzPN huz_append(void *p, int64_t cap, int64_t len, const void *s, int64_t n);
HUZ_ABI void *huz_dup(const void *p, int64_t n);
HUZ_ABI HuzII huz_words(const char *p, int64_t n);
HUZ_ABI int64_t huz_utf8(const char *p, int64_t n);
HUZ_ABI HuzPN huz_hex(const char *p, int64_t n);
HUZ_ABI HuzPN huz_unhex(const char *p, int64_t n);
HUZ_ABI int64_t huz_pack(char *p, uint64_t v);
HUZ_ABI HuzII huz_unpack(const char *p, int64_t n);
HUZ_ABI void *huz_items(int64_t n, int64_t size);
HUZ_ABI HuzPN huz_read_file(const char *p, int64_t n);
HUZ_ABI int64_t huz_write_file(const char *p, int64_t n, const char *d, int64_t m);
HUZ_ABI HuzPN huz_read_in(void);
HUZ_ABI int64_t huz_arg_count(void);
HUZ_ABI HuzPN huz_arg(int64_t i);
HUZ_ABI int64_t huz_clock_ns(void);
HUZ_ABI void huz_exit(int64_t code) __attribute__((noreturn));
HUZ_ABI void huz_sort_i64(int64_t *p, int64_t n);
HUZ_ABI void huz_sort_u64(uint64_t *p, int64_t n);
HUZ_ABI void huz_sort_f64(double *p, int64_t n);
HUZ_ABI void huz_sort_narrow(void *p, int64_t n, int64_t how);
HUZ_ABI void huz_sort_str(void *p, int64_t n);

// The program has read something that is not part of it (a file, input, arguments, the clock), or
// written something. Tests that did not will always end the same way.
extern int huz_outside;

// Test runner support: when set, traps and failed checks jump here instead of ending the process.
extern void *huz_test_jmp; // jmp_buf*
extern char huz_test_message[512];
