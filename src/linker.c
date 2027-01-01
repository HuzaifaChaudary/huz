// linker.c - see linker.h.
//
//   names      who defines what. The first definition counts, but a weak one only if there is no other. What nobody
//              defines is a function of a library of the system (Import), if its name says so
//   reach      which sections does the program need? Everything that the start needs, what that needs, and so on
//   layout     constants, code, data, memory full of zeros: four segments, because each has rights of its own
//   contents   the addresses are filled in
//   file       write_elf.h, write_macho.h or write_pe.h
#include "linker.h"
#include "backend.h"
#include "bytes.h"
#include "elf_object.h"
#include "target.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

typedef enum { SEG_CONST, SEG_CODE, SEG_DATA, SEG_ZERO, SEGS } Seg;

typedef struct { // who defines a name
  uint32_t obj;  // an object, or behind them: TABLE(l), IMPORT(l)
  uint32_t ix;   // its symbol, or which table or import
  bool weak;
} Definition;

#define TABLE(l) ((l)->in->nobj)
#define IMPORT(l) ((l)->in->nobj + 1)

typedef struct { // a function of a library that the system has
  const char *name, *lib;
  uint32_t nlib;       // characters of lib. 0: the library that every program of the system has
  uint32_t def;        // its Definition
  uint64_t slot, jump; // the system writes its address into the slot. Calls go to a jump to what the slot says
} Import;

typedef struct {
  const LinkInput *in;
  Obj *obj;
  uint8_t **seg; // by object and section: in which segment it is + 1, 0 if nobody needs it
  Names names;   // Symbol.fn: its definition + 1
  Definition *def;
  uint32_t ndef;
  Import *import; // sorted by library
  uint32_t nimport;
  uint64_t *table_at;            // addresses of the tables, 0 = not needed
  uint64_t from[SEGS], to[SEGS]; // addresses of the segments
  uint8_t *image;                // what is in memory from address from[SEG_CONST] on, without the zeros at the end
  uint64_t *moves;               // places that hold an address: whoever moves the program has to change them
  uint32_t nmoves;
  char *err;
  size_t errcap;
} Linker;

static bool refuse(const Linker *l, const char *what, const char *name) {
  snprintf(l->err, l->errcap, "cannot link the program for %s: %s%s", g_target->name, what, name);
  return false;
}

// ---------------------------------------------------------------- names
static void add_definition(Linker *l, const char *name, Definition d) {
  Symbol *s = symbol(&l->names, name);
  if (s->name && !(l->def[s->fn - 1].weak && !d.weak)) return;
  s->name = name, s->fn = l->ndef + 1;
  l->def[l->ndef++] = d;
}

static bool read_names(Linker *l) {
  const LinkInput *in = l->in;
  uint64_t n = in->ntable;
  for (uint32_t k = 0; k < in->nobj; k++) {
    if (!read_object(in->obj[k], &l->obj[k])) return refuse(l, "clang's output is not in a form that huz knows", "");
    l->seg[k] = xzalloc(l->obj[k].nsec);
    n += l->obj[k].nsym;
  }
  for (l->names.mask = 255; l->names.mask < n * 2; l->names.mask = l->names.mask * 2 + 1) {
  }
  l->names.table = xzalloc((l->names.mask + 1ull) * sizeof *l->names.table);
  l->def = xzalloc((2 * n + 1) * sizeof *l->def); // a name may have two: an import comes after what it is missing
  l->import = xzalloc((n + 1) * sizeof *l->import);
  for (uint32_t i = 0; i < in->ntable; i++) add_definition(l, in->table[i].name, (Definition){TABLE(l), i, false});
  for (uint32_t k = 0; k < in->nobj; k++)
    for (uint32_t i = 0; i < l->obj[k].nsym; i++) {
      const Elf64_Sym *s = &l->obj[k].sym[i];
      if (s->st_shndx != SHN_UNDEF && ELF64_ST_BIND(s->st_info) != STB_LOCAL)
        add_definition(l, l->obj[k].str + s->st_name, (Definition){k, i, ELF64_ST_BIND(s->st_info) == STB_WEAK});
    }
  return true;
}

// The names of imports: "kernel32.dll!WriteFile". On macOS everything that huz does not have itself is in the system's
// library: clang calls memcpy and others on its own.
static bool is_import(const char *name) {
  return strchr(name, '!') || (g_target->system == SYS_MACOS && strncmp(name, "huz", 3));
}

