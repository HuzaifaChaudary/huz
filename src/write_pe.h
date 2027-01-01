// write_pe.h - part of linker.c: a program for Windows. The system finds the functions of its libraries that are named
// in .idata and writes their addresses into slots of .data before it starts the program.
#define PE_BASE 0x140000000ull

enum { PE_PAGE = 4096, PE_IN_FILE = 512, PE_STACK = 8 << 20, PE_SECTIONS = 5 }; // sections start at multiples of these

typedef struct {
  uint32_t signature;
  uint16_t machine, sections;
  uint32_t time, symbols, nsymbols;
  uint16_t rest_size, flags;
  // the "optional header"
  uint16_t magic;
  uint8_t linker[2];
  uint32_t code, data, zeros, entry, code_at;
  uint64_t base;
  uint32_t page, in_file;
  uint16_t system[2], program[2], subsystem_version[2];
  uint32_t reserved, size, headers, checksum;
  uint16_t subsystem, dll_flags;
  uint64_t stack, stack_now, heap, heap_now;
  uint32_t loader, ndirectory;

  struct {
    uint32_t at, size;
  } directory[16];
} PeHeader;

typedef struct {
  char name[8];
  uint32_t size, at, in_file, file_at, relocations, lines;
  uint16_t nrelocation, nline;
  uint32_t rights;
} PeSection;

_Static_assert(sizeof(PeHeader) == 264 && sizeof(PeSection) == 40, "as Windows reads them");

static uint64_t pe_next(Seg seg, uint64_t end) { return (void)seg, align_up(end, PE_PAGE); }

// The table of imports, which will be at address `at`. What is in the slots at first: where the names are.
static void pe_imports(Linker *l, Bytes *b, uint32_t at) {
  enum { ENTRY = 20 };

  uint32_t n = 0;
  for (uint32_t i = 0; i < l->nimport; i++) n += !i || !same_library(&l->import[i], &l->import[i - 1]);
  // a list of libraries, a list of functions for each, the names
  const uint64_t lists = align_up((n + 1ull) * ENTRY, 8), names = lists + (l->nimport + (uint64_t)n) * 8;
  Bytes list = {0}, text = {0};
  for (uint32_t i = 0; i < l->nimport;) {
    const Import *first = &l->import[i];
    const uint32_t from = (uint32_t)list.n;
    for (; i < l->nimport && same_library(&l->import[i], first); i++) {
      const uint64_t name = at + names + text.n;
      put8(&list, name);
      memcpy(l->image + (l->import[i].slot - l->from[SEG_CONST]), &name, 8);
      put2(&text, 0), bytes_add(&text, l->import[i].name, strlen(l->import[i].name) + 1);
      put_zeros_to(&text, align_up(text.n, 2));
    }
    put8(&list, 0);
    put4(b, at + (uint32_t)lists + from), put4(b, 0), put4(b, 0), put4(b, at + (uint32_t)(names + text.n));
    put4(b, (uint32_t)(first->slot - PE_BASE));
    bytes_add(&text, first->lib, first->nlib), put_zeros_to(&text, align_up(text.n + 1, 2));
  }
  put_zeros_to(b, lists);
  bytes_add(b, list.p, list.n), bytes_add(b, text.p, text.n);
  free(list.p), free(text.p);
}

// The places that hold an address, page by page.
static void pe_moves(const Linker *l, Bytes *b) {
  for (uint32_t i = 0; i < l->nmoves;) {
    const uint64_t page = l->moves[i] / PE_PAGE;
    const size_t start = b->n;
    put4(b, (uint32_t)(page * PE_PAGE - PE_BASE)), put4(b, 0);
    for (; i < l->nmoves && l->moves[i] / PE_PAGE == page; i++) put2(b, 10 << 12 | l->moves[i] % PE_PAGE);
    put_zeros_to(b, align_up(b->n, 4));
    const uint32_t size = (uint32_t)(b->n - start);
    memcpy(b->p + start + 4, &size, 4);
  }
  if (!b->n) put4(b, 0), put4(b, 8); // Windows moves a program only if it has such a table
}

