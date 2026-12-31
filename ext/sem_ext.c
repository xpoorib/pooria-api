/* ext/sem_ext.c — semantic-query native for the POORIA API service
 * (contract v2; see docs/API-SERVICE.md).
 *
 * ARCHITECTURE
 *   `sem_request(req as Text) as Text` takes a JSON request, maintains a
 *   small document store ({uri, version, text}), mirrors the synced
 *   documents into a private scratch directory so the compiler's normal
 *   `use` resolution finds them, and runs parse+sema analysis
 *   (cs_analyze_string) against the entry document. Queries are answered
 *   by src/semquery.c from the AST + sema annotations — never from text
 *   search and never "nearest declaration".
 *
 * INCREMENTAL ANALYSIS
 *   A CompileSession is reused while its fingerprint (entry uri + every
 *   document version) holds; any version change rebuilds the analysis.
 *   Identical requests are served from a small result cache. Both facts
 *   are reported in `analysis` so clients can see what happened.
 *
 * MULTI-FILE
 *   Every synced document is analyzed (entry first) into one session;
 *   quoted imports resolve among the synced documents through the
 *   scratch tree. Files outside the synced set must be synced too (the
 *   API service can do that from disk) — otherwise `use` reports its
 *   normal "cannot load module" error, which is surfaced honestly.
 *
 * THREADING
 *   The VM is single-threaded and every native runs to completion, so
 *   the static state below is safe.
 */

#include "pooria.h"

#include "compile.h"
#include "json.h"
#include "semquery.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define SEM_MKDIR(p) _mkdir(p)
#define SEM_GETPID() _getpid()
#else
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#define SEM_MKDIR(p) mkdir((p), 0777)
#define SEM_GETPID() getpid()
#endif

#define SEM_API 2
#define SEM_MAX_DOCS 128
#define SEM_RING 16
#define SEM_PATH_MAX 1200

typedef struct {
  char *uri;
  char *path;    /* scratch path == analysis key */
  long version;
  char *text;
} SemDoc;

typedef struct {
  char *key;     /* full request text */
  char *resp;    /* stored response JSON */
} SemRingEnt;

static SemDoc g_docs[SEM_MAX_DOCS];
static int g_ndocs;
static char g_root[1024];
static char g_scratch[1024];
static int g_scratch_ready;

static CompileSession g_cs;
static int g_cs_live;
static char g_fp[2048];       /* current session fingerprint */
static char g_last_fp[2048];  /* fingerprint the session was built for */
static SemRingEnt g_ring[SEM_RING];
static int g_ring_at;
static long g_nqueries, g_nrebuilds, g_ncache_hits;

/* ---- small helpers ---------------------------------------------------- */

static char *sem_strdup(const char *s) {
  size_t n = strlen(s);
  char *p = malloc(n + 1);
  if (!p) abort();
  memcpy(p, s, n + 1);
  return p;
}

static void sem_dirname(const char *path, char *out, size_t outsz) {
  const char *slash = strrchr(path, '/');
  if (!slash) {
    snprintf(out, outsz, ".");
    return;
  }
  size_t n = (size_t)(slash - path);
  if (n == 0) {
    snprintf(out, outsz, "/");
    return;
  }
  if (n >= outsz) n = outsz - 1;
  memcpy(out, path, n);
  out[n] = 0;
}

static int sem_mkdir_p(const char *path) {
  char buf[SEM_PATH_MAX];
  if (strlen(path) >= sizeof buf) return -1;
  snprintf(buf, sizeof buf, "%s", path);
  for (char *p = buf + 1; *p; p++) {
    if (*p == '/') {
      *p = 0;
      SEM_MKDIR(buf);
      *p = '/';
    }
  }
  SEM_MKDIR(buf);
  return 0;
}

static int sem_scratch_init(void) {
  if (g_scratch_ready) return 0;
  const char *tmp = getenv("TMPDIR");
  if (!tmp || !*tmp) tmp = getenv("TEMP");
  if (!tmp || !*tmp) tmp = getenv("TMP");
  if (!tmp || !*tmp) tmp = "/tmp";
  int n = snprintf(g_scratch, sizeof g_scratch, "%s/por-sem-%d", tmp,
                   (int)SEM_GETPID());
  if (n < 0 || (size_t)n >= sizeof g_scratch) return -1;
  if (sem_mkdir_p(g_scratch) != 0) return -1;
  g_scratch_ready = 1;
  return 0;
}

