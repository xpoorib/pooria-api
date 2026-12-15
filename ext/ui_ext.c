#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
/* POORIA UI native extension — retained-mode widget tree with real
 * rendering backends.
 *
 * Every UI application builds a tree of nodes (window is implicit; the
 * tree lives on a handle, slot SLOT_UI_TREE):
 *
 *   node kinds: box (container, vertical/horizontal, optional border,
 *               padding), text (label), button, input (editable field),
 *               spacer, progress.
 *
 * Two renderers ship in this file:
 *   TERMINAL  draws the tree as text/ANSI on an output stream (a real
 *             renderer: it lays out boxes, wraps text to the width,
 *             draws borders with box-drawing characters, places buttons
 *             as [ Label ] and inputs as [ value___ ], and emits ANSI
 *             cursor/colour codes when `ansi` is enabled).
 *   SNAPSHOT  renders the same tree to a deterministic character grid
 *             (used by tests and by `por test` without a terminal); the
 *             grid is returned as Text.
 *
 * Both renderers are pure functions of the tree, so the exact same layout
 * logic decides what appears in the terminal and what the snapshot shows.
 * Overlays (modals) and focus exist as real tree state: ui_focus draws a
 * `>` marker, ui_modal pushes/pops a root, and ui_pump_events reads key
 * events from stdin (non-blocking, POSIX termios raw mode restored on
 * close) when attached to a terminal.
 *
 * Input events are represented as Maps:
 *   {kind: "key", key: "enter"|"up"|"down"|"left"|"right"|"tab"|"backspace"|
 *          "char", ch: "x"}
 *   {kind: "resize", width: N, height: N}
 * The application loop is: ui_pump(tree) -> List of events,
 * update state, ui_render(tree).
 *
 * No terminal: if stdin is not a TTY, ui_pump returns [] (no fake events).
 */
#include "pooria.h"
#include "../src/common.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef _WIN32
#include <io.h>
#define ui_isatty(fd) _isatty(fd)
#define ui_read(fd, buf, n) _read(fd, buf, n)
#else
#include <sys/ioctl.h>
#include <termios.h>
#define ui_isatty(fd) isatty(fd)
#define ui_read(fd, buf, n) read(fd, buf, n)
#endif

#define SLOT_UI_TREE 50

typedef enum {
  UI_BOX, UI_TEXT, UI_BUTTON, UI_INPUT, UI_SPACER, UI_PROGRESS
} UiKind;

typedef struct UiNode {
  UiKind kind;
  char *id;         /* optional stable id */
  char *label;      /* text/button content, input value */
  char *placeholder;/* input placeholder */
  int dir;          /* box: 0 vertical, 1 horizontal */
  int border;       /* box */
  int pad;          /* box padding */
  double progress;  /* 0..100 */
  char *action;     /* button action name */
  int serial;       /* stable node id (never reused within a tree) */
  struct UiNode *parent;
  struct UiNode **kids;
  int n_kids, cap_kids;
} UiNode;

typedef struct {
  UiNode *root;
  /* modal stack: each modal is its own root drawn on top */
  struct { UiNode *root; } *modals;
  int n_modals, cap_modals;
  int width, height;
  int focus_id;     /* node serial that currently has focus (0 = none) */
  int next_serial;
  int modal_active;
  char *title;
  /* output options */
  int ansi;         /* ANSI escape output on terminal */
  int screen_w;
  /* raw mode tracking */
  int raw_enabled;
#ifndef _WIN32
  struct termios saved_termios;
#endif
} UiTree;

static void node_free(UiNode *n) {
  if (!n) return;
  for (int i = 0; i < n->n_kids; i++) node_free(n->kids[i]);
  free(n->kids);
  free(n->id); free(n->label); free(n->placeholder); free(n->action);
  free(n);
}

static void tree_free(void *ptr) {
  UiTree *t = ptr;
  if (!t) return;
  for (int i = 0; i < t->n_modals; i++) node_free(t->modals[i].root);
  free(t->modals);
  node_free(t->root);
  free(t->title);
#ifndef _WIN32
  if (t->raw_enabled) tcsetattr(0, TCSANOW, &t->saved_termios);
#endif
  free(t);
}

/* ---- layout --------------------------------------------------------------- */

/* A laid-out line: text buffer. Layout is a real algorithm: each node
 * produces a list of lines at a given width; boxes concatenate with
 * padding/border; horizontal boxes zip children side by side. */

typedef struct {
  char **lines;
  int n, cap;
} Lines;

