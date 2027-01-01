// library.h - the library that is part of the compiler: the files of lib/, which programs name with `use`.
#pragma once
#include <stdint.h>

// The table in front of the compressed files, as pack.c writes it. An empty name ends it.
typedef struct {
  char name[24];             // without .huz
  uint32_t at, packed, size; // where its text is behind the table; bytes, compressed and not
} LibraryFile;

const LibraryFile *library_files(void);                          // the first one
const LibraryFile *library_find(const char *name, uint32_t len); // NULL if there is none
char *library_text(const LibraryFile *f);                        // f->size bytes, and 64 zeros behind them
