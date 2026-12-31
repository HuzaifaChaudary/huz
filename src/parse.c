// parse.c - tokens to syntax tree. One function body is parsed at a time, right before it is
// compiled, so the tree stays small and in cache.
#include "front.h"

static const char *tok_text(const Tok *t, char *buf, size_t cap) {
  static const char *FIXED[TK_COUNT] = {[TK_EOF] = "the end of the code",
                                        [TK_NL] = "the end of the line",
                                        [TK_INDENT] = "an indented block",
                                        [TK_DEDENT] = "the end of the block",
                                        [TK_INT] = "a number",
                                        [TK_FLT] = "a number",
                                        [TK_STR] = "a string",
                                        [TK_CHR] = "a character",
                                        [TK_LP] = "(",
                                        [TK_RP] = ")",
                                        [TK_LB] = "[",
                                        [TK_RB] = "]",
                                        [TK_LC] = "{",
                                        [TK_RC] = "}",
                                        [TK_COMMA] = ",",
                                        [TK_COLON] = ":",
                                        [TK_DOT] = ".",
                                        [TK_DOTDOT] = "..",
                                        [TK_DOTDOTEQ] = "..=",
                                        [TK_DECL] = ":=",
                                        [TK_ASSIGN] = "=",
                                        [TK_BANG] = "!",
                                        [TK_QUEST] = "?",
                                        [TK_TILDE] = "~",
                                        [TK_ADD] = "+",
                                        [TK_SUB] = "-",
                                        [TK_MUL] = "*",
                                        [TK_DIV] = "/",
                                        [TK_REM] = "%",
                                        [TK_AND] = "&",
                                        [TK_OR] = "|",
                                        [TK_XOR] = "^",
                                        [TK_SHL] = "<<",
                                        [TK_SHR] = ">>",
                                        [TK_EQ] = "==",
                                        [TK_NE] = "!=",
                                        [TK_LT] = "<",
                                        [TK_LE] = "<=",
                                        [TK_GT] = ">",
                                        [TK_GE] = ">="};
  if (FIXED[t->k]) {
    if (t->k < TK_LP) return FIXED[t->k];
    snprintf(buf, cap, "'%s'", FIXED[t->k]);
  } else if (t->k == TK_ID || t->k >= TK_USE) {
    snprintf(buf, cap, "%s'%.*s'", t->k == TK_ID ? "" : "the reserved word ", (int)t->sym->len, t->sym->s);
  } else {
    return "this operator";
  }
  return buf;
}

void parse_fail(Parser *p, const char *what) {
  char b[128];
  fail_at(p->d, p->m, p->t->line, p->t->col, "expected %s, found %s", what, tok_text(p->t, b, sizeof b));
}

static NORETURN void bad(Parser *p, const Tok *t, const char *msg) { fail_at(p->d, p->m, t->line, t->col, "%s", msg); }

static inline Node *node(Parser *p, int k, const Tok *t) {
  Node *n = arena_alloc(p->a, sizeof *n);
  memset(n, 0, sizeof *n);
  n->k = (u8)k;
  n->line = t->line;
  n->col = t->col;
  return n;
}

static inline bool eat(Parser *p, int k) {
  if (p->t->k != k) return false;
  p->t++;
  return true;
}

static inline void need(Parser *p, int k, const char *what) {
  if (UNLIKELY(p->t->k != k)) parse_fail(p, what);
  p->t++;
}

// Remember that this function changes the variable at the root of a place expression.
static void changes(Parser *p, const Node *x) {
  while (x->k == N_FIELD || x->k == N_IDX || x->k == N_SLICE || x->k == N_MUT || x->k == N_CALL) x = x->a;
  if (x->k == N_ID && p->asg) p->asg[x->sym->id] = p->epoch;
}

static void enter(Parser *p) {
  if (++p->depth > 2000) bad(p, p->t, "this expression is nested too deeply");
}

static inline void leave(Parser *p) { p->depth--; }

static void loop_head(Parser *p, Node *n);