static void add_import(Linker *l, const char *name) {
  const char *bang = strchr(name, '!');
  l->import[l->nimport] = (Import){.name = bang ? bang + 1 : name,
                                   .lib = name,
                                   .nlib = bang ? (uint32_t)(bang - name) : 0,
                                   .def = l->ndef};
  add_definition(l, name, (Definition){IMPORT(l), l->nimport++, false});
}

// ---------------------------------------------------------------- reach
typedef struct {
  uint32_t obj, sec;
} Place;

typedef struct {
  Place *p;
  uint32_t n, cap;
} Places;

static Seg segment_of(const Obj *o, const Elf64_Shdr *s) {
  if (s->sh_flags & SHF_EXECINSTR) return SEG_CODE;
  if (s->sh_type == SHT_NOBITS) return SEG_ZERO;
  if (!(s->sh_flags & SHF_WRITE)) return SEG_CONST;
  // Addresses in constants: on macOS the system fills them in, and it can do so only where the program may write.
  const bool constant = !strncmp(o->names + s->sh_name, ".data.rel.ro", 12);
  return constant && g_target->system != SYS_MACOS ? SEG_CONST : SEG_DATA;
}

static bool need_section(Linker *l, Places *todo, uint32_t obj, uint32_t sec) {
  const Obj *o = &l->obj[obj];
  if (sec >= o->nsec || l->seg[obj][sec]) return true;
  const Elf64_Shdr *s = &o->sec[sec];
  if (s->sh_flags & SHF_TLS) return refuse(l, "it has variables of a thread: ", o->names + s->sh_name);
  if (!(s->sh_flags & SHF_ALLOC)) return refuse(l, "it uses a section that is not in memory: ", o->names + s->sh_name);
  l->seg[obj][sec] = (uint8_t)(segment_of(o, s) + 1);
  if (todo->n == todo->cap) todo->p = xrealloc(todo->p, (todo->cap = todo->cap * 2 + 256) * sizeof *todo->p);
  todo->p[todo->n++] = (Place){obj, sec};
  return true;
}

static bool need_name(Linker *l, Places *todo, const char *name) {
  const Symbol *s = symbol(&l->names, name);
  if (!s->name) return is_import(name) ? add_import(l, name), true : refuse(l, "there is no ", name);
  const Definition *d = &l->def[s->fn - 1];
  if (d->obj == TABLE(l)) return l->table_at[d->ix] = 1, true;
  if (d->obj == IMPORT(l)) return true;
  const uint16_t sec = l->obj[d->obj].sym[d->ix].st_shndx;
  return sec >= SHN_LORESERVE || need_section(l, todo, d->obj, sec);
}

static bool is_relocation(const Obj *o, uint32_t sec, uint32_t of) {
  return o->sec[sec].sh_type == SHT_RELA && o->sec[sec].sh_info == of;
}

static bool find_needed(Linker *l, const char *start) {
  Places todo = {0};
  bool ok = need_name(l, &todo, start);
  while (ok && todo.n) {
    const Place p = todo.p[--todo.n];
    const Obj *o = &l->obj[p.obj];
    for (uint32_t k = 0; k < o->nsec && ok; k++) {
      if (!is_relocation(o, k, p.sec)) continue;
      const Elf64_Rela *r = (const Elf64_Rela *)(const void *)(o->p + o->sec[k].sh_offset);
      for (uint64_t i = 0; i < o->sec[k].sh_size / sizeof *r && ok; i++) {
        const uint32_t ix = ELF64_R_SYM(r[i].r_info);
        if (!ix || ix >= o->nsym) continue;
        const Elf64_Sym *s = &o->sym[ix];
        if (s->st_shndx == SHN_UNDEF || ELF64_ST_BIND(s->st_info) == STB_WEAK)
          ok = need_name(l, &todo, o->str + s->st_name);
        else if (s->st_shndx < SHN_LORESERVE)
          ok = need_section(l, &todo, p.obj, s->st_shndx);
      }
    }
  }
  free(todo.p);
  return ok;
}

// ---------------------------------------------------------------- layout
static int by_library(const void *x, const void *y) {
  const Import *a = x, *b = y;
  const uint32_t n = a->nlib < b->nlib ? a->nlib : b->nlib;
  const int c = memcmp(a->lib, b->lib, n);
  return c ? c : a->nlib != b->nlib ? (a->nlib > b->nlib) - (a->nlib < b->nlib) : strcmp(a->name, b->name);
}

