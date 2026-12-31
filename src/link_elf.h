// link_elf.h - part of llvm.c: puts the objects from clang into an executable for Linux.
//
// It works like native_write_exe in exe_elf.h: the program becomes the last segment of the stub program, which is the
// runtime, linked when huz itself was built. The segment starts with the same header. Here the stub's own symbols are
// needed too, to resolve calls of the runtime; they and the names of the program's functions go into the file, so that
// profilers and debuggers can name them.
#include "exe_elf.h"

typedef struct { // an object file from clang
  const uint8_t *p;
  const Elf64_Shdr *sec;
  const Elf64_Sym *sym;
  const char *str, *names; // of symbols and of sections
  uint32_t nsec, nsym;
  uint64_t *addr; // final address by section, 0 = left out
  uint64_t *at;   // final address by symbol, 0 = unknown
#ifdef __aarch64__
  Code *code; // by section: its functions, if they are placed one by one
#endif
} Obj;

static bool read_object(const Bytes *b, Obj *o) {
  memset(o, 0, sizeof *o);
  const Elf64_Ehdr *eh = (const Elf64_Ehdr *)(const void *)b->p;
  if (b->n < sizeof *eh || memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_type != ET_REL || !eh->e_shnum) return false;
  o->p = b->p;
  o->sec = (const Elf64_Shdr *)(const void *)(b->p + eh->e_shoff);
  o->nsec = eh->e_shnum;
  o->names = (const char *)b->p + o->sec[eh->e_shstrndx].sh_offset;
  for (uint32_t i = 0; i < o->nsec; i++) {
    if (o->sec[i].sh_type != SHT_SYMTAB) continue;
    o->sym = (const Elf64_Sym *)(const void *)(b->p + o->sec[i].sh_offset);
    o->nsym = (uint32_t)(o->sec[i].sh_size / sizeof *o->sym);
    o->str = (const char *)b->p + o->sec[o->sec[i].sh_link].sh_offset;
  }
  o->addr = xzalloc(o->nsec * sizeof *o->addr);
  o->at = xzalloc((o->nsym + 1ull) * sizeof *o->at);
#ifdef __aarch64__
  o->code = xzalloc(o->nsec * sizeof *o->code);
#endif
  return o->sym != NULL;
}

static void free_object(Obj *o) {
#ifdef __aarch64__
  for (uint32_t i = 0; o->code && i < o->nsec; i++) free(o->code[i].piece);
  free(o->code);
#endif
  free(o->addr), free(o->at);
}

static uint64_t placed(const Obj *o, uint32_t sec, uint64_t off) {
#ifdef __aarch64__
  if (o->code[sec].npiece) return code_at(&o->code[sec], off);
#endif
  return o->addr[sec] + off;
}

static bool is_function(const char *name) { return !strncmp(name, "huz.", 4); }

#ifdef __aarch64__
static uint64_t place_section(Obj *o, uint32_t sec, uint64_t at) {
  const Elf64_Shdr *s = &o->sec[sec];
  Piece *fn = xzalloc((o->nsym + 2ull) * sizeof *fn);
  uint32_t n = 1;
  for (uint32_t i = 0; i < o->nsym; i++)
    if (ELF64_ST_TYPE(o->sym[i].st_info) == STT_FUNC && o->sym[i].st_shndx == sec && o->sym[i].st_value < s->sh_size)
      fn[n++].start = (uint32_t)o->sym[i].st_value;
  o->code[sec] = (Code){.p = o->p + s->sh_offset, .size = s->sh_size, .align = s->sh_addralign};
  at = place_functions(&o->code[sec], fn, n, at);
  o->addr[sec] = o->code[sec].piece[0].at;
  return at;
}