/* ---- document store --------------------------------------------------- */

static SemDoc *doc_find(const char *uri) {
  for (int i = 0; i < g_ndocs; i++)
    if (strcmp(g_docs[i].uri, uri) == 0) return &g_docs[i];
  return NULL;
}

/* Map a client uri to its scratch path (analysis key).
 *
 * The URI is untrusted input.  In particular, never allow a `..` path
 * segment to escape g_scratch: the compiler needs relative imports, but
 * the API must not turn a document URI into an arbitrary file write.
 * Return -1 for an unsafe or unrepresentable URI. */
static int uri_to_path(const char *uri, char *out, size_t outsz) {
  const char *p = uri;
  if (strncmp(p, "file://", 7) == 0) p += 7;
  const char *rel = p;
  size_t root_len = strlen(g_root);
  while (root_len > 0 &&
         (g_root[root_len - 1] == '/' || g_root[root_len - 1] == '\\'))
    root_len--;
  if (root_len > 0 && strncmp(p, g_root, root_len) == 0) {
    char boundary = p[root_len];
    if (boundary == '\0' || boundary == '/' || boundary == '\\')
      rel = p + root_len;
  }
  if (!*rel) rel = "untitled.pooria";
  while (*rel == '/' || *rel == '\\') rel++;

  /* Reject parent traversal in either portable or Windows separators.
   * Ordinary dots (including `.pooria` and legacy `.por` suffixes) remain untouched. */
  const char *segment = rel;
  for (const char *q = rel;; q++) {
    if (*q == '/' || *q == '\\' || *q == '\0') {
      if (q - segment == 2 && segment[0] == '.' && segment[1] == '.')
        return -1;
      if (*q == '\0') break;
      segment = q + 1;
    }
  }

  /* Sanitize drive letters / separators into portable file names.  Do
   * not silently truncate: truncation can make two documents collide. */
  char clean[900];
  size_t j = 0;
  for (size_t i = 0; rel[i]; i++) {
    if (j + 1 >= sizeof clean) return -1;
    clean[j++] = (rel[i] == ':' || rel[i] == '\\') ? '_' : rel[i];
  }
  clean[j] = 0;
  int n = snprintf(out, outsz, "%s/%s", g_scratch, clean);
  if (n < 0 || (size_t)n >= outsz || (size_t)n >= SEM_PATH_MAX) return -1;
  return 0;
}

static int write_scratch(const SemDoc *d) {
  char dir[SEM_PATH_MAX];
  if (!d || !d->path || !d->text || strlen(d->path) >= sizeof dir) return -1;
  sem_dirname(d->path, dir, sizeof dir);
  if (sem_mkdir_p(dir) != 0) return -1;
  FILE *f = fopen(d->path, "wb");
  if (!f) return -1;
  size_t len = strlen(d->text);
  int ok = fwrite(d->text, 1, len, f) == len;
  if (fclose(f) != 0) ok = 0;
  return ok ? 0 : -1;
}

/* ---- session fingerprint & analysis ----------------------------------- */

static void fp_bytes(unsigned long long *h, const void *data, size_t len) {
  const unsigned char *p = (const unsigned char *)data;
  for (size_t i = 0; i < len; i++) {
    *h ^= p[i];
    *h *= 1099511628211ULL;
  }
}

static void fp_u64(unsigned long long *h, unsigned long long value) {
  fp_bytes(h, &value, sizeof value);
}

static void fp_text(unsigned long long *h, const char *text) {
  if (!text) text = "";
  size_t len = strlen(text);
  /* Length prefixes keep field boundaries unambiguous. */
  fp_u64(h, (unsigned long long)len);
  fp_bytes(h, text, len);
}

static void build_fp(const char *entry_uri) {
  /* Hash every field into a fixed-size fingerprint.  A concatenated
   * string can truncate and silently omit later documents; those updates
   * must never reuse an older CompileSession.  Sorting makes the hash
   * independent of document insertion order. */
  SemDoc *sorted[SEM_MAX_DOCS];
  int n = g_ndocs;
  for (int i = 0; i < n; i++) sorted[i] = &g_docs[i];
  for (int i = 1; i < n; i++) {
    SemDoc *x = sorted[i];
    int j = i - 1;
    while (j >= 0 && strcmp(sorted[j]->uri, x->uri) > 0) {
      sorted[j + 1] = sorted[j];
      j--;
    }
    sorted[j + 1] = x;
  }
  unsigned long long h = 14695981039346656037ULL;
  fp_text(&h, entry_uri ? entry_uri : "");
  fp_u64(&h, (unsigned long long)n);
  for (int i = 0; i < n; i++) {
    fp_text(&h, sorted[i]->uri);
    fp_u64(&h, (unsigned long long)sorted[i]->version);
    fp_text(&h, sorted[i]->text ? sorted[i]->text : "");
  }
  snprintf(g_fp, sizeof g_fp, "%016llx", h);
}