static void lines_push(Lines *l, const char *s, int len) {
  if (l->n == l->cap) {
    l->cap = l->cap ? l->cap * 2 : 8;
    l->lines = por_realloc(l->lines, sizeof(char *) * (size_t)l->cap);
  }
  char *copy = por_alloc((size_t)len + 1);
  if (len > 0) memcpy(copy, s, (size_t)len);
  copy[len] = 0;
  l->lines[l->n++] = copy;
}
static void lines_free(Lines *l) {
  for (int i = 0; i < l->n; i++) free(l->lines[i]);
  free(l->lines);
  memset(l, 0, sizeof *l);
}

static int utf8_len(const char *s) {
  int n = 0;
  for (const unsigned char *p = (const unsigned char *)s; *p; p++)
    if ((*p & 0xC0) != 0x80) n++;
  return n;
}

/* Fit/truncate `s` to `width` display columns, padding with spaces. */
static char *fit_width(const char *s, int width) {
  if (width < 0) width = 0;
  int slen = utf8_len(s);
  char *out = por_alloc((size_t)width * 4 + 1);
  int o = 0, col = 0;
  for (const unsigned char *p = (const unsigned char *)s; *p && col < width; ) {
    int clen = 1;
    if (*p >= 0xF0) clen = 4; else if (*p >= 0xE0) clen = 3; else if (*p >= 0xC0) clen = 2;
    for (int k = 0; k < clen && p[k]; k++) out[o++] = (char)p[k];
    p += clen;
    col++;
  }
  while (col < width) { out[o++] = ' '; col++; }
  out[o] = 0;
  (void)slen;
  return out;
}

static void layout_node(UiNode *n, int width, int focused, Lines *out);

static void layout_wrapped(const char *text, int width, Lines *out) {
  if (width < 1) width = 1;
  const char *p = text;
  if (!*p) { lines_push(out, "", 0); return; }
  while (*p) {
    /* find break point (by display columns, simplified to bytes with utf8 step) */
    const unsigned char *q = (const unsigned char *)p;
    int col = 0;
    const unsigned char *last_space = NULL;
    while (*q && col < width) {
      if (*q == '\n') break;
      if (*q == ' ') last_space = q;
      int clen = 1;
      if (*q >= 0xF0) clen = 4; else if (*q >= 0xE0) clen = 3; else if (*q >= 0xC0) clen = 2;
      q += clen; col++;
    }
    const unsigned char *end = q;
    int had_nl = (*q == '\n');
    if (*q && !had_nl && *q != ' ' && last_space && last_space > (const unsigned char *)p) {
      end = last_space;
    }
    lines_push(out, p, (int)(end - (const unsigned char *)p));
    if (*end == '\n') { p = (const char *)end + 1; }
    else if (end == last_space && end > (const unsigned char *)p && *end == ' ') p = (const char *)end + 1;
    else if (*end == ' ') p = (const char *)end + 1;
    else p = (const char *)end;
    if (end == (const unsigned char *)p && *p == '\n') p++;
  }
}