// Fill in one address: `to` belongs into what is at `place`, which will be at address `from`.
static bool relocate_one(uint32_t type, uint8_t *place, uint64_t from, uint64_t to) {
  uint32_t ins;
  const int64_t by = (int64_t)(to - from);
  memcpy(&ins, place, 4);
  switch (type) {
  case R_AARCH64_NONE: return true;
  case R_AARCH64_ABS64: memcpy(place, &to, 8); return true;
  case R_AARCH64_PREL64: memcpy(place, &by, 8); return true;
  case R_AARCH64_ABS32: ins = (uint32_t)to; break;
  case R_AARCH64_PREL32: ins = (uint32_t)by; break;
  case R_AARCH64_CALL26:
  case R_AARCH64_JUMP26:
  case R_AARCH64_CONDBR19:
  case R_AARCH64_TSTBR14:
    if (by & 3 || !(ins = jump_to(ins, by / 4))) return false;
    break;
  case R_AARCH64_ADR_PREL_PG_HI21:
  case R_AARCH64_ADR_GOT_PAGE: {
    const int64_t d = (int64_t)(to >> 12) - (int64_t)(from >> 12);
    if (d < -(1 << 20) || d >= 1 << 20) return false;
    ins = (ins & 0x9f00001f) | ((uint32_t)d & 3) << 29 | ((uint32_t)(d >> 2) & 0x7ffff) << 5;
    break;
  }
  case R_AARCH64_LD64_GOT_LO12_NC: // ldr x, [y, slot] becomes add x, y, offset
    ins = 0x91000000 | (uint32_t)(to & 0xfff) << 10 | (ins & 0x3ff);
    break;
  case R_AARCH64_ADD_ABS_LO12_NC:
  case R_AARCH64_LDST8_ABS_LO12_NC:
  case R_AARCH64_LDST16_ABS_LO12_NC:
  case R_AARCH64_LDST32_ABS_LO12_NC:
  case R_AARCH64_LDST64_ABS_LO12_NC:
  case R_AARCH64_LDST128_ABS_LO12_NC: { // a load or store scales its offset by the access size
    const uint32_t scale = type == R_AARCH64_LDST16_ABS_LO12_NC    ? 1
                           : type == R_AARCH64_LDST32_ABS_LO12_NC  ? 2
                           : type == R_AARCH64_LDST64_ABS_LO12_NC  ? 3
                           : type == R_AARCH64_LDST128_ABS_LO12_NC ? 4
                                                                   : 0;
    if (to & ((1u << scale) - 1)) return false;
    ins = (ins & 0xffc003ff) | (uint32_t)(to & 0xfff) >> scale << 10;
    break;
  }
  default: return false;
  }
  memcpy(place, &ins, 4);
  return true;
}
#else
static bool relocate_one(uint32_t type, uint8_t *place, uint64_t from, uint64_t to) {
  const int64_t by = (int64_t)(to - from);
  int32_t v = (int32_t)by;
  switch (type) {
  case R_X86_64_NONE: return true;
  case R_X86_64_64: memcpy(place, &to, 8); return true;
  case R_X86_64_PC64: memcpy(place, &by, 8); return true;
  case R_X86_64_PC32:
  case R_X86_64_PLT32: break;
  case R_X86_64_32:
  case R_X86_64_32S: // the whole program lies below 2 GB
    if (to >> 31) return false;
    v = (int32_t)to;
    memcpy(place, &v, 4);
    return true;
  case R_X86_64_GOTPCRELX:
  case R_X86_64_REX_GOTPCRELX: // mov reg, [address of the address] becomes lea reg, [address]
    if (place[-2] != 0x8b) return false;
    place[-2] = 0x8d;
    break;
  default: return false;
  }
  if (by != v) return false;
  memcpy(place, &v, 4);
  return true;
}
#endif

// Patch the content of a section with its relocations. out holds what is at address base.
static bool relocate(const Obj *o, const Elf64_Shdr *rs, uint8_t *out, uint64_t base) {
  const uint32_t sec = rs->sh_info;
  const Elf64_Rela *r = (const Elf64_Rela *)(const void *)(o->p + rs->sh_offset), *end = r + rs->sh_size / sizeof *r;
  for (; r < end; r++) {
    const uint32_t ix = (uint32_t)ELF64_R_SYM(r->r_info);
    if (ix >= o->nsym || r->r_offset + 4 > o->sec[sec].sh_size) return false;
    // What is relative to a section means the place there, wherever its function has gone.
    const Elf64_Sym *s = &o->sym[ix];
    uint64_t to;
    if (ELF64_ST_TYPE(s->st_info) == STT_SECTION) {
      if (s->st_shndx >= o->nsec || !o->addr[s->st_shndx]) return false;
      to = r->r_addend < 0 || (uint64_t)r->r_addend >= o->sec[s->st_shndx].sh_size
               ? o->addr[s->st_shndx] + (uint64_t)r->r_addend
               : placed(o, s->st_shndx, (uint64_t)r->r_addend);
    } else {
      if (!o->at[ix]) return false;
      to = o->at[ix] + (uint64_t)r->r_addend;
    }
    const uint64_t from = placed(o, sec, r->r_offset);
    if (!relocate_one((uint32_t)ELF64_R_TYPE(r->r_info), out + (from - base), from, to)) return false;
  }
  return true;
}

