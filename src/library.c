// library.c - see library.h
#include "library.h"
#include "embed.h"

EMBED(packed_library, HUZ_LIBRARY);

const LibraryFile *library_files(void) { return (const void *)packed_library; }

const LibraryFile *library_find(const char *name, uint32_t len) { return packed_find(packed_library, name, len); }

char *library_text(const LibraryFile *f) { return packed_text(packed_library, f); }
