// link_macho.h - part of llvm.c: puts the objects from clang into an executable for macOS.
//
// The runtime is linked once, when huz itself is built, together with a placeholder program (the
// HUZ_IMAGE_STUB part of llvm.c). The system linker has then already done everything that is hard:
// imports, stubs, fixups, load commands. To link a program we put its sections into the segment __HUZ
// of that image, resolve its relocations against the known addresses, move __LINKEDIT behind it and
// sign the result. That takes well under a millisecond; the system linker takes more than ten.
// Whatever is not recognised here is not guessed at: the system linker does the whole job instead.
#include <mach-o/arm64/reloc.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/reloc.h>
#ifndef HUZ_RT_DIR
#define HUZ_RT_DIR "build"
#endif
EMBED(huz_rt_image, HUZ_RT_DIR "/rt_llvm.image");
EMBED(huz_rt_object, HUZ_RT_DIR "/rt_llvm.o");

enum { PAGE = 0x4000, CS_PAGE = 0x1000, MAX_SECTIONS = 32 };

typedef struct { // the load commands of the image that matter, inside a writable copy of it
  struct segment_command_64 *text, *huz, *edit;
  struct section_64 *stubs;
  struct symtab_command *sym;
  struct dysymtab_command *dsym;
  struct linkedit_data_command *moved[8], *signature;
  struct uuid_command *uuid;
  struct build_version_command *version;
  uint32_t nmoved;
} Image;

typedef struct { // an object file from clang
  const uint8_t *p;
  const struct section_64 *sec;
  const struct nlist_64 *sym;
  const char *str;
  uint32_t nsec, nsym;
  uint64_t addr[MAX_SECTIONS]; // final address by section, 0 = left out
  uint64_t *at;                // final address by symbol, 0 = unknown
  Code text;                   // the functions of section number `code`, if they are placed one by one
  uint32_t code;
} Obj;

static bool name_is(const char field[16], const char *want) { return strncmp(field, want, 16) == 0; }

static bool read_image(uint8_t *p, Image *im) {
  struct mach_header_64 *mh = (struct mach_header_64 *)p;
  uint8_t *c = p + sizeof *mh;
  memset(im, 0, sizeof *im);
  for (uint32_t i = 0; i < mh->ncmds; i++, c += ((struct load_command *)c)->cmdsize) {
    struct load_command *lc = (struct load_command *)c;
    switch (lc->cmd) {
    case LC_SEGMENT_64: {
      struct segment_command_64 *s = (struct segment_command_64 *)c;
      struct section_64 *sec = (struct section_64 *)(s + 1);
      if (name_is(s->segname, "__TEXT")) im->text = s;
      if (name_is(s->segname, "__HUZ")) im->huz = s;
      if (name_is(s->segname, "__LINKEDIT")) im->edit = s;
      for (uint32_t k = 0; k < s->nsects; k++)
        if ((sec[k].flags & SECTION_TYPE) == S_SYMBOL_STUBS) im->stubs = &sec[k];
      break;
    }
    case LC_SYMTAB: im->sym = (struct symtab_command *)c; break;
    case LC_DYSYMTAB: im->dsym = (struct dysymtab_command *)c; break;
    case LC_UUID: im->uuid = (struct uuid_command *)c; break;
    case LC_BUILD_VERSION: im->version = (struct build_version_command *)c; break;
    case LC_CODE_SIGNATURE: im->signature = (struct linkedit_data_command *)c; break;
    case LC_DYLD_CHAINED_FIXUPS:
    case LC_DYLD_EXPORTS_TRIE:
    case LC_FUNCTION_STARTS:
    case LC_DATA_IN_CODE: im->moved[im->nmoved++] = (struct linkedit_data_command *)c; break;
    case LC_DYLD_INFO:
    case LC_DYLD_INFO_ONLY: return false; // an older layout than we know
    default: break;
    }
    if (im->nmoved == 8) return false;
  }
  if (!im->text || !im->huz || !im->edit || !im->stubs || !im->sym || !im->dsym || !im->signature || !im->version)
    return false;
  // __HUZ must be the last segment before __LINKEDIT, and the symbol table must follow everything
  // else in there except the tables that we rebuild along with it.
  if (im->huz->fileoff + im->huz->filesize != im->edit->fileoff || im->huz->nsects != 1) return false;
  for (uint32_t i = 0; i < im->nmoved; i++)
    if (im->moved[i]->dataoff + im->moved[i]->datasize > im->sym->symoff) return false;
  return im->dsym->indirectsymoff > im->sym->symoff && im->sym->stroff > im->sym->symoff;
}

