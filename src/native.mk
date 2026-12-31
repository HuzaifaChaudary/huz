# Rules for the native back end. Executables start as a copy of $(B)/stub, which native.o embeds.
ifeq ($(SYSTEM),Darwin)
STUB_FLAGS = -mno-outline -mmacosx-version-min=12.0 -Wl,-segprot,__HUZ,rx,rx -Wl,-no_data_const -Wl,-dead_strip -Wl,-x -Wl,-S
else
STUB_FLAGS = -DHUZ_NO_LIBC -nostartfiles -static -fno-stack-protector -O3 -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--build-id -Wl,-x \
  -Wl,-u,exp2 -Wl,-u,exp10 -Wl,-u,sincos -Wl,-u,log2 -Wl,-u,log10 -Wl,-u,cbrt -Wl,-u,ldexp -Wl,-u,fmodf -lm
endif

$(B)/stub: src/stub.c src/rt.c src/rt_num.h src/rt_text.h src/pow10.h src/rt.h src/ir.h src/simd.h src/rt_mem.h src/rt_os.h src/rt_win.h | $(B)
	$(CC) -std=gnu17 -O2 $(TARGET) $(CHECK_FLAGS) -fno-math-errno -Wno-initializer-overrides -o $@ src/stub.c src/rt.c $(STUB_FLAGS)

$(B)/native.o: $(B)/stub
$(B)/native.o: CFLAGS += -DHUZ_STUB='"$(B)/stub"'