static bool same_library(const Import *a, const Import *b) {
  return a->nlib == b->nlib && !memcmp(a->lib, b->lib, a->nlib);
}

static uint32_t jump_size(void) { return for_arm64() ? 12 : 8; }

static uint64_t place_tables(Linker *l, bool code, uint64_t at) {
  for (uint32_t i = 0; i < l->in->ntable; i++) {
    const LinkTable *t = &l->in->table[i];
    if (!l->table_at[i] || t->code != code) continue;
    l->table_at[i] = at = align_up(at, t->align ? t->align : 4);
    at += t->n;
  }
  return at;
}

// Each segment starts where `next` says, given the end of the one before. The first one starts with `head` bytes that
// belong to the format of the file.
static bool lay_out(Linker *l, uint64_t base, uint64_t head, uint64_t (*next)(Seg seg, uint64_t end)) {
  const LinkInput *in = l->in;
  uint64_t at = base + head;
  qsort(l->import, l->nimport, sizeof *l->import, by_library);
  for (uint32_t i = 0; i < l->nimport; i++) l->def[l->import[i].def].ix = i;
  for (Seg g = 0; g < SEGS; g++) {
    l->from[g] = g == SEG_CONST ? base : g == SEG_ZERO ? at : (at = next(g, at));
    if (g == SEG_DATA) { // an empty slot ends the list of each library
      at = align_up(at, 8);
      for (uint32_t i = 0; i < l->nimport; i++, at += 8) {
        if (i && !same_library(&l->import[i], &l->import[i - 1])) at += 8;
        l->import[i].slot = at;
      }
      if (l->nimport) at += 8;
    }
    if (g == SEG_CONST) at = place_tables(l, false, at);
    for (uint32_t k = 0; k < in->nobj; k++) {
      Obj *o = &l->obj[k];
      for (uint32_t i = 0; i < o->nsec; i++) {
        const Elf64_Shdr *s = &o->sec[i];
        if (l->seg[k][i] != g + 1) continue;
        at = align_up(at, s->sh_addralign ? s->sh_addralign : 1);
        o->addr[i] = at;
        if (g == SEG_CODE && for_arm64() && k < in->nplaced && s->sh_size)
          at = place_section(o, i, at);
        else
          at += s->sh_size;
      }
    }
    if (g == SEG_CODE) {
      at = align_up(at, 4);
      for (uint32_t i = 0; i < l->nimport; i++, at += jump_size()) l->import[i].jump = at;
      at = place_tables(l, true, at);
    }
    if (g != SEG_ZERO) at = align_up(at, 16); // where the next one starts, tools expect whole instructions
    l->to[g] = at;
  }
  if ((at - base) >> 31) return refuse(l, "it is larger than 2 GB", "");
  return true;
}

// The address of a name, 0 if it is not in the program.
static uint64_t address_of(const Linker *l, const char *name) {
  const Symbol *s = symbol(&l->names, name);
  if (!s->name) return 0;
  const Definition *d = &l->def[s->fn - 1];
  return d->obj == TABLE(l)    ? l->table_at[d->ix]
         : d->obj == IMPORT(l) ? l->import[d->ix].jump
                               : l->obj[d->obj].at[d->ix];
}

static void find_addresses(Linker *l) {
  for (int round = 0; round < 2; round++) // what the objects define, then what they take from each other
    for (uint32_t k = 0; k < l->in->nobj; k++)
      for (uint32_t i = 1; i < l->obj[k].nsym; i++) {
        Obj *o = &l->obj[k];
        const Elf64_Sym *s = &o->sym[i];
        const bool other = s->st_shndx == SHN_UNDEF || ELF64_ST_BIND(s->st_info) == STB_WEAK;
        if (round && other)
          o->at[i] = address_of(l, o->str + s->st_name);
        else if (!round && s->st_shndx == SHN_ABS)
          o->at[i] = s->st_value;
        else if (!round && s->st_shndx != SHN_UNDEF && s->st_shndx < o->nsec && l->seg[k][s->st_shndx])
          o->at[i] = placed(o, s->st_shndx, s->st_value);
      }
}

