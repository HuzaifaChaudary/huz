// exe_elf.h - part of exe.h: the file format of Linux.
//
// The stub has a note that nobody needs to have in memory; its program header becomes that of a new segment, the last
// one, which holds the program. If the functions of the program are given, they and those of the runtime go into a
// symbol table, so that profilers and debuggers can name them.
#include "elf64.h"

#include "exe_libc.h"

#define SEG_ALIGN 65536u // the largest page size of Linux on arm64

static bool open_stub(Stub *s) {
  const uint8_t *file = g_calls_c ? with_libc(stub_more, (size_t)(stub_more_end - stub_more))
                        : g_more  ? stub_more
                                  : stub_file;
  if (!file) return false;
  const Elf64_Ehdr *eh = (const Elf64_Ehdr *)(const void *)file;
  const Elf64_Phdr *ph = (const Elf64_Phdr *)(const void *)(file + eh->e_phoff);
  const Elf64_Shdr *sh = (const Elf64_Shdr *)(const void *)(file + eh->e_shoff);
  uint64_t top = 0;
  bool note = false;
  *s = (Stub){.file = file};
  for (int i = 0; i < eh->e_phnum; i++) {
    note |= ph[i].p_type == PT_NOTE;
    if (ph[i].p_type != PT_LOAD) continue;
    note = false; // the segments must be in the order of their addresses
    if (ph[i].p_offset + ph[i].p_filesz > s->end) s->end = ph[i].p_offset + ph[i].p_filesz;
    if (ph[i].p_vaddr + ph[i].p_memsz > top) top = ph[i].p_vaddr + ph[i].p_memsz;
  }
  if (!note) return false;
  s->at = (s->end + 4095) & ~4095ull;
  s->base = ((top + SEG_ALIGN - 1) & ~(uint64_t)(SEG_ALIGN - 1)) + s->at % SEG_ALIGN;
  for (int i = 0; i < eh->e_shnum; i++) {
    if (sh[i].sh_type != SHT_SYMTAB) continue;
    const Elf64_Sym *y = (const Elf64_Sym *)(const void *)(file + sh[i].sh_offset);
    const uint32_t n = (uint32_t)(sh[i].sh_size / sizeof *y);
    if (!(s->sym = calloc(n + 1, sizeof *s->sym))) return false;
    for (uint32_t k = 0; k < n; k++)
      if (ELF64_ST_BIND(y[k].st_info) != STB_LOCAL && y[k].st_shndx != SHN_UNDEF && y[k].st_shndx < SHN_LORESERVE)
        s->sym[s->nsym++] = (ExeSym){(const char *)file + sh[sh[i].sh_link].sh_offset + y[k].st_name, y[k].st_value,
                                     y[k].st_size, ELF64_ST_TYPE(y[k].st_info) == STT_OBJECT};
  }
  return true;
}

