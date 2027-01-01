// exe_macho.h - part of native.c: writes an image as a signed executable for macOS.
//
// The file is a copy of the embedded stub program whose __HUZ segment holds the image. That segment
// is the last one before __LINKEDIT, so growing it only moves __LINKEDIT. There are two stubs: without and with
// HUZ_RT_MORE.
#include "sha256.h"
#include <libkern/OSByteOrder.h>
#include <mach-o/loader.h>
#include <sys/mman.h>
#ifndef HUZ_STUB
#define HUZ_STUB "build/stub"
#define HUZ_STUB_MORE "build/stub_more"
#endif
EMBED(stub_file, HUZ_STUB);
EMBED(stub_more, HUZ_STUB_MORE);

#define SEG_ALIGN 16384u // page size of arm64 Macs
#define SIGN_SHIFT 14    // hash the file in pieces of 16 KB

static void put32(uint8_t *p, uint32_t v) {
  v = OSSwapHostToBigInt32(v);
  memcpy(p, &v, 4);
}

static void put64(uint8_t *p, uint64_t v) {
  v = OSSwapHostToBigInt64(v);
  memcpy(p, &v, 8);
}

enum { CD_HEAD = 88, SUPER_HEAD = 20 }; // CodeDirectory version 0x20400, SuperBlob with one entry

static size_t signature_size(size_t limit, size_t name) {
  return round_up(SUPER_HEAD + CD_HEAD + name + 1 + ((limit + (1u << SIGN_SHIFT) - 1) >> SIGN_SHIFT) * 32, 16);
}

// Ad-hoc signature of file[0, limit), written at file + limit
static void sign(uint8_t *file, size_t limit, const char *name, uint64_t text_size) {
  size_t nname = strlen(name) + 1, size = signature_size(limit, nname - 1);
  uint32_t pages = (uint32_t)((limit + (1u << SIGN_SHIFT) - 1) >> SIGN_SHIFT);
  uint8_t *s = file + limit, *cd = s + SUPER_HEAD;
  uint32_t hashes = (uint32_t)(CD_HEAD + nname), cdlen = hashes + pages * 32;
  memset(s, 0, size);
  put32(s, 0xfade0cc0); // SuperBlob
  put32(s + 4, SUPER_HEAD + cdlen);
  put32(s + 8, 1);
  put32(s + 12, 0); // slot 0: CodeDirectory
  put32(s + 16, SUPER_HEAD);
  put32(cd, 0xfade0c02);
  put32(cd + 4, cdlen);
  put32(cd + 8, 0x20400);
  put32(cd + 12, 0x20002); // ad hoc, made by the linker: codesign may replace it
  put32(cd + 16, hashes);
  put32(cd + 20, CD_HEAD);
  put32(cd + 28, pages);
  put32(cd + 32, (uint32_t)limit);
  cd[36] = 32; // SHA-256
  cd[37] = 2;
  cd[39] = SIGN_SHIFT;
  put64(cd + 64, 0); // executable segment: base, limit, is the main binary
  put64(cd + 72, text_size);
  put64(cd + 80, 1);
  memcpy(cd + CD_HEAD, name, nname);
  for (uint32_t k = 0; k < pages; k++) {
    size_t at = (size_t)k << SIGN_SHIFT, n = limit - at < 1u << SIGN_SHIFT ? limit - at : 1u << SIGN_SHIFT;
    sha256(file + at, n, cd + hashes + k * 32);
  }
}