// ---------------------------------------------------------------- contents
static void put_jump(uint8_t *p, const Import *m) {
  if (for_arm64()) { // adrp x16, slot; ldr x16, [x16, slot]; br x16
    const uint32_t pages = (uint32_t)((m->slot >> 12) - (m->jump >> 12));
    const uint32_t ins[3] = {0x90000010 | (pages & 3) << 29 | (pages >> 2 & 0x7ffff) << 5,
                             0xf9400210 | (uint32_t)(m->slot & 4095) >> 3 << 10, 0xd61f0200};
    memcpy(p, ins, sizeof ins);
  } else { // jmp *slot(%rip)
    const int32_t by = (int32_t)(m->slot - (m->jump + 6));
    memcpy(p, (const uint8_t[8]){0xff, 0x25, 0, 0, 0, 0, 0xcc, 0xcc}, 8);
    memcpy(p + 2, &by, 4);
  }
}

static int by_value(const void *a, const void *b) {
  const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}

static void note_moves(Linker *l, const Obj *o, const Elf64_Shdr *rs) {
  const Elf64_Rela *r = (const Elf64_Rela *)(const void *)(o->p + rs->sh_offset);
  const uint64_t n = rs->sh_size / sizeof *r;
  l->moves = xrealloc(l->moves, (l->nmoves + n) * sizeof *l->moves);
  for (uint64_t i = 0; i < n; i++)
    if (ELF64_R_TYPE(r[i].r_info) == (o->machine == EM_AARCH64 ? (uint32_t)R_AARCH64_ABS64 : (uint32_t)R_X86_64_64))
      l->moves[l->nmoves++] = placed(o, rs->sh_info, r[i].r_offset);
}

// moved: the system may load the program to another address than it is linked for
static bool fill(Linker *l, bool moved) {
  const LinkInput *in = l->in;
  const uint64_t base = l->from[SEG_CONST];
  l->image = xzalloc(l->to[SEG_DATA] - base);
  for (uint32_t i = 0; i < in->ntable; i++)
    if (l->table_at[i]) memcpy(l->image + (l->table_at[i] - base), in->table[i].p, in->table[i].n);
  for (uint32_t i = 0; i < l->nimport; i++) put_jump(l->image + (l->import[i].jump - base), &l->import[i]);
  for (uint32_t k = 0; k < in->nobj; k++) {
    const Obj *o = &l->obj[k];
    for (uint32_t i = 0; i < o->nsec; i++) {
      const Elf64_Shdr *s = &o->sec[i];
      if (!l->seg[k][i] || s->sh_type == SHT_NOBITS) continue;
      if (!o->code[i].npiece)
        memcpy(l->image + (o->addr[i] - base), o->p + s->sh_offset, s->sh_size);
      else if (!copy_functions(&o->code[i], l->image, base))
        return refuse(l, "clang's output needs something that huz cannot resolve", "");
    }
    for (uint32_t i = 0; i < o->nsec; i++) {
      const uint32_t sec = o->sec[i].sh_info;
      if (o->sec[i].sh_type != SHT_RELA || sec >= o->nsec || !l->seg[k][sec]) continue;
      if (!relocate(o, &o->sec[i], l->image, base, moved ? ABSOLUTE_64 : ABSOLUTE_ALL))
        return refuse(l, "clang's output needs something that huz cannot resolve, in ", o->names + o->sec[sec].sh_name);
      if (moved) note_moves(l, o, &o->sec[i]);
    }
  }
  if (l->nmoves) qsort(l->moves, l->nmoves, sizeof *l->moves, by_value);
  return true;
}

// ---------------------------------------------------------------- what it was made from
// The last bytes of the file, which no system looks at. (macOS does, so there it is the LC_UUID.)
typedef struct {
  uint8_t id[16]; // g_build_id
  uint64_t size;  // of the whole file
  char magic[8];
} Tail;

static const char TAIL_MAGIC[8] = "huz-exe";

static void put_tail(Bytes *out) {
  Tail t = {.size = out->n};
  memcpy(t.id, g_build_id, 16);
  memcpy(t.magic, TAIL_MAGIC, 8);
  memcpy(out->p + out->n - sizeof t, &t, sizeof t);
}

static uint8_t *file_new(Bytes *out, uint64_t size) { // full of zeros
  free(out->p);
  out->n = out->cap = size;
  return out->p = xzalloc(size);
}

// ---------------------------------------------------------------- the names of functions, for profilers and debuggers
typedef struct {
  const char *name;
  uint64_t addr, size;
  Seg seg;
} Named;