// ---------------------------------------------------------------- types
Node *parse_type(Parser *p) {
  enter(p);
  const Tok *t = p->t;
  Node *n;
  switch (t->k) {
  case TK_ID:
    n = node(p, N_TNAME, t);
    n->sym = t->sym;
    p->t++;
    if (p->t->k == TK_DOT && p->t[1].k == TK_ID) { // module.Name
      Node *q = node(p, N_TNAME, p->t + 1);
      q->sym = p->t[1].sym;
      q->b = n;
      n = q;
      p->t += 2;
    }
    if (p->t->k == TK_LB) {
      p->t++;
      Node **tail = &n->a;
      do {
        *tail = parse_type(p);
        tail = &(*tail)->next;
        n->n++;
      } while (eat(p, TK_COMMA));
      need(p, TK_RB, "']' after the type arguments");
    }
    break;
  case TK_LB:
    p->t++;
    n = node(p, N_TLIST, t);
    n->a = parse_type(p);
    need(p, TK_RB, "']' after the element type");
    break;
  case TK_LC:
    p->t++;
    n = node(p, N_TMAP, t);
    n->a = parse_type(p);
    need(p, TK_COLON, "':' between key and value type");
    n->b = parse_type(p);
    need(p, TK_RC, "'}' after the value type");
    break;
  case TK_XOR:
    p->t++;
    n = node(p, N_TBOX, t);
    if (p->t->k == TK_XOR) {
      n->a = parse_type(p);
      break;
    }
    { // '^' binds tighter than '?', so ^Node? is an optional box
      const Tok *s = p->t;
      Node *in = parse_type(p);
      int opts = 0;
      while (in->k == N_TOPT && p->t[-1].k == TK_QUEST) {
        in = in->a;
        opts++;
      }
      n->a = in;
      for (; opts; opts--) {
        Node *o = node(p, N_TOPT, s);
        o->a = n;
        n = o;
      }
      leave(p);
      return n;
    }
  case TK_LP:
    p->t++;
    n = node(p, N_TTUP, t);
    {
      Node **tail = &n->a;
      do {
        *tail = parse_type(p);
        tail = &(*tail)->next;
        n->n++;
      } while (eat(p, TK_COMMA));
    }
    need(p, TK_RP, "')' after the types");
    if (n->n == 1) n = n->a;
    break;
  default: parse_fail(p, "a type");
  }
  while (p->t->k == TK_QUEST) {
    Node *o = node(p, N_TOPT, p->t++);
    o->a = n;
    n = o;
  }
  leave(p);
  return n;
}

// ---------------------------------------------------------------- strings
static Node *str_piece(Parser *p, const Tok *t, const char *s, u32 n) {
  Node *q = node(p, N_STR, t);
  char *buf = NULL;
  u32 k = 0;
  if (memchr(s, '\\', n)) {
    buf = arena_alloc(p->a, n + 1);
    for (u32 i = 0; i < n; i++) {
      char c = s[i];
      if (c == '\\') {
        u32 len;
        int v = escape(s + i + 1, n - i - 1, &len);
        if (v < 0) bad(p, t, "unknown escape in this string (use \\n \\t \\r \\0 \\\\ \\\" \\{ \\} or \\xNN)");
        c = (char)v;
        i += len;
      }
      buf[k++] = c;
    }
    s = buf;
    n = k;
  }
  q->s = s;
  q->n = n;
  return q;
}

static Node *parse_string(Parser *p) {
  const Tok *t = p->t++;
  const char *s = p->m->src + t->pos;
  u32 n = t->len;
  if (!t->flag) {
    Node *q = node(p, N_STR, t);
    q->s = s;
    q->n = n;
    return q;
  }
  Node *parts = NULL, **tail = &parts;
  u32 count = 0, i = 0, from = 0, fl = 0;
  while (i < n) {
    if (s[i] == '\\') {
      i += 2;
      continue;
    }
    if (s[i] == '}') bad(p, t, "a } in a string must be written \\}");
    if (s[i] != '{') {
      i++;
      continue;
    }
    if (i > from) {
      *tail = str_piece(p, t, s + from, i - from);
      tail = &(*tail)->next;
      count++;
    }
    u32 start = i + 1, stop = (u32)(brace_end(s + start) - s);
    i = stop + 1;
    Toks inner = {0};
    // Lex the expression on its own. Its tokens must outlive this call, so copy them to the arena.
    jmp_buf *old = p->d->out, here;
    if (setjmp(here)) {
      free(inner.p);
      p->d->out = old;
      longjmp(*old, 1);
    }
    p->d->out = &here;
    lex(&inner, p->d, p->syms, p->m, t->pos + start, t->pos + stop, t->line & 0x3fffff, true);
    p->d->out = old;
    Tok *copy = arena_alloc(p->a, inner.n * sizeof(Tok));
    memcpy(copy, inner.p, inner.n * sizeof(Tok));
    free(inner.p);
    Tok *save = p->t;
    p->t = copy;
    Node *f = node(p, N_FMT, t);
    f->a = parse_expr(p);
    f->n = UINT32_MAX;
    if (eat(p, TK_COLON)) { // {x:.3}
      if (p->t->k == TK_DOT && p->t[1].k == TK_INT && p->t[1].u <= 40) {
        f->n = (u32)p->t[1].u;
        p->t += 2;
      } else if (p->t->k == TK_FLT)
        parse_fail(p, "a format such as .3");
      else
        parse_fail(p, "a format such as .3");
    }
    if (p->t->k != TK_EOF) parse_fail(p, "'}'");
    p->t = save;
    fl |= f->a->fl & NF_MUTS;
    *tail = f;
    tail = &f->next;
    count++;
    from = i;
  }
  if (count == 0) return str_piece(p, t, s, n);
  if (n > from) {
    *tail = str_piece(p, t, s + from, n - from);
    count++;
  }
  Node *q = node(p, N_INTERP, t);
  q->a = parts;
  q->n = count;
  q->fl = (u16)fl;
  return q;
}

