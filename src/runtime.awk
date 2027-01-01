# runtime.awk - the runtime as one text: rt.c with its own headers in it, without comments. See src/llvm.mk.
function put(name, line, part) {
  while ((getline line < ("src/" name)) > 0) {
    if (line ~ /^#include "/) {
      split(line, part, "\"")
      if (!seen[part[2]]++) put(part[2])
      continue
    }
    sub(/^[ \t]+/, "", line)
    if (line !~ /"/) sub(/[ \t]+\/\/.*/, "", line)
    if (line != "" && line != "#pragma once" && line !~ /^\/\//) print line
  }
  close("src/" name)
}
BEGIN { put("rt.c") }
