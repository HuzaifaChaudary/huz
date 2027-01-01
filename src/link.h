// link.h - part of llvm.c: what putting a program together has in common on all systems. link_macho.h and link_elf.h
// do the rest.
static inline uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

// Write a file under a temporary name first: a running copy keeps its old content, and macOS never
// sees new code behind a signature that it has already checked.
static bool write_exe(const char *path, const Bytes *b, char *err, size_t errcap) {
  char tmp[PATH_MAX];
  snprintf(tmp, sizeof tmp, "%s.huz-%d", path, getpid());
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0777);
  size_t done = 0;
  while (fd >= 0 && done < b->n) {
    ssize_t k = write(fd, b->p + done, b->n - done);
    if (k <= 0) break;
    done += (size_t)k;
  }
  bool ok = fd >= 0 && done == b->n;
  if (fd >= 0) ok = close(fd) == 0 && ok;
  if (ok && os_replace(tmp, path)) return true;
  snprintf(err, errcap, "cannot write %s: %s", path, strerror(errno));
  unlink(tmp);
  return false;
}

// The file names at the start of the module data, with the empty name that ends them.
static size_t file_names_size(const IrModule *m) {
  size_t i = 0;
  while (i < m->ndata && m->data[i]) i += strnlen((const char *)m->data + i, m->ndata - i) + 1;
  return i;
}

// What stands in front of every program: those names, and behind them the list for huz_find_cfuns if its start program
// can call functions of other libraries.
static Bytes program_head(const IrModule *m) {
  Bytes b = {0};
  bytes_add(&b, m->data, file_names_size(m));
  bytes_add(&b, "", 1);
  if (m->cfuns)
    bytes_add(&b, m->data + m->cfuns, m->cfuns_size);
  else if (g_more)
    bytes_add(&b, (char[4]){0}, 4);
  return b;
}

// An object with what link_image fills in by itself: the file names and the line tables.
__attribute__((unused)) static bool compile_tables(const Pool *p, Bytes *obj, char *err, size_t errcap) {
  const Mod *mod = &p->mod;
  Em x = {.mod = mod}, *e = &x;
  Bytes msg = {0};
  room(&e->t, 1024);
  P("target triple = \"", mod->triple, "\"\n");
  Bytes first = program_head(mod->m);
  put_bytes(e, "@huz_files = hidden", (const char *)first.p, first.n);
  free(first.p);
  for (uint32_t k = 0; k < mod->n; k++) {
    uint32_t fi = mod->order[k], from = mod->line_at[fi], n = mod->line_at[fi + 1] - from;
    if (!n) continue;
    room(&e->t, 64 + mod->name[fi].len + n * 24ull);
    put_table_name(e, fi);
    P(" = hidden constant [", n, " x i32] [");
    for (uint32_t i = 0; i < n; i++) P(i ? ", i32 " : "i32 ", mod->line[from + i]);
    P("]\n");
  }
  bool ok = compile_text(p, e->t.base, (size_t)(e->t.p - e->t.base), obj, &msg);
  if (!ok) snprintf(err, errcap, "clang failed: %.*s", (int)msg.n, (char *)msg.p);
  em_free(e), free(msg.p);
  return ok;
}

// ---------------------------------------------------------------- names
typedef struct {
  const char *name; // NULL: free entry
  uint64_t addr;    // 0: not placed
  uint32_t fn;      // for a line table: its function + 1
} Symbol;

typedef struct { // a hash table of everything that is referred to by name
  Symbol *table;
  uint32_t mask;
} Names;

// The entry of a name, or the free entry where it belongs.
static Symbol *symbol(const Names *l, const char *name) {
  uint32_t k = (uint32_t)hash_bytes(name, strlen(name)) & l->mask;
  while (l->table[k].name && strcmp(l->table[k].name, name)) k = (k + 1) & l->mask;
  return &l->table[k];
}

static void define(const Names *l, const char *name, uint64_t addr) { // the first definition counts
  Symbol *s = symbol(l, name);
  if (!s->name) s->name = name, s->addr = addr;
}

// ---------------------------------------------------------------- arm64: where functions go
#ifdef __aarch64__
typedef struct {
  uint32_t start, end; // where it is in the code
  uint32_t from, to;   // the function it belongs to. from == to: the piece is a whole function
  uint64_t at;         // its final address
} Piece;

