// names.h - part of the linkers: a table of everything that is referred to by name.
#pragma once
#include "mem.h"

typedef struct {
  const char *name; // NULL: free entry
  uint64_t addr;    // 0: not placed
  uint32_t fn;      // for a line table: its function + 1
} Symbol;

typedef struct { // a hash table
  Symbol *table;
  uint32_t mask;
} Names;

// The entry of a name, or the free entry where it belongs.
static Symbol *symbol(const Names *l, const char *name) {
  uint32_t k = (uint32_t)hash_bytes(name, strlen(name)) & l->mask;
  while (l->table[k].name && strcmp(l->table[k].name, name)) k = (k + 1) & l->mask;
  return &l->table[k];
}

static inline void define(const Names *l, const char *name, uint64_t addr) { // the first definition counts
  Symbol *s = symbol(l, name);
  if (!s->name) s->name = name, s->addr = addr;
}