static bool read_object(const Bytes *b, Obj *o) {
  const struct mach_header_64 *mh = (const struct mach_header_64 *)b->p;
  memset(o, 0, sizeof *o);
  if (b->n < sizeof *mh || mh->magic != MH_MAGIC_64 || mh->filetype != MH_OBJECT) return false;
  o->p = b->p;
  const uint8_t *c = b->p + sizeof *mh;
  for (uint32_t i = 0; i < mh->ncmds; i++, c += ((const struct load_command *)c)->cmdsize) {
    const struct load_command *lc = (const struct load_command *)c;
    if (lc->cmd == LC_SEGMENT_64) {
      o->sec = (const struct section_64 *)(c + sizeof(struct segment_command_64));
      o->nsec = ((const struct segment_command_64 *)c)->nsects;
    } else if (lc->cmd == LC_SYMTAB) {
      const struct symtab_command *s = (const struct symtab_command *)c;
      o->sym = (const struct nlist_64 *)(b->p + s->symoff);
      o->nsym = s->nsyms;
      o->str = (const char *)b->p + s->stroff;
    }
  }
  return o->nsec && o->nsec <= MAX_SECTIONS && o->sym;
}

typedef struct {
  const Mod *mod;
  Image im;
  Obj *obj;
  uint32_t nobj;
  Names names;
} Link;

// The final address of a place in a section.
static uint64_t placed(const Obj *o, uint32_t sec, uint64_t off) {
  return o->text.npiece && sec == o->code ? code_at(&o->text, off) : o->addr[sec] + off;
}

static uint64_t place_section(Obj *o, uint32_t sec, uint64_t at) {
  const struct section_64 *s = &o->sec[sec];
  Piece *fn = xzalloc((o->nsym + 2ull) * sizeof *fn);
  uint32_t n = 1; // the section may start with something that has no name
  for (uint32_t i = 0; i < o->nsym; i++) {
    const struct nlist_64 *y = &o->sym[i];
    if ((y->n_type & N_TYPE) != N_SECT || y->n_type & N_STAB || y->n_sect != sec + 1 || y->n_desc & N_ALT_ENTRY)
      continue;
    if (y->n_value - s->addr < s->size) fn[n++].start = (uint32_t)(y->n_value - s->addr);
  }
  o->code = sec;
  o->text = (Code){.p = o->p + s->offset, .size = s->size, .align = 1ull << s->align};
  at = place_functions(&o->text, fn, n, at);
  o->addr[sec] = o->text.piece[0].at;
  return at;
}

static uint64_t defined_at(const Obj *o, const struct nlist_64 *s) {
  if ((s->n_type & N_TYPE) != N_SECT || s->n_type & N_STAB || !o->addr[s->n_sect - 1]) return 0;
  return placed(o, s->n_sect - 1u, s->n_value - o->sec[s->n_sect - 1].addr);
}

static void define_image_symbols(const Link *l) {
  const Image *im = &l->im;
  const struct nlist_64 *sym = (const struct nlist_64 *)(huz_rt_image + im->sym->symoff);
  const char *str = (const char *)huz_rt_image + im->sym->stroff;
  for (uint32_t i = 0; i < im->dsym->nextdefsym; i++) {
    const struct nlist_64 *s = &sym[im->dsym->iextdefsym + i];
    define(&l->names, str + s->n_un.n_strx, s->n_value);
  }
  const uint32_t *indirect = (const uint32_t *)(huz_rt_image + im->dsym->indirectsymoff);
  uint32_t size = im->stubs->reserved2, n = size ? (uint32_t)(im->stubs->size / size) : 0;
  for (uint32_t i = 0; i < n; i++) {
    uint32_t ix = indirect[im->stubs->reserved1 + i];
    if (ix < im->sym->nsyms) define(&l->names, str + sym[ix].n_un.n_strx, im->stubs->addr + (uint64_t)i * size);
  }
}