typedef struct { // machine code whose functions are placed one by one
  const uint8_t *p;
  uint64_t size, align;
  Piece *piece;
  uint32_t npiece;
} Code;

// The final address of a place in the code.
static uint64_t code_at(const Code *c, uint64_t off) {
  uint32_t a = 0, b = c->npiece; // the last piece that does not start behind it
  while (b - a > 1) {
    uint32_t m = (a + b) / 2;
    if (c->piece[m].start <= off)
      a = m;
    else
      b = m;
  }
  return c->piece[a].at + (off - c->piece[a].start);
}

static int by_start(const void *a, const void *b) {
  uint32_t x = ((const Piece *)a)->start, y = ((const Piece *)b)->start;
  return (x > y) - (x < y);
}

// How far does the jump ins go, in instructions? 0 if it is none, or one that the linker fills in.
static int32_t jump_by(uint32_t ins) {
  if ((ins & 0xff000000) == 0x54000000 || (ins & 0x7e000000) == 0x34000000)
    return (int32_t)(ins << 8) >> 13;                                      // b.cond, cbz, cbnz
  if ((ins & 0x7e000000) == 0x36000000) return (int32_t)(ins << 13) >> 18; // tbz, tbnz
  if ((ins & 0xfc000000) == 0x14000000) return (int32_t)(ins << 6) >> 6;   // b
  return 0;
}

// Does the code around ins have to stay together? br: there may be a table of jumps in the code, which must not be
// taken for instructions. The others depend on their address in a way that is not looked after here: adr, ldr of a
// constant in the code, and the jumps that compare two numbers, which Apple's processors up to the M5 do not have.
static bool holds_together(uint32_t ins) {
  return (ins & 0xfffffc1f) == 0xd61f0000 || (ins & 0x9f000000) == 0x10000000 || (ins & 0x3b000000) == 0x18000000 ||
         (ins & 0x7e000000) == 0x74000000;
}

static uint32_t jump_to(uint32_t ins,
                        int64_t by) { // the same jump or call, `by` instructions far. 0 if that is too far
  const int bits = (ins & 0x7e000000) == 0x36000000   ? 14
                   : (ins & 0x7c000000) == 0x14000000 ? 26
                                                      : 19,
            at = bits == 26 ? 0 : 5;
  if (by >= 1ll << (bits - 1) || by < -(1ll << (bits - 1))) return 0;
  const uint32_t mask = ((1u << bits) - 1) << at;
  return (ins & ~mask) | ((uint32_t)by << at & mask);
}