static Named *list_names(const Linker *l, uint32_t *n) {
  uint64_t most = 1;
  for (uint32_t k = 0; k < l->in->nobj; k++) most += l->obj[k].nsym;
  Named *list = xzalloc(most * sizeof *list);
  *n = 0;
  for (uint32_t k = 0; k < l->in->nobj; k++)
    for (uint32_t i = 1; i < l->obj[k].nsym; i++) {
      const Obj *o = &l->obj[k];
      const Elf64_Sym *s = &o->sym[i];
      const int type = ELF64_ST_TYPE(s->st_info);
      if (s->st_shndx == SHN_UNDEF || s->st_shndx >= o->nsec || !l->seg[k][s->st_shndx] ||
          (type != STT_FUNC && type != STT_OBJECT))
        continue;
      list[(*n)++] = (Named){o->str + s->st_name, o->at[i], s->st_size, (Seg)(l->seg[k][s->st_shndx] - 1)};
    }
  return list;
}

#include "write_elf.h"
#include "write_macho.h"
#include "write_pe.h"

bool link_is_current(const char *path) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  struct stat st;
  Tail t;
  bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > (off_t)sizeof t;
  if (ok && g_target->system == SYS_MACOS)
    ok = macho_is_current(fd, (uint64_t)st.st_size);
  else
    ok = ok && os_read_at(fd, &t, sizeof t, (uint64_t)st.st_size - sizeof t) && !memcmp(t.magic, TAIL_MAGIC, 8) &&
         t.size == (uint64_t)st.st_size && !memcmp(t.id, g_build_id, 16);
  close(fd);
  return ok;
}

bool link_program(const LinkInput *in, Bytes *out, char *err, size_t errcap) {
  Linker l = {.in = in, .err = err, .errcap = errcap};
  l.obj = xzalloc((in->nobj + 1ull) * sizeof *l.obj);
  l.seg = xzalloc((in->nobj + 1ull) * sizeof *l.seg);
  l.table_at = xzalloc((in->ntable + 1ull) * sizeof *l.table_at);
  bool ok = read_names(&l);
  switch (g_target->system) {
  case SYS_LINUX: ok = ok && write_elf(&l, out); break;
  case SYS_MACOS: ok = ok && write_macho(&l, out); break;
  case SYS_WINDOWS: ok = ok && write_pe(&l, out); break;
  }
  for (uint32_t k = 0; k < in->nobj; k++) free_object(&l.obj[k]), free(l.seg[k]);
  free(l.obj), free(l.seg), free(l.table_at), free(l.names.table), free(l.def), free(l.import), free(l.moves);
  free(l.image);
  return ok;
}

bool link_between(const Bytes *obj, const char *from, const char *to, const uint8_t **p, size_t *n) {
  Obj o;
  const Elf64_Sym *a = NULL, *b = NULL;
  if (!read_object(obj, &o)) return free_object(&o), false;
  for (uint32_t i = 1; i < o.nsym; i++) {
    if (!strcmp(o.str + o.sym[i].st_name, from)) a = &o.sym[i];
    if (!strcmp(o.str + o.sym[i].st_name, to)) b = &o.sym[i];
  }
  const bool ok = a && b && a->st_shndx == b->st_shndx && a->st_shndx < o.nsec && b->st_value >= a->st_value;
  if (ok) *p = o.p + o.sec[a->st_shndx].sh_offset + a->st_value, *n = b->st_value - a->st_value;
  free_object(&o);
  return ok;
}

void link_keep(Bytes *obj, const char *table, const uint32_t *word, uint32_t n) {
  Obj o;
  const Elf64_Sym *t = NULL;
  if (read_object(obj, &o))
    for (uint32_t i = 1; i < o.nsym && !t; i++)
      if (!strcmp(o.str + o.sym[i].st_name, table) && o.sym[i].st_shndx < o.nsec) t = &o.sym[i];
  for (uint32_t k = 0; t && k < o.nsec; k++) {
    if (!is_relocation(&o, k, t->st_shndx)) continue;
    Elf64_Rela *r = (Elf64_Rela *)(void *)(obj->p + o.sec[k].sh_offset);
    for (uint64_t i = 0; i < o.sec[k].sh_size / sizeof *r; i++) {
      bool wanted = r[i].r_offset - t->st_value >= t->st_size;
      for (uint32_t w = 0; w < n && !wanted; w++) wanted = r[i].r_offset - t->st_value == word[w] * 8ull;
      if (!wanted) r[i].r_info = 0;
    }
  }
  free_object(&o);
}