// Patch the content of a section with its relocations. out holds what is at address base.
static bool relocate(const Obj *o, uint32_t ix, uint8_t *out, uint64_t base) {
  const struct section_64 *sec = &o->sec[ix];
  const struct relocation_info *r = (const struct relocation_info *)(o->p + sec->reloff);
  int64_t addend = 0;
  for (uint32_t i = 0; i < sec->nreloc; i++, r++) {
    if (r->r_address < 0 || (uint64_t)r->r_address + 4 > sec->size) return false;
    if (r->r_type == ARM64_RELOC_ADDEND) {
      addend = (int32_t)((uint32_t)r->r_symbolnum << 8) >> 8;
      continue;
    }
    if (!r->r_extern || r->r_symbolnum >= o->nsym || !o->at[r->r_symbolnum]) return false;
    uint64_t to = o->at[r->r_symbolnum] + (uint64_t)addend, from = placed(o, ix, (uint32_t)r->r_address);
    uint8_t *place = out + (from - base);
    uint32_t ins;
    memcpy(&ins, place, 4);
    addend = 0;
    switch (r->r_type) {
    case ARM64_RELOC_BRANCH26: {
      int64_t d = (int64_t)(to - from);
      if (d & 3 || d < -(1 << 27) || d >= 1 << 27) return false;
      ins = (ins & 0xfc000000) | ((uint32_t)(d >> 2) & 0x3ffffff);
      break;
    }
    case ARM64_RELOC_PAGE21:
    case ARM64_RELOC_GOT_LOAD_PAGE21: {
      int64_t d = (int64_t)(to >> 12) - (int64_t)(from >> 12);
      if (d < -(1 << 20) || d >= 1 << 20) return false;
      ins = (ins & 0x9f00001f) | ((uint32_t)d & 3) << 29 | ((uint32_t)(d >> 2) & 0x7ffff) << 5;
      break;
    }
    case ARM64_RELOC_PAGEOFF12: {
      uint32_t off = to & 0xfff, scale = 0;
      if ((ins & 0x3b000000) == 0x39000000) { // a load or store scales its offset by the access size
        scale = ins >> 30;
        if (!scale && (ins & 0x04800000) == 0x04800000) scale = 4;
      }
      if (off & ((1u << scale) - 1)) return false;
      ins = (ins & 0xffc003ff) | off >> scale << 10;
      break;
    }
    case ARM64_RELOC_GOT_LOAD_PAGEOFF12: // ldr x, [y, slot] becomes add x, y, offset
      ins = 0x91000000 | (uint32_t)(to & 0xfff) << 10 | (ins & 0x3ff);
      break;
    case ARM64_RELOC_SUBTRACTOR: { // a difference of two addresses, which does not move with the image
      const struct relocation_info *q = r + 1;
      if (++i >= sec->nreloc || q->r_type != ARM64_RELOC_UNSIGNED || !q->r_extern || q->r_address != r->r_address ||
          q->r_symbolnum >= o->nsym)
        return false;
      uint64_t plus = o->at[q->r_symbolnum];
      uint32_t size = 1u << r->r_length;
      if (!plus || size < 4 || (uint64_t)r->r_address + size > sec->size) return false;
      if (size == 8) {
        uint64_t v;
        memcpy(&v, place, 8);
        v += plus - to;
        memcpy(place, &v, 8);
      } else {
        ins += (uint32_t)(plus - to);
        memcpy(place, &ins, 4);
      }
      r++;
      continue;
    }
    default: return false; // absolute addresses need fixups by dyld
    }
    memcpy(place, &ins, 4);
  }
  return true;
}