static int module_loaded(CompileSession *cs, const char *path) {
  for (int i = 0; i < cs->modules.len; i++) {
    ModuleInfo *m = cs->modules.items[i];
    if (m->path && strcmp(m->path, path) == 0) return 1;
  }
  return 0;
}

static int analyze_all(const char *entry_uri, char *err, size_t errsz) {
  SemDoc *entry = doc_find(entry_uri);
  if (!entry) {
    snprintf(err, errsz, "document not synced: %s", entry_uri);
    return -1;
  }
  if (g_cs_live) {
    cs_free(&g_cs);
    g_cs_live = 0;
  }
  cs_init(&g_cs);
  g_cs_live = 1;

  /* entry first, then every other synced document (skipping modules
   * the imports already pulled in) */
  for (int pass = 0; pass < 2; pass++) {
    for (int i = 0; i < g_ndocs; i++) {
      SemDoc *d = &g_docs[i];
      int is_entry = (d == entry);
      if ((pass == 0) != is_entry) continue;
      if (module_loaded(&g_cs, d->path)) continue;
      char dir[SEM_PATH_MAX];
      sem_dirname(d->path, dir, sizeof dir);
      cs_analyze_string(&g_cs, d->path, d->text, dir);
    }
  }
  return 0;
}

/* ---- diagnostics / versions ------------------------------------------- */

static const char *path_to_uri(const char *path) {
  if (!path) return "";
  for (int i = 0; i < g_ndocs; i++)
    if (g_docs[i].path && strcmp(g_docs[i].path, path) == 0)
      return g_docs[i].uri;
  return path; /* unsynced dependency: its analysis key as honest pseudo-uri */
}

static void add_diagnostics(Json *root) {
  Json *arr = json_arr();
  for (int i = 0; i < g_cs.errs.len; i++) {
    Diag *dg = &g_cs.errs.items[i];
    Json *o = json_obj();
    json_obj_set(o, "uri", json_str(path_to_uri(dg->file)));
    json_obj_set(o, "line", json_num(dg->line > 0 ? dg->line - 1 : 0));
    json_obj_set(o, "col", json_num(dg->col > 0 ? dg->col - 1 : 0));
    json_obj_set(o, "message", json_str(dg->msg ? dg->msg : ""));
    json_arr_push(arr, o);
  }
  json_obj_set(root, "diagnostics", arr);
}

static void add_versions(Json *root) {
  Json *o = json_obj();
  for (int i = 0; i < g_ndocs; i++)
    json_obj_set(o, g_docs[i].uri, json_num((double)g_docs[i].version));
  json_obj_set(root, "versions", o);
}

/* ---- result cache ----------------------------------------------------- */

static char *ring_lookup(const char *key) {
  for (int i = 0; i < SEM_RING; i++)
    if (g_ring[i].key && strcmp(g_ring[i].key, key) == 0)
      return g_ring[i].resp;
  return NULL;
}

static void ring_store(const char *key, const char *resp) {
  SemRingEnt *e = &g_ring[g_ring_at];
  g_ring_at = (g_ring_at + 1) % SEM_RING;
  free(e->key);
  free(e->resp);
  e->key = sem_strdup(key);
  e->resp = sem_strdup(resp);
}

static void ring_clear(void) {
  for (int i = 0; i < SEM_RING; i++) {
    free(g_ring[i].key);
    free(g_ring[i].resp);
    g_ring[i].key = NULL;
    g_ring[i].resp = NULL;
  }
  g_ring_at = 0;
}

/* ---- request handling ------------------------------------------------- */

static Json *err_json(const char *op, const char *msg) {
  Json *o = json_obj();
  json_obj_set(o, "ok", json_bool(0));
  json_obj_set(o, "api", json_num(SEM_API));
  json_obj_set(o, "op", json_str(op ? op : ""));
  json_obj_set(o, "error", json_str(msg));
  return o;
}

/* Steal `key`'s value out of an object (so json_free of the container
 * does not free the stolen node). */
