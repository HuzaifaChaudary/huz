// linker.c - see linker.h.
//
//   names     who defines what. The first definition counts, but a weak one only if there is no other
//   reach     which sections does the program need? Everything that the start needs, and what that needs, and so on
//   layout    constants, code, data, memory full of zeros: four segments, because each has rights of its own
//   addresses are filled in, and the file is written (write_elf.h)
#include "linker.h"
#include "backend.h"
#include "elf_object.h"
#include "target.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

typedef enum { SEG_CONST, SEG_CODE, SEG_DATA, SEG_ZERO, SEGS } Seg;

typedef struct { // who defines a name: a symbol of an object, or (obj == nobj) a table
  uint32_t obj, ix;
  bool weak;
} Definition;

typedef struct {
  const LinkInput *in;
  Obj *obj;
  uint8_t **seg; // by object and section: in which segment it is + 1, 0 if nobody needs it
  Names names;   // Symbol.fn: its definition + 1
  Definition *def;
  uint32_t ndef;
  uint64_t *table_at;          // addresses of the tables, 0 = not needed
  uint64_t from[SEGS], to[SEGS]; // addresses of the segments
  uint8_t *image;              // what is in memory from address from[SEG_CONST] on, without the zeros at the end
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
  l->def = xzalloc((n + 1) * sizeof *l->def);
  for (uint32_t k = 0; k < in->nobj; k++)
    for (uint32_t i = 0; i < l->obj[k].nsym; i++) {
      const Elf64_Sym *s = &l->obj[k].sym[i];
      if (s->st_shndx != SHN_UNDEF && ELF64_ST_BIND(s->st_info) != STB_LOCAL)
        add_definition(l, l->obj[k].str + s->st_name, (Definition){k, i, ELF64_ST_BIND(s->st_info) == STB_WEAK});
    }
  for (uint32_t i = 0; i < in->ntable; i++) add_definition(l, in->table[i].name, (Definition){in->nobj, i, false});
  return true;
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
  // Addresses in constants are known when the program is linked, so nobody has to write there.
  if (!(s->sh_flags & SHF_WRITE) || !strncmp(o->names + s->sh_name, ".data.rel.ro", 12)) return SEG_CONST;
  return s->sh_type == SHT_NOBITS ? SEG_ZERO : SEG_DATA;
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
  if (!s->name) return refuse(l, "there is no ", name);
  const Definition *d = &l->def[s->fn - 1];
  if (d->obj == l->in->nobj) return l->table_at[d->ix] = 1, true;
  const uint16_t sec = l->obj[d->obj].sym[d->ix].st_shndx;
  return sec >= SHN_LORESERVE || need_section(l, todo, d->obj, sec);
}

static bool find_needed(Linker *l, const char *start) {
  Places todo = {0};
  bool ok = need_name(l, &todo, start);
  while (ok && todo.n) {
    const Place p = todo.p[--todo.n];
    const Obj *o = &l->obj[p.obj];
    for (uint32_t k = 0; k < o->nsec && ok; k++) {
      if (o->sec[k].sh_type != SHT_RELA || o->sec[k].sh_info != p.sec) continue;
      const Elf64_Rela *r = (const Elf64_Rela *)(const void *)(o->p + o->sec[k].sh_offset);
      for (uint64_t i = 0; i < o->sec[k].sh_size / sizeof *r && ok; i++) {
        const uint32_t ix = ELF64_R_SYM(r[i].r_info);
        if (!ix || ix >= o->nsym) continue;
        const Elf64_Sym *s = &o->sym[ix];
        if (s->st_shndx == SHN_UNDEF)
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
// Each segment starts at a new page of the memory, `step` bytes or less behind the end of the one before.
static bool lay_out(Linker *l, uint64_t base, uint64_t head, uint64_t (*next)(uint64_t end)) {
  const LinkInput *in = l->in;
  uint64_t at = base + head;
  for (Seg g = 0; g < SEGS; g++) {
    l->from[g] = g == SEG_CONST ? base : g == SEG_ZERO ? at : (at = next(at));
    for (uint32_t i = 0; g == SEG_CONST && i < in->ntable; i++)
      if (l->table_at[i]) l->table_at[i] = at = align_up(at, 4), at += in->table[i].n;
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
  return d->obj == l->in->nobj ? l->table_at[d->ix] : l->obj[d->obj].at[d->ix];
}

static void find_addresses(Linker *l) {
  for (uint32_t k = 0; k < l->in->nobj; k++)
    for (uint32_t i = 1; i < l->obj[k].nsym; i++) {
      Obj *o = &l->obj[k];
      const Elf64_Sym *s = &o->sym[i];
      if (s->st_shndx == SHN_ABS)
        o->at[i] = s->st_value;
      else if (s->st_shndx != SHN_UNDEF && s->st_shndx < o->nsec && l->seg[k][s->st_shndx])
        o->at[i] = placed(o, s->st_shndx, s->st_value);
    }
  for (uint32_t k = 0; k < l->in->nobj; k++)
    for (uint32_t i = 1; i < l->obj[k].nsym; i++) {
      Obj *o = &l->obj[k];
      if (o->sym[i].st_shndx == SHN_UNDEF) o->at[i] = address_of(l, o->str + o->sym[i].st_name);
    }
}

// ---------------------------------------------------------------- contents
static bool fill(Linker *l, Absolute allowed) {
  const LinkInput *in = l->in;
  const uint64_t base = l->from[SEG_CONST];
  l->image = xzalloc(l->to[SEG_DATA] - base);
  for (uint32_t i = 0; i < in->ntable; i++)
    if (l->table_at[i]) memcpy(l->image + (l->table_at[i] - base), in->table[i].p, in->table[i].n);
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
    for (uint32_t i = 0; i < o->nsec; i++)
      if (o->sec[i].sh_type == SHT_RELA && o->sec[i].sh_info < o->nsec && l->seg[k][o->sec[i].sh_info] &&
          !relocate(o, &o->sec[i], l->image, base, allowed))
        return refuse(l, "clang's output needs something that huz cannot resolve, in ",
                      o->names + o->sec[o->sec[i].sh_info].sh_name);
  }
  return true;
}

// ---------------------------------------------------------------- what it was made from
// The last bytes of the file, which no system looks at.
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

bool link_is_current(const char *path) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  struct stat st;
  Tail t;
  bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > (off_t)sizeof t &&
            os_read_at(fd, &t, sizeof t, (uint64_t)st.st_size - sizeof t);
  close(fd);
  return ok && !memcmp(t.magic, TAIL_MAGIC, 8) && t.size == (uint64_t)st.st_size && !memcmp(t.id, g_build_id, 16);
}

#include "write_elf.h"

bool link_program(const LinkInput *in, Bytes *out, char *err, size_t errcap) {
  Linker l = {.in = in, .err = err, .errcap = errcap};
  l.obj = xzalloc((in->nobj + 1ull) * sizeof *l.obj);
  l.seg = xzalloc((in->nobj + 1ull) * sizeof *l.seg);
  l.table_at = xzalloc((in->ntable + 1ull) * sizeof *l.table_at);
  const bool ok = read_names(&l) && write_elf(&l, out);
  for (uint32_t k = 0; k < in->nobj; k++) free_object(&l.obj[k]), free(l.seg[k]);
  free(l.obj), free(l.seg), free(l.table_at), free(l.names.table), free(l.def), free(l.image);
  return ok;
}
