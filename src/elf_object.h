// elf_object.h - part of the linkers: reads the object files that clang makes, and fills in the addresses in them.
#pragma once
#include "elf64.h"
#include "names.h"
#include "place.h"

typedef struct { // an object file from clang
  const uint8_t *p;
  const Elf64_Shdr *sec;
  const Elf64_Sym *sym;
  const char *str, *names; // of symbols and of sections
  uint32_t nsec, nsym;
  uint16_t machine; // EM_AARCH64 or EM_X86_64
  uint64_t *addr;   // final address by section, 0 = left out
  uint64_t *at;     // final address by symbol, 0 = unknown
  Code *code;       // by section: its functions, if they are placed one by one. Only for arm64
} Obj;

static bool read_object(const Bytes *b, Obj *o) {
  memset(o, 0, sizeof *o);
  const Elf64_Ehdr *eh = (const Elf64_Ehdr *)(const void *)b->p;
  if (b->n < sizeof *eh || memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_type != ET_REL || !eh->e_shnum) return false;
  o->p = b->p, o->machine = eh->e_machine;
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
  o->code = xzalloc(o->nsec * sizeof *o->code);
  return o->sym != NULL;
}

static void free_object(Obj *o) {
  for (uint32_t i = 0; o->code && i < o->nsec; i++) free(o->code[i].piece);
  free(o->code), free(o->addr), free(o->at);
}

static uint64_t placed(const Obj *o, uint32_t sec, uint64_t off) {
  return o->code[sec].npiece ? code_at(&o->code[sec], off) : o->addr[sec] + off;
}

// Place the functions of a section one by one (place.h), from address at on. Gives the address behind them.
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

// Which absolute addresses can be filled in? Distances always can. If a program may be loaded to another place than it
// was linked for, somebody has to look after them.
typedef enum { ABSOLUTE_NONE, ABSOLUTE_64, ABSOLUTE_ALL } Absolute;

// Fill in one address: `to` belongs into what is at `place`, which will be at address `from`.
static bool relocate_arm64(uint32_t type, uint8_t *place, uint64_t from, uint64_t to, Absolute allowed) {
  uint32_t ins;
  const int64_t by = (int64_t)(to - from);
  memcpy(&ins, place, 4);
  switch (type) {
  case R_AARCH64_NONE: return true;
  case R_AARCH64_ABS64: memcpy(place, &to, 8); return allowed >= ABSOLUTE_64;
  case R_AARCH64_PREL64: memcpy(place, &by, 8); return true;
  case R_AARCH64_ABS32:
    if (allowed < ABSOLUTE_ALL || to >> 32) return false;
    ins = (uint32_t)to;
    break;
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

static bool relocate_x64(uint32_t type, uint8_t *place, uint64_t from, uint64_t to, Absolute allowed) {
  const int64_t by = (int64_t)(to - from);
  int32_t v = (int32_t)by;
  switch (type) {
  case R_X86_64_NONE: return true;
  case R_X86_64_64: memcpy(place, &to, 8); return allowed >= ABSOLUTE_64;
  case R_X86_64_PC64: memcpy(place, &by, 8); return true;
  case R_X86_64_PC32:
  case R_X86_64_PLT32: break;
  case R_X86_64_32:
  case R_X86_64_32S: // the whole program lies below 2 GB
    if (allowed < ABSOLUTE_ALL || to >> 31) return false;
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

// Patch the content of a section with its relocations. out holds what is at address base.
static bool relocate(const Obj *o, const Elf64_Shdr *rs, uint8_t *out, uint64_t base, Absolute allowed) {
  const uint32_t sec = rs->sh_info;
  const Elf64_Rela *r = (const Elf64_Rela *)(const void *)(o->p + rs->sh_offset), *end = r + rs->sh_size / sizeof *r;
  for (; r < end; r++) {
    const uint32_t ix = (uint32_t)ELF64_R_SYM(r->r_info);
    if (!r->r_info) continue; // see link_keep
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
    if (!(o->machine == EM_AARCH64 ? relocate_arm64 : relocate_x64)((uint32_t)ELF64_R_TYPE(r->r_info),
                                                                    out + (from - base), from, to, allowed))
      return false;
  }
  return true;
}
