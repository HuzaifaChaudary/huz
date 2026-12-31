// exe_elf.h - part of native.c: writes an image as an executable for Linux.
//
// The file is a copy of the embedded stub program with the image behind it. The stub has a note that nobody needs to
// have in memory; its program header becomes that of a new segment, the last one, which holds the image.
// The last bytes of the file say what it was made from and how long it is (Trailer).
#include <elf.h>
#ifndef HUZ_STUB
#define HUZ_STUB "build/stub"
#endif
EMBED(stub_file, HUZ_STUB);

#define SEG_ALIGN 65536u // the largest page size of Linux on arm64

typedef struct {
  uint8_t id[16]; // g_build_id
  uint64_t size;  // of the whole file
  char magic[8];
} Trailer;

static const char TRAILER_MAGIC[8] = "huz-exe";

bool native_write_exe(const NativeImage *im, const char *path, char *err, size_t errcap) {
  const size_t nstub = (size_t)(stub_file_end - stub_file);
  Elf64_Ehdr eh;
  memcpy(&eh, stub_file, sizeof eh);
  uint64_t top = 0;
  int note = -1;
  for (int i = 0; i < eh.e_phnum; i++) {
    Elf64_Phdr ph;
    memcpy(&ph, stub_file + eh.e_phoff + (size_t)i * sizeof ph, sizeof ph);
    if (ph.p_type == PT_LOAD && ph.p_vaddr + ph.p_memsz > top) top = ph.p_vaddr + ph.p_memsz, note = -1;
    if (ph.p_type == PT_NOTE) note = i; // the segments must be in the order of their addresses
  }
  if (note < 0) return fail(err, errcap, "huz was built with a broken stub program", NULL);
  Layout l;
  if (!layout(im, &l, err, errcap)) return false;
  const uint64_t at = round_up(nstub, 4096), total = round_up(at + l.size, 8) + sizeof(Trailer);
  uint8_t *f = os_pages(total);
  memcpy(f, stub_file, nstub);
  write_image(im, &l, f + at);
  free(l.buf);
  Elf64_Phdr ph = {.p_type = PT_LOAD, .p_flags = PF_R | PF_X, .p_offset = at, .p_align = SEG_ALIGN};
  ph.p_vaddr = ph.p_paddr = round_up(top, SEG_ALIGN) + at % SEG_ALIGN;
  ph.p_filesz = ph.p_memsz = l.size;
  memcpy(f + eh.e_phoff + (size_t)note * sizeof ph, &ph, sizeof ph);
  Trailer t = {.size = total};
  memcpy(t.id, g_build_id, 16);
  memcpy(t.magic, TRAILER_MAGIC, 8);
  memcpy(f + total - sizeof t, &t, sizeof t);
  bool ok = write_file(path, f, total, err, errcap);
  munmap(f, total);
  return ok;
}

bool exe_is_current(const char *path) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  struct stat st;
  Trailer t;
  bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_mode & 0100 && st.st_size > (off_t)sizeof t &&
            pread(fd, &t, sizeof t, st.st_size - (off_t)sizeof t) == (ssize_t)sizeof t;
  close(fd);
  return ok && !memcmp(t.magic, TRAILER_MAGIC, 8) && t.size == (uint64_t)st.st_size && !memcmp(t.id, g_build_id, 16);
}