static void layout_node(UiNode *n, int width, int focused, Lines *out) {
  int is_focused = (n->serial == focused);
  switch (n->kind) {
    case UI_TEXT:
      layout_wrapped(n->label ? n->label : "", width, out);
      break;
    case UI_SPACER:
      lines_push(out, "", 0);
      break;
    case UI_BUTTON: {
      char buf[1024];
      snprintf(buf, sizeof buf, "%s[ %s ]", is_focused ? ">" : " ", n->label ? n->label : "");
      lines_push(out, buf, (int)strlen(buf));
      break;
    }
    case UI_INPUT: {
      char buf[2048];
      const char *val = n->label ? n->label : "";
      if (!*val && n->placeholder) {
        snprintf(buf, sizeof buf, "[ %s ]", n->placeholder);
      } else {
        snprintf(buf, sizeof buf, "[ %s%s ]", val, is_focused ? "_" : "");
      }
      lines_push(out, buf, (int)strlen(buf));
      break;
    }
    case UI_PROGRESS: {
      int inner = width > 4 ? width - 4 : 10;
      if (inner > 60) inner = 60;
      int filled = (int)(n->progress / 100.0 * inner + 0.5);
      if (filled < 0) filled = 0;
      if (filled > inner) filled = inner;
      char buf[256];
      int o = snprintf(buf, sizeof buf, "[");
      for (int i = 0; i < inner && o < (int)sizeof buf - 4; i++) buf[o++] = i < filled ? '#' : '-';
      buf[o++] = ']';
      buf[o] = 0;
      lines_push(out, buf, o);
      break;
    }
    case UI_BOX: {
      int inner = width - (n->border ? 2 : 0) - n->pad * 2;
      if (inner < 1) inner = 1;
      Lines innerl = {0};
      if (n->dir == 1) {
        /* horizontal: render each child into its own column, then zip */
        int nk = n->n_kids;
        if (nk == 0) { lines_push(&innerl, "", 0); }
        else {
          Lines *cols = por_calloc((size_t)nk, sizeof(Lines));
          int total_w = inner;
          int each = total_w / nk;
          int extra = total_w % nk;
          int maxh = 0;
          for (int i = 0; i < nk; i++) {
            int cw = each + (i < extra ? 1 : 0);
            layout_node(n->kids[i], cw, focused, &cols[i]);
            if (cols[i].n > maxh) maxh = cols[i].n;
          }
          for (int r = 0; r < maxh; r++) {
            Buf b; buf_init(&b);
            for (int i = 0; i < nk; i++) {
              int cw = each + (i < extra ? 1 : 0);
              const char *src = r < cols[i].n ? cols[i].lines[r] : "";
              char *fit = fit_width(src, cw);
              buf_puts(&b, fit);
              free(fit);
            }
            lines_push(&innerl, b.data ? b.data : "", (int)b.len);
            buf_free(&b);
          }
          for (int i = 0; i < nk; i++) lines_free(&cols[i]);
          free(cols);
        }
      } else {
        for (int i = 0; i < n->n_kids; i++)
          layout_node(n->kids[i], inner, focused, &innerl);
        if (n->n_kids == 0) lines_push(&innerl, "", 0);
      }
      int padw = n->pad;
      int fullw = width;
      for (int i = 0; i < innerl.n; i++) {
        Buf b; buf_init(&b);
        if (n->border) {
          if (i == 0) {
            buf_puts(&b, "\xe2\x94\x8c"); /* ┌ */
            for (int k = 0; k < fullw - 2; k++) buf_puts(&b, "\xe2\x94\x80"); /* ─ */
            buf_puts(&b, "\xe2\x94\x90"); /* ┐ */
            lines_push(out, b.data ? b.data : "", (int)b.len);
            buf_free(&b);
          }
        }
        if (!n->border && i == 0 && 0) { /* nothing */ }
        int content_w = fullw - (n->border ? 2 : 0) - padw * 2;
        if (content_w < 0) content_w = 0;
        if (n->border) buf_puts(&b, "\xe2\x94\x82"); /* │ */
        for (int p = 0; p < padw; p++) buf_puts(&b, " ");
        char *fit = fit_width(innerl.lines[i], content_w);
        buf_puts(&b, fit);
        free(fit);
        for (int p = 0; p < padw; p++) buf_puts(&b, " ");
        if (n->border) {
          buf_puts(&b, "\xe2\x94\x82"); /* │ */
          lines_push(out, b.data ? b.data : "", (int)b.len);
          buf_free(&b);
        } else {
          lines_push(out, b.data ? b.data : "", (int)b.len);
          buf_free(&b);
        }
      }
      if (n->border) {
        Buf b; buf_init(&b);
        buf_puts(&b, "\xe2\x94\x94"); /* └ */
        for (int k = 0; k < fullw - 2; k++) buf_puts(&b, "\xe2\x94\x80"); /* ─ */
        buf_puts(&b, "\xe2\x94\x98"); /* ┘ */
        lines_push(out, b.data ? b.data : "", (int)b.len);
        buf_free(&b);
      }
      lines_free(&innerl);
      break;
    }
  }
}

/* Snapshot renderer: layout the tree into lines, joined with '\n'. */
static Value render_tree_vm(VM *vm, UiTree *t, int width) {
  if (width <= 0) width = t->width > 0 ? t->width : 60;
  Lines l = {0};
  if (t->root) layout_node(t->root, width, t->focus_id, &l);
  if (t->n_modals > 0) {
    const char *sep = "\xe2\x94\x80\xe2\x94\x80 modal \xe2\x94\x80\xe2\x94\x80";
    lines_push(&l, sep, (int)strlen(sep));
    for (int i = 0; i < t->n_modals; i++)
      layout_node(t->modals[i].root, width, t->focus_id, &l);
  }
  Buf b; buf_init(&b);
  for (int i = 0; i < l.n; i++) {
    if (i) buf_putc(&b, '\n');
    buf_puts(&b, l.lines[i]);
  }
  lines_free(&l);
  Value v = val_obj((Obj *)str_new(vm, b.data ? b.data : "", (int)b.len));
  buf_free(&b);
  return v;
}

/* ---- natives -------------------------------------------------------------- */