// ---------------------------------------------------------------- expressions
static Node *parse_pick(Parser *p, bool expr);

static Node *args(Parser *p, Node *call, int close, const char *what) {
  Node **tail = &call->b;
  while (p->t->k != close) {
    Node *x;
    if (p->t->k == TK_ID && p->t[1].k == TK_COLON) {
      x = node(p, N_NAMED, p->t);
      x->sym = p->t->sym;
      p->t += 2;
      x->a = parse_expr(p);
      x->fl = x->a->fl & NF_MUTS;
    } else {
      x = parse_expr(p);
    }
    if (p->t->k == TK_BANG) {
      Node *m = node(p, N_MUT, p->t++), **at = x->k == N_NAMED ? &x->a : &x;
      m->a = *at;
      changes(p, m->a);
      *at = m;
      m->fl = NF_MUTS;
      x->fl |= NF_MUTS;
    }
    call->fl |= x->fl & NF_MUTS;
    call->n++;
    *tail = x;
    tail = &x->next;
    if (!eat(p, TK_COMMA)) break;
  }
  need(p, close, what);
  return call;
}

static Node *if_value(Parser *p) { // if a then b elif c then d else e; stands at the if or elif
  Node *n = node(p, N_IFX, p->t);
  p->t++;
  n->a = parse_expr(p);
  need(p, TK_THEN, "'then' (an if inside an expression reads: if a then b else c)");
  n->b = parse_expr(p);
  if (p->t->k == TK_ELIF)
    n->c = if_value(p);
  else {
    need(p, TK_ELSE, "'else'");
    n->c = parse_expr(p);
  }
  n->fl = (n->a->fl | n->b->fl | n->c->fl) & NF_MUTS;
  return n;
}