static void be32(uint8_t *p, uint32_t v) { v = __builtin_bswap32(v), memcpy(p, &v, 4); }

static void be64(uint8_t *p, uint64_t v) { v = __builtin_bswap64(v), memcpy(p, &v, 8); }

// An ad-hoc code signature, which arm64 macOS wants on everything it runs: the SHA-256 of each page.
enum { SIG_DIRECTORY = 20, DIRECTORY_SIZE = 88 };

static size_t signature_size(size_t limit, const char *id) {
  return SIG_DIRECTORY + DIRECTORY_SIZE + strlen(id) + 1 + (limit + CS_PAGE - 1) / CS_PAGE * HASH;
}

// The signature goes behind the limit, where file holds zeros.
static void sign(uint8_t *file, size_t limit, const char *id, uint64_t text_size) {
  uint8_t *s = file + limit, *d = s + SIG_DIRECTORY;
  size_t total = signature_size(limit, id), head = SIG_DIRECTORY + DIRECTORY_SIZE + strlen(id) + 1;
  uint32_t pages = (uint32_t)((limit + CS_PAGE - 1) / CS_PAGE);
  be32(s, 0xfade0cc0), be32(s + 4, (uint32_t)total), be32(s + 8, 1); // embedded signature, one blob
  be32(s + 12, 0), be32(s + 16, SIG_DIRECTORY);                      // slot 0: the code directory
  be32(d, 0xfade0c02), be32(d + 4, (uint32_t)(total - SIG_DIRECTORY));
  be32(d + 8, 0x20400), be32(d + 12, 0x20002);                                  // version; ad hoc, linker signed
  be32(d + 16, (uint32_t)(head - SIG_DIRECTORY)), be32(d + 20, DIRECTORY_SIZE); // hashes, identifier
  be32(d + 28, pages), be32(d + 32, (uint32_t)limit);
  d[36] = HASH, d[37] = 2, d[39] = 12;      // SHA-256, pages of 1 << 12
  be64(d + 72, text_size), be64(d + 80, 1); // executable segment, main binary
  memcpy(d + DIRECTORY_SIZE, id, strlen(id));
  for (uint32_t i = 0; i < pages; i++) {
    size_t at = (size_t)i * CS_PAGE, n = limit - at < CS_PAGE ? limit - at : CS_PAGE;
    sha256(file + at, n, s + head + (size_t)i * HASH);
  }
}