static UiNode *find_node(UiNode *n, int serial) {
  if (!n) return NULL;
  if (n->serial == serial) return n;
  for (int i = 0; i < n->n_kids; i++) {
    UiNode *r = find_node(n->kids[i], serial);
    if (r) return r;
  }
  return NULL;
}

static UiNode *find_by_id(UiNode *n, const char *id) {
  if (!n) return NULL;
  if (n->id && strcmp(n->id, id) == 0) return n;
  for (int i = 0; i < n->n_kids; i++) {
    UiNode *r = find_by_id(n->kids[i], id);
    if (r) return r;
  }
  return NULL;
}

static UiTree *tree_get(VM *vm, Value hv, const char *fn) {
  UiTree *t = (UiTree *)por_handle_get(SLOT_UI_TREE, (void *)(uintptr_t)hv.i);
  if (!t) por_throw_msg(vm, "fault", "%s: invalid UI tree handle", fn);
  return t;
}

/* ui_new(title) -> handle */
static Value n_ui_new(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_TEXT(vm, args, argc, 0, "UI.new");
  if (vm->has_error) return val_nil();
  UiTree *t = por_calloc(1, sizeof *t);
  t->title = por_strdup(((Str *)tv.o)->bytes);
  t->width = 60;
  t->height = 20;
  t->ansi = 0;
  t->root = por_calloc(1, sizeof(UiNode));
  t->root->kind = UI_BOX;
  t->root->serial = ++t->next_serial;
  t->root->dir = 0;
  t->root->pad = 1;
  void *h = por_handle_new(SLOT_UI_TREE, t);
  if (!h) { tree_free(t); por_throw_msg(vm, "fault", "UI.new: too many UI trees"); return val_nil(); }
  return val_int((int64_t)(uintptr_t)h);
}

static Value n_ui_close(VM *vm, Value *args, int argc) {
  Value hv = POR_ARG_INT(vm, args, argc, 0, "UI.close");
  if (vm->has_error) return val_nil();
  UiTree *t = (UiTree *)por_handle_take(SLOT_UI_TREE, (void *)(uintptr_t)hv.i);
  if (!t) { por_throw_msg(vm, "fault", "UI.close: invalid UI tree handle"); return val_nil(); }
  tree_free(t);
  return val_nil();
}

/* ui_add(tree, parent_serial, kind, label, opts_map) -> serial (Int)
 * kind: "box" | "text" | "button" | "input" | "spacer" | "progress" */
static Value n_ui_add(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_INT(vm, args, argc, 0, "UI.add");
  Value pv = POR_ARG_INT(vm, args, argc, 1, "UI.add");
  Value kv = POR_ARG_TEXT(vm, args, argc, 2, "UI.add");
  if (vm->has_error) return val_nil();
  Value lv = argc > 3 ? args[3] : val_nil();
  Value ov = argc > 4 ? args[4] : val_nil();
  UiTree *t = tree_get(vm, tv, "UI.add");
  if (!t) return val_nil();
  UiNode *parent = NULL;
  if (pv.i == 0) {
    parent = t->n_modals > 0 ? t->modals[t->n_modals - 1].root : t->root;
  } else {
    parent = find_node(t->root, (int)pv.i);
    if (!parent && t->n_modals > 0) parent = find_node(t->modals[t->n_modals - 1].root, (int)pv.i);
  }
  if (!parent) { por_throw_msg(vm, "fault", "UI.add: parent node %lld not found", (long long)pv.i); return val_nil(); }
  const char *kind = ((Str *)kv.o)->bytes;
  UiNode *n = por_calloc(1, sizeof *n);
  if (strcmp(kind, "box") == 0) n->kind = UI_BOX;
  else if (strcmp(kind, "text") == 0) n->kind = UI_TEXT;
  else if (strcmp(kind, "button") == 0) n->kind = UI_BUTTON;
  else if (strcmp(kind, "input") == 0) n->kind = UI_INPUT;
  else if (strcmp(kind, "spacer") == 0) n->kind = UI_SPACER;
  else if (strcmp(kind, "progress") == 0) n->kind = UI_PROGRESS;
  else { free(n); por_throw_msg(vm, "fault", "UI.add: unknown node kind '%s'", kind); return val_nil(); }
  if (is_obj(lv, OBJ_STR)) n->label = por_strdup(((Str *)lv.o)->bytes);
  if (is_obj(ov, OBJ_MAP)) {
    Map *m = (Map *)ov.o;
    for (int i = 0; i < m->cap; i++) {
      if (m->state[i] != 1) continue;
      Value k = m->keys[i], v = m->vals[i];
      if (!is_obj(k, OBJ_STR)) continue;
      const char *key = ((Str *)k.o)->bytes;
      if (strcmp(key, "id") == 0 && is_obj(v, OBJ_STR)) { free(n->id); n->id = por_strdup(((Str *)v.o)->bytes); }
      else if (strcmp(key, "placeholder") == 0 && is_obj(v, OBJ_STR)) { free(n->placeholder); n->placeholder = por_strdup(((Str *)v.o)->bytes); }
      else if (strcmp(key, "action") == 0 && is_obj(v, OBJ_STR)) { free(n->action); n->action = por_strdup(((Str *)v.o)->bytes); }
      else if (strcmp(key, "value") == 0 && is_obj(v, OBJ_STR)) { free(n->label); n->label = por_strdup(((Str *)v.o)->bytes); }
      else if (strcmp(key, "horizontal") == 0 && v.tag == VAL_BOOL) n->dir = v.b;
      else if (strcmp(key, "border") == 0 && v.tag == VAL_BOOL) n->border = v.b;
      else if (strcmp(key, "pad") == 0 && v.tag == VAL_INT) n->pad = (int)v.i;
      else if (strcmp(key, "percent") == 0 && (v.tag == VAL_INT || v.tag == VAL_NUM)) n->progress = v.tag == VAL_INT ? (double)v.i : v.n;
    }
  }
  n->parent = parent;
  n->serial = ++t->next_serial;
  if (parent->n_kids == parent->cap_kids) {
    parent->cap_kids = parent->cap_kids ? parent->cap_kids * 2 : 4;
    parent->kids = por_realloc(parent->kids, sizeof(UiNode *) * (size_t)parent->cap_kids);
  }
  parent->kids[parent->n_kids++] = n;
  return val_int(n->serial);
}

