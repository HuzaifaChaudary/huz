// exe_pe.h - part of exe.h: the file format of Windows.
//
// The program becomes one more section, the last one. It uses only distances between addresses, so it may be loaded
// anywhere, like the stub.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static IMAGE_NT_HEADERS64 *pe_header(const uint8_t *f) {
  return (IMAGE_NT_HEADERS64 *)(uintptr_t)(f + ((const IMAGE_DOS_HEADER *)(const void *)f)->e_lfanew);
}

static uint64_t pe_round(uint64_t v, uint64_t to) { return (v + to - 1) & ~(to - 1); }

static bool open_stub(Stub *s) {
  const uint8_t *file = g_more ? stub_more : stub_file;
  const IMAGE_NT_HEADERS64 *nt = pe_header(file);
  const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
  const uint32_t n = nt->FileHeader.NumberOfSections;
  uint64_t top = 0;
  *s = (Stub){.file = file};
  for (uint32_t i = 0; i < n; i++) {
    if (sec[i].PointerToRawData + sec[i].SizeOfRawData > s->end)
      s->end = sec[i].PointerToRawData + sec[i].SizeOfRawData;
    if (sec[i].VirtualAddress + sec[i].Misc.VirtualSize > top) top = sec[i].VirtualAddress + sec[i].Misc.VirtualSize;
  }
  // There has to be room for the header of one more section.
  if ((const uint8_t *)(sec + n + 1) > file + nt->OptionalHeader.SizeOfHeaders) return false;
  s->at = pe_round(s->end, 4096);
  s->base = nt->OptionalHeader.ImageBase + pe_round(top, nt->OptionalHeader.SectionAlignment);
  const IMAGE_SYMBOL *y = (const void *)(file + nt->FileHeader.PointerToSymbolTable);
  const uint32_t nsym = nt->FileHeader.PointerToSymbolTable ? nt->FileHeader.NumberOfSymbols : 0;
  const char *str = (const char *)(y + nsym);
  // Behind the symbols: copies of the names of exactly eight characters, which have no zero behind them.
  if (!(s->sym = calloc(nsym + 1, sizeof *s->sym + 9))) return false;
  char *copy = (char *)(s->sym + nsym + 1);
  for (uint32_t i = 0; i < nsym; i += 1u + y[i].NumberOfAuxSymbols) {
    if (y[i].StorageClass != IMAGE_SYM_CLASS_EXTERNAL || y[i].SectionNumber < 1) continue;
    const char *name = y[i].N.Name.Short ? (const char *)y[i].N.ShortName : str + y[i].N.Name.Long;
    if (y[i].N.Name.Short && y[i].N.ShortName[7]) name = memcpy(copy, name, 8), copy += 9;
    // Only functions that are called as on Linux: those of the runtime, and sysv_memcpy instead of memcpy (rt_mem.h).
    if (!strncmp(name, "sysv_", 5))
      name += 5;
    else if (strncmp(name, "huz_", 4))
      continue;
    s->sym[s->nsym++] = (ExeSym){
        name, nt->OptionalHeader.ImageBase + sec[y[i].SectionNumber - 1].VirtualAddress + y[i].Value, 0, false};
  }
  return true;
}

static uint8_t *exe_new(const Stub *s, uint64_t size, const ExeSym *fn, uint32_t nfn, uint64_t *total) {
  (void)fn, (void)nfn;
  const uint64_t raw = pe_round(size, 512);
  *total = s->at + raw + sizeof(Trailer);
  uint8_t *f = calloc(1, *total);
  if (!f) return NULL;
  memcpy(f, s->file, s->end);
  IMAGE_NT_HEADERS64 *nt = pe_header(f);
  IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt) + nt->FileHeader.NumberOfSections++;
  *sec = (IMAGE_SECTION_HEADER){.Name = ".huz",
                                .Misc.VirtualSize = (DWORD)size,
                                .VirtualAddress = (DWORD)(s->base - nt->OptionalHeader.ImageBase),
                                .SizeOfRawData = (DWORD)raw,
                                .PointerToRawData = (DWORD)s->at,
                                .Characteristics = IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ};
  nt->OptionalHeader.SizeOfImage = (DWORD)pe_round(sec->VirtualAddress + size, nt->OptionalHeader.SectionAlignment);
  nt->OptionalHeader.SizeOfCode += (DWORD)raw;
  nt->OptionalHeader.CheckSum = 0;
  nt->FileHeader.PointerToSymbolTable = nt->FileHeader.NumberOfSymbols = 0;
  put_trailer(f, *total);
  return f;
}
