// write_elf.h - part of linker.c: a program for Linux, without any library: the kernel loads it and jumps to _start.
//
// The file has no gaps: a page that holds the end of one segment and the start of the next one is loaded twice, to two
// addresses. The names of the functions come last, for profilers and debuggers; they are never loaded.
#define ELF_PAGE 65536u // the largest page of Linux on arm64. On other processors it is 4096
#define ELF_BASE 0x200000u

enum { ELF_PHDRS = 4, ELF_HEAD = sizeof(Elf64_Ehdr) + ELF_PHDRS * sizeof(Elf64_Phdr) };

static uint64_t elf_next(uint64_t end) { return end % ELF_PAGE ? end + ELF_PAGE : end; }

typedef struct {
  Elf64_Sym *sym;
  uint32_t n;
  char *str;
  size_t nstr;
} ElfNames;

static ElfNames elf_names(const Linker *l) {
  ElfNames e = {0};
  uint64_t n = 1, chars = 1;
  for (int count = 1; count >= 0; count--) { // first count, then write
    if (!count) e.sym = xzalloc(n * sizeof *e.sym), e.str = xzalloc(chars), e.n = 1, e.nstr = 1;
    for (uint32_t k = 0; k < l->in->nobj; k++)
      for (uint32_t i = 1; i < l->obj[k].nsym; i++) {
        const Obj *o = &l->obj[k];
        const Elf64_Sym *s = &o->sym[i];
        const int type = ELF64_ST_TYPE(s->st_info);
        const char *name = o->str + s->st_name;
        if (s->st_shndx == SHN_UNDEF || s->st_shndx >= o->nsec || !l->seg[k][s->st_shndx] || !*name ||
            (type != STT_FUNC && type != STT_OBJECT))
          continue;
        const size_t len = strlen(name) + 1;
        if (count) {
          n++, chars += len;
          continue;
        }
        e.sym[e.n++] = (Elf64_Sym){.st_name = (uint32_t)e.nstr,
                                   .st_info = ELF64_ST_INFO(STB_LOCAL, type),
                                   .st_shndx = l->seg[k][s->st_shndx],
                                   .st_value = o->at[i],
                                   .st_size = s->st_size};
        memcpy(e.str + e.nstr, name, len);
        e.nstr += len;
      }
  }
  return e;
}

static bool write_elf(Linker *l, Bytes *out) {
  static const char SECTIONS[] = "\0.rodata\0.text\0.data\0.bss\0.symtab\0.strtab\0.shstrtab";

  enum { S_SYMTAB = SEGS + 1, S_STRTAB, S_NAMES, S_COUNT };

  if (!find_needed(l, "_start") || !lay_out(l, ELF_BASE, ELF_HEAD, elf_next)) return false;
  find_addresses(l);
  if (!fill(l, ABSOLUTE_ALL)) return false;

  const ElfNames names = elf_names(l);
  uint64_t at[SEGS], end = 0; // places in the file
  for (Seg g = 0; g < SEG_ZERO; g++) at[g] = end, end += l->to[g] - l->from[g];
  at[SEG_ZERO] = end;
  const uint64_t symbols = align_up(end, 8), strings = symbols + names.n * sizeof *names.sym,
                 sections = strings + names.nstr, headers = align_up(sections + sizeof SECTIONS, 8);
  free(out->p);
  out->n = out->cap = headers + S_COUNT * sizeof(Elf64_Shdr) + sizeof(Tail);
  out->p = xzalloc(out->n);
  for (Seg g = 0; g < SEG_ZERO; g++)
    memcpy(out->p + at[g], l->image + (l->from[g] - ELF_BASE), l->to[g] - l->from[g]);
  memcpy(out->p + symbols, names.sym, names.n * sizeof *names.sym);
  memcpy(out->p + strings, names.str, names.nstr);
  memcpy(out->p + sections, SECTIONS, sizeof SECTIONS);
  free(names.sym), free(names.str);

  Elf64_Ehdr *eh = (Elf64_Ehdr *)(void *)out->p;
  *eh = (Elf64_Ehdr){.e_ident = {0x7f, 'E', 'L', 'F', 2, 1, 1}, // 64 bits, the lowest byte first
                     .e_type = ET_EXEC,
                     .e_machine = l->obj[0].machine,
                     .e_version = 1,
                     .e_entry = address_of(l, "_start"),
                     .e_phoff = sizeof *eh,
                     .e_shoff = headers,
                     .e_ehsize = sizeof *eh,
                     .e_phentsize = sizeof(Elf64_Phdr),
                     .e_phnum = ELF_PHDRS,
                     .e_shentsize = sizeof(Elf64_Shdr),
                     .e_shnum = S_COUNT,
                     .e_shstrndx = S_NAMES};
  Elf64_Phdr *ph = (Elf64_Phdr *)(void *)(eh + 1);
  for (Seg g = 0; g < SEG_ZERO; g++)
    ph[g] = (Elf64_Phdr){.p_type = PT_LOAD,
                         .p_flags = PF_R | (g == SEG_CODE ? PF_X : g == SEG_DATA ? PF_W : 0),
                         .p_offset = at[g],
                         .p_vaddr = l->from[g],
                         .p_paddr = l->from[g],
                         .p_filesz = l->to[g] - l->from[g],
                         .p_memsz = (g == SEG_DATA ? l->to[SEG_ZERO] : l->to[g]) - l->from[g],
                         .p_align = ELF_PAGE};
  ph[SEG_ZERO] = (Elf64_Phdr){.p_type = PT_GNU_STACK, .p_flags = PF_R | PF_W, .p_align = 16};

  static const uint32_t TITLE[SEGS] = {1, 9, 15, 21}; // in SECTIONS
  static const uint64_t FLAGS[SEGS] = {SHF_ALLOC, SHF_ALLOC | SHF_EXECINSTR, SHF_ALLOC | SHF_WRITE,
                                       SHF_ALLOC | SHF_WRITE};
  Elf64_Shdr *sh = (Elf64_Shdr *)(void *)(out->p + headers);
  for (Seg g = 0; g < SEGS; g++) {
    const uint64_t skip = g == SEG_CONST ? ELF_HEAD : 0;
    sh[g + 1] = (Elf64_Shdr){.sh_name = TITLE[g],
                             .sh_type = g == SEG_ZERO ? SHT_NOBITS : SHT_PROGBITS,
                             .sh_flags = FLAGS[g],
                             .sh_addr = l->from[g] + skip,
                             .sh_offset = at[g] + skip,
                             .sh_size = l->to[g] - l->from[g] - skip,
                             .sh_addralign = 1};
  }
  sh[S_SYMTAB] = (Elf64_Shdr){26, SHT_SYMTAB, 0, 0, symbols, strings - symbols, S_STRTAB, names.n, 8, sizeof(Elf64_Sym)};
  sh[S_STRTAB] = (Elf64_Shdr){34, SHT_STRTAB, 0, 0, strings, sections - strings, 0, 0, 1, 0};
  sh[S_NAMES] = (Elf64_Shdr){42, SHT_STRTAB, 0, 0, sections, sizeof SECTIONS, 0, 0, 1, 0};
  put_tail(out);
  return true;
}