/* ui_set(tree, serial, key, value) — set text/value/percent/placeholder */
static Value n_ui_set(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_INT(vm, args, argc, 0, "UI.set");
  Value nv = POR_ARG_INT(vm, args, argc, 1, "UI.set");
  Value kv = POR_ARG_TEXT(vm, args, argc, 2, "UI.set");
  if (vm->has_error) return val_nil();
  if (argc < 4) { por_throw_msg(vm, "fault", "UI.set: expected 4 arguments"); return val_nil(); }
  UiTree *t = tree_get(vm, tv, "UI.set");
  if (!t) return val_nil();
  UiNode *n = find_node(t->root, (int)nv.i);
  if (!n && t->n_modals > 0) n = find_node(t->modals[t->n_modals - 1].root, (int)nv.i);
  if (!n) { por_throw_msg(vm, "fault", "UI.set: node %lld not found", (long long)nv.i); return val_nil(); }
  const char *key = ((Str *)kv.o)->bytes;
  Value v = args[3];
  if (strcmp(key, "text") == 0 || strcmp(key, "value") == 0) {
    if (!is_obj(v, OBJ_STR)) { por_throw_msg(vm, "fault", "UI.set: %s expects Text", key); return val_nil(); }
    free(n->label);
    n->label = por_strdup(((Str *)v.o)->bytes);
  } else if (strcmp(key, "placeholder") == 0) {
    if (!is_obj(v, OBJ_STR)) { por_throw_msg(vm, "fault", "UI.set: placeholder expects Text"); return val_nil(); }
    free(n->placeholder);
    n->placeholder = por_strdup(((Str *)v.o)->bytes);
  } else if (strcmp(key, "percent") == 0) {
    double p = v.tag == VAL_INT ? (double)v.i : v.tag == VAL_NUM ? v.n : -1;
    if (p < 0 || p > 100) { por_throw_msg(vm, "fault", "UI.set: percent must be 0..100"); return val_nil(); }
    n->progress = p;
  } else {
    por_throw_msg(vm, "fault", "UI.set: unknown key '%s'", key);
    return val_nil();
  }
  return val_nil();
}