// Build the executable in out. False if the objects hold something that is not known here; then *why says what.
static bool link_image(const Mod *mod, const Job *job, Bytes *out, const char **why) {
  const IrModule *m = mod->m;
  const uint32_t njob = mod->nparts;
  Stub stub;
  *why = "huz was built with a broken stub program";
  if (!read_stub(&stub) || !stub.sym) return false;
  Obj *obj = xzalloc(njob * sizeof *obj);
  Names names = {0};
  char *table_names = NULL;
  bool ok = false;
  *why = "clang's output is not in a form that huz knows";
  for (uint32_t k = 0; k < njob; k++)
    if (!read_object(&job[k].obj, &obj[k])) goto done;

  // Every name: line tables, what the objects define, what the runtime defines.
  uint64_t nname = mod->n + stub.nsym;
  for (uint32_t k = 0; k < njob; k++) nname += obj[k].nsym;
  for (names.mask = 255; names.mask < nname * 2; names.mask = names.mask * 2 + 1) {
  }
  names.table = xzalloc((names.mask + 1ull) * sizeof *names.table);
  char *tn = table_names = xrealloc(NULL, mod->symbols_size + mod->n * 8ull);
  for (uint32_t k = 0; k < mod->n; k++) {
    const uint32_t fi = mod->order[k];
    if (mod->line_at[fi] == mod->line_at[fi + 1]) continue;
    char *name = tn;
    tn = stpcpy(stpcpy(tn, "huz:"), mod->symbol[fi]) + 1;
    Symbol *s = symbol(&names, name);
    s->name = name, s->fn = fi + 1;
  }

  // Lay out the segment: header, file names, line tables, then every section.
  const uint64_t start = align_up(stub.end, 4096), base = align_up(stub.top, SEG_ALIGN) + start % SEG_ALIGN;
  const uint64_t file_names = file_names_size(m);
  uint64_t at = align_up(base + 32 + file_names + 1, 4);
  uint32_t nfn = 0;
  size_t fn_chars = 0;
  for (uint32_t k = 0; k < njob; k++)
    for (uint32_t i = 0; i < obj[k].nsym; i++) {
      const char *name = obj[k].str + obj[k].sym[i].st_name;
      if (obj[k].sym[i].st_shndx != SHN_UNDEF || strncmp(name, "huz:", 4)) continue;
      Symbol *s = symbol(&names, name);
      if (s->fn && !s->addr) s->addr = at, at += (mod->line_at[s->fn] - mod->line_at[s->fn - 1]) * 4ull;
    }
  for (uint32_t k = 0; k < njob; k++) {
    Obj *o = &obj[k];
    for (uint32_t i = 0; i < o->nsec; i++) {
      const Elf64_Shdr *s = &o->sec[i];
      if (!(s->sh_flags & SHF_ALLOC) || !s->sh_size || s->sh_type == SHT_NOTE) continue;
      const char *name = o->names + s->sh_name;
      if (!strcmp(name, ".eh_frame")) continue; // for unwinding, which nobody does
      if (s->sh_type != SHT_PROGBITS || s->sh_flags & SHF_TLS) goto done;
      if (s->sh_flags & SHF_WRITE && strncmp(name, ".data.rel.ro", 12)) goto done; // the segment is read-only
      at = align_up(at, s->sh_addralign ? s->sh_addralign : 1);
      o->addr[i] = at;
#ifdef __aarch64__
      if (s->sh_flags & SHF_EXECINSTR && enabled(mod, OPT_place)) {
        at = place_section(o, i, at);
        continue;
      }
#endif
      at += s->sh_size;
    }
    for (uint32_t i = 0; i < o->nsym; i++) {
      const Elf64_Sym *s = &o->sym[i];
      const char *name = o->str + s->st_name;
      if (s->st_shndx == SHN_UNDEF || s->st_shndx >= o->nsec || !o->addr[s->st_shndx]) continue;
      o->at[i] = placed(o, s->st_shndx, s->st_value);
      if (ELF64_ST_BIND(s->st_info) != STB_LOCAL) define(&names, name, o->at[i]);
      if (is_function(name)) nfn++, fn_chars += strlen(name) + 1;
    }
  }
  for (uint32_t i = 0; i < stub.nsym; i++)
    if (stub_symbol(&stub, i)) define(&names, stub.str + stub.sym[i].st_name, stub.sym[i].st_value);
  for (uint32_t k = 0; k < njob; k++)
    for (uint32_t i = 1; i < obj[k].nsym; i++) {
      const Elf64_Sym *s = &obj[k].sym[i];
      if (s->st_shndx == SHN_UNDEF) obj[k].at[i] = symbol(&names, obj[k].str + s->st_name)->addr;
    }

  // The file: stub, segment, symbols, their names, names of sections, section headers, trailer.
  static const char SECTIONS[] = "\0.runtime\0.data\0.huz\0.symtab\0.strtab\0.shstrtab";

  enum { S_NONE, S_RUNTIME, S_DATA, S_HUZ, S_SYMTAB, S_STRTAB, S_NAMES, S_COUNT };

  uint32_t nkeep = 0;
  size_t keep_chars = 1;
  for (uint32_t i = 0; i < stub.nsym; i++)
    if (stub_symbol(&stub, i)) nkeep++, keep_chars += strlen(stub.str + stub.sym[i].st_name) + 1;
  const uint64_t size = at - base, symoff = align_up(start + size, 8),
                 stroff = symoff + (1ull + nfn + nkeep) * sizeof(Elf64_Sym);
  const uint64_t secoff = stroff + keep_chars + fn_chars, headers = align_up(secoff + sizeof SECTIONS, 8);
  const uint64_t total = headers + S_COUNT * sizeof(Elf64_Shdr) + sizeof(Trailer);
  bytes_room(out, total);
  out->n = total;
  uint8_t *file = out->p, *seg = file + start;
  memcpy(file, stub_file, stub.end);
  memset(file + stub.end, 0, total - stub.end);

  *why = "the program has no start";
  const uint64_t entry = symbol(&names, "huz_main")->addr;
  if (!entry) goto done;
  const uint64_t head[3] = {entry - base, 0, 32}; // the same as Header in native.c: enter, entry, data
  memcpy(seg, head, sizeof head);
  if (file_names) memcpy(seg + 32, m->data, file_names);
  for (uint32_t k = 0; k <= names.mask; k++) {
    const Symbol *t = &names.table[k];
    if (t->fn && t->addr)
      memcpy(seg + (t->addr - base), mod->line + mod->line_at[t->fn - 1],
             (mod->line_at[t->fn] - mod->line_at[t->fn - 1]) * 4ull);
  }
  *why = "clang's output needs something that huz cannot resolve";
  for (uint32_t k = 0; k < njob; k++) {
    const Obj *o = &obj[k];
    for (uint32_t i = 0; i < o->nsec; i++) {
      if (!o->addr[i]) continue;
#ifdef __aarch64__
      if (o->code[i].npiece) {
        if (!copy_functions(&o->code[i], seg, base)) goto done;
        continue;
      }
#endif
      memcpy(seg + (o->addr[i] - base), o->p + o->sec[i].sh_offset, o->sec[i].sh_size);
    }
    for (uint32_t i = 0; i < o->nsec; i++)
      if (o->sec[i].sh_type == SHT_RELA && o->sec[i].sh_info < o->nsec && o->addr[o->sec[i].sh_info] &&
          !relocate(o, &o->sec[i], seg, base))
        goto done;
  }

  Elf64_Sym *now = (Elf64_Sym *)(void *)(file + symoff) + 1; // the first one stays empty
  char *str = (char *)file + stroff, *s = str + 1;
  for (uint32_t k = 0; k < njob; k++)
    for (uint32_t i = 0; i < obj[k].nsym; i++) {
      const Elf64_Sym *y = &obj[k].sym[i];
      const char *name = obj[k].str + y->st_name;
      if (!is_function(name) || y->st_shndx == SHN_UNDEF || !obj[k].at[i]) continue;
      *now++ = (Elf64_Sym){.st_name = (uint32_t)(s - str),
                           .st_info = ELF64_ST_INFO(STB_LOCAL, STT_FUNC),
                           .st_shndx = S_HUZ,
                           .st_value = obj[k].at[i],
                           .st_size = y->st_size};
      s = stpcpy(s, name) + 1;
    }
  for (uint32_t i = 0; i < stub.nsym; i++) {
    if (!stub_symbol(&stub, i)) continue;
    *now = stub.sym[i];
    now->st_name = (uint32_t)(s - str);
    now->st_shndx = now->st_value >= stub.data ? S_DATA : S_RUNTIME;
    now++;
    s = stpcpy(s, stub.str + stub.sym[i].st_name) + 1;
  }
  memcpy(file + secoff, SECTIONS, sizeof SECTIONS);
  Elf64_Shdr *sh = (Elf64_Shdr *)(void *)(file + headers);
  sh[S_RUNTIME] = (Elf64_Shdr){.sh_name = 1,
                               .sh_type = SHT_PROGBITS,
                               .sh_flags = SHF_ALLOC | SHF_EXECINSTR,
                               .sh_addr = stub.text,
                               .sh_offset = stub.text_offset,
                               .sh_size = stub.text_size,
                               .sh_addralign = 64};
  sh[S_DATA] = (Elf64_Shdr){.sh_name = 10,
                            .sh_type = SHT_PROGBITS,
                            .sh_flags = SHF_ALLOC | SHF_WRITE,
                            .sh_addr = stub.data,
                            .sh_offset = stub.data_offset,
                            .sh_size = stub.data_size,
                            .sh_addralign = 64};
  sh[S_HUZ] = (Elf64_Shdr){.sh_name = 16,
                           .sh_type = SHT_PROGBITS,
                           .sh_flags = SHF_ALLOC | SHF_EXECINSTR,
                           .sh_addr = base,
                           .sh_offset = start,
                           .sh_size = size,
                           .sh_addralign = 4096};
  sh[S_SYMTAB] = (Elf64_Shdr){.sh_name = 21,
                              .sh_type = SHT_SYMTAB,
                              .sh_offset = symoff,
                              .sh_size = stroff - symoff,
                              .sh_link = S_STRTAB,
                              .sh_info = 1 + nfn,
                              .sh_addralign = 8,
                              .sh_entsize = sizeof(Elf64_Sym)};
  sh[S_STRTAB] = (Elf64_Shdr){
      .sh_name = 29, .sh_type = SHT_STRTAB, .sh_offset = stroff, .sh_size = secoff - stroff, .sh_addralign = 1};
  sh[S_NAMES] = (Elf64_Shdr){
      .sh_name = 37, .sh_type = SHT_STRTAB, .sh_offset = secoff, .sh_size = sizeof SECTIONS, .sh_addralign = 1};
  finish_file(&stub, file, start, base, size, total);
  Elf64_Ehdr *eh = (Elf64_Ehdr *)(void *)file;
  eh->e_shoff = headers, eh->e_shnum = S_COUNT, eh->e_shstrndx = S_NAMES, eh->e_shentsize = sizeof(Elf64_Shdr);
  ok = true;
done:
  for (uint32_t k = 0; k < njob; k++) free_object(&obj[k]);
  free(obj), free(names.table), free(table_names);
  return ok;
}

static bool put_together(const Pool *p, const char *path, char *err, size_t errcap) {
  Bytes exe = {0};
  const char *why;
  const double t = now_ms();
  bool ok = link_image(&p->mod, p->job, &exe, &why);
  if (!ok) snprintf(err, errcap, "cannot link the program: %s (%s)", why, p->tools->clang);
  ok = ok && write_exe(path, &exe, err, errcap);
  if (p->opt->verbose) fprintf(stderr, "huz: linked in %.1f ms\n", now_ms() - t);
  free(exe.p);
  return ok;
}