static Node *primary(Parser *p) {
  const Tok *t = p->t;
  Node *n;
  switch (t->k) {
  case TK_INT:
    n = node(p, N_INT, t);
    n->i = (i64)t->u;
    if (t->flag) n->fl = NF_BIG;
    p->t++;
    return n;
  case TK_FLT:
    n = node(p, N_FLT, t);
    n->f = t->f;
    p->t++;
    return n;
  case TK_CHR:
    n = node(p, N_INT, t);
    n->i = (i64)t->u;
    n->op = 1;
    p->t++;
    return n;
  case TK_STR: return parse_string(p);
  case TK_TRUE:
  case TK_FALSE:
    n = node(p, N_BOOL, t);
    n->i = t->k == TK_TRUE;
    p->t++;
    return n;
  case TK_NONE: p->t++; return node(p, N_NONE, t);
  case TK_ID:
    n = node(p, N_ID, t);
    n->sym = t->sym;
    p->t++;
    if (t->sym->prim && p->t->k == TK_REM && p->t[1].k == TK_LP) { // u8%(x): wrapping conversion
      p->t += 2;
      Node *w = node(p, N_WCAST, t);
      w->sym = t->sym;
      w->a = parse_expr(p);
      w->fl = w->a->fl & NF_MUTS;
      need(p, TK_RP, "')'");
      return w;
    }
    return n;
  case TK_LP: {
    p->t++;
    n = parse_expr(p);
    if (p->t->k == TK_COMMA) {
      Node *tp = node(p, N_TUPLE, t);
      Node **tail = &tp->a;
      *tail = n;
      tail = &n->next;
      tp->n = 1;
      tp->fl = n->fl & NF_MUTS;
      while (eat(p, TK_COMMA)) {
        if (p->t->k == TK_RP) break;
        n = parse_expr(p);
        *tail = n;
        tail = &n->next;
        tp->n++;
        tp->fl |= n->fl & NF_MUTS;
      }
      n = tp;
    }
    need(p, TK_RP, "')'");
    return n;
  }
  case TK_LB: {
    p->t++;
    n = node(p, N_LIST, t);
    if (eat(p, TK_RB)) return n;
    Node *x = parse_expr(p);
    if (p->t->k == TK_ID && 0) return n;
    n->a = x;
    n->n = 1;
    n->fl = x->fl & NF_MUTS;
    if (p->t->k == TK_FOR) { // [expr for x in xs if cond]
      Node *f = node(p, N_FOR, p->t++);
      loop_head(p, f);
      if (eat(p, TK_IF)) f->c = parse_expr(p);
      n->op = 1; // comprehension
      n->b = f;
      n->fl |= f->a->fl & NF_MUTS;
      need(p, TK_RB, "']'");
      return n;
    }
    if (p->t->k == TK_COLON) { // [value: count]
      p->t++;
      Node *f = node(p, N_FILL, t);
      f->a = x;
      f->b = parse_expr(p);
      f->fl = (x->fl | f->b->fl) & NF_MUTS;
      need(p, TK_RB, "']'");
      return f;
    }
    Node **tail = &x->next;
    while (eat(p, TK_COMMA)) {
      if (p->t->k == TK_RB) break;
      x = parse_expr(p);
      *tail = x;
      tail = &x->next;
      n->n++;
      n->fl |= x->fl & NF_MUTS;
    }
    need(p, TK_RB, "']'");
    return n;
  }
  case TK_LC: {
    p->t++;
    n = node(p, N_MAPLIT, t);
    Node **tail = &n->a;
    while (p->t->k != TK_RC) {
      Node *k = parse_expr(p);
      need(p, TK_COLON, "':' between key and value");
      Node *v = parse_expr(p);
      *tail = k;
      k->next = v;
      tail = &v->next;
      n->n++;
      n->fl |= (k->fl | v->fl) & NF_MUTS;
      if (!eat(p, TK_COMMA)) break;
    }
    need(p, TK_RC, "'}'");
    return n;
  }
  case TK_IF: return if_value(p);
  case TK_PICK: return parse_pick(p, true);
  default: parse_fail(p, "a value");
  }
}

static Node *postfix(Parser *p) {
  Node *n = primary(p);
  for (;;) {
    const Tok *t = p->t;
    if (t->k == TK_LP) {
      p->t++;
      Node *c = node(p, N_CALL, t);
      c->a = n;
      c->line = n->line;
      c->col = n->col;
      if (n->k == N_FIELD && !n->op && !n->sym->pure) { // a method may change its receiver
        c->fl |= NF_MUTS;
        changes(p, n->a);
      }
      n = args(p, c, TK_RP, "')' after the arguments");
    } else if (t->k == TK_LB) {
      p->t++;
      Node *lo = p->t->k == TK_DOTDOT ? NULL : parse_expr(p);
      if (p->t->k == TK_DOTDOT || p->t->k == TK_DOTDOTEQ) {
        Node *s = node(p, N_SLICE, p->t);
        if ((p->t++)->k == TK_DOTDOTEQ) s->fl |= NF_INCL;
        s->a = n;
        s->b = lo;
        if (p->t->k != TK_RB) s->c = parse_expr(p);
        s->fl |= (n->fl | (lo ? lo->fl : 0) | (s->c ? s->c->fl : 0)) & NF_MUTS;
        n = s;
      } else {
        Node *x = node(p, N_IDX, t);
        x->a = n;
        x->b = lo;
        x->fl = (n->fl | lo->fl) & NF_MUTS;
        n = x;
      }
      need(p, TK_RB, "']'");
    } else if (t->k == TK_DOT) {
      p->t++;
      if (p->t->k != TK_ID && p->t->k != TK_INT && p->t->k < TK_USE) parse_fail(p, "a name after '.'");
      Node *f = node(p, N_FIELD, p->t);
      if (p->t->k == TK_INT) {
        f->op = 1;
        f->i = (i64)p->t->u;
      } else
        f->sym = p->t->sym;
      p->t++;
      f->a = n;
      f->fl = n->fl & NF_MUTS;
      n = f;
    } else {
      return n;
    }
  }
}

