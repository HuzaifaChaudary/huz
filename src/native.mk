# Rules for the native back end. Executables start as a copy of $(B)/stub, which native.o embeds.
# exe_macho.h expects what the linker does for arm64: a signature, segments of 16 KB pages, chained fixups.
LIKE_ARM64 = -Wl,-adhoc_codesign -Wl,-segalign,0x4000 -Wl,-fixup_chains
STUB_FLAGS = $(if $(X86),-march=x86-64-v3 $(LIKE_ARM64),-mno-outline)

$(B)/stub: src/stub.c src/rt.c src/rt_num.h src/rt_text.h src/pow10.h src/rt.h src/ir.h | $(B)
	$(CC) -std=gnu17 -O2 $(STUB_FLAGS) $(CHECK_FLAGS) -fno-math-errno -Wno-initializer-overrides -mmacosx-version-min=12.0 -o $@ src/stub.c src/rt.c \
	  -Wl,-segprot,__HUZ,rx,rx -Wl,-no_data_const -Wl,-dead_strip -Wl,-x -Wl,-S

$(B)/native.o: $(B)/stub
$(B)/native.o: CFLAGS += -DHUZ_STUB='"$(B)/stub"'
