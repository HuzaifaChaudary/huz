// native.c - turns the output of a64.c or x64.c into something that runs: executable memory in this
// process, or an executable file, for this system (exe_*.h) or for another one (linker.c). No tool is started.
//
// Both use the same image, position independent and read-only once written:
//   header | shared code (enter, NEW and GROW slow paths) | code buffers | module data
#include "backend.h"
#include "embed.h"
#include "linker.h"
#include "os.h"
#include "rt.h"
#include "runtime.h"
#include "target.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// ---------------------------------------------------------------- shared code
typedef struct {
  uint64_t enter, entry, data;
} Header; // the same as Image in stub.c

extern const uint8_t shared[] __asm("_huz_image_code"), shared_new[] __asm("_huz_image_new");
extern const uint8_t shared_grow[] __asm("_huz_image_grow"), shared_end[] __asm("_huz_image_end");
#ifdef __aarch64__
#include "image_a64.h"
#else
#include "image_x64.h"
#endif
#include "native_a64.h"
#include "native_x64.h"

typedef struct { // the code above, or the same for another processor
  const uint8_t *code;
  size_t size, new, grow; // where the slow paths are in it
  bool arm64;
} Shared;

static Shared own_shared(void) {
#ifdef __aarch64__
  const bool arm64 = true;
#else
  const bool arm64 = false;
#endif
  return (Shared){shared, (size_t)(shared_end - shared), (size_t)(shared_new - shared), (size_t)(shared_grow - shared),
                  arm64};
}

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

#define SHARED_AT 32 // behind the header

typedef struct {
  uint64_t *buf, data, size;
} Layout; // byte offsets in the image

static bool layout(const NativeImage *im, const Shared *sh, Layout *l, char *err, size_t errcap) {
  l->buf = malloc((im->nbufs + 1) * sizeof *l->buf);
  if (!l->buf) return fail(err, errcap, "out of memory", NULL);
  uint64_t at = round_up(SHARED_AT + sh->size, 16);
  for (uint32_t k = 0; k < im->nbufs; k++) {
    l->buf[k] = at;
    at = round_up(at + im->bufs[k].len, 16);
  }
  if (at >= (sh->arm64 ? A64_REACH : X64_REACH)) {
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
static inline __attribute__((always_inline)) void write_image_with(const NativeImage *im, const Shared *sh,
                                                                   const Layout *l, uint8_t *out) {
  Header h = {SHARED_AT, im->entry < im->nfns ? fn_at(im, l, im->entry) : 0, l->data};
  memcpy(out, &h, sizeof h);
  memcpy(out + SHARED_AT, sh->code, sh->size);
  for (uint32_t k = 0; k < im->nbufs; k++) {
    const CodeBuf *b = &im->bufs[k];
    uint8_t *code = out + l->buf[k];
    if (b->len) memcpy(code, b->code, b->len);
    for (uint32_t j = 0; j < b->nrel; j++) {
      const CodeRel *r = &b->rel[j];
      uint64_t at = l->buf[k] + r->at;
      if (r->kind == REL_CALL)
        (sh->arm64 ? a64_call : x64_call)(code + r->at, at,
                                          r->target == CALL_NEW    ? SHARED_AT + sh->new
                                          : r->target == CALL_GROW ? SHARED_AT + sh->grow
                                                                   : fn_at(im, l, r->target));
      else
        (sh->arm64 ? a64_address : x64_address)(code + r->at, at,
                                                r->kind == REL_DATA ? l->data + r->target : fn_at(im, l, r->target));
    }
  }
  if (im->ndata) memcpy(out + l->data, im->data, im->ndata);
}

static void write_image(const NativeImage *im, const Layout *l, uint8_t *out) {
  const Shared sh = own_shared();
  write_image_with(im, &sh, l, out);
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
  const Shared sh = own_shared();
  if (!layout(im, &sh, &l, err, errcap)) return NULL;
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
  ok = ok && os_make_executable(fd);
  ok = close(fd) == 0 && ok;
  // A running program keeps its old file: overwriting a signed file in place would kill it.
  ok = ok && os_replace(tmp, path);
  if (!ok) {
    fail(err, errcap, "write", path);
    unlink(tmp);
  }
  return ok;
}

// ---------------------------------------------------------------- for another system
bool native_link_exe(const NativeImage *im, const char *path, char *err, size_t errcap) {
  Bytes runtime, exe = {0};
  Shared sh = {.arm64 = for_arm64()};
  const uint8_t *p;
  if (!g_target->finished || !runtime_object(g_target->finished, &runtime) ||
      !link_between(&runtime, "_huz_image_code", "_huz_image_end", &sh.code, &sh.size) ||
      !link_between(&runtime, "_huz_image_code", "_huz_image_new", &p, &sh.new) ||
      !link_between(&runtime, "_huz_image_code", "_huz_image_grow", &p, &sh.grow))
    return fail(err, errcap, "this huz has no runtime for instant programs of that system; try build -O", NULL);
  Layout l;
  if (!layout(im, &sh, &l, err, errcap)) return free(runtime.p), false;
  uint8_t *image = calloc(1, l.size + 1);
  if (!image) return free(runtime.p), free(l.buf), fail(err, errcap, "out of memory", NULL);
  write_image_with(im, &sh, &l, image);
  size_t files = 0; // the names of the files lie in front of the data, behind them is an empty one
  while (files < im->ndata && im->data[files]) files += strlen((const char *)im->data + files) + 1;
  // Of the runtime only what the program calls gets into it.
  uint32_t call[RT_COUNT], n = 0;
  for (uint32_t id = 0; id < RT_COUNT; id++) {
    bool used = id == RT_alloc || id == RT_grow; // by the code that every image has
    for (uint32_t k = 0; k < im->nbufs; k++) used |= im->bufs[k].calls[id];
    if (used) call[n++] = HUZ_SLOT(id);
  }
  link_keep(&runtime, "huz_ctx", call, n);
  const LinkTable table[] = {{"huz_image", image, l.size, 4096, true}, {"huz_files", im->data, files + 1, 1, false}};
  const Bytes *const obj[] = {&runtime};
  const LinkInput in = {.id = os_file_name(path), .obj = obj, .nobj = 1, .table = table, .ntable = 2};
  const bool ok = link_program(&in, &exe, err, errcap) && write_file(path, exe.p, exe.n, err, errcap);
  free(runtime.p), free(l.buf), free(image), free(exe.p);
  return ok;
}

// ---------------------------------------------------------------- for this system
#ifdef __APPLE__
#include "exe_macho.h"
#else
#include "exe.h"
#endif