// Build the executable in out. False if the objects hold something only a real linker can handle.
static bool link_image(const Mod *mod, const Job *job, const char *id, Bytes *out) {
  const IrModule *m = mod->m;
  uint32_t njob = mod->nparts;
  size_t nimage = (size_t)(huz_rt_image_end - huz_rt_image);
  Bytes head = {0}; // a writable copy of the image up to the program's segment
  bytes_add(&head, huz_rt_image, nimage);
  Obj *obj = xzalloc(njob * sizeof *obj);
  Link l = {.mod = mod, .obj = obj, .nobj = njob};
  char *table_names = NULL;
  bool ok = read_image(head.p, &l.im);
  Image *im = &l.im;
  for (uint32_t k = 0; k < njob && ok; k++) ok = read_object(&job[k].obj, &obj[k]);
  if (!ok) goto done;

  // Every name: line tables, what the objects define, what the image defines.
  uint64_t names = mod->n + im->sym->nsyms * 2ull;
  for (uint32_t k = 0; k < njob; k++) names += obj[k].nsym;
  for (l.names.mask = 255; l.names.mask < names * 2; l.names.mask = l.names.mask * 2 + 1) {
  }
  l.names.table = xzalloc((l.names.mask + 1ull) * sizeof *l.names.table);
  char *tn = table_names = xrealloc(NULL, mod->symbols_size + mod->n * 8ull);
  for (uint32_t k = 0; k < mod->n; k++) {
    uint32_t fi = mod->order[k];
    if (mod->line_at[fi] == mod->line_at[fi + 1]) continue;
    Symbol *s;
    char *name = tn;
    tn = stpcpy(stpcpy(tn, "_huz:"), mod->symbol[fi]) + 1;
    s = symbol(&l.names, name);
    s->name = name, s->fn = fi + 1;
  }

  // Lay out the segment: jump to the program (16 bytes), file names, line tables, then every section.
  uint64_t base = im->huz->vmaddr, file_names = file_names_size(m), at = align_up(base + 16 + file_names + 1, 4);
  uint32_t nfn = 0;
  size_t fn_chars = 0;
  for (uint32_t k = 0; k < njob; k++)
    for (uint32_t i = 0; i < obj[k].nsym; i++) {
      const char *name = obj[k].str + obj[k].sym[i].n_un.n_strx;
      if ((obj[k].sym[i].n_type & N_TYPE) != N_UNDF || strncmp(name, "_huz:", 5)) continue;
      Symbol *s = symbol(&l.names, name);
      if (s->fn && !s->addr) s->addr = at, at += (mod->line_at[s->fn] - mod->line_at[s->fn - 1]) * 4ull;
    }
  for (uint32_t k = 0; k < njob; k++) {
    Obj *o = &obj[k];
    for (uint32_t i = 0; i < o->nsec; i++) {
      const struct section_64 *s = &o->sec[i];
      uint32_t type = s->flags & SECTION_TYPE;
      if (name_is(s->segname, "__LD") || name_is(s->segname, "__DWARF")) continue;
      if (type != S_REGULAR && type != S_CSTRING_LITERALS && type != S_4BYTE_LITERALS && type != S_8BYTE_LITERALS &&
          type != S_16BYTE_LITERALS)
        goto fail;
      if (!name_is(s->segname, "__TEXT") && !name_is(s->sectname, "__const")) goto fail; // writable
      at = align_up(at, 1ull << s->align);
      o->addr[i] = at;
      const bool apart = ((const struct mach_header_64 *)o->p)->flags & MH_SUBSECTIONS_VIA_SYMBOLS;
      if (!apart || !s->size || o->text.npiece || !name_is(s->sectname, "__text") || !enabled(mod, OPT_place))
        at += s->size;
      else
        at = place_section(o, i, at);
    }
    for (uint32_t i = 0; i < o->nsym; i++) {
      const char *name = o->str + o->sym[i].n_un.n_strx;
      uint64_t a = defined_at(o, &o->sym[i]);
      if (a && o->sym[i].n_type & N_EXT) define(&l.names, name, a);
      if (a && !strncmp(name, "_huz.", 5)) nfn++, fn_chars += strlen(name) + 1;
    }
  }
  define_image_symbols(&l);
  for (uint32_t k = 0; k < njob; k++) {
    Obj *o = &obj[k];
    o->at = xzalloc(o->nsym * sizeof *o->at);
    for (uint32_t i = 0; i < o->nsym; i++) {
      const struct nlist_64 *s = &o->sym[i];
      if ((s->n_type & N_TYPE) == N_SECT)
        o->at[i] = defined_at(o, s);
      else if ((s->n_type & N_TYPE) == N_UNDF && !s->n_value)
        o->at[i] = symbol(&l.names, o->str + s->n_un.n_strx)->addr;
    }
  }

  uint64_t size = align_up(at - base, PAGE), start = im->huz->fileoff;
  uint64_t old_edit = im->edit->fileoff, edit = start + size, shift = edit - old_edit;
  uint64_t prefix = im->sym->symoff - old_edit;
  uint64_t symoff = align_up(edit + prefix, 8);
  uint64_t indoff = symoff + (im->sym->nsyms + nfn) * sizeof(struct nlist_64);
  uint64_t stroff = align_up(indoff + im->dsym->nindirectsyms * 4ull, 8);
  uint64_t limit = align_up(stroff + im->sym->strsize + fn_chars, 16);
  size_t nsig = align_up(signature_size(limit, id), 16);
  bytes_room(out, limit + nsig);
  out->n = limit + nsig;
  uint8_t *file = out->p, *seg = file + start;
  memset(seg, 0, limit + nsig - start);

  uint64_t entry = symbol(&l.names, "_huz_main")->addr;
  if (!entry) goto fail;
  uint32_t jump_to_main = 0x14000000 | ((uint32_t)((entry - base) >> 2) & 0x3ffffff);
  memcpy(seg, &jump_to_main, 4);
  if (file_names) memcpy(seg + 16, m->data, file_names);
  for (uint32_t k = 0; k <= l.names.mask; k++) {
    const Symbol *t = &l.names.table[k];
    if (t->fn && t->addr)
      memcpy(seg + (t->addr - base), mod->line + mod->line_at[t->fn - 1],
             (mod->line_at[t->fn] - mod->line_at[t->fn - 1]) * 4ull);
  }
  for (uint32_t k = 0; k < njob; k++)
    for (uint32_t i = 0; i < obj[k].nsec; i++) {
      const struct section_64 *s = &obj[k].sec[i];
      if (!obj[k].addr[i]) continue;
      const uint8_t *from = obj[k].p + s->offset;
      if (!obj[k].text.npiece || obj[k].code != i)
        memcpy(seg + (obj[k].addr[i] - base), from, s->size);
      else if (!copy_functions(&obj[k].text, seg, base))
        goto fail;
      if (!relocate(&obj[k], i, seg, base)) goto fail;
    }

  // __LINKEDIT: the tables before the symbols as they were; then symbols, with the program's functions
  // among the local ones so that profilers can name them; indirect symbols; strings.
  const uint8_t *img = huz_rt_image;
  memcpy(file + edit, img + old_edit, prefix);
  const struct nlist_64 *was = (const struct nlist_64 *)(img + im->sym->symoff);
  struct nlist_64 *now = (struct nlist_64 *)(file + symoff);
  uint32_t nlocal = im->dsym->nlocalsym;
  char *str = (char *)file + stroff, *s = str + im->sym->strsize;
  memcpy(str, img + im->sym->stroff, im->sym->strsize);
  memcpy(now, was, nlocal * sizeof *now);
  memcpy(now + nlocal + nfn, was + nlocal, (im->sym->nsyms - nlocal) * sizeof *now);
  struct nlist_64 *fn = now + nlocal;
  uint8_t huz_section = 1; // number of the section in __HUZ, counting through all segments
  const struct load_command *lc = (const struct load_command *)(head.p + sizeof(struct mach_header_64));
  for (; (const void *)lc != (const void *)im->huz;
       lc = (const struct load_command *)((const uint8_t *)lc + lc->cmdsize))
    if (lc->cmd == LC_SEGMENT_64) huz_section += (uint8_t)((const struct segment_command_64 *)lc)->nsects;
  for (uint32_t k = 0; k < njob; k++)
    for (uint32_t i = 0; i < obj[k].nsym; i++) {
      const char *name = obj[k].str + obj[k].sym[i].n_un.n_strx;
      uint64_t a = strncmp(name, "_huz.", 5) ? 0 : defined_at(&obj[k], &obj[k].sym[i]);
      if (!a) continue;
      *fn++ =
          (struct nlist_64){.n_un.n_strx = (uint32_t)(s - str), .n_type = N_SECT, .n_sect = huz_section, .n_value = a};
      size_t n = strlen(name) + 1;
      memcpy(s, name, n);
      s += n;
    }
  const uint32_t *ind = (const uint32_t *)(img + im->dsym->indirectsymoff);
  uint32_t *to = (uint32_t *)(file + indoff);
  for (uint32_t i = 0; i < im->dsym->nindirectsyms; i++)
    to[i] = ind[i] & (INDIRECT_SYMBOL_LOCAL | INDIRECT_SYMBOL_ABS) || ind[i] < nlocal ? ind[i] : ind[i] + nfn;

  // Patch the load commands, then copy everything in front of the segment.
  struct section_64 *hs = (struct section_64 *)(im->huz + 1);
  im->huz->vmsize = im->huz->filesize = size;
  im->huz->initprot = im->huz->maxprot = VM_PROT_READ | VM_PROT_EXECUTE;
  hs->size = at - base;
  im->edit->vmaddr = base + size;
  im->edit->fileoff = edit;
  im->edit->filesize = limit + nsig - edit;
  im->edit->vmsize = align_up(im->edit->filesize, PAGE);
  for (uint32_t i = 0; i < im->nmoved; i++) im->moved[i]->dataoff += (uint32_t)shift;
  im->sym->symoff = (uint32_t)symoff, im->sym->nsyms += nfn;
  im->sym->stroff = (uint32_t)stroff, im->sym->strsize += (uint32_t)fn_chars;
  im->dsym->nlocalsym += nfn, im->dsym->iextdefsym += nfn, im->dsym->iundefsym += nfn;
  im->dsym->indirectsymoff = (uint32_t)indoff;
  im->signature->dataoff = (uint32_t)limit, im->signature->datasize = (uint32_t)nsig;
  if (im->uuid) {
    uint8_t h[HASH];
    sha256(seg, (size_t)(at - base), h);
    memcpy(im->uuid->uuid, has_build_id() ? g_build_id : h, 16);
  }
  uint64_t text_size = im->text->filesize;
  memcpy(file, head.p, start);
  sign(file, limit, id, text_size);
done:
  for (uint32_t k = 0; k < njob; k++) free(obj[k].at), free(obj[k].text.piece);
  free(head.p), free(obj), free(l.names.table), free(table_names);
  return ok;
fail:
  ok = false;
  goto done;
}

