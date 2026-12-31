// native.c - turns the output of a64.c into something that runs: executable memory in this process,
// or a signed Mach-O file. No tool is started for either.
//
// Both use the same image, position independent and read-only once written:
//   header | shared code (enter, NEW and GROW slow paths) | code buffers | module data
#include "backend.h"
#include "rt.h"
#include <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <fcntl.h>
#include <libkern/OSByteOrder.h>
#include <libkern/OSCacheControl.h>
#include <mach-o/loader.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

// ---------------------------------------------------------------- shared code
// a64.c calls these two through REL_CALL with these targets.
#define A64_STUB_NEW 0xfffffffeu
#define A64_STUB_GROW 0xffffffffu

typedef struct {
  uint64_t enter, entry, data;
} Header; // the same as Image in stub.c

_Static_assert(offsetof(HuzCtx, bump) == 1032 && offsetof(HuzCtx, bump_end) == 1040, "used in the code below");
_Static_assert(RT_alloc * 8 == 16 && RT_grow * 8 == 40, "used in the code below");
extern const uint8_t shared[] __asm("_huz_image_code"), shared_new[] __asm("_huz_image_new");
extern const uint8_t shared_grow[] __asm("_huz_image_grow"), shared_end[] __asm("_huz_image_end");
__asm__(
    ".text\n.p2align 4\n"
    ".macro huz_save\n" // everything a C function may change, except x16, x17
    "  stp x29, x30, [sp, #-336]!\n  mov x29, sp\n"
    "  stp x0, x1, [sp, #16]\n  stp x2, x3, [sp, #32]\n  stp x4, x5, [sp, #48]\n  stp x6, x7, [sp, #64]\n"
    "  stp x8, x9, [sp, #80]\n  stp x10, x11, [sp, #96]\n  stp x12, x13, [sp, #112]\n  stp x14, x15, [sp, #128]\n"
    "  stp d0, d1, [sp, #144]\n  stp d2, d3, [sp, #160]\n  stp d4, d5, [sp, #176]\n  stp d6, d7, [sp, #192]\n"
    "  stp d16, d17, [sp, #208]\n  stp d18, d19, [sp, #224]\n  stp d20, d21, [sp, #240]\n  stp d22, d23, [sp, #256]\n"
    "  stp d24, d25, [sp, #272]\n  stp d26, d27, [sp, #288]\n  stp d28, d29, [sp, #304]\n  stp d30, d31, [sp, #320]\n"
    ".endmacro\n"
    ".macro huz_restore\n"
    "  ldp x0, x1, [sp, #16]\n  ldp x2, x3, [sp, #32]\n  ldp x4, x5, [sp, #48]\n  ldp x6, x7, [sp, #64]\n"
    "  ldp x8, x9, [sp, #80]\n  ldp x10, x11, [sp, #96]\n  ldp x12, x13, [sp, #112]\n  ldp x14, x15, [sp, #128]\n"
    "  ldp d0, d1, [sp, #144]\n  ldp d2, d3, [sp, #160]\n  ldp d4, d5, [sp, #176]\n  ldp d6, d7, [sp, #192]\n"
    "  ldp d16, d17, [sp, #208]\n  ldp d18, d19, [sp, #224]\n  ldp d20, d21, [sp, #240]\n  ldp d22, d23, [sp, #256]\n"
    "  ldp d24, d25, [sp, #272]\n  ldp d26, d27, [sp, #288]\n  ldp d28, d29, [sp, #304]\n  ldp d30, d31, [sp, #320]\n"
    "  ldp x29, x30, [sp], #336\n  ret\n"
    ".endmacro\n"
    "_huz_image_code:\n" // enter(function, HuzCtx): huz code keeps every register C wants kept but x28
    "  stp x29, x30, [sp, #-32]!\n  str x28, [sp, #16]\n  mov x29, sp\n"
    "  mov x28, x1\n  blr x0\n"
    "  ldr x28, [sp, #16]\n  ldp x29, x30, [sp], #32\n  ret\n"
    ".p2align 4\n"
    "_huz_image_new:\n" // x16 = bytes; the free list is empty: cut the block from fresh memory
    "  str x0, [sp, #-16]!\n"
    "  ldr x17, [x28, #1032]\n  ldr x0, [x28, #1040]\n"
    "  add x16, x17, x16\n  cmp x16, x0\n  ldr x0, [sp], #16\n  b.hi 1f\n"
    "  str x16, [x28, #1032]\n  mov x16, x17\n  ret\n"
    "1: sub x16, x16, x17\n"
    "  huz_save\n"
    "  mov x0, x16\n  ldr x16, [x28, #16]\n  blr x16\n  mov x16, x0\n"
    "  huz_restore\n"
    ".p2align 4\n"
    "_huz_image_grow:\n" // [sp] = ptr, cap, len, element size; ptr and cap are replaced
    "  huz_save\n"
    "  ldp x0, x1, [sp, #336]\n  ldp x2, x3, [sp, #352]\n  ldr x16, [x28, #40]\n  blr x16\n"
    "  stp x0, x1, [sp, #336]\n"
    "  huz_restore\n"
    ".p2align 4\n"
    "_huz_image_end:\n");