static Json *obj_steal(Json *o, const char *key) {
  if (!o || o->kind != JSON_OBJ) return NULL;
  for (int i = 0; i < o->u.obj.len; i++) {
    if (strcmp(o->u.obj.keys[i], key) == 0) {
      Json *v = o->u.obj.vals[i];
      o->u.obj.vals[i] = json_new(JSON_NULL);
      return v;
    }
  }
  return NULL;
}

static int update_error(char *err, size_t errsz, const char *message) {
  snprintf(err, errsz, "%s", message);
  return -1;
}

/* Validate the complete update before changing the document store.  The
 * POORIA routes provide friendly structural 422 responses; this native-side
 * validation also protects direct sem_request callers and unsafe paths. */
static int apply_doc_updates(Json *j, char *err, size_t errsz, int *changed) {
  *changed = 0;
  Json *docs = json_obj_get(j, "documents");
  if (docs) {
    if (docs->kind != JSON_ARR)
      return update_error(err, errsz, "documents must be an array");
    int prospective = g_ndocs;
    for (int i = 0; i < docs->u.arr.len; i++) {
      Json *d = docs->u.arr.items[i];
      if (!d || d->kind != JSON_OBJ)
        return update_error(err, errsz, "each document must be an object");
      const char *uri = json_get_str(d, "uri", NULL);
      const char *text = json_get_str(d, "text", NULL);
      if (!uri || !*uri || !text)
        return update_error(err, errsz, "document uri and text are required");
      Json *version = json_obj_get(d, "version");
      if (version && version->kind != JSON_NUM)
        return update_error(err, errsz, "document version must be a number");
      if (!doc_find(uri)) prospective++;
      if (prospective > SEM_MAX_DOCS)
        return update_error(err, errsz, "too many synced documents");
      size_t pathsz = strlen(uri) + strlen(g_scratch) + 64;
      char *path = malloc(pathsz);
      if (!path) return update_error(err, errsz, "out of memory");
      int rc = uri_to_path(uri, path, pathsz);
      free(path);
      if (rc != 0) {
        snprintf(err, errsz, "unsafe or too long document uri: %s", uri);
        return -1;
      }
    }
  }
  Json *rm = json_obj_get(j, "remove");
  if (rm) {
    if (rm->kind != JSON_ARR)
      return update_error(err, errsz, "remove must be an array");
    for (int i = 0; i < rm->u.arr.len; i++) {
      Json *e = rm->u.arr.items[i];
      if (!e || e->kind != JSON_STR || !e->u.str || !*e->u.str)
        return update_error(err, errsz, "remove entries must be non-empty strings");
    }
  }

  if (docs) {
    for (int i = 0; i < docs->u.arr.len; i++) {
      Json *d = docs->u.arr.items[i];
      const char *uri = json_get_str(d, "uri", NULL);
      const char *text = json_get_str(d, "text", NULL);
      Json *version_value = json_obj_get(d, "version");
      long version = version_value ? (long)json_get_num(d, "version", 0) : 0;
      SemDoc *slot = doc_find(uri);
      int is_new = slot == NULL;
      if (is_new && g_ndocs >= SEM_MAX_DOCS)
        return update_error(err, errsz, "too many synced documents");

      size_t pathsz = strlen(uri) + strlen(g_scratch) + 64;
      char *path = malloc(pathsz);
      if (!path) return update_error(err, errsz, "out of memory");
      if (uri_to_path(uri, path, pathsz) != 0) {
        free(path);
        return update_error(err, errsz, "could not map document uri");
      }
      char *new_text = sem_strdup(text);
      SemDoc candidate;
      candidate.uri = is_new ? sem_strdup(uri) : slot->uri;
      candidate.path = path;
      candidate.text = new_text;
      /* An omitted version preserves an existing document's version;
       * new documents default to 0 and explicit versions always win. */
      candidate.version = (!is_new && !version_value) ? slot->version : version;
      if (write_scratch(&candidate) != 0) {
        if (is_new) free(candidate.uri);
        free(path);
        free(new_text);
        return update_error(err, errsz, "could not write synced document");
      }

      if (is_new || !slot->text || strcmp(slot->text, text) != 0 ||
          (version_value && slot->version != version))
        *changed = 1;
      if (is_new) {
        g_docs[g_ndocs++] = candidate;
      } else {
        free(slot->path);
        free(slot->text);
        slot->path = path;
        slot->text = new_text;
        slot->version = candidate.version;
      }
    }
  }
  if (rm) {
    for (int i = 0; i < rm->u.arr.len; i++) {
      Json *e = rm->u.arr.items[i];
      for (int k = 0; k < g_ndocs; k++) {
        if (strcmp(g_docs[k].uri, e->u.str) != 0) continue;
        free(g_docs[k].uri);
        free(g_docs[k].path);
        free(g_docs[k].text);
        g_docs[k] = g_docs[--g_ndocs];
        k--;
        *changed = 1;
      }
    }
  }
  return 0;
}

