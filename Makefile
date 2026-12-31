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
SYSTEM := $(shell uname -s)
OPT = -O3 -mcpu=native
ifneq ($(SYSTEM),Darwin)
TARGET = -D_GNU_SOURCE
LIBS = -lm -lpthread -Wl,--build-id
endif
CHECK_FLAGS = $(if $(CHECK),-DHUZ_IR_CHECK $(if $(CHECK:ir=),-DHUZ_SMALL_MAX=0 -DHUZ_RT_DEBUG))
CFLAGS = -std=gnu17 $(OPT) $(TARGET) $(CHECK_FLAGS) -Wall -Wextra -Wno-initializer-overrides -fno-math-errno
SRC = main decl lex parse types lower expr math glue ahead ranges ir ir_check os a64 native llvm rt
OBJ = $(SRC:%=$(B)/%.o) $(B)/library.o
SEED = 1
COUNT = 400

all: $(B)/huz

$(B)/huz: $(OBJ)
	$(CC) -o $@.tmp $(OBJ) $(LIBS)
	mv -f $@.tmp $@

# -MMD lists the headers that a file includes in a .d file, which is read below.
$(B)/%.o: src/%.c | $(B)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

# The library files that are written in huz become part of the compiler.
LIBRARY = prelude.huz math_trig.huz math_exp.huz math_atan.huz
$(B)/library.o: $(LIBRARY:%=src/%) | $(B)
	cd src && for f in $(LIBRARY); do xxd -i $$f; done > $(abspath $(B))/library.c
	$(CC) -c $(B)/library.c -o $@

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
	python3 tests/math/tables.py --check
	python3 tests/math/accuracy.py --compiler $(B)/huz --count 10000
	python3 tests/math/many.py --compiler $(B)/huz --count 1000000
	python3 tests/run.py --memory $(B)/debug/huz

debug:
	$(MAKE) B=$(B)/debug CHECK=1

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