// ---------------------------------------------------------------- images
static bool fail(char *err, size_t cap, const char *what, const char *path) {
  if (path)
    snprintf(err, cap, "cannot %s %s: %s", what, path, strerror(errno));
  else
    snprintf(err, cap, "%s", what);
  return false;
}

static uint64_t round_up(uint64_t x, uint64_t to) { return (x + to - 1) & ~(to - 1); }

#define SHARED_AT 32 // behind the header

typedef struct {
  uint64_t *buf, data, size;
} Layout; // byte offsets in the image

static bool layout(const NativeImage *im, Layout *l, char *err, size_t errcap) {
  l->buf = malloc((im->nbufs + 1) * sizeof *l->buf);
  if (!l->buf) return fail(err, errcap, "out of memory", NULL);
  uint64_t at = round_up(SHARED_AT + (uint64_t)(shared_end - shared), 16);
  for (uint32_t k = 0; k < im->nbufs; k++) {
    l->buf[k] = at;
    at = round_up(at + im->bufs[k].len, 16);
  }
  if (at >= 1u << 27) { // reach of a bl instruction
    free(l->buf);
    return fail(err, errcap, "the program has more than 128 MB of machine code", NULL);
  }
  l->data = at;
  l->size = at + im->ndata;
  return true;
}

static uint64_t fn_at(const NativeImage *im, const Layout *l, uint32_t fn) {
  return l->buf[im->fns[fn].buf] + im->fns[fn].off;
}

// Write the image to `out`, which will run at a multiple of 4096.
static void write_image(const NativeImage *im, const Layout *l, uint8_t *out) {
  Header h = {SHARED_AT, im->entry < im->nfns ? fn_at(im, l, im->entry) : 0, l->data};
  memcpy(out, &h, sizeof h);
  memcpy(out + SHARED_AT, shared, (size_t)(shared_end - shared));
  for (uint32_t k = 0; k < im->nbufs; k++) {
    const A64Buf *b = &im->bufs[k];
    uint8_t *code = out + l->buf[k];
    if (b->len) memcpy(code, b->code, b->len);
    for (uint32_t j = 0; j < b->nrel; j++) {
      const A64Rel *r = &b->rel[j];
      uint32_t *p = (uint32_t *)(void *)(code + r->at);
      uint64_t at = l->buf[k] + r->at, to;
      if (r->kind == REL_CALL) {
        to = r->target == A64_STUB_NEW    ? SHARED_AT + (uint64_t)(shared_new - shared)
             : r->target == A64_STUB_GROW ? SHARED_AT + (uint64_t)(shared_grow - shared)
                                          : fn_at(im, l, r->target);
        p[0] |= (uint32_t)((to - at) >> 2) & 0x3ffffff;
        continue;
      }
      to = r->kind == REL_DATA ? l->data + r->target : fn_at(im, l, r->target);
      uint32_t pages = (uint32_t)((to >> 12) - (at >> 12));
      p[0] |= (pages & 3) << 29 | (pages >> 2 & 0x7ffff) << 5;
      p[1] |= (uint32_t)(to & 4095) << 10;
    }
  }
  if (im->ndata) memcpy(out + l->data, im->data, im->ndata);
}