static uint8_t *exe_new(const Stub *s, uint64_t size, const ExeSym *fn, uint32_t nfn, uint64_t *total) {
  static const char SECTIONS[] = "\0.runtime\0.data\0.huz\0.symtab\0.strtab\0.shstrtab";

  enum { S_NONE, S_RUNTIME, S_DATA, S_HUZ, S_SYMTAB, S_STRTAB, S_NAMES, S_COUNT };

  const uint32_t nsym = nfn ? 1 + nfn + s->nsym : 0;
  uint64_t chars = 1;
  for (uint32_t i = 0; i < nfn; i++) chars += strlen(fn[i].name) + 1;
  for (uint32_t i = 0; nfn && i < s->nsym; i++) chars += strlen(s->sym[i].name) + 1;
  const uint64_t symbols = (s->at + size + 7) & ~7ull, names = symbols + nsym * sizeof(Elf64_Sym),
                 sections = names + chars, headers = (sections + sizeof SECTIONS + 7) & ~7ull;
  *total = (nfn ? headers + S_COUNT * sizeof(Elf64_Shdr) : symbols) + sizeof(Trailer);
  uint8_t *f = calloc(1, *total);
  if (!f) return NULL;
  memcpy(f, s->file, s->end);
  Elf64_Ehdr *eh = (Elf64_Ehdr *)(void *)f;
  Elf64_Phdr *ph = (Elf64_Phdr *)(void *)(f + eh->e_phoff);
  const Elf64_Phdr *text = NULL, *data = NULL;
  int note = 0;
  for (int i = 0; i < eh->e_phnum; i++) {
    if (ph[i].p_type == PT_NOTE) note = i;
    if (ph[i].p_type != PT_LOAD) continue;
    if (ph[i].p_flags & PF_X && !text) text = &ph[i];
    if (ph[i].p_flags & PF_W && !data) data = &ph[i];
  }
  ph[note] = (Elf64_Phdr){.p_type = PT_LOAD,
                          .p_flags = PF_R | PF_X,
                          .p_offset = s->at,
                          .p_vaddr = s->base,
                          .p_paddr = s->base,
                          .p_filesz = size,
                          .p_memsz = size,
                          .p_align = SEG_ALIGN};
  eh->e_shoff = 0, eh->e_shnum = eh->e_shstrndx = 0; // the stub's own sections are not copied
  put_trailer(f, *total);
  if (!nfn || !text || !data) return f;

  Elf64_Sym *now = (Elf64_Sym *)(void *)(f + symbols) + 1; // the first one stays empty
  char *str = (char *)f + names, *t = str + 1;
  for (uint32_t i = 0; i < nfn + s->nsym; i++) {
    const ExeSym *y = i < nfn ? &fn[i] : &s->sym[i - nfn];
    const size_t n = strlen(y->name) + 1;
    *now++ = (Elf64_Sym){.st_name = (uint32_t)(t - str),
                         .st_info = ELF64_ST_INFO(i < nfn ? STB_LOCAL : STB_GLOBAL, y->data ? STT_OBJECT : STT_FUNC),
                         .st_shndx = i < nfn                    ? S_HUZ
                                     : y->addr >= data->p_vaddr ? S_DATA
                                                                : S_RUNTIME,
                         .st_value = y->addr,
                         .st_size = y->size};
    memcpy(t, y->name, n);
    t += n;
  }
  memcpy(f + sections, SECTIONS, sizeof SECTIONS);
  Elf64_Shdr *sh = (Elf64_Shdr *)(void *)(f + headers);
  const uint64_t code = SHF_ALLOC | SHF_EXECINSTR;
  sh[S_RUNTIME] = (Elf64_Shdr){1, SHT_PROGBITS, code, text->p_vaddr, text->p_offset, text->p_filesz, 0, 0, 64, 0};
  sh[S_DATA] =
      (Elf64_Shdr){10, SHT_PROGBITS, SHF_ALLOC | SHF_WRITE, data->p_vaddr, data->p_offset, data->p_filesz, 0, 0, 64, 0};
  sh[S_HUZ] = (Elf64_Shdr){16, SHT_PROGBITS, code, s->base, s->at, size, 0, 0, 4096, 0};
  sh[S_SYMTAB] = (Elf64_Shdr){21, SHT_SYMTAB, 0, 0, symbols, names - symbols, S_STRTAB, 1 + nfn, 8, sizeof(Elf64_Sym)};
  sh[S_STRTAB] = (Elf64_Shdr){29, SHT_STRTAB, 0, 0, names, chars, 0, 0, 1, 0};
  sh[S_NAMES] = (Elf64_Shdr){37, SHT_STRTAB, 0, 0, sections, sizeof SECTIONS, 0, 0, 1, 0};
  eh->e_shoff = headers, eh->e_shnum = S_COUNT, eh->e_shstrndx = S_NAMES, eh->e_shentsize = sizeof(Elf64_Shdr);
  return f;
}