// An object with what link_image fills in by itself: the file names and the line tables.
static bool compile_tables(const Pool *p, Bytes *obj, char *err, size_t errcap) {
  const Mod *mod = &p->mod;
  Em x = {.mod = mod}, *e = &x;
  Bytes msg = {0};
  room(&e->t, 1024);
  P("target triple = \"", mod->triple, "\"\n");
  put_bytes(e, "@huz_files = hidden", (const char *)mod->m->data, file_names_size(mod->m) + 1);
  for (uint32_t k = 0; k < mod->n; k++) {
    uint32_t fi = mod->order[k], from = mod->line_at[fi], n = mod->line_at[fi + 1] - from;
    if (!n) continue;
    room(&e->t, 64 + mod->name[fi].len + n * 24ull);
    put_table_name(e, fi);
    P(" = hidden constant [", n, " x i32] [");
    for (uint32_t i = 0; i < n; i++) P(i ? ", i32 " : "i32 ", mod->line[from + i]);
    P("]\n");
  }
  bool ok = compile_text(p, e->t.base, (size_t)(e->t.p - e->t.base), obj, &msg);
  if (!ok) snprintf(err, errcap, "clang failed: %.*s", (int)msg.n, (char *)msg.p);
  em_free(e), free(msg.p);
  return ok;
}

