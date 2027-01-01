# Rules for the native back end. Executables start as a copy of $(B)/stub$(EXE), which native.o embeds, or of
# $(B)/stub_more$(EXE), which has the functions of HUZ_RT_MORE, too.
ifdef MAC
STUB_FLAGS = -mmacosx-version-min=12.0 -Wl,-segprot,__HUZ,rx,rx -Wl,-no_data_const -Wl,-dead_strip -Wl,-x -Wl,-S
# exe_macho.h expects what the linker does for arm64: a signature, segments of 16 KB pages, chained fixups.
STUB_FLAGS += $(if $(X86),-Wl$(,)-adhoc_codesign -Wl$(,)-segalign$(,)0x4000 -Wl$(,)-fixup_chains,-mno-outline)
else
# No C library: the runtime has what it needs, and what clang calls on its own (memcpy and the like).
STUB_FLAGS = -DHUZ_NO_LIBC -nostdlib -fno-stack-protector -O3 -ffunction-sections -fdata-sections 
# Windows: the whole stack is there from the start, because huz code does not touch its pages in order.
STUB_FLAGS += $(if $(WINDOWS),-lkernel32 -Wl$(,)-e$(,)sys_start -Xlinker --stack=8388608$(,)8388608,-static -Wl$(,)--gc-sections -Wl$(,)--build-id -Wl$(,)-x)
endif
, := ,
STUB = $(CC) -std=gnu17 -O2 $(if $(X86),-march=x86-64-v3) $(TARGET) $(CHECK_FLAGS) -fno-math-errno -Wno-initializer-overrides -o $@ src/stub.c src/rt.c $(STUB_FLAGS)
RT_SRC = src/rt.c src/rt_num.h src/rt_text.h src/pow10.h src/rt.h src/ir.h src/simd.h src/rt_mem.h src/rt_os.h src/rt_win.h \
  src/rt_kernel.h
RT_MORE_SRC = $(RT_SRC) $(wildcard src/rt_*.h)

$(B)/stub$(EXE): src/stub.c src/cpu.h $(RT_SRC) | $(B)
	$(STUB)

$(B)/stub_more$(EXE): src/stub.c src/cpu.h $(RT_MORE_SRC) | $(B)
	$(STUB) -DHUZ_MORE

$(B)/native.o: $(B)/stub$(EXE) $(B)/stub_more$(EXE)
$(B)/os.o: $(if $(WINDOWS),src/huz.manifest)
$(B)/native.o: CFLAGS += -DHUZ_STUB='"$(B)/stub$(EXE)"' -DHUZ_STUB_MORE='"$(B)/stub_more$(EXE)"'