static Node *unary(Parser *p) {
  const Tok *t = p->t;
  int k;
  switch (t->k) {
  case TK_SUB: k = N_NEG; break;
  case TK_TILDE: k = N_INV; break;
  case TK_COPY: k = N_COPY; break;
  case TK_BOX: k = N_BOX; break;
  default: return postfix(p);
  }
  p->t++;
  enter(p);
  Node *x = unary(p);
  leave(p);
  if (k == N_NEG && x->k == N_INT && !(x->fl & NF_BIG) && !x->op) {
    x->i = -x->i;
    x->col = t->col;
    return x;
  }
  if (k == N_NEG && x->k == N_INT && (x->fl & NF_BIG) && (u64)x->i == 1ull << 63) {
    x->fl &= (u16)~NF_BIG;
    return x;
  }
  if (k == N_NEG && x->k == N_FLT) {
    x->f = -x->f;
    return x;
  }
  Node *n = node(p, k, t);
  n->a = x;
  n->fl = x->fl & NF_MUTS;
  return n;
}

static const u8 PREC[TK_COUNT] = {
    [TK_MUL] = 9, [TK_DIV] = 9,  [TK_REM] = 9,  [TK_MULW] = 9, [TK_MULR] = 9, [TK_ADD] = 8,
    [TK_SUB] = 8, [TK_ADDW] = 8, [TK_SUBW] = 8, [TK_ADDR] = 8, [TK_SUBR] = 8, [TK_SHL] = 7,
    [TK_SHR] = 7, [TK_AND] = 6,  [TK_XOR] = 5,  [TK_OR] = 4,   [TK_EQ] = 3,   [TK_NE] = 3,
    [TK_LT] = 3,  [TK_LE] = 3,   [TK_GT] = 3,   [TK_GE] = 3,   [TK_IN] = 3};

static Node *binary(Parser *p, int min) {
  Node *l = unary(p);
  for (;;) {
    const Tok *t = p->t;
    int pr = PREC[t->k];
    if (pr < min || pr == 0) return l;
    if (t->k == TK_IN && p->depth & 0x10000) return l; // the 'in' of a for loop
    p->t++;
    enter(p);
    Node *r = binary(p, pr + 1);
    if (t->k == TK_IN && (p->t->k == TK_DOTDOT || p->t->k == TK_DOTDOTEQ)) { // x in a..b
      Node *g = node(p, N_RANGE, p->t);
      if ((p->t++)->k == TK_DOTDOTEQ) g->fl |= NF_INCL;
      g->a = r;
      g->b = binary(p, pr + 1);
      g->fl |= (r->fl | g->b->fl) & NF_MUTS;
      r = g;
    }
    leave(p);
    Node *n = node(p, t->k == TK_IN ? N_IN : N_BIN, t);
    n->op = t->k == TK_IN ? 0 : t->k;
    n->a = l;
    n->b = r;
    n->fl = (l->fl | r->fl) & NF_MUTS;
    if (pr == 3 && PREC[p->t->k] == 3) bad(p, p->t, "comparisons do not chain; join them with 'and'");
    l = n;
  }
}

static Node *not_expr(Parser *p) {
  if (p->t->k != TK_KNOT) return binary(p, 1);
  const Tok *t = p->t++;
  enter(p);
  Node *n = node(p, N_NOT, t);
  n->a = not_expr(p);
  leave(p);
  n->fl = n->a->fl & NF_MUTS;
  return n;
}

static Node *and_expr(Parser *p) {
  Node *l = not_expr(p);
  while (p->t->k == TK_KAND) {
    Node *n = node(p, N_ANDAND, p->t++);
    n->a = l;
    n->b = not_expr(p);
    n->fl = (l->fl | n->b->fl) & NF_MUTS;
    l = n;
  }
  return l;
}

Node *parse_expr(Parser *p) {
  enter(p);
  Node *l = and_expr(p);
  while (p->t->k == TK_KOR) {
    Node *n = node(p, N_OROR, p->t++);
    n->a = l;
    n->b = and_expr(p);
    n->fl = (l->fl | n->b->fl) & NF_MUTS;
    l = n;
  }
  leave(p);
  return l;
}

// ---------------------------------------------------------------- statements
static Node *statement(Parser *p);

static Node *statements(Parser *p) { // up to TK_DEDENT or TK_EOF
  Node *first = NULL, **tail = &first;
  while (p->t->k != TK_DEDENT && p->t->k != TK_EOF) {
    if (p->t->k == TK_INDENT) bad(p, p->t, "this line is indented for no reason");
    *tail = statement(p);
    tail = &(*tail)->next;
  }
  return first;
}

