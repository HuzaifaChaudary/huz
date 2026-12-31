// Binary trees: build perfect trees bottom up with one heap allocation per node, count their
// nodes by walking them, and free them node by node.
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef DEPTH
#define DEPTH 16
#endif
#define MIN_DEPTH 4

typedef struct Node {
  struct Node *left, *right;
} Node;

static Node *build(uint64_t depth) {
  Node *n = malloc(sizeof(Node));
  if (!n) abort();
  if (depth > 0) {
    n->left = build(depth - 1);
    n->right = build(depth - 1);
  } else {
    n->left = NULL;
    n->right = NULL;
  }
  return n;
}

static uint64_t count(const Node *n) {
  uint64_t c = 1;
  if (n->left) c += count(n->left);
  if (n->right) c += count(n->right);
  return c;
}

static void destroy(Node *n) {
  if (n->left) destroy(n->left);
  if (n->right) destroy(n->right);
  free(n);
}

int main(void) {
  Node *stretch = build(DEPTH + 1);
  printf("stretch tree of depth %d: %" PRIu64 "\n", DEPTH + 1, count(stretch));
  destroy(stretch);

  Node *long_lived = build(DEPTH);
  for (uint64_t depth = MIN_DEPTH; depth <= DEPTH; depth += 2) {
    const uint64_t trees = (uint64_t)1 << (DEPTH - depth + MIN_DEPTH);
    uint64_t nodes = 0;
    for (uint64_t i = 0; i < trees; i++) {
      Node *t = build(depth);
      nodes += count(t);
      destroy(t);
    }
    printf("%" PRIu64 " trees of depth %" PRIu64 ": %" PRIu64 "\n", trees, depth, nodes);
  }
  printf("long lived tree of depth %d: %" PRIu64 "\n", DEPTH, count(long_lived));
  destroy(long_lived);
  return 0;
}