bool native_write_exe(const NativeImage *im, const char *path, char *err, size_t errcap) {
  const uint8_t *stub = g_more ? stub_more : stub_file, *stub_end = g_more ? stub_more_end : stub_file_end;
  const struct mach_header_64 *mh = (const void *)stub;
  uint64_t huz_at = 0, huz_size = 0, link_at = 0, sig_at = 0, text_size = 0;
  const uint8_t *lc = stub + sizeof *mh;
  for (uint32_t k = 0; k < mh->ncmds; k++, lc += ((const struct load_command *)(const void *)lc)->cmdsize) {
    const struct load_command *cmd = (const void *)lc;
    if (cmd->cmd == LC_SEGMENT_64) {
      const struct segment_command_64 *sg = (const void *)lc;
      if (!strcmp(sg->segname, "__HUZ")) {
        huz_at = sg->fileoff;
        huz_size = sg->filesize;
      }
      if (!strcmp(sg->segname, "__TEXT")) text_size = sg->filesize;
      if (!strcmp(sg->segname, "__LINKEDIT")) link_at = sg->fileoff;
    } else if (cmd->cmd == LC_CODE_SIGNATURE) {
      sig_at = ((const struct linkedit_data_command *)cmd)->dataoff;
    }
  }
  if (!huz_at || !sig_at || huz_at + huz_size != link_at || sig_at > (uint64_t)(stub_end - stub))
    return fail(err, errcap, "huz was built with a broken stub program", NULL);

  Layout l;
  if (!layout(im, &l, err, errcap)) return false;
  uint64_t grow = round_up(l.size, SEG_ALIGN) - huz_size, limit = sig_at + grow;
  if (limit > 0x7fffffff) {
    free(l.buf);
    return fail(err, errcap, "the program is larger than 2 GB", NULL);
  }
  const char *name = os_file_name(path);
  size_t sig_size = signature_size(limit, strlen(name)), total = limit + sig_size;
  uint8_t *f = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (f == MAP_FAILED) {
    free(l.buf);
    return fail(err, errcap, "out of memory", NULL);
  }
  memcpy(f, stub, huz_at);
  write_image(im, &l, f + huz_at);
  memcpy(f + link_at + grow, stub + link_at, sig_at - link_at);
  free(l.buf);

  uint32_t d = (uint32_t)grow;
  uint8_t *uuid = NULL, *at = f + sizeof *mh;
  for (uint32_t k = 0; k < mh->ncmds; k++, at += ((struct load_command *)(void *)at)->cmdsize) {
    struct load_command *cmd = (void *)at;
    switch (cmd->cmd) {
    case LC_SEGMENT_64: {
      struct segment_command_64 *sg = (void *)at;
      if (!strcmp(sg->segname, "__HUZ")) {
        sg->filesize += grow;
        sg->vmsize += grow;
        if (sg->nsects) ((struct section_64 *)(sg + 1))->size = l.size;
      } else if (!strcmp(sg->segname, "__LINKEDIT")) {
        sg->vmaddr += grow;
        sg->fileoff += grow;
        sg->filesize = total - sg->fileoff;
        sg->vmsize = round_up(sg->filesize, SEG_ALIGN);
      }
      break;
    }
    case LC_SYMTAB: {
      struct symtab_command *s = (void *)at;
      s->symoff += d;
      s->stroff += d;
      break;
    }
    case LC_DYSYMTAB: {
      struct dysymtab_command *s = (void *)at;
      if (s->indirectsymoff) s->indirectsymoff += d;
      break;
    }
    case LC_CODE_SIGNATURE:
      ((struct linkedit_data_command *)cmd)->datasize = (uint32_t)sig_size; // and move it:
      // fall through
    case LC_DYLD_CHAINED_FIXUPS:
    case LC_DYLD_EXPORTS_TRIE:
    case LC_FUNCTION_STARTS:
    case LC_DATA_IN_CODE: ((struct linkedit_data_command *)cmd)->dataoff += d; break;
    case LC_UUID: uuid = ((struct uuid_command *)cmd)->uuid; break;
    }
  }
  sign(f, limit, name, text_size);
  if (uuid) { // the same program gets the same id: take it from the hashes, then hash page 0 again
    uint8_t h[32], *cd = f + limit + SUPER_HEAD, *hashes = cd + CD_HEAD + strlen(name) + 1;
    sha256(hashes, ((limit + (1u << SIGN_SHIFT) - 1) >> SIGN_SHIFT) * 32, h);
    memcpy(uuid, memcmp(g_build_id, (uint8_t[16]){0}, 16) ? g_build_id : h, 16);
    uuid[6] = (uint8_t)((uuid[6] & 0x0f) | 0x50);
    uuid[8] = (uint8_t)((uuid[8] & 0x3f) | 0x80);
    sha256(f, limit < 1u << SIGN_SHIFT ? limit : 1u << SIGN_SHIFT, hashes);
  }
  bool ok = write_file(path, f, total, err, errcap);
  munmap(f, total);
  return ok;
}

static const uint8_t *find_uuid(const struct mach_header_64 *h, size_t size,
                                uint64_t *end) { // and where the file must end
  const uint8_t *p = (const uint8_t *)(h + 1), *stop = (const uint8_t *)h + size, *id = NULL;
  for (uint32_t i = 0; i < h->ncmds && p + sizeof(struct load_command) <= stop; i++) {
    struct load_command c;
    memcpy(&c, p, sizeof c);
    if (c.cmdsize < sizeof c || c.cmdsize > (size_t)(stop - p)) break;
    if (c.cmd == LC_UUID && c.cmdsize >= sizeof(struct uuid_command)) id = p + sizeof c;
    if (c.cmd == LC_CODE_SIGNATURE && c.cmdsize >= sizeof(struct linkedit_data_command)) {
      struct linkedit_data_command s;
      memcpy(&s, p, sizeof s);
      *end = (uint64_t)s.dataoff + s.datasize;
    }
    p += c.cmdsize;
  }
  return id;
}

bool exe_is_current(const char *path) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  static _Alignas(8) uint8_t b[16384];
  struct stat st;
  ssize_t n = pread(fd, b, sizeof b, 0);
  bool ok =
      n > (ssize_t)sizeof(struct mach_header_64) && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_mode & 0100;
  close(fd);
  const struct mach_header_64 *h = (const void *)b;
  if (!ok || h->magic != MH_MAGIC_64) return false;
  uint64_t end = 0;
  const uint8_t *id = find_uuid(h, (size_t)n, &end);
  return id && end == (uint64_t)st.st_size && !memcmp(id, g_build_id, 16);
}
