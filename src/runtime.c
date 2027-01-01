// runtime.c - see runtime.h. src/runtime.mk makes what is embedded here.
#include "runtime.h"
#include "embed.h"
#include "packed.h"
#include <string.h>

EMBED(packed_runtime, HUZ_RUNTIME);

static bool unpack(const char *name, Bytes *b) {
  const PackedFile *f = packed_find(packed_runtime, name, strlen(name));
  *b = (Bytes){0};
  if (!f) return false;
  *b = (Bytes){(uint8_t *)packed_text(packed_runtime, f), f->size, f->size};
  return true;
}

bool runtime_object(const char *target, Bytes *obj) { return unpack(target, obj); }

Bytes runtime_text(void) {
  Bytes b;
  unpack("text", &b);
  return b;
}
