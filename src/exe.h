// exe.h - part of native.c and llvm.c: executables for Linux and Windows (macOS: exe_macho.h).
//
// They are a copy of the embedded stub program (stub.c), which holds the runtime, with the compiled program behind it
// as the last thing that is loaded into memory. exe_elf.h and exe_pe.h know the two file formats:
//   open_stub    chooses the stub and reads it: where the program goes, and the symbols of the runtime if there are any
//   exe_new      makes the whole file but for the program itself, for which it leaves `size` bytes at stub->at
// The last bytes of the file say what it was made from and how long it is (Trailer).
#pragma once

typedef struct {
  const char *name;
  uint64_t addr, size;
  bool data;
} ExeSym;

typedef struct {
  const uint8_t *file;
  uint64_t at;   // where in the file the program goes
  uint64_t base; // its address in memory
  uint64_t end;  // how much of the stub is copied
  ExeSym *sym;
  uint32_t nsym;
} Stub;

typedef struct {
  uint8_t id[16]; // g_build_id
  uint64_t size;  // of the whole file
  char magic[8];
} Trailer;

static const char TRAILER_MAGIC[8] = "huz-exe";

extern const uint8_t stub_file[], stub_more[]; // native.c embeds them: without and with HUZ_RT_MORE

static void put_trailer(uint8_t *file, uint64_t total) {
  Trailer t = {.size = total};
  memcpy(t.id, g_build_id, 16);
  memcpy(t.magic, TRAILER_MAGIC, 8);
  memcpy(file + total - sizeof t, &t, sizeof t);
}

#ifdef _WIN32
#include "exe_pe.h"
#else
#include "exe_elf.h"
#endif

#ifdef HUZ_STUB // in native.c
EMBED(stub_file, HUZ_STUB);
EMBED(stub_more, HUZ_STUB_MORE);

bool native_write_exe(const NativeImage *im, const char *path, char *err, size_t errcap) {
  Stub stub;
  Layout l;
  uint64_t total;
  if (!open_stub(&stub)) return fail(err, errcap, "huz was built with a broken stub program", NULL);
  const Shared sh = own_shared();
  if (!layout(im, &sh, &l, err, errcap)) return free(stub.sym), false;
  uint8_t *f = exe_new(&stub, l.size, NULL, 0, &total);
  if (!f) return free(l.buf), free(stub.sym), fail(err, errcap, "out of memory", NULL);
  write_image(im, &l, f + stub.at);
  bool ok = write_file(path, f, total, err, errcap);
  free(f), free(l.buf), free(stub.sym);
  return ok;
}

#ifdef _WIN32
#define MAY_RUN(st) true // the name decides
#else
#define MAY_RUN(st) ((st).st_mode & 0100)
#endif

bool exe_is_current(const char *path) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  struct stat st;
  Trailer t;
  bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && MAY_RUN(st) && st.st_size > (off_t)sizeof t &&
            os_read_at(fd, &t, sizeof t, (uint64_t)st.st_size - sizeof t);
  close(fd);
  return ok && !memcmp(t.magic, TRAILER_MAGIC, 8) && t.size == (uint64_t)st.st_size && !memcmp(t.id, g_build_id, 16);
}
#endif