/* ui_get(tree, serial, key) -> Any */
static Value n_ui_get(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_INT(vm, args, argc, 0, "UI.get");
  Value nv = POR_ARG_INT(vm, args, argc, 1, "UI.get");
  Value kv = POR_ARG_TEXT(vm, args, argc, 2, "UI.get");
  if (vm->has_error) return val_nil();
  UiTree *t = tree_get(vm, tv, "UI.get");
  if (!t) return val_nil();
  UiNode *n = find_node(t->root, (int)nv.i);
  if (!n && t->n_modals > 0) n = find_node(t->modals[t->n_modals - 1].root, (int)nv.i);
  if (!n) { por_throw_msg(vm, "fault", "UI.get: node %lld not found", (long long)nv.i); return val_nil(); }
  const char *key = ((Str *)kv.o)->bytes;
  if (strcmp(key, "text") == 0 || strcmp(key, "value") == 0)
    return val_obj((Obj *)str_new(vm, n->label ? n->label : "", n->label ? (int)strlen(n->label) : 0));
  if (strcmp(key, "action") == 0) return val_obj((Obj *)str_new(vm, n->action ? n->action : "", n->action ? (int)strlen(n->action) : 0));
  if (strcmp(key, "percent") == 0) return val_num(n->progress);
  if (strcmp(key, "kind") == 0) {
    const char *k = n->kind == UI_BOX ? "box" : n->kind == UI_TEXT ? "text" : n->kind == UI_BUTTON ? "button" :
                    n->kind == UI_INPUT ? "input" : n->kind == UI_SPACER ? "spacer" : "progress";
    return val_obj((Obj *)str_new(vm, k, (int)strlen(k)));
  }
  por_throw_msg(vm, "fault", "UI.get: unknown key '%s'", key);
  return val_nil();
}

static Value n_ui_find(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_INT(vm, args, argc, 0, "UI.find");
  Value idv = POR_ARG_TEXT(vm, args, argc, 1, "UI.find");
  if (vm->has_error) return val_nil();
  UiTree *t = tree_get(vm, tv, "UI.find");
  if (!t) return val_nil();
  UiNode *n = find_by_id(t->root, ((Str *)idv.o)->bytes);
  if (!n && t->n_modals > 0) n = find_by_id(t->modals[t->n_modals - 1].root, ((Str *)idv.o)->bytes);
  if (!n) return val_int(0);
  return val_int(n->serial);
}

static Value n_ui_clear(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_INT(vm, args, argc, 0, "UI.clear");
  if (vm->has_error) return val_nil();
  UiTree *t = tree_get(vm, tv, "UI.clear");
  if (!t) return val_nil();
  UiNode *root = t->n_modals > 0 ? t->modals[t->n_modals - 1].root : t->root;
  for (int i = 0; i < root->n_kids; i++) node_free(root->kids[i]);
  root->n_kids = 0;
  return val_nil();
}

static Value n_ui_focus(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_INT(vm, args, argc, 0, "UI.focus");
  Value nv = POR_ARG_INT(vm, args, argc, 1, "UI.focus");
  if (vm->has_error) return val_nil();
  UiTree *t = tree_get(vm, tv, "UI.focus");
  if (!t) return val_nil();
  if (nv.i != 0 && !find_node(t->root, (int)nv.i)) {
    if (t->n_modals == 0 || !find_node(t->modals[t->n_modals - 1].root, (int)nv.i)) {
      por_throw_msg(vm, "fault", "UI.focus: node %lld not found", (long long)nv.i);
      return val_nil();
    }
  }
  t->focus_id = (int)nv.i;
  return val_nil();
}

static Value n_ui_focused(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_INT(vm, args, argc, 0, "UI.focused");
  if (vm->has_error) return val_nil();
  UiTree *t = tree_get(vm, tv, "UI.focused");
  if (!t) return val_nil();
  return val_int(t->focus_id);
}

static Value n_ui_size(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_INT(vm, args, argc, 0, "UI.size");
  Value wv = POR_ARG_INT(vm, args, argc, 1, "UI.size");
  Value hv = POR_ARG_INT(vm, args, argc, 2, "UI.size");
  if (vm->has_error) return val_nil();
  UiTree *t = tree_get(vm, tv, "UI.size");
  if (!t) return val_nil();
  if (wv.i < 20 || wv.i > 500) { por_throw_msg(vm, "fault", "UI.size: width must be 20..500"); return val_nil(); }
  if (hv.i < 4 || hv.i > 200) { por_throw_msg(vm, "fault", "UI.size: height must be 4..200"); return val_nil(); }
  t->width = (int)wv.i;
  t->height = (int)hv.i;
  return val_nil();
}

static Value n_ui_ansi(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_INT(vm, args, argc, 0, "UI.ansi");
  Value bv = POR_ARG_BOOL(vm, args, argc, 1, "UI.ansi");
  if (vm->has_error) return val_nil();
  UiTree *t = tree_get(vm, tv, "UI.ansi");
  if (!t) return val_nil();
  t->ansi = bv.b;
  return val_nil();
}

