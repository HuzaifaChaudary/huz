// link_elf.h - part of llvm.c: puts the objects from clang into an executable for Linux or Windows. exe.h says how the
// result looks. Clang makes ELF objects on Windows, too, so there is one kind of object and one way to call functions.
#include "elf_object.h"
#include "exe.h"
#ifdef _WIN32 // to another address than they were linked for
#define SYSTEM_MOVES_PROGRAMS true
#else
#define SYSTEM_MOVES_PROGRAMS false
#endif

static char *put_text(char *to, const char *s) { // gives the end, where the zero is
  const size_t n = strlen(s);
  return (char *)memcpy(to, s, n + 1) + n;
}

// Build the executable in out. False if the objects hold something that is not known here; then *why says what.
static bool link_image(const Mod *mod, const Job *job, Bytes *out, const char **why) {
  const IrModule *m = mod->m;
  const uint32_t njob = mod->nparts;
  Stub stub;
  *why = "huz was built with a broken stub program";
  if (!open_stub(&stub) || !stub.nsym) return free(stub.sym), false;
  Obj *obj = xzalloc(njob * sizeof *obj);
  Names names = {0};
  ExeSym *fn = NULL;
  char *table_names = NULL;
  bool ok = false;
  *why = "clang's output is not in a form that huz knows";
  for (uint32_t k = 0; k < njob; k++)
    if (!read_object(&job[k].obj, &obj[k])) goto done;

  // Every name: line tables, what the objects define, what the runtime defines.
  uint64_t nname = mod->n + stub.nsym;
  for (uint32_t k = 0; k < njob; k++) nname += obj[k].nsym;
  for (names.mask = 255; names.mask < nname * 2; names.mask = names.mask * 2 + 1) {
  }
  names.table = xzalloc((names.mask + 1ull) * sizeof *names.table);
  fn = xzalloc(nname * sizeof *fn);
  char *tn = table_names = xrealloc(NULL, mod->symbols_size + mod->n * 8ull);
  for (uint32_t k = 0; k < mod->n; k++) {
    const uint32_t fi = mod->order[k];
    if (mod->line_at[fi] == mod->line_at[fi + 1]) continue;
    char *name = tn;
    tn = put_text(put_text(tn, "huz:"), mod->symbol[fi]) + 1;
    Symbol *s = symbol(&names, name);
    s->name = name, s->fn = fi + 1;
  }

  // Lay out the program: header, file names, line tables, then every section.
  const uint64_t base = stub.base, file_names = file_names_size(m);
  uint64_t at = align_up(base + 32 + file_names + 1, 4);
  uint32_t nfn = 0;
  for (uint32_t k = 0; k < njob; k++)
    for (uint32_t i = 0; i < obj[k].nsym; i++) {
      const char *name = obj[k].str + obj[k].sym[i].st_name;
      if (obj[k].sym[i].st_shndx != SHN_UNDEF || strncmp(name, "huz:", 4)) continue;
      Symbol *s = symbol(&names, name);
      if (s->fn && !s->addr) s->addr = at, at += (mod->line_at[s->fn] - mod->line_at[s->fn - 1]) * 4ull;
    }
  for (uint32_t k = 0; k < njob; k++) {
    Obj *o = &obj[k];
    for (uint32_t i = 0; i < o->nsec; i++) {
      const Elf64_Shdr *s = &o->sec[i];
      if (!(s->sh_flags & SHF_ALLOC) || !s->sh_size || s->sh_type == SHT_NOTE) continue;
      const char *name = o->names + s->sh_name;
      if (!strcmp(name, ".eh_frame")) continue; // for unwinding, which nobody does
      if (s->sh_type != SHT_PROGBITS || s->sh_flags & SHF_TLS) goto done;
      if (s->sh_flags & SHF_WRITE && strncmp(name, ".data.rel.ro", 12)) goto done; // the program cannot be written to
      at = align_up(at, s->sh_addralign ? s->sh_addralign : 1);
      o->addr[i] = at;
      if (for_arm64() && s->sh_flags & SHF_EXECINSTR && enabled(mod, OPT_place))
        at = place_section(o, i, at);
      else
        at += s->sh_size;
    }
    for (uint32_t i = 0; i < o->nsym; i++) {
      const Elf64_Sym *s = &o->sym[i];
      const char *name = o->str + s->st_name;
      if (s->st_shndx == SHN_UNDEF || s->st_shndx >= o->nsec || !o->addr[s->st_shndx]) continue;
      o->at[i] = placed(o, s->st_shndx, s->st_value);
      if (ELF64_ST_BIND(s->st_info) != STB_LOCAL) define(&names, name, o->at[i]);
      if (!strncmp(name, "huz.", 4)) fn[nfn++] = (ExeSym){name, o->at[i], s->st_size, false};
    }
  }
  for (uint32_t i = 0; i < stub.nsym; i++) define(&names, stub.sym[i].name, stub.sym[i].addr);
  for (uint32_t k = 0; k < njob; k++)
    for (uint32_t i = 1; i < obj[k].nsym; i++) {
      const Elf64_Sym *s = &obj[k].sym[i];
      if (s->st_shndx == SHN_UNDEF) obj[k].at[i] = symbol(&names, obj[k].str + s->st_name)->addr;
    }

  *why = "the program has no start";
  const uint64_t entry = symbol(&names, "huz_main")->addr;
  if (!entry) goto done;
  uint64_t total;
  free(out->p);
  if (!(out->p = exe_new(&stub, at - base, fn, nfn, &total))) goto done;
  out->n = out->cap = total;
  uint8_t *seg = out->p + stub.at;
  const uint64_t head[3] = {entry - base, 0, 32}; // the same as Header in native.c: enter, entry, data
  memcpy(seg, head, sizeof head);
  if (file_names) memcpy(seg + 32, m->data, file_names);
  for (uint32_t k = 0; k <= names.mask; k++) {
    const Symbol *t = &names.table[k];
    if (t->fn && t->addr)
      memcpy(seg + (t->addr - base), mod->line + mod->line_at[t->fn - 1],
             (mod->line_at[t->fn] - mod->line_at[t->fn - 1]) * 4ull);
  }
  *why = "clang's output needs something that huz cannot resolve";
  for (uint32_t k = 0; k < njob; k++) {
    const Obj *o = &obj[k];
    for (uint32_t i = 0; i < o->nsec; i++) {
      if (!o->addr[i]) continue;
      if (!o->code[i].npiece)
        memcpy(seg + (o->addr[i] - base), o->p + o->sec[i].sh_offset, o->sec[i].sh_size);
      else if (!copy_functions(&o->code[i], seg, base))
        goto done;
    }
    for (uint32_t i = 0; i < o->nsec; i++)
      if (o->sec[i].sh_type == SHT_RELA && o->sec[i].sh_info < o->nsec && o->addr[o->sec[i].sh_info] &&
          !relocate(o, &o->sec[i], seg, base, SYSTEM_MOVES_PROGRAMS ? ABSOLUTE_NONE : ABSOLUTE_ALL))
        goto done;
  }
  ok = true;
done:
  for (uint32_t k = 0; k < njob; k++) free_object(&obj[k]);
  free(obj), free(names.table), free(table_names), free(fn), free(stub.sym);
  return ok;
}

static bool put_together(Pool *p, const char *path, char *err, size_t errcap) {
  Bytes exe = {0};
  const char *why;
  const double t = now_ms();
  bool ok = link_image(&p->mod, p->job, &exe, &why);
  if (!ok) snprintf(err, errcap, "cannot link the program: %s (%s)", why, p->tools->clang);
  ok = ok && write_exe(path, &exe, err, errcap);
  if (p->opt->verbose) fprintf(stderr, "huz: linked in %.1f ms\n", now_ms() - t);
  free(exe.p);
  return ok;
}
