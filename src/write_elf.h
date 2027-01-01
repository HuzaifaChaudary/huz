// write_elf.h - part of linker.c: a program for Linux, without any library: the kernel loads it and jumps to _start.
//
// The file has no gaps: a page that holds the end of one segment and the start of the next one is loaded twice, to two
// addresses. The names of the functions come last, for profilers and debuggers; they are never loaded.
#define ELF_PAGE 65536u // the largest page of Linux on arm64. On other processors it is 4096
#define ELF_BASE 0x200000u

enum { ELF_PHDRS = 4, ELF_HEAD = sizeof(Elf64_Ehdr) + ELF_PHDRS * sizeof(Elf64_Phdr) };

static uint64_t elf_next(Seg seg, uint64_t end) { return (void)seg, end % ELF_PAGE ? end + ELF_PAGE : end; }

static bool write_elf(Linker *l, Bytes *out) {
  static const char SECTIONS[] = "\0.rodata\0.text\0.data\0.bss\0.symtab\0.strtab\0.shstrtab";

  enum { S_SYMTAB = SEGS + 1, S_STRTAB, S_NAMES, S_COUNT };

  if (!find_needed(l, "_start") || !lay_out(l, ELF_BASE, ELF_HEAD, elf_next)) return false;
  find_addresses(l);
  if (!fill(l, false)) return false;

  uint32_t nsym;
  Named *name = list_names(l, &nsym);
  Bytes text = {0}; // the names
  put_zeros_to(&text, 1);
  uint64_t at[SEGS], end = 0; // places in the file
  for (Seg g = 0; g < SEG_ZERO; g++) at[g] = end, end += l->to[g] - l->from[g];
  at[SEG_ZERO] = end;
  const uint64_t symbols = align_up(end, 8), strings = symbols + (nsym + 1ull) * sizeof(Elf64_Sym);
  Elf64_Sym *sym = xzalloc((nsym + 1ull) * sizeof *sym);
  for (uint32_t i = 0; i < nsym; i++) {
    sym[i + 1] = (Elf64_Sym){.st_name = (uint32_t)text.n,
                             .st_info = ELF64_ST_INFO(STB_LOCAL, name[i].seg == SEG_CODE ? STT_FUNC : STT_OBJECT),
                             .st_shndx = (uint16_t)(name[i].seg + 1),
                             .st_value = name[i].addr,
                             .st_size = name[i].size};
    bytes_add(&text, name[i].name, strlen(name[i].name) + 1);
  }
  const uint64_t sections = strings + text.n, headers = align_up(sections + sizeof SECTIONS, 8);
  file_new(out, headers + S_COUNT * sizeof(Elf64_Shdr) + sizeof(Tail));
  for (Seg g = 0; g < SEG_ZERO; g++)
    memcpy(out->p + at[g], l->image + (l->from[g] - ELF_BASE), l->to[g] - l->from[g]);
  memcpy(out->p + symbols, sym, strings - symbols);
  memcpy(out->p + strings, text.p, text.n);
  memcpy(out->p + sections, SECTIONS, sizeof SECTIONS);
  free(sym), free(name), free(text.p);

  Elf64_Ehdr *eh = (Elf64_Ehdr *)(void *)out->p;
  *eh = (Elf64_Ehdr){.e_ident = {0x7f, 'E', 'L', 'F', 2, 1, 1}, // 64 bits, the lowest byte first
                     .e_type = ET_EXEC,
                     .e_machine = l->obj[0].machine,
                     .e_version = 1,
                     .e_entry = address_of(l, "_start"),
                     .e_phoff = sizeof *eh,
                     .e_shoff = headers,
                     .e_flags = l->obj[0].flags,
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
  sh[S_SYMTAB] = (Elf64_Shdr){26, SHT_SYMTAB, 0, 0, symbols, strings - symbols, S_STRTAB, nsym + 1, 8, sizeof(Elf64_Sym)};
  sh[S_STRTAB] = (Elf64_Shdr){34, SHT_STRTAB, 0, 0, strings, sections - strings, 0, 0, 1, 0};
  sh[S_NAMES] = (Elf64_Shdr){42, SHT_STRTAB, 0, 0, sections, sizeof SECTIONS, 0, 0, 1, 0};
  put_tail(out);
  return true;
}
