// linker.h - huz's own linker: makes whole programs for other systems than the one that huz runs on.
//
// (For its own system huz has the runtime as a finished program, into which it puts what it has compiled: link_elf.h,
// link_macho.h. That is quicker still.) Nothing but clang is needed, and clang makes ELF objects for every system, so
// there is one kind of file to read. What the systems want to have is in files of its own: write_elf.h.
//
// Only what the program can reach gets into it, function by function and table by table.
#pragma once
#include "os.h"

typedef struct { // something that the objects refer to by name and that none of them has
  const char *name;
  const void *p;
  size_t n;
} LinkTable;

typedef struct {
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
