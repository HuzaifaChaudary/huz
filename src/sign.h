// sign.h - the signature that macOS wants on programs for Apple's processors: the SHA-256 of each piece of the file. It
// says only that nothing has changed since then; nobody vouches for the program ("ad hoc").
#pragma once
#include "sha256.h"

enum { SIGN_HEAD = 20, SIGN_DIRECTORY = 88 }; // a list with one entry, the code directory of version 0x20400

static inline void sign_put4(uint8_t *p, uint32_t v) { v = __builtin_bswap32(v), memcpy(p, &v, 4); }

static inline void sign_put8(uint8_t *p, uint64_t v) { v = __builtin_bswap64(v), memcpy(p, &v, 8); }

static inline size_t sign_pieces(size_t limit, int shift) { return (limit + (1ull << shift) - 1) >> shift; }

// id: the name of the program. The pieces have 1 << shift bytes: 12 or 14.
static inline size_t signature_size(size_t limit, const char *id, int shift) {
  return SIGN_HEAD + SIGN_DIRECTORY + strlen(id) + 1 + sign_pieces(limit, shift) * 32;
}

static inline uint8_t *sign_hashes(uint8_t *file, size_t limit, const char *id) {
  return file + limit + SIGN_HEAD + SIGN_DIRECTORY + strlen(id) + 1;
}

// The signature of file[0, limit) goes behind it, where the file holds zeros.
static inline void sign(uint8_t *file, size_t limit, const char *id, uint64_t text_size, int shift) {
  uint8_t *s = file + limit, *d = s + SIGN_HEAD, *hashes = sign_hashes(file, limit, id);
  const size_t total = signature_size(limit, id, shift), pieces = sign_pieces(limit, shift), piece = 1ull << shift;
  sign_put4(s, 0xfade0cc0), sign_put4(s + 4, (uint32_t)total), sign_put4(s + 8, 1);
  sign_put4(s + 12, 0), sign_put4(s + 16, SIGN_HEAD); // slot 0: the code directory
  sign_put4(d, 0xfade0c02), sign_put4(d + 4, (uint32_t)(total - SIGN_HEAD));
  sign_put4(d + 8, 0x20400), sign_put4(d + 12, 0x20002); // ad hoc, made by the linker: codesign may replace it
  sign_put4(d + 16, (uint32_t)(hashes - d)), sign_put4(d + 20, SIGN_DIRECTORY); // where the hashes are, and the name
  sign_put4(d + 28, (uint32_t)pieces), sign_put4(d + 32, (uint32_t)limit);
  d[36] = 32, d[37] = 2, d[39] = (uint8_t)shift;      // SHA-256
  sign_put8(d + 72, text_size), sign_put8(d + 80, 1); // the segment that runs; this is a program, not a library
  memcpy(d + SIGN_DIRECTORY, id, strlen(id));
  for (size_t i = 0; i < pieces; i++) {
    const size_t at = i << shift;
    sha256(file + at, limit - at < piece ? limit - at : piece, hashes + i * 32);
  }
}
