// write_macho.h - part of linker.c: a program for macOS. Libraries do for it what the system can do, first of all
// libSystem. dyld, the part of macOS that starts programs, loads them and fills in the addresses.
//
// The segments, as Apple's linker makes them:
//   __PAGEZERO   the lowest 4 GB, where nothing is
//   __TEXT       the header, constants, code: may be read and run
//   __DATA       slots for the addresses of imports, constants that hold addresses, data, zeros
//   __LINKEDIT   what dyld has to fill in, the names of the functions, the signature
#include "sign.h"
#define MACHO_BASE 0x100000000ull
#define MACHO_PAGE 16384u // on Apple's processors. On Intel's it is 4096, which divides it
#define MACHO_LIBRARY "/usr/lib/libSystem.B.dylib"

enum { MACHO_VERSION = 12 << 16, MACHO_SDK = 15 << 16, MACHO_SIGN_SHIFT = 12 };

enum { MACHO_SEGMENT = 72, MACHO_SECTION = 80 }; // sizes

static uint64_t macho_next(Seg seg, uint64_t end) { return seg == SEG_CODE ? end : align_up(end, MACHO_PAGE); }

static void put_uleb(Bytes *b, uint64_t v) {
  do {
    const uint8_t x = (v & 127) | (v > 127 ? 128 : 0);
    bytes_add(b, &x, 1);
  } while (v >>= 7);
}

static void put1(Bytes *b, uint32_t v) { bytes_add(b, &(uint8_t){(uint8_t)v}, 1); }

static void macho_segment(Bytes *b, const char *name, uint64_t from, uint64_t size, uint64_t at, uint64_t in_file,
                          uint32_t rights, uint32_t sections) {
  put4(b, 0x19), put4(b, MACHO_SEGMENT + sections * MACHO_SECTION), put_field(b, name, 16);
  put8(b, from), put8(b, size), put8(b, at), put8(b, in_file);
  put4(b, rights), put4(b, rights), put4(b, sections), put4(b, 0);
}

static void macho_section(Bytes *b, const char *name, const char *segment, uint64_t from, uint64_t to, uint64_t at,
                          uint32_t flags) {
  put_field(b, name, 16), put_field(b, segment, 16), put8(b, from), put8(b, to - from);
  put4(b, (uint32_t)at), put4(b, 0), put4(b, 0), put4(b, 0), put4(b, flags); // alignment, relocations: none
  put4(b, 0), put4(b, 0), put4(b, 0);
}

static size_t macho_text_size(const char *text) { return align_up(strlen(text) + 1, 8); }

static void macho_library(Bytes *b, const char *name) {
  const uint32_t size = (uint32_t)(24 + macho_text_size(name));
  put4(b, 0xc), put4(b, size), put4(b, 24), put4(b, 2), put4(b, 1 << 16), put4(b, 1 << 16);
  put_field(b, name, size - 24);
}

