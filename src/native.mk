# Rules for the native back end. Executables start as a copy of $(B)/stub, which native.o embeds.
$(B)/stub: src/stub.c src/rt.c src/rt_num.h src/rt_text.h src/pow10.h src/rt.h src/ir.h | $(B)
	$(CC) -std=gnu17 -O2 -mno-outline $(CHECK_FLAGS) -fno-math-errno -Wno-initializer-overrides -mmacosx-version-min=12.0 -o $@ src/stub.c src/rt.c \
	  -Wl,-segprot,__HUZ,rx,rx -Wl,-no_data_const -Wl,-dead_strip -Wl,-x -Wl,-S

$(B)/native.o: $(B)/stub
$(B)/native.o: CFLAGS += -DHUZ_STUB='"$(B)/stub"'
