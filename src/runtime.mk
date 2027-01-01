# runtime.mk - the runtime for other systems than the one that huz is built on, for the top Makefile to include. It becomes
# part of the compiler (src/runtime.c): finished objects for the systems that instant programs are made for, and the
# source as one text, which clang compiles for all others when somebody asks for them (src/llvm.c).
#
# src/target.c has the same flags for processors. All of them are compiled as if for Linux: see src/linker.h.
RUNTIMES = linux-arm64 linux-x64 macos-arm64 macos-x64 windows-arm64 windows-x64
RUNTIME_arm64 = -target aarch64-unknown-linux-gnu
RUNTIME_x64 = -target x86_64-unknown-linux-gnu -march=x86-64-v3
RUNTIME_linux = -DHUZ_NO_LIBC
RUNTIME_macos = -U__linux__ -D__APPLE__ -DHUZ_NO_HEADERS
RUNTIME_windows = -U__linux__ -D_WIN32 -DHUZ_NO_LIBC -fshort-wchar
RUNTIME_linux-arm64 = -ffixed-x18 # for android-arm64, which takes the same one
RUNTIME_macos-arm64 = -mcpu=apple-m1 -ffixed-x18
RUNTIME_windows-arm64 = -ffixed-x18
RUNTIME_FILES = src/rt.c $(wildcard src/rt*.h) src/image_a64.h src/image_x64.h src/cpu.h src/ir.h src/pow10.h src/simd.h

$(B)/runtime:
	mkdir -p $@

$(B)/runtime/%.o: src/rt_linked.c $(RUNTIME_FILES) src/runtime.mk | $(B)/runtime
	$(HOST_CC) $(RUNTIME_$(lastword $(subst -, ,$*))) $(RUNTIME_$(firstword $(subst -, ,$*))) $(RUNTIME_$*) -DHUZ_LINKED \
	  $(CHECK_FLAGS) -std=gnu17 -O3 -nostdlibinc -fPIE -fvisibility=hidden -fno-stack-protector -fno-math-errno \
	  -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections -fno-ident -fno-addrsig \
	  -Wall -Wextra -Wno-initializer-overrides -c $< -o $@

$(B)/runtime/text: src/runtime.awk src/rt_linked.c $(RUNTIME_FILES) | $(B)/runtime
	awk -f src/runtime.awk > $@

$(B)/runtime.bin: $(B)/pack$(EXE) $(B)/runtime/text $(RUNTIMES:%=$(B)/runtime/%.o)
	$(B)/pack$(EXE) $@ $(filter-out $<,$^)
$(B)/runtime.o: $(B)/runtime.bin
$(B)/runtime.o: CFLAGS += -DHUZ_RUNTIME='"$(B)/runtime.bin"'
