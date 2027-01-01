# llvm.mk - the runtime that `huz build -O` links programs with, for the top Makefile to include.
#
# Include it after the first target, or one of these becomes the default goal. src/llvm.c embeds the
# results, so its object has to depend on $(HUZ_RT_FILES); HUZ_RT_DIR tells it where they are.

# For other systems it is a text, which clang compiles for the system that somebody asks for, once (src/llvm.c).
HUZ_RT_FILES := $(B)/runtime.c
$(B)/runtime.c: src/runtime.awk src/rt.c $(wildcard src/rt*.h) src/cpu.h src/ir.h src/pow10.h src/simd.h
	@mkdir -p $(@D)
	awk -f src/runtime.awk > $@

# For this Mac it is a finished program. These commands ignore CFLAGS on purpose: this is code for the compiled
# programs, which --portable promises to run on every Apple silicon Mac. -mno-outline: clang otherwise saves space by
# moving common instructions of the busiest functions into helpers.
ifeq ($(and $(MAC),$(if $(X86),,arm64)),arm64)
HUZ_RT_FILES += $(B)/rt_llvm.o $(B)/rt_llvm.image
HUZ_RT_FLAGS := -mno-outline -mcpu=apple-m1 -mmacosx-version-min=13.0 $(CHECK_FLAGS)

# The runtime as an object, for the system linker (used when the quick linker declines).
$(B)/rt_llvm.o: src/rt.c $(wildcard src/rt*.h) src/cpu.h src/ir.h src/pow10.h src/simd.h
	@mkdir -p $(@D)
	$(CC) -std=c17 -O3 $(HUZ_RT_FLAGS) -fno-stack-protector -DHUZ_LLVM_MAIN -c src/rt.c -o $@

# A place for the program inside the image below.
$(B)/image_stub.o: src/llvm.c
	@mkdir -p $(@D)
	$(CC) -std=c17 $(HUZ_RT_FLAGS) -DHUZ_IMAGE_STUB -c src/llvm.c -o $@

# The runtime as a finished executable without a program; llvm.c patches programs into it.
$(B)/rt_llvm.image: $(B)/rt_llvm.o $(B)/image_stub.o
	$(CC) $(HUZ_RT_FLAGS) $(B)/rt_llvm.o $(B)/image_stub.o -o $@

endif
$(B)/llvm.o: CFLAGS += -DHUZ_RT_DIR='"$(B)"'

