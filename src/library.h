// library.h - the library that is part of the compiler: the files of lib/, which programs name with `use`.
#pragma once
#include "packed.h"

typedef PackedFile LibraryFile;

const LibraryFile *library_files(void);                          // the first one
const LibraryFile *library_find(const char *name, uint32_t len); // NULL if there is none
char *library_text(const LibraryFile *f);                        // f->size bytes, and 64 zeros behind them