static Node *simple(Parser *p);

// The block after a header: indented lines, or one statement after ':' on the same line.
static Node *block(Parser *p) {
  enter(p);
  Node *b;
  if (eat(p, TK_COLON)) {
    b = simple(p);
    need(p, TK_NL, "the end of the line");
  } else {
    if (p->t->k != TK_NL) parse_fail(p, "':' or a new line");
    p->t++;
    if (p->t->k != TK_INDENT) parse_fail(p, "an indented block");
    p->t++;
    b = statements(p);
    need(p, TK_DEDENT, "the end of the block");
  }
  leave(p);
  return b;
}

// if and while accept a plain condition or `name := optional`
static Node *condition(Parser *p) {
  if (p->t->k == TK_ID && (p->t[1].k == TK_DECL || (p->t[1].k == TK_BANG && p->t[2].k == TK_DECL))) {
    Node *b = node(p, N_BIND, p->t);
    b->sym = p->t->sym;
    p->t++;
    if (eat(p, TK_BANG)) b->fl |= NF_BANG;
    p->t++;
    b->a = parse_expr(p);
    if (b->fl & NF_BANG) changes(p, b->a);
    return b;
  }
  return parse_expr(p);
}

static Node *if_stmt(Parser *p) {
  Node *n = node(p, N_IF, p->t++);
  n->a = condition(p);
  n->b = block(p);
  if (p->t->k == TK_ELIF)
    n->c = if_stmt(p);
  else if (eat(p, TK_ELSE)) {
    n->c = block(p);
    n->op = 1;
  } // op 1: c is a plain block, even an empty one
  return n;
}

// x in xs / i, x in xs / k, v in map / x! in xs / i in rev 0..n by 2
static void loop_head(Parser *p, Node *n) {
  if (p->t->k != TK_ID) parse_fail(p, "a name after 'for'");
  n->sym = (p->t++)->sym;
  if (eat(p, TK_BANG)) n->fl |= NF_BANG;
  if (eat(p, TK_COMMA)) {
    if (p->t->k != TK_ID) parse_fail(p, "a second name");
    Node *v = node(p, N_ID, p->t);
    v->sym = (p->t++)->sym;
    if (eat(p, TK_BANG)) v->fl |= NF_BANG;
    n->d = v;
  }
  need(p, TK_IN, "'in'");
  if (eat(p, TK_REV)) n->fl |= NF_REV;
  Node *a = parse_expr(p);
  if (p->t->k == TK_DOTDOT || p->t->k == TK_DOTDOTEQ) {
    Node *r = node(p, N_RANGE, p->t);
    if ((p->t++)->k == TK_DOTDOTEQ) r->fl |= NF_INCL;
    r->a = a;
    r->b = parse_expr(p);
    if (p->t->k == TK_ID && p->t->sym == S.by) {
      p->t++;
      r->c = parse_expr(p);
    }
    a = r;
  }
  if ((n->fl & NF_BANG) || (n->d && n->d->fl & NF_BANG)) changes(p, a);
  n->a = a;
}

static Node *for_stmt(Parser *p) {
  Node *n = node(p, N_FOR, p->t++);
  loop_head(p, n);
  n->b = block(p);
  return n;
}

static Node *pattern(Parser *p) {
  const Tok *t = p->t;
  Node *n = node(p, N_PAT, t);
  switch (t->k) {
  case TK_ELSE:
    p->t++;
    n->op = 0;
    return n; // anything
  case TK_NONE:
    p->t++;
    n->op = 1;
    return n;
  case TK_ID:
    n->sym = t->sym;
    p->t++;
    if (t->sym == S.under) {
      n->op = 0;
      return n;
    }
    n->op = 2; // variant, binding or constant
    n->b = node(p, N_ID, t);
    n->b->sym = t->sym;
    if (p->t->k == TK_DOT && p->t[1].k == TK_ID) {
      Node *f = node(p, N_FIELD, p->t + 1);
      f->a = n->b;
      f->sym = n->sym = p->t[1].sym;
      n->b = f;
      p->t += 2;
    }
    if (p->t->k == TK_DOTDOT || p->t->k == TK_DOTDOTEQ ||
        (p->t->k >= TK_ADD && p->t->k <= TK_SHR && p->t->k != TK_OR)) {
      p->t = (Tok *)t;
      goto value;
    }
    if (eat(p, TK_BANG)) n->fl |= NF_BANG;
    if (eat(p, TK_LP)) {
      n->op = 3; // variant with bindings
      Node **tail = &n->a;
      while (p->t->k != TK_RP) {
        if (p->t->k != TK_ID) parse_fail(p, "a name");
        Node *b = node(p, N_ID, p->t);
        b->sym = (p->t++)->sym;
        if (eat(p, TK_BANG)) b->fl |= NF_BANG;
        *tail = b;
        tail = &b->next;
        n->n++;
        if (!eat(p, TK_COMMA)) break;
      }
      need(p, TK_RP, "')'");
    }
    return n;
  default:
  value:
    n->op = 4;           // value or range
    n->a = binary(p, 5); // stops before '|', which separates patterns
    if (p->t->k == TK_DOTDOT || p->t->k == TK_DOTDOTEQ) {
      if ((p->t++)->k == TK_DOTDOTEQ) n->fl |= NF_INCL;
      n->b = binary(p, 5);
      n->op = 5;
    }
    return n;
  }
}

