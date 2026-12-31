// The same search as ../search.huz in C: search QUESTION COUNT FILE...
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NO_WORD 14695981039346656037u

// Words of a question that say nothing about its subject
static const char COMMON[] = "a an and are as at be by can did do does for from how i in is it my of on or the to what "
                             "when where which who why you";

typedef struct {
  char *data;
  size_t len;
} Text;

typedef struct {
  int file;
  size_t start, stop, words;
} Section;

typedef struct {
  double score;
  size_t section;
} Hit;

typedef struct {
  uint64_t *data;
  size_t len, cap;
} Words;

typedef struct {
  Section *data;
  size_t len, cap;
} Sections;

static void fail(const char *message, const char *what) {
  printf("%s%s\n", message, what);
  exit(1);
}

static void *grown(void *data, size_t size) {
  data = realloc(data, size);
  if (!data) fail("out of memory", "");
  return data;
}

static void add_section(Sections *all, Section s) {
  if (all->len == all->cap) all->data = grown(all->data, (all->cap = all->cap ? 2 * all->cap : 64) * sizeof(Section));
  all->data[all->len++] = s;
}

static void add_word(Words *all, uint64_t word) {
  if (all->len == all->cap) all->data = grown(all->data, (all->cap = all->cap ? 2 * all->cap : 64) * sizeof(uint64_t));
  all->data[all->len++] = word;
}

static bool starts(const char *line, size_t len, const char *with) {
  size_t n = strlen(with);
  return len >= n && !memcmp(line, with, n);
}

// Cuts a text at its headings. A # inside a block of code is no heading.
static void cut(Text text, int file, Sections *sections) {
  size_t start = 0;
  bool code = false;
  for (size_t at = 0; at < text.len;) {
    const char *line = text.data + at, *end = memchr(line, '\n', text.len - at);
    size_t len = end ? (size_t)(end - line) : text.len - at;
    if (starts(line, len, "```")) code = !code;
    if (at > start && !code && (starts(line, len, "# ") || starts(line, len, "## ") || starts(line, len, "### "))) {
      add_section(sections, (Section){file, start, at, 0});
      start = at;
    }
    at += len + (end != NULL);
  }
  if (start < text.len) add_section(sections, (Section){file, start, text.len, 0});
}

// The words of a text as numbers: their FNV-1a hash in lower case, so that comparing two of them is one step. A plural
// counts as the same word: from four letters on, an s at the end is left out.
static void words_of(const char *text, size_t len, Words *words) {
  uint64_t h = NO_WORD, before = NO_WORD; // the hash of the word so far, with and without its last letter
  size_t letters = 0;
  unsigned char last = 0;
  words->len = 0;
  for (size_t i = 0; i <= len; i++) {
    unsigned char c = i < len ? text[i] : ' ';
    if (c >= 'A' && c <= 'Z') c += 32;
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
      before = h;
      h = (h ^ c) * 1099511628211u;
      last = c;
      letters++;
    } else if (letters) {
      add_word(words, last == 's' && letters > 3 ? before : h);
      h = NO_WORD;
      letters = 0;
    }
  }
}

static bool holds(Words words, uint64_t word) {
  for (size_t i = 0; i < words.len; i++)
    if (words.data[i] == word) return true;
  return false;
}

static size_t search(const Text *texts, Sections sections, const char *question, size_t wanted, Hit *best) {
  Words all = {0}, terms = {0}, found = {0}, common = {0};
  words_of(question, strlen(question), &all);
  words_of(COMMON, strlen(COMMON), &common);
  for (size_t i = 0; i < all.len; i++)
    if (!holds(terms, all.data[i]) && !holds(common, all.data[i])) add_word(&terms, all.data[i]);
  size_t *times = calloc(sections.len * terms.len + 1, sizeof *times); // how often each term is in each section
  size_t *holding = calloc(terms.len + 1, sizeof *holding);            // how many sections hold it
  if (!times || !holding) fail("out of memory", "");
  size_t words = 0;
  for (size_t s = 0; s < sections.len; s++) {
    Section *section = &sections.data[s];
    words_of(texts[section->file].data + section->start, section->stop - section->start, &found);
    section->words = found.len;
    words += found.len;
    for (size_t i = 0; i < found.len; i++)
      for (size_t t = 0; t < terms.len; t++)
        if (found.data[i] == terms.data[t] && times[s * terms.len + t]++ == 0) holding[t]++;
  }

  double average = (double)(words ? words : 1) / (double)(sections.len ? sections.len : 1);
  size_t n_best = 0;
  for (size_t s = 0; s < sections.len; s++) {
    double score = 0;
    for (size_t t = 0; t < terms.len; t++) {
      double n = (double)times[s * terms.len + t];
      if (n > 0) {
        double rare = log(1 + ((double)(sections.len - holding[t]) + 0.5) / ((double)holding[t] + 0.5));
        score += rare * n * 2.2 / (n + 1.2 * (0.25 + 0.75 * (double)sections.data[s].words / average));
      }
    }
    if (score > 0) {
      size_t i = n_best;
      while (i > 0 && best[i - 1].score < score) i--;
      if (i < wanted) {
        if (n_best < wanted) n_best++;
        memmove(best + i + 1, best + i, (n_best - 1 - i) * sizeof *best);
        best[i] = (Hit){score, s};
      }
    }
  }
  free(times), free(holding), free(all.data), free(terms.data), free(found.data), free(common.data);
  return n_best;
}

static void json(const char *text, size_t len) {
  putchar('"');
  for (size_t i = 0; i < len; i++) {
    unsigned char c = text[i];
    if (c == '"' || c == '\\')
      printf("\\%c", c);
    else if (c == '\n')
      fputs("\\n", stdout);
    else if (c < 32)
      printf("\\u%04x", c);
    else
      putchar(c);
  }
  putchar('"');
}

static Text read_file(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f || fseek(f, 0, SEEK_END)) fail("cannot read ", path);
  long len = ftell(f);
  rewind(f);
  Text text = {grown(NULL, (size_t)len + 1), (size_t)len};
  if (fread(text.data, 1, text.len, f) != text.len) fail("cannot read ", path);
  fclose(f);
  return text;
}

int main(int argc, char **argv) {
  if (argc < 4) fail("usage: search QUESTION COUNT FILE...", "");
  char *end;
  long wanted = strtol(argv[2], &end, 10);
  if (*end || end == argv[2] || wanted < 0) fail(argv[2], " is no number");
  int files = argc - 3;
  Text *texts = grown(NULL, (size_t)files * sizeof *texts);
  Sections sections = {0};
  for (int i = 0; i < files; i++) {
    texts[i] = read_file(argv[3 + i]);
    cut(texts[i], i, &sections);
  }
  Hit *best = grown(NULL, ((size_t)wanted + 1) * sizeof *best);
  size_t n = search(texts, sections, argv[1], (size_t)wanted, best);
  for (size_t i = 0; i < n; i++) {
    Section s = sections.data[best[i].section];
    fputs("{\"file\": ", stdout);
    json(argv[3 + s.file], strlen(argv[3 + s.file]));
    printf(", \"score\": %.3f, \"text\": ", best[i].score);
    json(texts[s.file].data + s.start, s.stop - s.start);
    puts("}");
  }
  for (int i = 0; i < files; i++) free(texts[i].data);
  free(texts), free(sections.data), free(best);
}