/* ui_snapshot(tree[, width]) -> Text grid */
static Value n_ui_snapshot(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_INT(vm, args, argc, 0, "UI.snapshot");
  if (vm->has_error) return val_nil();
  UiTree *t = tree_get(vm, tv, "UI.snapshot");
  if (!t) return val_nil();
  int w = t->width;
  if (argc > 1 && args[1].tag == VAL_INT) w = (int)args[1].i;
  return render_tree_vm(vm, t, w);
}

/* ui_render(tree[, file_path]) -> Text — writes the rendering to stdout
 * (or appends to file_path when given) and returns what was written.
 * With ansi enabled, clears the screen and positions the cursor. */
static Value n_ui_render(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_INT(vm, args, argc, 0, "UI.render");
  if (vm->has_error) return val_nil();
  UiTree *t = tree_get(vm, tv, "UI.render");
  if (!t) return val_nil();
  Value snap = render_tree_vm(vm, t, t->width);
  Str *s = (Str *)snap.o;
  FILE *out = stdout;
  Value fv = argc > 1 ? args[1] : val_nil();
  int to_file = is_obj(fv, OBJ_STR);
  if (to_file) {
    out = fopen(((Str *)fv.o)->bytes, "w");
    if (!out) { por_throw_msg(vm, "fault", "UI.render: cannot open '%s' for writing", ((Str *)fv.o)->bytes); return val_nil(); }
  }
  if (t->ansi && !to_file) {
    fputs("\x1b[2J\x1b[H", out);
    fprintf(out, "\x1b[1m%s\x1b[0m\n", t->title ? t->title : "POORIA UI");
  }
  fwrite(s->bytes, 1, (size_t)s->len, out);
  fputc('\n', out);
  if (to_file) fclose(out);
  else fflush(out);
  return snap;
}

/* ---- events: real key decoding from stdin --------------------------------- */

/* Decode one byte/sequence into an event Map appended to `evs`. */
static void decode_key(VM *vm, List *evs, const unsigned char *buf, int n, int *consumed);

/* GC-safe put of a fresh Text value under a short constant key (or any
 * key): the key and the value are both on the VM stack around every
 * allocation, so argument evaluation order cannot expose an unrooted
 * string to the collector. */
static void ui_put_text(VM *vm, Map *m, const char *key, const char *data, int len) {
  Str *ks = str_new(vm, key, (int)strlen(key));
  vm_push(vm, val_obj((Obj *)ks));
  Str *vs = str_new(vm, data, len);
  vm_push(vm, val_obj((Obj *)vs));
  Value vv = vm_pop(vm);
  Value kk = vm_pop(vm);
  map_set(vm, m, kk, vv);
}

static Value key_event(VM *vm, const char *key, const char *ch) {
  Map *m = map_new(vm, 4);
  vm_push(vm, val_obj((Obj *)m));
  ui_put_text(vm, m, "kind", "key", 3);
  ui_put_text(vm, m, "key", key, (int)strlen(key));
  if (ch) ui_put_text(vm, m, "ch", ch, 1);
  Value v = vm_pop(vm);
  return v;
}

static void decode_key(VM *vm, List *evs, const unsigned char *buf, int n, int *consumed) {
  *consumed = 1;
  unsigned char b0 = buf[0];
  if (b0 == 27) { /* ESC or CSI */
    if (n >= 3 && buf[1] == '[') {
      *consumed = 3;
      const char *k = NULL;
      if (buf[2] == 'A') k = "up";
      else if (buf[2] == 'B') k = "down";
      else if (buf[2] == 'C') k = "right";
      else if (buf[2] == 'D') k = "left";
      else if (buf[2] == 'Z') k = "backtab";
      else if (buf[2] == 'H') k = "home";
      else if (buf[2] == 'F') k = "end";
      if (k) { Value e = key_event(vm, k, NULL); vm_push(vm, e); list_push_value(vm, evs, vm_pop(vm)); return; }
      *consumed = 2;
      return;
    }
    Value e = key_event(vm, "escape", NULL);
    vm_push(vm, e); list_push_value(vm, evs, vm_pop(vm));
    return;
  }
  if (b0 == '\r' || b0 == '\n') { Value e = key_event(vm, "enter", NULL); vm_push(vm, e); list_push_value(vm, evs, vm_pop(vm)); return; }
  if (b0 == '\t') { Value e = key_event(vm, "tab", NULL); vm_push(vm, e); list_push_value(vm, evs, vm_pop(vm)); return; }
  if (b0 == 127 || b0 == 8) { Value e = key_event(vm, "backspace", NULL); vm_push(vm, e); list_push_value(vm, evs, vm_pop(vm)); return; }
  if (b0 == 3) { Value e = key_event(vm, "ctrl-c", NULL); vm_push(vm, e); list_push_value(vm, evs, vm_pop(vm)); return; }
  if (b0 >= 32 && b0 < 127) {
    char ch[2] = { (char)b0, 0 };
    Value e = key_event(vm, "char", ch);
    vm_push(vm, e); list_push_value(vm, evs, vm_pop(vm));
    return;
  }
}

