// ir_check.c - does src/ir_check.c notice broken intermediate code? One small function for each reason.
//   clang -std=gnu17 -DHUZ_IR_CHECK tests/random/ir_check.c src/ir_check.c src/ir.c -o /tmp/x && /tmp/x
#include "../../src/ir.h"
#include "../../src/rt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define I(o, ...) {.op = IR_##o, .line = 1, __VA_ARGS__}
#define JUMP(l) I(JMP, .a = l)
#define LAB(l) I(LABEL, .a = l)
#define IF(v, l) I(JNZ, .ty = T_BOOL, .a = v, .c = l) // a register and a label
#define SETI(v, n) I(ICONST, .dst = v, .b = (uint32_t)(n), .c = (n) < 0 ? UINT32_MAX : 0)
#define OUT(at) I(RT, .a = RT_out_int, .b = at, .c = 1)
#define END I(RET)

// Registers: 1 to 3 i64 (1 is a parameter), 4 and 5 bool (4 is a parameter), 6 ptr, 7 f64, 8 u8. The operand
// lists start with 1, 2, 3, ...
static uint8_t vty[] = {0, T_I64, T_I64, T_I64, T_BOOL, T_BOOL, T_PTR, T_F64, T_U8};
static uint32_t extra[] = {1, 2, 3, 4, 5, 6, 7, 8, 0, 1};
static uint32_t params[] = {1, 4};

static const struct {
  const char *want;
  Ins code[16];
} T[] = {
    {"",
     {SETI(2, 0), I(LOOP), LAB(0), OUT(1), I(ADD, .dst = 2, .a = 2, .b = 1, .fl = F_IMM),
      I(JCC, .a = 2, .b = 1, .c = 0, .x = CC_LT), I(ENDLOOP), END}},
    {"", {IF(4, 0), SETI(2, 1), JUMP(1), LAB(0), SETI(2, 2), LAB(1), OUT(1), END}},
    {"", {IF(4, 0), END, LAB(0), I(TRAP, .c = TRAP_NONE), OUT(1), JUMP(1), LAB(1), OUT(1)}}, // nothing gets there
    {"LOOP without ENDLOOP", {I(LOOP), LAB(0), JUMP(0)}},
    {"ENDLOOP without LOOP", {LAB(0), I(ENDLOOP), END}},
    {"L0 is also at instruction 0", {LAB(0), LAB(0), END}},
    {"there is no label L9", {LAB(9), END}},
    {"jumps to L3, which is nowhere", {JUMP(3), END}},
    {"jumps back to L0, out of the innermost loop", {LAB(0), IF(4, 0), END}},
    {"jumps back to L0, out of the innermost loop",
     {I(LOOP), LAB(0), I(LOOP), LAB(1), IF(4, 0), IF(4, 1), I(ENDLOOP), I(ENDLOOP), END}},
    {"in the middle of a loop that it is not in", {IF(4, 0), I(LOOP), LAB(0), IF(4, 0), I(ENDLOOP), END}},
    {"v2 is read, but never set", {OUT(1), END}},
    {"v2 is read, but not set on every way", {IF(4, 0), SETI(2, 1), LAB(0), OUT(1), END}},
    {"v2 is read, but not set on every way",
     {I(LOOP), LAB(0), IF(4, 1), SETI(2, 1), JUMP(2), LAB(1), OUT(1), LAB(2), IF(4, 0), I(ENDLOOP), END}},
    {"v2 is first set inside the loop (instruction 6), but keeps its value",
     {I(LOOP), JUMP(1), LAB(0), OUT(1), LAB(2), LAB(1), SETI(2, 1), IF(4, 0), I(ENDLOOP), END}},
    {"v1 is i64, but FNEG takes f64", {I(FNEG, .ty = T_F64, .dst = 7, .a = 1), END}},
    {"v4 is bool, but ADD takes i64", {I(ADD, .dst = 2, .a = 1, .b = 4), END}},
    {"v6 is ptr, but ADD gives i64", {I(ADD, .dst = 6, .a = 1, .b = 1), END}},
    {"FADD does not work on i64", {I(FADD, .dst = 2, .a = 1, .b = 1), END}},
    {"v99 is not a register", {I(MOV, .dst = 2, .a = 99), END}},
    {"300 is not a number of type u8", {I(ICONST, .ty = T_U8, .dst = 8, .b = 300), END}},
    {"there is no trap 0", {I(TRAPIF, .a = 4), END}},
    {"control runs off the end", {IF(4, 0), END, LAB(0), OUT(0)}},
    {"1 results instead of 0", {I(RET, .c = 1)}},
    {"2 arguments and 0 results instead of 1 and 0", {I(RT, .a = RT_out_int, .c = 2), END}},
    {"v1 is i64, but RT takes ptr", {I(RT, .a = RT_free, .c = 2), END}},
    {"outside of the operand list", {I(RT, .a = RT_out_int, .b = 10, .c = 1), END}},
    {"function f5 is (i64 -> ) here, but (i64 bool ->", {I(CALL, .a = 5, .b = 0, .c = 1), END}},
    {"NEW of 0 bytes", {I(NEW, .dst = 6), END}},
};

int main(void) {
  uint32_t failed = 0, n = sizeof T / sizeof *T;
  for (uint32_t i = 0; i < n; i++) {
    IrFunc f = {.name = "test",
                .code = (Ins *)T[i].code,
                .extra = extra,
                .nextra = 10,
                .vty = vty,
                .nvreg = 9,
                .params = params,
                .nparams = 2,
                .nlabels = 4};
    while (f.ncode < 16 && f.code[f.ncode].line) f.ncode++;
    int fd[2];
    if (pipe(fd)) return 1;
    fflush(stdout);
    pid_t p = fork();
    if (!p) {
      dup2(fd[1], 2);
      IrFunc five = {.name = "five",
                     .code = &(Ins){.op = IR_RET, .line = 1},
                     .ncode = 1,
                     .vty = vty,
                     .nvreg = 9,
                     .params = params,
                     .nparams = 2,
                     .index = 5};
      ir_check(&five);
      ir_check(&f);
      _exit(0);
    }
    close(fd[1]);
    char text[4096];
    size_t len = 0;
    for (ssize_t k; len < sizeof text - 1 && (k = read(fd[0], text + len, sizeof text - 1 - len)) > 0;)
      len += (size_t)k;
    text[len] = 0;
    close(fd[0]);
    int st;
    waitpid(p, &st, 0);
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    if (*T[i].want ? code == 99 && strstr(text, T[i].want) : code == 0 && !len) continue;
    failed++;
    printf("FAIL ir_check %u: wanted \"%s\", got exit code %d and %s\n", i, T[i].want, code, len ? text : "no message");
  }
  printf("ir_check: %u functions, %u failed\n", n, failed);
  return failed != 0;
}
