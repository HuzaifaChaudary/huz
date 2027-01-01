// link.h - part of llvm.c: what putting a program together has in common on all systems. link_macho.h and link_elf.h
// do the rest for the system that huz runs on, linker.c for the others.
#include "names.h"
#include "place.h"

// Write a file under a temporary name first: a running copy keeps its old content, and macOS never
// sees new code behind a signature that it has already checked.
static bool write_exe(const char *path, const Bytes *b, char *err, size_t errcap) {
  char tmp[PATH_MAX];
  snprintf(tmp, sizeof tmp, "%s.huz-%d", path, getpid());
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0777);
  size_t done = 0;
  while (fd >= 0 && done < b->n) {
    ssize_t k = write(fd, b->p + done, b->n - done);
    if (k <= 0) break;
    done += (size_t)k;
  }
  bool ok = fd >= 0 && done == b->n;
  if (fd >= 0) ok = close(fd) == 0 && ok;
  if (ok && os_replace(tmp, path)) return true;
  snprintf(err, errcap, "cannot write %s: %s", path, strerror(errno));
  unlink(tmp);
  return false;
}

// The file names at the start of the module data, with the empty name that ends them.
static size_t file_names_size(const IrModule *m) {
  size_t i = 0;
  while (i < m->ndata && m->data[i]) i += strnlen((const char *)m->data + i, m->ndata - i) + 1;
  return i;
}

// An object with what link_image fills in by itself: the file names and the line tables.
__attribute__((unused)) static bool compile_tables(const Pool *p, Bytes *obj, char *err, size_t errcap) {
  const Mod *mod = &p->mod;
  Em x = {.mod = mod}, *e = &x;
  Bytes msg = {0};
  room(&e->t, 1024);
  P("target triple = \"", mod->triple, "\"\n");
  put_bytes(e, "@huz_files = hidden", (const char *)mod->m->data, file_names_size(mod->m) + 1);
  for (uint32_t k = 0; k < mod->n; k++) {
    uint32_t fi = mod->order[k], from = mod->line_at[fi], n = mod->line_at[fi + 1] - from;
    if (!n) continue;
    room(&e->t, 64 + mod->name[fi].len + n * 24ull);
    put_table_name(e, fi);
    P(" = hidden constant [", n, " x i32] [");
    for (uint32_t i = 0; i < n; i++) P(i ? ", i32 " : "i32 ", mod->line[from + i]);
    P("]\n");
  }
  bool ok = compile_text(p, e->t.base, (size_t)(e->t.p - e->t.base), obj, &msg);
  if (!ok) snprintf(err, errcap, "clang failed: %.*s", (int)msg.n, (char *)msg.p);
  em_free(e), free(msg.p);
  return ok;
}