static bool write_macho(Linker *l, Bytes *out) {
  if (!find_needed(l, "main")) return false;
  // The libraries: the system's is number 1, the others follow. by_library has put the first one's functions in front.
  char (*library)[256] = xzalloc((l->nimport + 1ull) * sizeof *library);
  uint32_t nlibrary = 1, *number = xzalloc((l->nimport + 1ull) * sizeof *number);
  size_t head = 32 + 24 + 16 + 4 * MACHO_SEGMENT + 4 * MACHO_SECTION + 48 + 24 + 80 + 32 + 24 + 24;
  strcpy(library[0], MACHO_LIBRARY);
  qsort(l->import, l->nimport, sizeof *l->import, by_library);
  for (uint32_t i = 0; i < l->nimport; i++) {
    const Import *m = &l->import[i];
    if (m->nlib && (!i || !same_library(m, m - 1)))
      snprintf(library[nlibrary++], sizeof *library, "%.*s", (int)m->nlib, m->lib);
    number[i] = m->nlib ? nlibrary : 1;
  }
  for (uint32_t i = 0; i < nlibrary; i++) head += 24 + macho_text_size(library[i]);

  Bytes h = {0}, edit = {0}, names = {0};
  bool ok = lay_out(l, MACHO_BASE, head, macho_next);
  if (ok) find_addresses(l), ok = fill(l, true);
  if (!ok) goto done;
  const uint64_t text = align_up(l->to[SEG_CODE], MACHO_PAGE) - MACHO_BASE, data = l->from[SEG_DATA],
                 in_data = align_up(l->to[SEG_DATA], MACHO_PAGE) - data,
                 data_size = align_up(l->to[SEG_ZERO], MACHO_PAGE) - data, edit_at = text + in_data;

  // What dyld has to do: add to the addresses how far the program was moved, and write those of the imports
  put1(&edit, 0x11);
  for (uint32_t i = 0; i < l->nmoves; i++) put1(&edit, 0x22), put_uleb(&edit, l->moves[i] - data), put1(&edit, 0x51);
  put1(&edit, 0);
  put_zeros_to(&edit, align_up(edit.n, 8));
  const size_t binds = edit.n;
  put1(&edit, 0x51);
  for (uint32_t i = 0; i < l->nimport; i++) {
    const Import *m = &l->import[i];
    if ((!i || number[i] != number[i - 1]) && number[i] < 16)
      put1(&edit, 0x10 | number[i]);
    else if (!i || number[i] != number[i - 1])
      put1(&edit, 0x20), put_uleb(&edit, number[i]);
    put1(&edit, 0x40), put1(&edit, '_'), bytes_add(&edit, m->name, strlen(m->name) + 1);
    put1(&edit, 0x72), put_uleb(&edit, m->slot - data), put1(&edit, 0x90);
  }
  put1(&edit, 0);
  put_zeros_to(&edit, align_up(edit.n, 8));

  uint32_t nsym;
  Named *sym = list_names(l, &nsym);
  const size_t symbols = edit.n;
  put1(&names, ' '), put1(&names, 0);
  for (uint32_t i = 0; i < nsym; i++) {
    put4(&edit, (uint32_t)names.n), put1(&edit, 0xe), put1(&edit, sym[i].seg + 1u), put2(&edit, 0);
    put8(&edit, sym[i].addr);
    put1(&names, '_'), bytes_add(&names, sym[i].name, strlen(sym[i].name) + 1);
  }
  free(sym);
  const size_t strings = edit.n;
  bytes_add(&edit, names.p, names.n);
  put_zeros_to(&edit, align_up(edit.n, 16));
  const uint64_t limit = edit_at + edit.n, signature = signature_size(limit, l->in->id, MACHO_SIGN_SHIFT);
  if (limit >> 31) ok = refuse(l, "it is larger than 2 GB", "");
  if (!ok) goto done;

  // The header. macho_is_current reads the first two commands
  const uint32_t at = (uint32_t)edit_at;
  put4(&h, 0xfeedfacf), put4(&h, for_arm64() ? 0x100000c : 0x1000007), put4(&h, for_arm64() ? 0 : 3);
  put4(&h, 2), put4(&h, 12 + nlibrary), put4(&h, (uint32_t)head - 32);
  put4(&h, 0x200085), put4(&h, 0); // nothing is missing, needs dyld, names have libraries, may be moved
  put4(&h, 0x1b), put4(&h, 24), put8(&h, 0), put8(&h, 0);
  put4(&h, 0x1d), put4(&h, 16), put4(&h, (uint32_t)limit), put4(&h, (uint32_t)signature);
  macho_segment(&h, "__PAGEZERO", 0, MACHO_BASE, 0, 0, 0, 0);
  macho_segment(&h, "__TEXT", MACHO_BASE, text, 0, text, 5, 2);
  macho_section(&h, "__const", "__TEXT", MACHO_BASE + head, l->to[SEG_CONST], head, 0);
  macho_section(&h, "__text", "__TEXT", l->from[SEG_CODE], l->to[SEG_CODE], l->from[SEG_CODE] - MACHO_BASE, 0x80000400);
  macho_segment(&h, "__DATA", data, data_size, text, in_data, 3, 2);
  macho_section(&h, "__data", "__DATA", data, l->to[SEG_DATA], text, 0);
  macho_section(&h, "__bss", "__DATA", l->from[SEG_ZERO], l->to[SEG_ZERO], 0, 1);
  macho_segment(&h, "__LINKEDIT", data + data_size, align_up(edit.n + signature, MACHO_PAGE), edit_at,
                edit.n + signature, 1, 0);
  put4(&h, 0x80000022), put4(&h, 48), put4(&h, at), put4(&h, (uint32_t)binds);
  put4(&h, at + (uint32_t)binds), put4(&h, (uint32_t)(symbols - binds));
  put_zeros_to(&h, h.n + 24);
  put4(&h, 2), put4(&h, 24), put4(&h, at + (uint32_t)symbols), put4(&h, nsym);
  put4(&h, at + (uint32_t)strings), put4(&h, (uint32_t)names.n);
  put4(&h, 0xb), put4(&h, 80), put4(&h, 0), put4(&h, nsym), put4(&h, nsym), put4(&h, 0), put4(&h, nsym);
  put_zeros_to(&h, h.n + 52);
  put4(&h, 0xe), put4(&h, 32), put4(&h, 12), put_field(&h, "/usr/lib/dyld", 20);
  put4(&h, 0x32), put4(&h, 24), put4(&h, 1), put4(&h, MACHO_VERSION), put4(&h, MACHO_SDK), put4(&h, 0);
  put4(&h, 0x80000028), put4(&h, 24), put8(&h, address_of(l, "main") - MACHO_BASE), put8(&h, 0);
  for (uint32_t i = 0; i < nlibrary; i++) macho_library(&h, library[i]);

  uint8_t *f = file_new(out, limit + signature);
  memcpy(f, l->image, l->to[SEG_CODE] - MACHO_BASE);
  memcpy(f + text, l->image + (data - MACHO_BASE), l->to[SEG_DATA] - data);
  memcpy(f + edit_at, edit.p, edit.n);
  memcpy(f, h.p, h.n);
  uint8_t id[32];
  sha256(f, limit, id); // without an id from the driver: the same program gets the same one
  memcpy(f + 40, memcmp(g_build_id, (uint8_t[16]){0}, 16) ? g_build_id : id, 16);
  sign(f, limit, l->in->id, text, MACHO_SIGN_SHIFT);
done:
  free(library), free(number), free(h.p), free(edit.p), free(names.p);
  return ok;
}

static bool macho_is_current(int fd, uint64_t size) {
  uint32_t h[18]; // the header, LC_UUID, LC_CODE_SIGNATURE
  return os_read_at(fd, h, sizeof h, 0) && h[0] == 0xfeedfacf && h[8] == 0x1b && h[14] == 0x1d &&
         (uint64_t)h[16] + h[17] == size && !memcmp(h + 10, g_build_id, 16);
}
