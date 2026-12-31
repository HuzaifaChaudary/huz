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
# The processor that the compiler runs on and makes code for. An Intel Mac, or Rosetta: CC="clang -arch x86_64"
ARCH := $(firstword $(subst -, ,$(shell $(CC) -dumpmachine)))
X86 = $(filter x86_64,$(ARCH))
OPT = -O3 $(if $(X86),-march=x86-64-v3,-mcpu=native)
CHECK_FLAGS = $(if $(CHECK),-DHUZ_IR_CHECK $(if $(CHECK:ir=),-DHUZ_SMALL_MAX=0 -DHUZ_RT_DEBUG))
CFLAGS = -std=gnu17 $(OPT) $(CHECK_FLAGS) -Wall -Wextra -Wno-initializer-overrides -fno-math-errno
# The optimising back end makes programs for arm64 Macs only.
LLVM = $(if $(X86),no_llvm,llvm)
SRC = main decl lex parse types lower expr glue ahead ranges ir ir_check $(if $(X86),x64,a64) native $(LLVM) rt
OBJ = $(SRC:%=$(B)/%.o) $(B)/prelude.o
SEED = 1
COUNT = 400

all: $(B)/huz

$(B)/huz: $(OBJ)
	$(CC) -o $@.tmp $(OBJ)
	mv -f $@.tmp $@

# -MMD lists the headers that a file includes in a .d file, which is read below.
$(B)/%.o: src/%.c | $(B)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(B)/prelude.o: src/prelude.huz | $(B)
	cd src && xxd -i prelude.huz > $(abspath $(B))/prelude.c
	$(CC) -c $(B)/prelude.c -o $@

$(B):
	mkdir -p $(B)

-include $(OBJ:.o=.d)
include src/native.mk
$(if $(X86),,$(eval include src/llvm.mk))

# llvm.c embeds the runtime that src/llvm.mk builds.
$(B)/llvm.o: $(HUZ_RT_FILES)

check: all
	python3 tests/run.py

test: all debug
	@python3 tests/run.py & a=$$!; python3 tests/run.py --backend llvm -j 3 & b=$$!; \
	python3 tests/llvm/run.py --random 400 -j 2 & c=$$!; python3 tests/examples.py & d=$$!; \
	wait $$a && wait $$b && wait $$c && wait $$d
	python3 tests/backend/run.py
	python3 tests/run.py --memory

debug:
	$(MAKE) B=build/debug CHECK=1

fuzz:
	$(MAKE) B=build/ir CHECK=ir
	python3 tests/random/run.py --compiler build/ir/huz --seed $(SEED) --count $(COUNT) -j 2

bench: all
	python3 benchmarks/run.py

format:
	xcrun clang-format -i $$(find src tests benchmarks examples -name '*.c' -o -name '*.h')

install: all
	mkdir -p $(PREFIX)/bin
	install -m 755 $(B)/huz $(PREFIX)/bin/huz

clean:
	rm -rf $(B)

.PHONY: all check test debug fuzz bench format install clean
