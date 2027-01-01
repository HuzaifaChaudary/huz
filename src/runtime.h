// runtime.h - the runtime for other systems, which is part of the compiler.
#pragma once
#include "os.h"

// Finished, for the system of this name (linker.h). False if there is none. To be freed.
bool runtime_object(const char *target, Bytes *obj);

// Its source, one text that clang can compile for every system. To be freed.
Bytes runtime_text(void);
