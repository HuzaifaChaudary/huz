# Rules for the native back end. Executables start as a copy of $(B)/stub, which native.o embeds.
ifeq ($(SYSTEM),Darwin)
STUB_FLAGS = -mno-outline -mmacosx-version-min=12.0 -Wl,-segprot,__HUZ,rx,rx -Wl,-no_data_const -Wl,-dead_strip -Wl,-x -Wl,-S
else
# No C library: the runtime has what it needs, and what clang calls on its own (memcpy and the like).
STUB_FLAGS = -DHUZ_NO_LIBC -nostdlib -static -fno-stack-protector -O3 -ffunction-sections -fdata-sections \
  -Wl,--gc-sections -Wl,--build-id -Wl,-x
endif

$(B)/stub: src/stub.c src/rt.c src/rt_num.h src/rt_text.h src/pow10.h src/rt.h src/ir.h src/simd.h src/rt_mem.h src/rt_os.h src/rt_win.h | $(B)
	$(CC) -std=gnu17 -O2 $(TARGET) $(CHECK_FLAGS) -fno-math-errno -Wno-initializer-overrides -o $@ src/stub.c src/rt.c $(STUB_FLAGS)

$(B)/native.o: $(B)/stub
$(B)/native.o: CFLAGS += -DHUZ_STUB='"$(B)/stub"'
