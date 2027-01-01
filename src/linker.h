// linker.h - huz's own linker: makes whole programs for other systems than the one that huz runs on.
//
// (For its own system huz has the runtime as a finished program, into which it puts what it has compiled: exe_*.h,
// link_elf.h, link_macho.h. That is quicker still.) Clang makes ELF objects for every system, so there is one kind of
// file to read. What the systems want to have is in files of its own: write_elf.h, write_macho.h, write_pe.h.
//
// Only what the program can reach gets into it, function by function and table by table.
#pragma once
#include "os.h"

typedef struct { // something that the objects refer to by name and that none of them has
  const char *name;
  const void *p;
  size_t n;
  uint32_t align; // 0: of 4 bytes
  bool code;      // machine code, which uses only distances between addresses
} LinkTable;

typedef struct {
  const char *id;          // the name of the program, for its signature
  const Bytes *const *obj; // the parts of the program, the runtime
  uint32_t nobj;
  uint32_t nplaced; // the functions of the first ones are placed one by one (place.h)
  const LinkTable *table;
  uint32_t ntable;
} LinkInput;

// The program is in out afterwards, ready to be written to a file. False if it cannot be linked: err says why.
bool link_program(const LinkInput *in, Bytes *out, char *err, size_t errcap);

// Is there a whole program at `path` that link_program made from what g_build_id stands for?
bool link_is_current(const char *path);

// What an object has between two of its symbols. False if it does not have them.
bool link_between(const Bytes *obj, const char *from, const char *to, const uint8_t **p, size_t *n);

// Of the addresses that the variable `table` of an object holds, only those in n words stay, which are counted from its
// start. What only the others need is left out of the program then.
void link_keep(Bytes *obj, const char *table, const uint32_t *word, uint32_t n);
