// native.c - turns the output of a64.c or x64.c into something that runs: executable memory in this
// process, or an executable file (exe_*.h). No tool is started for either.
//
// Both use the same image, position independent and read-only once written:
//   header | shared code (enter, NEW and GROW slow paths) | code buffers | module data
#include "backend.h"
#include "embed.h"
#include "os.h"
#include "rt.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// ---------------------------------------------------------------- shared code
typedef struct {
  uint64_t enter, entry, data, cfuns;
} Header; // the same as Image in stub.c

#ifdef __aarch64__
#include "native_a64.h"
#else
#include "native_x64.h"
#endif

// ---------------------------------------------------------------- images
static bool fail(char *err, size_t cap, const char *what, const char *path) {
  if (path)
    snprintf(err, cap, "cannot %s %s: %s", what, path, strerror(errno));
  else
    snprintf(err, cap, "%s", what);
  return false;
}

static uint64_t round_up(uint64_t x, uint64_t to) { return (x + to - 1) & ~(to - 1); }

_Atomic bool g_more;
bool g_calls_c;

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
  if (at >= CALL_REACH) {
    free(l->buf);
    return fail(err, errcap, "the program has too much machine code", NULL);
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
  Header h = {SHARED_AT, im->entry < im->nfns ? fn_at(im, l, im->entry) : 0, l->data, im->cfuns};
  memcpy(out, &h, sizeof h);
  memcpy(out + SHARED_AT, shared, (size_t)(shared_end - shared));
  for (uint32_t k = 0; k < im->nbufs; k++) {
    const CodeBuf *b = &im->bufs[k];
    uint8_t *code = out + l->buf[k];
    if (b->len) memcpy(code, b->code, b->len);
    for (uint32_t j = 0; j < b->nrel; j++) {
      const CodeRel *r = &b->rel[j];
      uint64_t at = l->buf[k] + r->at;
      if (r->kind == REL_CALL)
        patch_call(code + r->at, at,
                   r->target == CALL_NEW    ? SHARED_AT + (uint64_t)(shared_new - shared)
                   : r->target == CALL_GROW ? SHARED_AT + (uint64_t)(shared_grow - shared)
                                            : fn_at(im, l, r->target));
      else
        patch_address(code + r->at, at, r->kind == REL_DATA ? l->data + r->target : fn_at(im, l, r->target));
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
  void *mem = c ? os_code_pages(l.size) : NULL;
  if (!mem) {
    fail(err, errcap, "cannot get executable memory", NULL);
    free(c);
    free(l.buf);
    return NULL;
  }
  c->mem = mem;
  c->size = l.size;
  c->nfns = im->nfns;
  for (uint32_t k = 0; k < im->nfns; k++) c->fn[k] = (uint32_t)fn_at(im, &l, k);
  write_image(im, &l, mem);
  os_code_ready(mem, l.size);
  free(l.buf);
  return c;
}

void native_call(NativeCode *c, uint32_t fn) {
  HUZ_ABI void (*enter)(void *, void *) = (HUZ_ABI void (*)(void *, void *))(uintptr_t)(c->mem + SHARED_AT);
  enter(c->mem + c->fn[fn], &huz_ctx);
}

void native_unload(NativeCode *c) {
  if (!c) return;
  os_code_free(c->mem, c->size);
  free(c);
}

// ---------------------------------------------------------------- write an executable
static bool write_bytes(int fd, const uint8_t *p, size_t n) {
  while (n > 0) {
    ssize_t k = write(fd, p, n < 1 << 30 ? n : 1 << 30);
    if (k <= 0) return false;
    p += k;
    n -= (size_t)k;
  }
  return true;
}

static bool write_file(const char *path, const uint8_t *p, size_t n, char *err, size_t errcap) {
  char tmp[4096];
  if (snprintf(tmp, sizeof tmp, "%s.%d.XXXXXX", path, (int)getpid()) >= (int)sizeof tmp) {
    errno = ENAMETOOLONG;
    return fail(err, errcap, "write", path);
  }
  int fd = mkstemp(tmp);
  if (fd < 0) return fail(err, errcap, "write", path);
  bool ok = write_bytes(fd, p, n) && os_make_executable(fd);
  ok = close(fd) == 0 && ok;
  // A running program keeps its old file: overwriting a signed file in place would kill it.
  ok = ok && os_replace(tmp, path);
  if (!ok) {
    fail(err, errcap, "write", path);
    unlink(tmp);
  }
  return ok;
}

#ifdef __APPLE__
#include "exe_macho.h"
#else
#include "exe.h"
#endif