// The system linker, for whatever link_image does not understand.
static bool link_with_ld(const Pool *p, const char *path, char *err, size_t errcap) {
  const Tools *t = p->tools;
  uint32_t nparts = p->mod.nparts, nfile = nparts + 2; // the parts, their tables, the runtime
  Bytes tables = {0}, msg = {0}, exe = {0};
  bool ok = compile_tables(p, &tables, err, errcap);
  const char *tmp = getenv("TMPDIR"), *id = base_name(path);
  char dir[PATH_MAX], ld[PATH_MAX], out[PATH_MAX + 300], minos[32] = "11.0", sdk[32] = "11.0";
  snprintf(dir, sizeof dir, "%s/huz-link-XXXXXX", tmp ? tmp : "/tmp");
  if (ok && !mkdtemp(dir)) ok = false, snprintf(err, errcap, "cannot create a temporary folder: %s", strerror(errno));
  if (!ok) return free(tables.p), false;
  snprintf(ld, sizeof ld, "%.*s/ld", (int)(base_name(t->clang) - t->clang - 1), t->clang);
  if (access(ld, X_OK)) strcpy(ld, "/usr/bin/ld");
  Bytes image = {0};
  Image im;
  bytes_add(&image, huz_rt_image, (size_t)(huz_rt_image_end - huz_rt_image));
  read_image(image.p, &im);
  if (im.version) {
    snprintf(minos, sizeof minos, "%u.%u", im.version->minos >> 16, im.version->minos >> 8 & 255);
    snprintf(sdk, sizeof sdk, "%u.%u", im.version->sdk >> 16, im.version->sdk >> 8 & 255);
  }
  free(image.p);
  char (*file)[PATH_MAX + 16] = xrealloc(NULL, nfile * sizeof *file),
                          **argv = xrealloc(NULL, (nfile + 24ull) * sizeof *argv);
  int n = 0;
  snprintf(out, sizeof out, "%s/%s", dir, id); // ld writes the name into the signature
  char *fixed[] = {ld, "-arch", "arm64", "-platform_version", "macos", minos, sdk, "-o", out};
  for (size_t i = 0; i < sizeof fixed / sizeof *fixed; i++) argv[n++] = fixed[i];
  for (uint32_t k = 0; k < nfile; k++) {
    Bytes rt = {(uint8_t *)huz_rt_object, (size_t)(huz_rt_object_end - huz_rt_object), 0};
    snprintf(file[k], sizeof file[k], "%s/%u.o", dir, k);
    ok = ok && write_exe(file[k], k < nparts ? &p->job[k].obj : k == nparts ? &tables : &rt, err, errcap);
    argv[n++] = file[k];
  }
  if (*t->sdk) argv[n++] = "-syslibroot", argv[n++] = (char *)t->sdk;
  argv[n++] = "-lSystem", argv[n] = NULL;
  double t0 = now_ms();
  if (ok && !(ok = run(argv, NULL, 0, &exe, &msg)))
    snprintf(err, errcap, "linking failed: %.*s", (int)msg.n, (char *)msg.p);
  if (p->opt->verbose) print_command(argv, now_ms() - t0);
  exe.n = 0;
  int fd = ok ? open(out, O_RDONLY | O_CLOEXEC) : -1;
  struct stat st;
  if (fd >= 0 && fstat(fd, &st) == 0) {
    bytes_room(&exe, (size_t)st.st_size);
    if (read(fd, exe.p, (size_t)st.st_size) == st.st_size) exe.n = (size_t)st.st_size;
  }
  if (fd >= 0) close(fd);
  if (ok && !exe.n) ok = false, snprintf(err, errcap, "cannot read the result of the linker");
  if (ok) {
    read_image(exe.p, &im); // false, since it has no __HUZ, but it finds what we need
    if (has_build_id() && im.uuid && im.signature && im.text &&
        signature_size(im.signature->dataoff, id) <= im.signature->datasize) {
      memcpy(im.uuid->uuid, g_build_id, 16);
      memset(exe.p + im.signature->dataoff, 0, im.signature->datasize);
      sign(exe.p, im.signature->dataoff, id, im.text->filesize);
    }
    ok = write_exe(path, &exe, err, errcap);
  }
  unlink(out);
  for (uint32_t k = 0; k < nfile; k++) unlink(file[k]);
  rmdir(dir);
  free(tables.p), free(msg.p), free(exe.p), free(file), free(argv);
  return ok;
}

static bool put_together(const Pool *p, const char *path, char *err, size_t errcap) {
  Bytes exe = {0};
  const double t = now_ms();
  bool ok;
  if (!getenv("HUZ_LLVM_LD") && link_image(&p->mod, p->job, base_name(path), &exe)) {
    ok = write_exe(path, &exe, err, errcap);
    if (p->opt->verbose) fprintf(stderr, "huz: linked into the runtime image in %.1f ms\n", now_ms() - t);
  } else {
    ok = link_with_ld(p, path, err, errcap);
  }
  free(exe.p);
  return ok;
}
