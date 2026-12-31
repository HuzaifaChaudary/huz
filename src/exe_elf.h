// exe_elf.h - part of native.c and llvm.c: executables for Linux.
//
// They are a copy of the embedded stub program (stub.c) with the program behind it. The stub has a note that nobody
// needs to have in memory; its program header becomes that of a new segment, the last one, which holds the program.
// The last bytes of the file say what it was made from and how long it is (Trailer).
#pragma once
#include <elf.h>

#define SEG_ALIGN 65536u // the largest page size of Linux on arm64

typedef struct {
  uint8_t id[16]; // g_build_id
  uint64_t size;  // of the whole file
  char magic[8];
} Trailer;

static const char TRAILER_MAGIC[8] = "huz-exe";

extern const uint8_t stub_file[], stub_file_end[]; // native.c embeds it

typedef struct {
  uint64_t end, top; // where the part that gets loaded ends, in the file and in memory
  uint64_t note;     // offset of the program header that can go
  uint64_t text, text_offset, text_size, data, data_offset, data_size;
  const Elf64_Sym *sym;
  const char *str;
  uint32_t nsym;
} Stub;

// Is symbol i of the stub one that a program can use?
static inline bool stub_symbol(const Stub *s, uint32_t i) {
  return ELF64_ST_BIND(s->sym[i].st_info) != STB_LOCAL && s->sym[i].st_shndx != SHN_UNDEF &&
         s->sym[i].st_shndx != SHN_ABS;
}

static bool read_stub(Stub *s) {
  const Elf64_Ehdr *eh = (const Elf64_Ehdr *)(const void *)stub_file;
  const Elf64_Phdr *ph = (const Elf64_Phdr *)(const void *)(stub_file + eh->e_phoff);
  const Elf64_Shdr *sh = (const Elf64_Shdr *)(const void *)(stub_file + eh->e_shoff);
  *s = (Stub){0};
  for (int i = 0; i < eh->e_phnum; i++) {
    const uint64_t end = ph[i].p_offset + ph[i].p_filesz;
    if (ph[i].p_type == PT_NOTE) s->note = eh->e_phoff + (uint64_t)i * sizeof *ph;
    if (ph[i].p_type != PT_LOAD) continue;
    s->note = 0; // the segments must be in the order of their addresses
    if (end > s->end) s->end = end;
    if (ph[i].p_vaddr + ph[i].p_memsz > s->top) s->top = ph[i].p_vaddr + ph[i].p_memsz;
    if (ph[i].p_flags & PF_X) s->text = ph[i].p_vaddr, s->text_offset = ph[i].p_offset, s->text_size = ph[i].p_filesz;
    if (ph[i].p_flags & PF_W && !s->data)
      s->data = ph[i].p_vaddr, s->data_offset = ph[i].p_offset, s->data_size = ph[i].p_filesz;
  }
  for (int i = 0; i < eh->e_shnum; i++)
    if (sh[i].sh_type == SHT_SYMTAB) {
      s->sym = (const Elf64_Sym *)(const void *)(stub_file + sh[i].sh_offset);
      s->nsym = (uint32_t)(sh[i].sh_size / sizeof *s->sym);
      s->str = (const char *)stub_file + sh[sh[i].sh_link].sh_offset;
    }
  return s->note && s->end && s->top;
}

// The program lies at offset `at` of the file, will be at address `base` and has `size` bytes. The rest is done here.
static void finish_file(const Stub *s, uint8_t *file, uint64_t at, uint64_t base, uint64_t size, uint64_t total) {
  const Elf64_Phdr ph = {.p_type = PT_LOAD,
                         .p_flags = PF_R | PF_X,
                         .p_offset = at,
                         .p_vaddr = base,
                         .p_paddr = base,
                         .p_filesz = size,
                         .p_memsz = size,
                         .p_align = SEG_ALIGN};
  memcpy(file + s->note, &ph, sizeof ph);
  Elf64_Ehdr *eh = (Elf64_Ehdr *)(void *)file;
  eh->e_shoff = 0, eh->e_shnum = eh->e_shstrndx = 0; // the stub's own sections are not copied
  Trailer t = {.size = total};
  memcpy(t.id, g_build_id, 16);
  memcpy(t.magic, TRAILER_MAGIC, 8);
  memcpy(file + total - sizeof t, &t, sizeof t);
}

#ifdef HUZ_STUB // in native.c
EMBED(stub_file, HUZ_STUB);

bool native_write_exe(const NativeImage *im, const char *path, char *err, size_t errcap) {
  Stub stub;
  Layout l;
  if (!read_stub(&stub)) return fail(err, errcap, "huz was built with a broken stub program", NULL);
  if (!layout(im, &l, err, errcap)) return false;
  const uint64_t at = round_up(stub.end, 4096), total = round_up(at + l.size, 8) + sizeof(Trailer);
  uint8_t *f = os_pages(total);
  memcpy(f, stub_file, stub.end);
  write_image(im, &l, f + at);
  finish_file(&stub, f, at, round_up(stub.top, SEG_ALIGN) + at % SEG_ALIGN, l.size, total);
  free(l.buf);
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
#endif