static Node *parse_pick(Parser *p, bool expr) {
  Node *n = node(p, expr ? N_PICKX : N_PICK, p->t++);
  n->a = parse_expr(p);
  n->fl = n->a->fl & NF_MUTS;
  need(p, TK_NL, "a new line after the picked value");
  if (p->t->k != TK_INDENT) parse_fail(p, "indented cases");
  p->t++;
  Node **tail = &n->b;
  while (p->t->k != TK_DEDENT) {
    Node *arm = node(p, N_ARM, p->t);
    Node **pt = &arm->a;
    do {
      *pt = pattern(p);
      if ((*pt)->fl & NF_BANG) changes(p, n->a);
      for (Node *b = (*pt)->a; b && (*pt)->op == 3; b = b->next)
        if (b->fl & NF_BANG) changes(p, n->a);
      pt = &(*pt)->next;
    } while (eat(p, TK_OR));
    if (eat(p, TK_IF)) arm->c = parse_expr(p);
    if (expr) {
      need(p, TK_COLON, "':' and a value");
      arm->b = parse_expr(p);
      if (arm->b->k != N_PICKX)
        need(p, TK_NL, "the end of the line");
      else
        eat(p, TK_NL);
      n->fl |= arm->b->fl & NF_MUTS;
    } else {
      arm->b = block(p);
    }
    *tail = arm;
    tail = &arm->next;
    n->n++;
  }
  p->t++; // dedent
  if (expr) {
    p->t--;
    p->t[0].k = TK_NL;
  } // the statement that holds the pick ends here
  return n;
}

static Node *one_or_tuple(Parser *p) {
  const Tok *t = p->t;
  Node *x = parse_expr(p);
  if (p->t->k != TK_COMMA) return x;
  Node *tp = node(p, N_TUPLE, t);
  tp->a = x;
  tp->n = 1;
  tp->fl = x->fl & NF_MUTS;
  Node **tail = &x->next;
  while (eat(p, TK_COMMA)) {
    x = parse_expr(p);
    *tail = x;
    tail = &x->next;
    tp->n++;
    tp->fl |= x->fl & NF_MUTS;
  }
  return tp;
}

