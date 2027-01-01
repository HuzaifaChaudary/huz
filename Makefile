# make            build the compiler: build/huz
# make check      run the language tests with the instant back end (seconds)
# make test       run all tests (about a minute)
# make fuzz       compile random programs in several ways and compare what they print; SEED=N, COUNT=N
# make bench      run the benchmarks and print a table
# make format     format the C code
# make install    copy the compiler to PREFIX/bin
#
# B=FOLDER builds somewhere else. CHECK=1 builds a compiler that checks its own intermediate code and whose
# programs report leaks and memory errors; CHECK=ir does only the former.
CC = clang
B = build
PREFIX = /usr/local
# The system and the processor that the compiler runs on and makes programs for, as clang names them.
# For an Intel Mac, or Rosetta: CC="clang -arch x86_64". For Windows: CC="clang -target x86_64-w64-windows-gnu"
MACHINE := $(shell $(CC) -dumpmachine)
MAC := $(findstring darwin,$(MACHINE))
WINDOWS := $(findstring windows,$(MACHINE))
X86 := $(filter x86_64-%,$(MACHINE))
EXE := $(if $(WINDOWS),.exe)
OPT = -O3 $(if $(X86),-march=x86-64-v3,-mcpu=native)
ifndef MAC
TARGET = -D_GNU_SOURCE
LIBS = -lm -lpthread -Wl,--build-id
endif
ifdef WINDOWS
TARGET = -D_GNU_SOURCE -D__USE_MINGW_ANSI_STDIO=1 -D__USE_MINGW_SETJMP_NON_SEH
LIBS = -static -lpthread -Wl,--stack,16777216
endif
CHECK_FLAGS = $(if $(CHECK),-DHUZ_IR_CHECK $(if $(CHECK:ir=),-DHUZ_SMALL_MAX=0 -DHUZ_RT_DEBUG))
CFLAGS = -std=gnu17 $(OPT) $(TARGET) $(CHECK_FLAGS) -DHUZ_MORE -Wall -Wextra -Wno-initializer-overrides -fno-math-errno
# There is no optimising back end for Intel Macs.
LLVM = $(if $(and $(X86),$(MAC)),no_llvm,llvm)
SRC = main decl library lex parse types lower expr extern math glue ahead ranges ir ir_check os $(if $(X86),x64,a64) native $(LLVM) rt
OBJ = $(SRC:%=$(B)/%.o) $(B)/prelude.o
SEED = 1
COUNT = 400

all: $(B)/huz$(EXE)

$(B)/huz$(EXE): $(OBJ)
	$(CC) -o $@.tmp $(OBJ) $(LIBS)
	mv -f $@.tmp $@

# -MMD lists the headers that a file includes in a .d file, which is read below.
$(B)/%.o: src/%.c | $(B)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

# The parts of the compiler that are written in huz.
PRELUDE = prelude.huz math_trig.huz math_exp.huz math_atan.huz
$(B)/prelude.o: $(PRELUDE:%=src/%) | $(B)
	cd src && for f in $(PRELUDE); do xxd -i $$f; done > $(abspath $(B))/prelude.c
	$(CC) -c $(B)/prelude.c -o $@

# The library, lib/*.huz, becomes one of them, too, compressed by a program that runs here, whatever huz is built for.
HOST_CC = $(if $(filter Windows_NT,$(OS)),$(CC),$(firstword $(CC)))
LIBRARY = $(wildcard lib/*.huz)
$(B)/pack$(EXE): src/pack.c src/library.h | $(B)
	$(HOST_CC) -std=gnu17 -O2 -Wall -Wextra $< -o $@
# The folder is as new as the last file that was added or taken away.
$(B)/library.bin: $(B)/pack$(EXE) $(LIBRARY) $(wildcard lib)
	$(B)/pack$(EXE) $@ $(LIBRARY)
$(B)/library.o: $(B)/library.bin
$(B)/library.o: CFLAGS += -DHUZ_LIBRARY='"$(B)/library.bin"'

$(B):
	mkdir -p $(B)

-include $(OBJ:.o=.d)
include src/native.mk src/llvm.mk

# llvm.c embeds the runtime that src/llvm.mk builds.
$(B)/llvm.o: $(HUZ_RT_FILES)

check: all
	python3 tests/run.py --compiler $(B)/huz

test: all debug
	@python3 tests/run.py --compiler $(B)/huz & a=$$!; python3 tests/run.py --compiler $(B)/huz --backend llvm -j 3 & b=$$!; \
	python3 tests/llvm/run.py --compiler $(B)/huz --random 400 -j 2 & c=$$!; \
	python3 tests/examples.py --compiler $(B)/huz & d=$$!; \
	wait $$a && wait $$b && wait $$c && wait $$d
	python3 tests/backend/run.py --build $(B)
	python3 tests/extern/run.py --compiler $(B)/huz --seed 2
	python3 tests/math/tables.py --check
	python3 tests/math/accuracy.py --compiler $(B)/huz --count 10000
	python3 tests/math/many.py --compiler $(B)/huz --count 1000000
	python3 tests/run.py --memory $(B)/debug/huz
	python3 tests/editors/run.py

debug:
	$(MAKE) B=$(B)/debug CHECK=1

fuzz:
	$(MAKE) B=build/ir CHECK=ir
	python3 tests/random/run.py --compiler build/ir/huz --seed $(SEED) --count $(COUNT) -j 2
	python3 tests/extern/run.py --compiler build/ir/huz --seed $(SEED) --functions $(COUNT)

bench: all
	python3 benchmarks/run.py

format:
	xcrun clang-format -i $$(find src tests benchmarks examples -name '*.c' -o -name '*.h')

install: all
	mkdir -p $(PREFIX)/bin
	install -m 755 $(B)/huz$(EXE) $(PREFIX)/bin/huz$(EXE)

# The file that people download: runs on every computer with this system and kind of processor, and needs nothing.
RELEASE = huz-$(if $(MAC),macos,$(if $(WINDOWS),windows,linux))-$(if $(X86),x86_64,arm64)
release:
	$(MAKE) B=build/$(RELEASE) OPT="-O3 $(if $(X86),-march=x86-64-v3,$(if $(MAC),-mcpu=apple-m1,-march=armv8-a)) $(if $(MAC),-mmacosx-version-min=13.0)" \
	  $(if $(MAC)$(WINDOWS),,LIBS="-static -lm -lpthread -Wl$(,)--build-id")
	mkdir -p build/release
	cp build/$(RELEASE)/huz$(EXE) build/release/$(RELEASE)$(EXE)

clean:
	rm -rf $(B)

.PHONY: all check test debug fuzz bench format install release clean