/* A workspace root is session state.  If it changes, existing documents
 * need new scratch paths as well as new cache fingerprints. */
static int remap_docs(char *err, size_t errsz) {
  for (int i = 0; i < g_ndocs; i++) {
    SemDoc *d = &g_docs[i];
    size_t pathsz = strlen(d->uri) + strlen(g_scratch) + 64;
    char *path = malloc(pathsz);
    if (!path) return update_error(err, errsz, "out of memory");
    if (uri_to_path(d->uri, path, pathsz) != 0) {
      free(path);
      snprintf(err, errsz, "unsafe or too long document uri: %s", d->uri);
      return -1;
    }
    SemDoc candidate = *d;
    candidate.path = path;
    if (write_scratch(&candidate) != 0) {
      free(path);
      return update_error(err, errsz, "could not write synced document");
    }
    free(d->path);
    d->path = path;
  }
  return 0;
}

static Json *handle_request(const char *req, int reqlen, const char *reqkey) {
  char perr[256];
  Json *j = json_parse(req, (size_t)reqlen, perr, sizeof perr);
  if (!j || j->kind != JSON_OBJ) {
    json_free(j);
    return err_json("", "invalid JSON request");
  }
  const char *op = json_get_str(j, "op", "");
  g_nqueries++;

  char previous_root[1024];
  snprintf(previous_root, sizeof previous_root, "%s", g_root);
  Json *root_value = json_obj_get(j, "root");
  if (root_value && root_value->kind != JSON_STR) {
    json_free(j);
    return err_json(op, "root must be a string");
  }
  const char *root = json_get_str(j, "root", NULL);
  if (root && strlen(root) >= sizeof g_root) {
    json_free(j);
    return err_json(op, "root is too long");
  }
  int root_changed = 0;
  if (root && strcmp(root, g_root) != 0) {
    snprintf(g_root, sizeof g_root, "%s", root);
    root_changed = 1;
  }
  int changed = 0;
  char update_err[512];
  if (apply_doc_updates(j, update_err, sizeof update_err, &changed) != 0 ||
      (root_changed && remap_docs(update_err, sizeof update_err) != 0)) {
    snprintf(g_root, sizeof g_root, "%s", previous_root);
    /* Do not serve a result from a partially updated document set. */
    ring_clear();
    g_last_fp[0] = 0;
    Json *error = err_json(op, update_err);
    json_free(j);
    return error;
  }
  if (changed || root_changed) {
    ring_clear();
    /* The fingerprint does not contain the root; force a rebuild when
     * scratch paths changed even if document contents did not. */
    if (root_changed) g_last_fp[0] = 0;
  }

  /* Result cache: exact request match, but only after applying the
   * current document state.  A sync must never replay a pre-sync answer. */
  if (strcmp(op, "sync") != 0 && strcmp(op, "ping") != 0 &&
      strcmp(op, "stats") != 0) {
    char *hit = ring_lookup(reqkey);
    if (hit) {
      g_ncache_hits++;
      Json *cached = json_parse(hit, strlen(hit), NULL, 0);
      if (cached) {
        /* replayed result: report it as cached */
        Json *ap = json_obj_get(cached, "analysis");
        if (ap && ap->kind == JSON_OBJ)
          json_obj_set(ap, "cached", json_bool(1));
        json_free(j);
        return cached;
      }
    }
  }

  Json *resp;

  if (strcmp(op, "ping") == 0) {
    resp = json_obj();
    json_obj_set(resp, "ok", json_bool(1));
    Json *p = json_obj();
    json_obj_set(p, "engine", json_str("pooria-ast-sema"));
    json_obj_set(p, "api", json_num(SEM_API));
    json_obj_set(p, "docs", json_num(g_ndocs));
    json_obj_set(resp, "payload", p);
  } else if (strcmp(op, "stats") == 0) {
    resp = json_obj();
    json_obj_set(resp, "ok", json_bool(1));
    Json *p = json_obj();
    json_obj_set(p, "queries", json_num((double)g_nqueries));
    json_obj_set(p, "rebuilds", json_num((double)g_nrebuilds));
    json_obj_set(p, "cache_hits", json_num((double)g_ncache_hits));
    json_obj_set(p, "docs", json_num(g_ndocs));
    json_obj_set(p, "session_live", json_num(g_cs_live));
    json_obj_set(resp, "payload", p);
  } else if (strcmp(op, "sync") == 0) {
    resp = json_obj();
    json_obj_set(resp, "ok", json_bool(1));
    Json *p = json_obj();
    json_obj_set(p, "docs", json_num(g_ndocs));
    json_obj_set(resp, "payload", p);
    add_versions(resp);
  } else {
    /* query ops need an entry document + analysis */
    const char *uri = json_get_str(j, "uri", NULL);
    if (!uri) {
      resp = err_json(op, "missing 'uri'");
      goto done;
    }
    build_fp(uri);
    int fresh = 0;
    if (!g_cs_live || strcmp(g_fp, g_last_fp) != 0) {
      char aerr[512];
      if (analyze_all(uri, aerr, sizeof aerr) != 0) {
        resp = err_json(op, aerr);
        goto done;
      }
      snprintf(g_last_fp, sizeof g_last_fp, "%s", g_fp);
      g_nrebuilds++;
      fresh = 1;
    }

    /* uri map: scratch path -> client uri */
    SemqUriMap map[SEM_MAX_DOCS];
    for (int i = 0; i < g_ndocs; i++) {
      map[i].path = g_docs[i].path;
      map[i].uri = g_docs[i].uri;
    }

    const char *qop = (strcmp(op, "symbols") == 0) ? "model" : op;
    SemDoc *entry = doc_find(uri);
    const char *entry_path = entry ? entry->path : uri;
    int line = (int)json_get_num(j, "line", 0);
    int col = (int)json_get_num(j, "col", 0);
    const char *prefix = json_get_str(j, "prefix", "");
    const char *new_name = json_get_str(j, "new_name", "");

    char *qjson = semq_query(&g_cs, qop, map, g_ndocs, entry_path, line, col,
                             prefix, new_name);
    Json *q = json_parse(qjson, strlen(qjson), NULL, 0);
    semq_free(qjson);

    resp = json_obj();
    json_obj_set(resp, "ok", json_bool(1));
    if (q && q->kind == JSON_OBJ) {
      json_obj_set(resp, "engine",
                   json_str(json_get_str(q, "engine", "sema")));
      Json *payload = obj_steal(q, "payload");
      json_obj_set(resp, "payload", payload ? payload : json_obj());
    } else {
      json_obj_set(resp, "engine", json_str("parse"));
      json_obj_set(resp, "payload", json_obj());
    }
    json_free(q);
    {
      Json *an = json_obj();
      json_obj_set(an, "cached", json_bool(!fresh));
      add_versions(an);
      json_obj_set(resp, "analysis", an);
    }
    add_diagnostics(resp);
  }

done:
  json_obj_set(resp, "api", json_num(SEM_API));
  json_obj_set(resp, "op", json_str(op));
  json_free(j);
  return resp;
}

/* ---- native entry point ----------------------------------------------- */

static Value n_sem_request(VM *vm, Value *a, int argc) {
  Value reqv = POR_ARG_TEXT(vm, a, argc, 0, "sem_request");
  if (por_has_error(vm)) return val_nil();
  int reqlen = 0;
  char *req = por_text_dup(reqv, &reqlen); /* NUL-terminated copy */
  if (!req) {
    por_throw_msg(vm, "fault", "sem_request: out of memory");
    return val_nil();
  }
  if (sem_scratch_init() != 0) {
    free(req);
    por_throw_msg(vm, "fault", "sem_request: scratch path is invalid");
    return val_nil();
  }

  Json *resp = handle_request(req, reqlen, req);
  char *out = json_dump(resp, 0);
  json_free(resp);
  if (!out) {
    free(req);
    por_throw_msg(vm, "fault", "sem_request: out of memory");
    return val_nil();
  }
  /* populate the result cache (lookups already skip sync/ping/stats) */
  ring_store(req, out);
  free(req);
  Value v = por_text(vm, out, (int)strlen(out));
  free(out);
  return v;
}

int por_ext_sem_register(int abi) {
  if (abi != POR_EXT_ABI) return -1;
  return por_register("sem_request", n_sem_request, 1);
}