// Place functions one by one, from address at on, and give the address behind them. fn[0] to fn[n - 1] say where they
// start, in any order; there is room for one more, and they are freed here. How fast a loop
// is can depend on its address, which changes with every line of the program. Two such cases on Apple's processors
// (measured on an M5) are avoided here. Aligning the loops themselves would help too, but fills them up with
// instructions that do nothing: quicksort became 8% slower. What is done here costs no instruction.
// 1. Code is fetched from one 4 KB page per cycle, so a loop that lies across a border needs two cycles for a round.
//    Loops of up to 16 instructions would take less; one of six takes twice as long. The whole function moves.
// 2. A conditional jump and another jump right behind it disturb each other if they share the same aligned 8 bytes.
//    Why is not known. In a heapsort that made 8%, and only the position modulo 8 mattered. Behind a jump that is
//    always taken there is room for 4 bytes that nobody runs, so every stretch of code between two of these gets
//    the better of two positions. The jumps in the function change with that. If one cannot, the function stays whole.
static uint64_t place_functions(Code *c, Piece *fn, uint32_t n, uint64_t at) {
  enum { SHORT = 16, BORDER = 4096, LONG = 2048, DEEP = 6 };

  const uint8_t *code = c->p;
  const uint64_t unit = c->align;
  uint32_t k = 0, *loop = NULL, cap = 0, room = 0;
  qsort(fn, n, sizeof *fn, by_start);
  for (uint32_t i = 1; i < n; i++)
    if (fn[i].start != fn[k].start) fn[++k] = fn[i];
  fn[n = k + 1].start = (uint32_t)c->size;
  int32_t *depth =
      xzalloc((c->size / 4 + 2) * sizeof *depth); // by instruction: how many loops start here, less those that end
  for (uint32_t i = 0; i < n; i++) {
    const uint32_t from = fn[i].start, to = fn[i + 1].start, len = from % 4 ? 0 : (to - from) / 4, first = c->npiece;
    const uint32_t *ins = (const uint32_t *)(const void *)(code + from);
    uint32_t nloop = 0;
    const uint64_t start =
        at + ((from - at) & (unit - 1)); // functions are aligned in the section, and the section is aligned to unit
    bool whole = len == 0;
    memset(depth, 0, (len + 1ull) * sizeof *depth);
    for (uint32_t w = 0; w < len; w++) {
      whole |= holds_together(ins[w]);
      int32_t d = jump_by(ins[w]);
      if (d >= 0 || d < -LONG || w < (uint32_t)-d) continue;
      depth[w - (uint32_t)-d]++, depth[w + 1]--;
      if (d <= -SHORT) continue;
      if (nloop + 2 > cap) loop = xrealloc(loop, (cap = cap * 2 + 32) * sizeof *loop);
      loop[nloop++] = from + (w - (uint32_t)-d) * 4, loop[nloop++] = from + w * 4;
    }
  again:
    at = start;
    int32_t in = 0;
    for (uint32_t a = 0, b; a < len || a == 0; a = b) { // a stretch
      uint64_t pairs[2] = {
          0}; // by the position of the first jump in it: an even number of instructions from its start, or odd
      for (b = a; b < len;) {
        const uint32_t x = ins[b], w = b++;
        in += depth[w];
        const bool always = (x & 0xfc000000) == 0x14000000;
        if (in > 0 && b < len && !always && jump_by(x) && jump_by(ins[b]))
          pairs[(w - a) & 1] += 1ull << 3 * (in < DEEP ? in : DEEP);
        if (!whole && (always || x == 0xd65f03c0)) break; // b, ret
      }
      const uint32_t odd = at / 4 & 1;
      if (pairs[odd] > pairs[!odd]) at += 4;
      if (c->npiece + 1 > room) c->piece = xrealloc(c->piece, (room = room * 2 + 64) * sizeof *c->piece);
      const uint32_t end = b >= len ? to : from + b * 4;
      c->piece[c->npiece++] = (Piece){from + a * 4, end, from, whole ? from : to, at};
      at += end - (from + a * 4);
      if (b >= len) break;
    }
    for (uint32_t w = 0; w < len && !whole; w++) {
      const int64_t d = jump_by(ins[w]), to_w = w + d;
      if (!d) continue;
      whole =
          to_w < 0 || to_w >= len ||
          !jump_to(ins[w], ((int64_t)code_at(c, from + (uint32_t)to_w * 4) - (int64_t)code_at(c, from + w * 4)) / 4);
      if (whole) {
        c->npiece = first;
        goto again;
      }
    }
    uint32_t least = UINT32_MAX, best = 0;
    for (uint32_t by = 0; by < BORDER && least; by += 8) {
      uint32_t bad = 0;
      for (uint32_t j = 0; j < nloop; j += 2)
        if ((code_at(c, loop[j]) + by) / BORDER != (code_at(c, loop[j + 1]) + by) / BORDER)
          bad += SHORT + 1 - (loop[j + 1] - loop[j]) / 4; // the shortest lose most
      if (bad < least) least = bad, best = by;
    }
    for (uint32_t j = first; best && j < c->npiece; j++) c->piece[j].at += best;
    at += best;
  }
  free(loop), free(depth), free(fn);
  return at;
}

// Copy the functions to where they were placed. out holds what is at address base.
static bool copy_functions(const Code *c, uint8_t *out, uint64_t base) {
  const uint8_t *code = c->p;
  for (const Piece *q = c->piece; q < c->piece + c->npiece; q++) {
    uint8_t *to = out + (q->at - base);
    memcpy(to, code + q->start, q->end - q->start);
    if (q->from == q->to) continue;
    for (uint32_t off = 0; off < q->end - q->start; off += 4) {
      uint32_t ins;
      memcpy(&ins, to + off, 4);
      const int32_t d =
          (ins & 0xfc000000) == 0x94000000 ? (int32_t)(ins << 6) >> 6 : jump_by(ins); // a function may call itself
      const int64_t want = (int64_t)q->start + off + (int64_t)d * 4;
      if (!d) continue;
      if (want < q->from || want >= q->to) return false;
      if (!(ins = jump_to(ins, ((int64_t)code_at(c, (uint64_t)want) - (int64_t)(q->at + off)) / 4))) return false;
      memcpy(to + off, &ins, 4);
    }
  }
  return true;
}
#endif