static Node *simple(Parser *p) { // a statement without its line end
  const Tok *t = p->t;
  Node *n;
  switch (t->k) {
  case TK_RET:
    p->t++;
    n = node(p, N_RET, t);
    if (p->t->k != TK_NL) n->a = one_or_tuple(p);
    return n;
  case TK_BREAK: p->t++; return node(p, N_BREAK, t);
  case TK_CONTINUE: p->t++; return node(p, N_CONTINUE, t);
  case TK_SAY:
  case TK_PUT:
    p->t++;
    n = node(p, N_SAY, t);
    if (t->k == TK_SAY) n->fl |= NF_NL;
    if (p->t->k != TK_NL) n->a = parse_expr(p);
    return n;
  case TK_CHECK:
    p->t++;
    n = node(p, N_CHECK, t);
    n->a = parse_expr(p);
    if (eat(p, TK_COMMA)) n->b = parse_expr(p);
    return n;
  case TK_IF:
  case TK_WHILE:
  case TK_FOR: bad(p, t, "this statement needs its own line");
  default: break;
  }
  if (t->k == TK_ID && t[1].k == TK_COLON) { // name: type = value
    n = node(p, N_LET, t);
    n->sym = t->sym;
    p->t += 2;
    n->b = parse_type(p);
    need(p, TK_ASSIGN, "'=' and a starting value");
    n->a = parse_expr(p);
    return n;
  }
  Node *l = one_or_tuple(p);
  if (p->t->k == TK_COLON && l->k == N_TUPLE) { // a, b: type = x, y
    n = node(p, N_LETT, t);
    n->b = l->a;
    n->n = l->n;
    for (Node *x = l->a; x; x = x->next)
      if (x->k != N_ID) fail_at(p->d, p->m, x->line, x->col, "only names can stand before ':'");
    p->t++;
    n->c = parse_type(p);
    need(p, TK_ASSIGN, "'=' and the starting values");
    n->a = one_or_tuple(p);
    return n;
  }
  if (p->t->k == TK_DECL) {
    p->t++;
    if (l->k == N_TUPLE) {
      n = node(p, N_LETT, t);
      n->b = l->a;
      n->n = l->n;
      for (Node *x = l->a; x; x = x->next)
        if (x->k != N_ID) fail_at(p->d, p->m, x->line, x->col, "only names can stand before ':='");
      n->a = one_or_tuple(p);
      return n;
    }
    if (l->k != N_ID) fail_at(p->d, p->m, l->line, l->col, "only a name can stand before ':='");
    n = node(p, N_LET, t);
    n->sym = l->sym;
    n->a = one_or_tuple(p);
    if (p->t->k == TK_ELSE) { // v := maybe else <leave>
      p->t++;
      n->op = 1;
      n->c = simple(p);
    }
    return n;
  }
  if (p->t->k == TK_ASSIGN) {
    p->t++;
    n = node(p, l->k == N_TUPLE ? N_SETT : N_SET, t);
    n->a = l;
    if (l->k == N_TUPLE)
      for (Node *x = l->a; x; x = x->next) changes(p, x);
    else
      changes(p, l);
    n->b = one_or_tuple(p);
    return n;
  }
  if (p->t->k >= TK_ADD_A && p->t->k <= TK_SHR_A) {
    n = node(p, N_SET, p->t);
    n->op = (u8)(p->t->k - TK_ADD_A + TK_ADD);
    changes(p, l);
    p->t++;
    n->a = l;
    n->b = parse_expr(p);
    return n;
  }
  if (l->k != N_CALL && l->k != N_PICKX)
    fail_at(p->d, p->m, l->line, l->col, "this value is computed and then thrown away");
  n = node(p, N_EXPR, t);
  n->a = l;
  return n;
}

static Node *statement(Parser *p) {
  Node *n;
  switch (p->t->k) {
  case TK_IF: return if_stmt(p);
  case TK_WHILE:
    n = node(p, N_WHILE, p->t++);
    n->a = condition(p);
    n->b = block(p);
    return n;
  case TK_FOR: return for_stmt(p);
  case TK_PICK: return parse_pick(p, false);
  case TK_FUN:
  case TK_REC:
  case TK_KIND:
  case TK_CONST:
  case TK_USE:
  case TK_TEST: bad(p, p->t, "declarations start at the left edge of the file");
  case TK_ELSE:
  case TK_ELIF: bad(p, p->t, "there is no 'if' for this branch");
  default:
    n = simple(p);
    if (p->t->k == TK_DEDENT || p->t->k == TK_EOF) return n; // after a pick expression
    need(p, TK_NL, "the end of the line");
    return n;
  }
}

Node *parse_body(Parser *p) {
  Node *b = statements(p);
  if (p->t->k != TK_EOF) parse_fail(p, "a statement");
  return b;
}

// What follows a function header: "= expression", ": statement", or an indented block.
Node *parse_fun_body(Parser *p, bool *is_expr) {
  *is_expr = false;
  if (eat(p, TK_ASSIGN)) {
    *is_expr = true;
    Node *r = node(p, N_RET, p->t);
    r->a = parse_expr(p);
    r->op = 1;
    if (p->t->k == TK_NL) p->t++;
    if (p->t->k != TK_EOF) parse_fail(p, "the end of the function");
    return r;
  }
  Node *b;
  if (eat(p, TK_INDENT)) { // the header's line end is not part of the body's text
    b = statements(p);
    need(p, TK_DEDENT, "the end of the block");
  } else {
    if (p->t->k != TK_COLON) parse_fail(p, "an indented block");
    b = block(p);
  }
  if (p->t->k != TK_EOF) parse_fail(p, "the end of the function");
  return b;
}