static bool write_pe(Linker *l, Bytes *out) {
  enum { DOS = 64, READ = 0x40000000, WRITE = 0x80000000, RUN = 0x20000000, CODE = 0x20, DATA = 0x40, DROP = 0x2000000 };

  if (!find_needed(l, "sys_start") || !lay_out(l, PE_BASE + PE_PAGE, 0, pe_next)) return false;
  find_addresses(l);
  if (!fill(l, true)) return false;
  Bytes imports = {0}, moves = {0};
  const uint64_t base = l->from[SEG_CONST], imports_at = pe_next(SEGS, l->to[SEG_ZERO]);
  pe_imports(l, &imports, (uint32_t)(imports_at - PE_BASE));
  pe_moves(l, &moves);
  const uint64_t moves_at = pe_next(SEGS, imports_at + imports.n);

  const struct {
    const char *name;
    const uint8_t *p;
    uint64_t from, to, size; // size: how much of it is in the file
    uint32_t rights;
  } part[PE_SECTIONS] = {
      {".rdata", l->image, base, l->to[SEG_CONST], l->to[SEG_CONST] - base, READ | DATA},
      {".text", l->image + (l->from[SEG_CODE] - base), l->from[SEG_CODE], l->to[SEG_CODE],
       l->to[SEG_CODE] - l->from[SEG_CODE], READ | RUN | CODE},
      {".data", l->image + (l->from[SEG_DATA] - base), l->from[SEG_DATA], l->to[SEG_ZERO],
       l->to[SEG_DATA] - l->from[SEG_DATA], READ | WRITE | DATA},
      {".idata", imports.p, imports_at, imports_at + imports.n, imports.n, READ | DATA},
      {".reloc", moves.p, moves_at, moves_at + moves.n, moves.n, READ | DATA | DROP},
  };
  const uint32_t headers = (uint32_t)align_up(DOS + sizeof(PeHeader) + sizeof part / sizeof *part * sizeof(PeSection),
                                              PE_IN_FILE);
  uint64_t size = headers;
  for (int i = 0; i < PE_SECTIONS; i++) size += align_up(part[i].size, PE_IN_FILE);
  uint8_t *f = file_new(out, size + sizeof(Tail));
  memcpy(f, "MZ", 2);
  f[60] = DOS; // where the header is
  PeHeader *h = (PeHeader *)(void *)(f + DOS);
  *h = (PeHeader){.signature = 0x4550,
                  .machine = for_arm64() ? 0xaa64 : 0x8664,
                  .sections = PE_SECTIONS,
                  .rest_size = sizeof *h - 24,
                  .flags = 0x22, // a program, which may lie above 2 GB
                  .magic = 0x20b,
                  .code = (uint32_t)align_up(part[1].size, PE_IN_FILE),
                  .data = (uint32_t)(size - headers - align_up(part[1].size, PE_IN_FILE)),
                  .entry = (uint32_t)(address_of(l, "sys_start") - PE_BASE),
                  .code_at = (uint32_t)(l->from[SEG_CODE] - PE_BASE),
                  .base = PE_BASE,
                  .page = PE_PAGE,
                  .in_file = PE_IN_FILE,
                  .system = {6, 2},
                  .subsystem_version = {6, 2},
                  .size = (uint32_t)(pe_next(SEGS, moves_at + moves.n) - PE_BASE),
                  .headers = headers,
                  .subsystem = 3,       // it talks to a console
                  .dll_flags = 0x8160,  // may be moved far, data is no code, knows several users
                  .stack = PE_STACK,    // all of it is there from the start, because huz code does not touch its pages
                  .stack_now = PE_STACK, // in order
                  .heap = 1 << 20,
                  .heap_now = PE_PAGE,
                  .ndirectory = 16,
                  .directory = {[1] = {(uint32_t)(imports_at - PE_BASE), (uint32_t)imports.n},
                                [5] = {(uint32_t)(moves_at - PE_BASE), (uint32_t)moves.n}}};
  PeSection *s = (PeSection *)(void *)(h + 1);
  uint32_t at = headers;
  for (int i = 0; i < PE_SECTIONS; i++) {
    const uint32_t in_file = (uint32_t)align_up(part[i].size, PE_IN_FILE);
    s[i] = (PeSection){.size = (uint32_t)(part[i].to - part[i].from),
                       .at = (uint32_t)(part[i].from - PE_BASE),
                       .in_file = in_file,
                       .file_at = at,
                       .rights = part[i].rights};
    memcpy(s[i].name, part[i].name, strlen(part[i].name));
    memcpy(f + at, part[i].p, part[i].size);
    at += in_file;
  }
  put_tail(out);
  free(imports.p), free(moves.p);
  return true;
}
