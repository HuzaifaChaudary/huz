// exe_libc.h - part of exe_elf.h: gives a start program for Linux the C library of the system, which it does not have on
// its own, for programs that call functions of other libraries. All other programs stay without.
//
// A new page in front of the start program holds another ELF header and another table of segments. They tell the system to
// start the dynamic linker first, and that one which libraries to load and where the runtime wants the addresses of a few
// functions (huz_libc in rt_os.h). None of them is asked for in a certain version, so old systems will do as well.
#ifdef __aarch64__
#define FRONT 65536u // as large as the pages of this processor can be
#define LD_SO "/lib/ld-linux-aarch64.so.1"
#define SET_ADDRESS 1025 // R_AARCH64_GLOB_DAT
#else
#define FRONT 4096u
#define LD_SO "/lib64/ld-linux-x86-64.so.2"
#define SET_ADDRESS 6 // R_X86_64_GLOB_DAT
#endif

typedef struct {
  Elf64_Ehdr head;
  Elf64_Phdr ph[16];
  Elf64_Dyn dyn[10]; // the last one and the first symbol stay empty
  Elf64_Sym sym[5];
  Elf64_Rela rela[4];
  char ld[32], text[128];
} Front;

_Static_assert(sizeof(Front) <= 4096, "it must fit into the smallest page");

// The start program of n bytes with that page in front of it, or NULL
static const uint8_t *with_libc(const uint8_t *file, size_t n) {
  // libc.so.6 has had all of them since glibc 2.34, libdl.so.2 those for libraries before. The order is that of huz_libc.
  static const char TEXT[] = "\0libc.so.6\0libdl.so.2\0__libc_start_main\0dlopen\0dlsym\0dlerror";

  enum { LIBC = 1, LIBDL = 11 };

  static const uint8_t NAME[] = {22, 40, 47, 53};
  uint8_t *out = calloc(1, FRONT + n);
  if (!out) return NULL;
  memcpy(out + FRONT, file, n);
  Front *f = (Front *)(void *)out;
  Elf64_Ehdr *old = (Elf64_Ehdr *)(void *)(out + FRONT);
  const Elf64_Phdr *ph = (const Elf64_Phdr *)(const void *)(out + FRONT + old->e_phoff), *first = ph;
  Elf64_Shdr *sh = (Elf64_Shdr *)(void *)(out + FRONT + old->e_shoff);
  while (first->p_type != PT_LOAD) first++;
  const uint64_t base = first->p_vaddr - FRONT;
  uint64_t slots = 0;
  for (int i = 0; i < old->e_shnum; i++) {
    sh[i].sh_offset += FRONT;
    if (sh[i].sh_type != SHT_SYMTAB) continue;
    const Elf64_Sym *y = (const Elf64_Sym *)(const void *)(out + sh[i].sh_offset);
    const char *names = (const char *)file + sh[sh[i].sh_link].sh_offset - (sh[i].sh_link < (uint32_t)i ? FRONT : 0);
    for (uint64_t k = 0; k < sh[i].sh_size / sizeof *y; k++)
      if (!strcmp(names + y[k].st_name, "huz_libc")) slots = y[k].st_value;
  }
  if (!slots || first->p_offset || old->e_phnum + 3 > (int)(sizeof f->ph / sizeof *f->ph)) return free(out), NULL;

  f->head = *old;
  f->head.e_phoff = offsetof(Front, ph);
  f->head.e_shoff += FRONT;
#define FRONT_AT(what) offsetof(Front, what), base + offsetof(Front, what), base + offsetof(Front, what)
  Elf64_Phdr *to = f->ph;
  *to++ = (Elf64_Phdr){PT_INTERP, PF_R, FRONT_AT(ld), sizeof LD_SO, sizeof LD_SO, 1};
  *to++ = (Elf64_Phdr){PT_LOAD, PF_R, 0, base, base, sizeof *f, sizeof *f, FRONT};
  *to++ = (Elf64_Phdr){PT_DYNAMIC, PF_R, FRONT_AT(dyn), sizeof f->dyn, sizeof f->dyn, 8};
  for (int i = 0; i < old->e_phnum; i++) {
    *to = ph[i];
    to++->p_offset += FRONT;
  }
  f->head.e_phnum = (uint16_t)(to - f->ph);
  // The runtime looks for its program in the table of segments, starting from the old header.
  old->e_phoff = offsetof(Front, ph) - (uint64_t)FRONT;
  old->e_phnum = f->head.e_phnum;

  memcpy(f->ld, LD_SO, sizeof LD_SO);
  memcpy(f->text, TEXT, sizeof TEXT);
  for (int i = 0; i < 4; i++) {
    f->sym[i + 1] = (Elf64_Sym){.st_name = NAME[i], .st_info = ELF64_ST_INFO(STB_GLOBAL, STT_FUNC)};
    f->rela[i] = (Elf64_Rela){slots + 8 * (uint64_t)i, ELF64_R_INFO((uint64_t)i + 1, SET_ADDRESS), 0};
  }
  const Elf64_Dyn dyn[] = {{DT_NEEDED, {LIBC}},
                           {DT_NEEDED, {LIBDL}},
                           {DT_STRTAB, {base + offsetof(Front, text)}},
                           {DT_STRSZ, {sizeof TEXT}},
                           {DT_SYMTAB, {base + offsetof(Front, sym)}},
                           {DT_SYMENT, {sizeof(Elf64_Sym)}},
                           {DT_RELA, {base + offsetof(Front, rela)}},
                           {DT_RELASZ, {sizeof f->rela}},
                           {DT_RELAENT, {sizeof(Elf64_Rela)}}};
  _Static_assert(sizeof dyn < sizeof f->dyn, "one that is empty ends them");
  memcpy(f->dyn, dyn, sizeof dyn);
  return out;
}