// ---------------------------------------------------------------- run in this process
struct NativeCode {
  uint8_t *mem;
  size_t size;
  uint32_t nfns;
  uint32_t fn[]; // byte offset of each function
};

NativeCode *native_load(const NativeImage *im, char *err, size_t errcap) {
  Layout l;
  if (!layout(im, &l, err, errcap)) return NULL;
  NativeCode *c = malloc(sizeof *c + im->nfns * sizeof c->fn[0]);
  void *mem = MAP_FAILED;
  if (c) mem = mmap(NULL, l.size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
  if (mem == MAP_FAILED) {
    fail(err, errcap, "cannot get executable memory", NULL);
    free(c);
    free(l.buf);
    return NULL;
  }
  c->mem = mem;
  c->size = l.size;
  c->nfns = im->nfns;
  for (uint32_t k = 0; k < im->nfns; k++) c->fn[k] = (uint32_t)fn_at(im, &l, k);
  pthread_jit_write_protect_np(0);
  write_image(im, &l, mem);
  pthread_jit_write_protect_np(1);
  sys_icache_invalidate(mem, l.data);
  free(l.buf);
  return c;
}

void native_call(NativeCode *c, uint32_t fn) {
  void (*enter)(void *, void *) = (void (*)(void *, void *))(uintptr_t)(c->mem + SHARED_AT);
  enter(c->mem + c->fn[fn], &huz_ctx);
}

void native_unload(NativeCode *c) {
  if (!c) return;
  munmap(c->mem, c->size);
  free(c);
}

// ---------------------------------------------------------------- write an executable
// The file is a copy of the embedded stub program whose __HUZ segment holds the image. That segment
// is the last one before __LINKEDIT, so growing it only moves __LINKEDIT.
#ifndef HUZ_STUB
#define HUZ_STUB "build/stub"
#endif
__asm__(".section __TEXT,__const\n.p2align 4\n_huz_stub_file:\n.incbin \"" HUZ_STUB "\"\n_huz_stub_file_end:\n.text\n");
extern const uint8_t stub_file[] __asm("_huz_stub_file"), stub_file_end[] __asm("_huz_stub_file_end");

#define SEG_ALIGN 16384u // page size of arm64 Macs
#define SIGN_SHIFT 14    // hash the file in pieces of 16 KB

static void put32(uint8_t *p, uint32_t v) {
  v = OSSwapHostToBigInt32(v);
  memcpy(p, &v, 4);
}

static void put64(uint8_t *p, uint64_t v) {
  v = OSSwapHostToBigInt64(v);
  memcpy(p, &v, 8);
}

enum { CD_HEAD = 88, SUPER_HEAD = 20 }; // CodeDirectory version 0x20400, SuperBlob with one entry

static size_t signature_size(size_t limit, size_t name) {
  return round_up(SUPER_HEAD + CD_HEAD + name + 1 + ((limit + (1u << SIGN_SHIFT) - 1) >> SIGN_SHIFT) * 32, 16);
}

// Ad-hoc signature of file[0, limit), written at file + limit
static void sign(uint8_t *file, size_t limit, const char *name, uint64_t text_size) {
  size_t nname = strlen(name) + 1, size = signature_size(limit, nname - 1);
  uint32_t pages = (uint32_t)((limit + (1u << SIGN_SHIFT) - 1) >> SIGN_SHIFT);
  uint8_t *s = file + limit, *cd = s + SUPER_HEAD;
  uint32_t hashes = (uint32_t)(CD_HEAD + nname), cdlen = hashes + pages * 32;
  memset(s, 0, size);
  put32(s, 0xfade0cc0); // SuperBlob
  put32(s + 4, SUPER_HEAD + cdlen);
  put32(s + 8, 1);
  put32(s + 12, 0); // slot 0: CodeDirectory
  put32(s + 16, SUPER_HEAD);
  put32(cd, 0xfade0c02);
  put32(cd + 4, cdlen);
  put32(cd + 8, 0x20400);
  put32(cd + 12, 0x20002); // ad hoc, made by the linker: codesign may replace it
  put32(cd + 16, hashes);
  put32(cd + 20, CD_HEAD);
  put32(cd + 28, pages);
  put32(cd + 32, (uint32_t)limit);
  cd[36] = 32; // SHA-256
  cd[37] = 2;
  cd[39] = SIGN_SHIFT;
  put64(cd + 64, 0); // executable segment: base, limit, is the main binary
  put64(cd + 72, text_size);
  put64(cd + 80, 1);
  memcpy(cd + CD_HEAD, name, nname);
  for (uint32_t k = 0; k < pages; k++) {
    size_t at = (size_t)k << SIGN_SHIFT, n = limit - at < 1u << SIGN_SHIFT ? limit - at : 1u << SIGN_SHIFT;
    CC_SHA256(file + at, (CC_LONG)n, cd + hashes + k * 32);
  }
}

static bool write_file(const char *path, const uint8_t *p, size_t n, char *err, size_t errcap) {
  char tmp[4096];
  if (snprintf(tmp, sizeof tmp, "%s.%d.XXXXXX", path, (int)getpid()) >= (int)sizeof tmp) {
    errno = ENAMETOOLONG;
    return fail(err, errcap, "write", path);
  }
  int fd = mkstemp(tmp);
  if (fd < 0) return fail(err, errcap, "write", path);
  bool ok = true;
  while (ok && n > 0) {
    ssize_t k = write(fd, p, n < 1 << 30 ? n : 1 << 30);
    if (k <= 0) {
      ok = false;
      break;
    }
    p += k;
    n -= (size_t)k;
  }
  mode_t mask = umask(0);
  umask(mask);
  ok = ok && fchmod(fd, 0777 & ~mask) == 0;
  ok = close(fd) == 0 && ok;
  // A running program keeps its old file: overwriting a signed file in place would kill it.
  ok = ok && rename(tmp, path) == 0;
  if (!ok) {
    fail(err, errcap, "write", path);
    unlink(tmp);
  }
  return ok;
}

bool native_write_exe(const NativeImage *im, const char *path, char *err, size_t errcap) {
  const uint8_t *stub = stub_file;
  const struct mach_header_64 *mh = (const void *)stub;
  uint64_t huz_at = 0, huz_size = 0, link_at = 0, sig_at = 0, text_size = 0;
  const uint8_t *lc = stub + sizeof *mh;
  for (uint32_t k = 0; k < mh->ncmds; k++, lc += ((const struct load_command *)(const void *)lc)->cmdsize) {
    const struct load_command *cmd = (const void *)lc;
    if (cmd->cmd == LC_SEGMENT_64) {
      const struct segment_command_64 *sg = (const void *)lc;
      if (!strcmp(sg->segname, "__HUZ")) {
        huz_at = sg->fileoff;
        huz_size = sg->filesize;
      }
      if (!strcmp(sg->segname, "__TEXT")) text_size = sg->filesize;
      if (!strcmp(sg->segname, "__LINKEDIT")) link_at = sg->fileoff;
    } else if (cmd->cmd == LC_CODE_SIGNATURE) {
      sig_at = ((const struct linkedit_data_command *)cmd)->dataoff;
    }
  }
  if (!huz_at || !sig_at || huz_at + huz_size != link_at || sig_at > (uint64_t)(stub_file_end - stub_file))
    return fail(err, errcap, "huz was built with a broken stub program", NULL);

  Layout l;
  if (!layout(im, &l, err, errcap)) return false;
  uint64_t grow = round_up(l.size, SEG_ALIGN) - huz_size, limit = sig_at + grow;
  if (limit > 0x7fffffff) {
    free(l.buf);
    return fail(err, errcap, "the program is larger than 2 GB", NULL);
  }
  const char *name = strrchr(path, '/');
  name = name ? name + 1 : path;
  size_t sig_size = signature_size(limit, strlen(name)), total = limit + sig_size;
  uint8_t *f = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (f == MAP_FAILED) {
    free(l.buf);
    return fail(err, errcap, "out of memory", NULL);
  }
  memcpy(f, stub, huz_at);
  write_image(im, &l, f + huz_at);
  memcpy(f + link_at + grow, stub + link_at, sig_at - link_at);
  free(l.buf);

  uint32_t d = (uint32_t)grow;
  uint8_t *uuid = NULL, *at = f + sizeof *mh;
  for (uint32_t k = 0; k < mh->ncmds; k++, at += ((struct load_command *)(void *)at)->cmdsize) {
    struct load_command *cmd = (void *)at;
    switch (cmd->cmd) {
    case LC_SEGMENT_64: {
      struct segment_command_64 *sg = (void *)at;
      if (!strcmp(sg->segname, "__HUZ")) {
        sg->filesize += grow;
        sg->vmsize += grow;
        if (sg->nsects) ((struct section_64 *)(sg + 1))->size = l.size;
      } else if (!strcmp(sg->segname, "__LINKEDIT")) {
        sg->vmaddr += grow;
        sg->fileoff += grow;
        sg->filesize = total - sg->fileoff;
        sg->vmsize = round_up(sg->filesize, SEG_ALIGN);
      }
      break;
    }
    case LC_SYMTAB: {
      struct symtab_command *s = (void *)at;
      s->symoff += d;
      s->stroff += d;
      break;
    }
    case LC_DYSYMTAB: {
      struct dysymtab_command *s = (void *)at;
      if (s->indirectsymoff) s->indirectsymoff += d;
      break;
    }
    case LC_CODE_SIGNATURE:
      ((struct linkedit_data_command *)cmd)->datasize = (uint32_t)sig_size; // and move it:
      // fall through
    case LC_DYLD_CHAINED_FIXUPS:
    case LC_DYLD_EXPORTS_TRIE:
    case LC_FUNCTION_STARTS:
    case LC_DATA_IN_CODE: ((struct linkedit_data_command *)cmd)->dataoff += d; break;
    case LC_UUID: uuid = ((struct uuid_command *)cmd)->uuid; break;
    }
  }
  sign(f, limit, name, text_size);
  if (uuid) { // the same program gets the same id: take it from the hashes, then hash page 0 again
    uint8_t h[32], *cd = f + limit + SUPER_HEAD, *hashes = cd + CD_HEAD + strlen(name) + 1;
    CC_SHA256(hashes, (CC_LONG)(((limit + (1u << SIGN_SHIFT) - 1) >> SIGN_SHIFT) * 32), h);
    memcpy(uuid, memcmp(g_build_id, (uint8_t[16]){0}, 16) ? g_build_id : h, 16);
    uuid[6] = (uint8_t)((uuid[6] & 0x0f) | 0x50);
    uuid[8] = (uint8_t)((uuid[8] & 0x3f) | 0x80);
    CC_SHA256(f, limit < 1u << SIGN_SHIFT ? (CC_LONG)limit : 1u << SIGN_SHIFT, hashes);
  }
  bool ok = write_file(path, f, total, err, errcap);
  munmap(f, total);
  return ok;
}
