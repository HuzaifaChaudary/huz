// link_elf.h - part of llvm.c: puts the objects from clang into an executable for Linux.
static const char *base_name(const char *path) {
  const char *s = strrchr(path, '/');
  return s && s[1] ? s + 1 : path;
}

static bool link_image(const Mod *mod, const Job *job, const char *id, Bytes *out) {
  (void)mod, (void)job, (void)id, (void)out;
  return false;
}

static bool write_exe(const char *path, const Bytes *b, char *err, size_t errcap) {
  (void)path, (void)b, (void)err, (void)errcap;
  return false;
}

static bool link_with_ld(const Pool *p, const char *path, char *err, size_t errcap) {
  (void)p, (void)path;
  snprintf(err, errcap, "huz build -O does not work on Linux yet");
  return false;
}