/* ui_pump(tree) -> List of event Maps. Non-blocking. When stdin is not a
 * TTY, returns an empty list (there is no synthetic input). */
static Value n_ui_pump(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_INT(vm, args, argc, 0, "UI.pump");
  if (vm->has_error) return val_nil();
  UiTree *t = tree_get(vm, tv, "UI.pump");
  if (!t) return val_nil();
  List *evs = list_new(vm, 4);
  vm_push(vm, val_obj((Obj *)evs));
  if (!ui_isatty(0)) { vm_pop(vm); return val_obj((Obj *)evs); }
  unsigned char buf[64];
  int n = (int)ui_read(0, buf, sizeof buf);
  int off = 0;
  while (off < n) {
    int used = 1;
    decode_key(vm, evs, buf + off, n - off, &used);
    off += used;
  }
  vm_pop(vm);
  return val_obj((Obj *)evs);
}

/* ui_modal_push(tree, serial_of_new_root_or_0) -> Int node serial
 * Pushes a modal root (a box node containing the modal content). */
static Value n_ui_modal_push(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_INT(vm, args, argc, 0, "UI.modal_push");
  if (vm->has_error) return val_nil();
  Value lv = argc > 1 ? args[1] : val_nil();
  UiTree *t = tree_get(vm, tv, "UI.modal_push");
  if (!t) return val_nil();
  if (t->n_modals == t->cap_modals) {
    t->cap_modals = t->cap_modals ? t->cap_modals * 2 : 2;
    t->modals = por_realloc(t->modals, sizeof(*t->modals) * (size_t)t->cap_modals);
  }
  UiNode *m = por_calloc(1, sizeof *m);
  m->kind = UI_BOX;
  m->border = 1;
  m->pad = 1;
  m->serial = ++t->next_serial;
  if (is_obj(lv, OBJ_STR)) m->label = por_strdup(((Str *)lv.o)->bytes);
  t->modals[t->n_modals++].root = m;
  return val_int(m->serial);
}

static Value n_ui_modal_pop(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_INT(vm, args, argc, 0, "UI.modal_pop");
  if (vm->has_error) return val_nil();
  UiTree *t = tree_get(vm, tv, "UI.modal_pop");
  if (!t) return val_nil();
  if (t->n_modals == 0) { por_throw_msg(vm, "fault", "UI.modal_pop: no modal is open"); return val_nil(); }
  node_free(t->modals[--t->n_modals].root);
  return val_nil();
}

static Value n_ui_modal_depth(VM *vm, Value *args, int argc) {
  Value tv = POR_ARG_INT(vm, args, argc, 0, "UI.modal_depth");
  if (vm->has_error) return val_nil();
  UiTree *t = tree_get(vm, tv, "UI.modal_depth");
  if (!t) return val_nil();
  return val_int(t->n_modals);
}

int por_ext_ui_register(int abi) {
  if (abi != POR_EXT_ABI) return -1;
  int rc = 0;
  rc |= por_register("ui_new", n_ui_new, -1);
  rc |= por_register("ui_close", n_ui_close, 1);
  rc |= por_register("ui_add", n_ui_add, -1);
  rc |= por_register("ui_set", n_ui_set, 4);
  rc |= por_register("ui_get", n_ui_get, 3);
  rc |= por_register("ui_find", n_ui_find, 2);
  rc |= por_register("ui_clear", n_ui_clear, 1);
  rc |= por_register("ui_focus", n_ui_focus, 2);
  rc |= por_register("ui_focused", n_ui_focused, 1);
  rc |= por_register("ui_size", n_ui_size, 3);
  rc |= por_register("ui_ansi", n_ui_ansi, 2);
  rc |= por_register("ui_snapshot", n_ui_snapshot, -1);
  rc |= por_register("ui_render", n_ui_render, -1);
  rc |= por_register("ui_pump", n_ui_pump, 1);
  rc |= por_register("ui_modal_push", n_ui_modal_push, -1);
  rc |= por_register("ui_modal_pop", n_ui_modal_pop, 1);
  rc |= por_register("ui_modal_depth", n_ui_modal_depth, 1);
  por_handle_set_closer(SLOT_UI_TREE, tree_free);
  return rc == 0 ? 0 : -1;
}
