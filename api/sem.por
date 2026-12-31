# api/sem.por — semantic engine bridge for the POORIA Language API
# (contract v2, additive over v1 — see docs/API-SERVICE.md).
#
# The six language-intelligence endpoints (completion, hover,
# definition, references, rename, symbols) are answered by the real
# compiler: the `sem_request` native parses and analyzes the submitted
# documents (AST + sema annotations) and resolves every query through
# real scopes, types and signatures — never text search, never
# "nearest declaration". This module maps the semantic payloads onto
# the v1 response shapes: every v1 field keeps its name and type, and
# v2 adds fields (`id`, `range`, `type`, `engine`, `analysis`, ...) so
# existing clients keep working.
#
# Coordinates are 0-based everywhere (UTF-8 byte columns).
use Strings.
use Collections.
use JSON.

# One native entry point: JSON request in, JSON response out. The
# native keeps a document store + a version-keyed analysis session and
# a result cache (see ext/sem_ext.c).
native sem_request(req as Text) as Text.

# Send a request map and return the decoded response map.
function call(req as Map[Any, Any]) as Map[Any, Any]
  let out as Map[Any, Any] be JSON.decode(sem_request(JSON.encode(req))).
  return out.
end

function ok_field(r as Map[Any, Any]) as Bool
  return r["ok"] == true.
end

function err_text(r as Map[Any, Any]) as Text
  if Collections.has(r, "error") then
    return to_text(r["error"]).
  end
  return "semantic analysis failed".
end

# analysis metadata block ({} for responses that carry none)
function analysis_of(r as Map[Any, Any]) as Map[Any, Any]
  if Collections.has(r, "analysis") then
    let a as Map[Any, Any] be r["analysis"].
    return a.
  end
  return {}.
end

function sf(m as Map[Any, Any], k as Text) as Text
  if Collections.has(m, k) then
    return to_text(m[k]).
  end
  return "".
end

function inf(m as Map[Any, Any], k as Text) as Int
  if Collections.has(m, k) then
    return to_int(to_text(m[k])).
  end
  return -1.
end

function payload_of(r as Map[Any, Any]) as Map[Any, Any]
  if Collections.has(r, "payload") then
    let p as Map[Any, Any] be r["payload"].
    return p.
  end
  return {}.
end

# ---- request builders ------------------------------------------------------

# Validate the optional v2 fields before they reach the native document
# store. The native API is deliberately small, so malformed client input
# is rejected here rather than being coerced or silently discarded.
function validate_documents(data as Map[Any, Any]) as Text
  if not Collections.has(data, "documents") then
    return "".
  end
  let value as Any be data["documents"].
  if type_of(value) != "List" then
    return "documents must be a list".
  end
  let docs as List[Any] be value.
  if len(docs) > 128 then
    return "documents must contain at most 128 entries".
  end
  for d in docs do
    if type_of(d) != "Map" then
      return "each document must be an object".
    end
    let dm as Map[Any, Any] be d.
    if not Collections.has(dm, "uri") then
      return "document uri is required".
    end
    if type_of(dm["uri"]) != "Text" then
      return "document uri must be text".
    end
    if Strings.length(to_text(dm["uri"])) == 0 then
      return "document uri must not be empty".
    end
    if not Collections.has(dm, "text") then
      return "document text is required".
    end
    if type_of(dm["text"]) != "Text" then
      return "document text must be text".
    end
    if Collections.has(dm, "version") then
      if type_of(dm["version"]) != "Int" then
        return "document version must be an integer".
      end
    end
  end
  return "".
end

function validate_v2(data as Map[Any, Any]) as Text
  if Collections.has(data, "uri") then
    if type_of(data["uri"]) != "Text" then
      return "uri must be text".
    end
    if Strings.length(to_text(data["uri"])) == 0 then
      return "uri must not be empty".
    end
  end
  if Collections.has(data, "root") then
    if type_of(data["root"]) != "Text" then
      return "root must be text".
    end
  end
  return validate_documents(data).
end

function validate_sync(data as Map[Any, Any]) as Text
  let msg be validate_v2(data).
  if Strings.length(msg) > 0 then
    return msg.
  end
  if Collections.has(data, "remove") then
    let value as Any be data["remove"].
    if type_of(value) != "List" then
      return "remove must be a list of document uris".
    end
    let uris as List[Any] be value.
    for uri in uris do
      if type_of(uri) != "Text" then
        return "remove entries must be text uris".
      end
      if Strings.length(to_text(uri)) == 0 then
        return "remove entries must not be empty".
      end
    end
  end
  return "".
end

# v1 body: {source, line, col} (+ new_name for rename); v2 adds
# {uri, root, documents}. The entry text is always `source` (v1 rule);
# `documents` carries any extra synced files {uri, text, version}.
function pos_req(data as Map[Any, Any], op as Text) as Map[Any, Any]
  let req as Map[Any, Any] be {"op": op, "uri": "<inline>"}.
  if Collections.has(data, "uri") then
    set req["uri"] to to_text(data["uri"]).
  end
  if Collections.has(data, "root") then
    set req["root"] to to_text(data["root"]).
  end
  if Collections.has(data, "line") then
    set req["line"] to to_int(to_text(data["line"])).
  end
  if Collections.has(data, "col") then
    set req["col"] to to_int(to_text(data["col"])).
  end
  if Collections.has(data, "new_name") then
    set req["new_name"] to to_text(data["new_name"]).
  end
  # The entry text is authoritative (v1).  Keep its version only when a
  # matching v2 document entry supplies one; an omitted version means
  # "preserve the synced version" in the native store (new documents use 0).
  let entry as Map[Any, Any] be {"uri": to_text(req["uri"]),
                                 "text": to_text(data["source"])}.
  let docs be [].
  if Collections.has(data, "documents") then
    let ds as List[Any] be data["documents"].
    for d in ds do
      let dm as Map[Any, Any] be d.
      let ent as Map[Any, Any] be {"uri": to_text(dm["uri"]),
                                   "text": to_text(dm["text"])}.
      if Collections.has(dm, "version") then
        set ent["version"] to dm["version"].
        if to_text(dm["uri"]) == to_text(req["uri"]) then
          set entry["version"] to dm["version"].
        end
      end
      Collections.push(docs, ent).
    end
  end
  let out_docs be [entry].
  for d in docs do
    let dm as Map[Any, Any] be d.
    if to_text(dm["uri"]) != to_text(req["uri"]) then
      Collections.push(out_docs, dm).
    end
  end
  set req["documents"] to out_docs.
  return req.
end

# ---- v1 shape mapping ------------------------------------------------------

# Semantic kind -> v1 kind names (v1 spelled parameters "parameter",
# locals "variable" and builtin types "builtinType").
function v1kind(k as Text) as Text
  if k == "param" then
    return "parameter".
  end
  if k == "builtin" then
    return "builtinType".
  end
  if k == "value" or k == "loop" or k == "rescue" or k == "fix" then
    return "variable".
  end
  return k.
end

# v1 `source` field: where the declaration lives ("<document>" for the
# submitted file, the stdlib source path for stdlib modules, the uri
# otherwise).
function source_of(uri as Text, entry_uri as Text, stdlib as List[Any],
                   modname as Text) as Text
  if uri == "" then
    return "".
  end
  if uri == entry_uri then
    return "<document>".
  end
  if Strings.starts_with(uri, "std:") then
    for m in stdlib do
      let mm as Map[Any, Any] be m.
      if to_text(mm["name"]) == modname then
        return sf(mm, "source").
      end
    end
  end
  return uri.
end

function prelude_row(name as Text, prelude as List[Any]) as Map[Any, Any]
  for pr in prelude do
    let pm as Map[Any, Any] be pr.
    if to_text(pm["name"]) == name then
      return pm.
    end
  end
  return {}.
end

function builtin_row(name as Text, builtins as List[Any]) as Map[Any, Any]
  for bt in builtins do
    let bm as Map[Any, Any] be bt.
    if to_text(bm["name"]) == name then
      return bm.
    end
  end
  return {}.
end

# POST /api/hover -> v1 {found, word, kind, signature, documentation,
# module, source, line, col} + additive {id, uri, type, range, engine,
# analysis, occurrence_line, occurrence_col, diagnostics}.
function hover_of(r as Map[Any, Any], stdlib as List[Any],
                  entry_uri as Text, prelude as List[Any],
                  builtins as List[Any]) as Map[Any, Any]
  let p be payload_of(r).
  let out as Map[Any, Any] be {"found": false, "word": sf(p, "word"),
                               "kind": "", "signature": "", "documentation": "",
                               "module": "", "source": "", "line": -1, "col": -1,
                               "engine": sf(r, "engine"),
                               "analysis": analysis_of(r)}.
  if Collections.has(r, "diagnostics") then
    set out["diagnostics"] to r["diagnostics"].
  end
  if not Collections.has(p, "found") or p["found"] != true then
    return out.
  end
  set out["found"] to true.
  let kind be v1kind(sf(p, "kind")).
  set out["kind"] to kind.
  if kind == "prelude" then
    let row be prelude_row(to_text(p["word"]), prelude).
    if len(row) > 0 then
      set out["signature"] to sf(row, "signature").
      set out["documentation"] to sf(row, "doc").
    end
    return out.
  end
  if kind == "builtinType" then
    set out["signature"] to sf(p, "word").
    let row be builtin_row(to_text(p["word"]), builtins).
    if len(row) > 0 then
      set out["documentation"] to sf(row, "doc").
    end
    return out.
  end
  if kind == "error-member" then
    set out["kind"] to "property".
    set out["signature"] to sf(p, "signature").
    set out["type"] to sf(p, "type").
    return out.
  end
  set out["signature"] to sf(p, "signature").
  set out["documentation"] to sf(p, "documentation").
  set out["module"] to sf(p, "module").
  set out["source"] to source_of(sf(p, "uri"), entry_uri, stdlib,
                                 sf(p, "module")).
  set out["line"] to inf(p, "line").
  set out["col"] to inf(p, "col").
  if Collections.has(p, "id") then
    set out["id"] to sf(p, "id").
  end
  if Collections.has(p, "uri") then
    set out["uri"] to sf(p, "uri").
  end
  if Collections.has(p, "type") then
    set out["type"] to sf(p, "type").
  end
  if Collections.has(p, "range") then
    set out["range"] to p["range"].
  end
  if Collections.has(p, "occurrence_line") then
    set out["occurrence_line"] to inf(p, "occurrence_line").
    set out["occurrence_col"] to inf(p, "occurrence_col").
  end
  return out.
end

# POST /api/definition -> v1 {found, word, kind, source, line, col} +
# additive {id, uri, type, signature, documentation, range, module,
# engine, analysis, diagnostics}.
function definition_of(r as Map[Any, Any], stdlib as List[Any],
                       entry_uri as Text) as Map[Any, Any]
  let p be payload_of(r).
  let out as Map[Any, Any] be {"found": false, "word": sf(p, "word"),
                               "kind": "", "source": "", "line": -1, "col": -1,
                               "engine": sf(r, "engine"),
                               "analysis": analysis_of(r)}.
  if Collections.has(r, "diagnostics") then
    set out["diagnostics"] to r["diagnostics"].
  end
  if not Collections.has(p, "found") or p["found"] != true then
    return out.
  end
  set out["found"] to true.
  let kind be v1kind(sf(p, "kind")).
  set out["kind"] to kind.
  if kind == "prelude" or kind == "builtinType" then
    set out["source"] to "".
    return out.
  end
  if Collections.has(p, "uri") then
    set out["uri"] to sf(p, "uri").
    set out["source"] to source_of(sf(p, "uri"), entry_uri, stdlib,
                                   sf(p, "module")).
  end
  set out["line"] to inf(p, "line").
  set out["col"] to inf(p, "col").
  if Collections.has(p, "id") then
    set out["id"] to sf(p, "id").
  end
  if Collections.has(p, "module") then
    set out["module"] to sf(p, "module").
  end
  if Collections.has(p, "type") then
    set out["type"] to sf(p, "type").
  end
  if Collections.has(p, "signature") then
    set out["signature"] to sf(p, "signature").
  end
  if Collections.has(p, "documentation") then
    set out["documentation"] to sf(p, "documentation").
  end
  if Collections.has(p, "range") then
    set out["range"] to p["range"].
  end
  return out.
end

# POST /api/references -> v1 {word, count, references: [{line, col}]} +
# additive per entry {length, uri, is_decl, range} and top-level
# {found, id, kind, engine, analysis, diagnostics}. References are
# semantic: only real name bindings (comments and strings excluded).
function references_of(r as Map[Any, Any]) as Map[Any, Any]
  let p be payload_of(r).
  let out as Map[Any, Any] be {"word": sf(p, "word"), "count": 0,
                               "references": [],
                               "found": Collections.has(p, "found") and p["found"] == true,
                               "engine": sf(r, "engine"),
                               "analysis": analysis_of(r)}.
  if Collections.has(r, "diagnostics") then
    set out["diagnostics"] to r["diagnostics"].
  end
  if Collections.has(p, "id") then
    set out["id"] to sf(p, "id").
  end
  if Collections.has(p, "kind") then
    set out["kind"] to v1kind(sf(p, "kind")).
  end
  let refs be [].
  if Collections.has(p, "refs") then
    let rs as List[Any] be p["refs"].
    for e in rs do
      let em as Map[Any, Any] be e.
      let one as Map[Any, Any] be {"line": inf(em, "line"),
                                   "col": inf(em, "col"),
                                   "length": 0,
                                   "uri": sf(em, "uri"),
                                   "is_decl": em["is_decl"] == true}.
      if Collections.has(em, "range") then
        let rg as Map[Any, Any] be em["range"].
        let st as Map[Any, Any] be rg["start"].
        let en as Map[Any, Any] be rg["end"].
        set one["length"] to to_int(to_text(en["col"])) - to_int(to_text(st["col"])).
        set one["range"] to rg.
      end
      Collections.push(refs, one).
    end
  end
  set out["references"] to refs.
  set out["count"] to len(refs).
  return out.
end

# POST /api/rename -> v1 {ok, reason?, word?, new_name?, count?, edits:
# [{line, col, length, new_text}]} + additive per edit {uri, range} and
# top-level {engine, analysis, diagnostics}.
function rename_of(r as Map[Any, Any]) as Map[Any, Any]
  let p be payload_of(r).
  let out as Map[Any, Any] be {"ok": Collections.has(p, "ok") and p["ok"] == true,
                               "engine": sf(r, "engine"),
                               "analysis": analysis_of(r)}.
  if Collections.has(r, "diagnostics") then
    set out["diagnostics"] to r["diagnostics"].
  end
  if not Collections.has(p, "ok") or p["ok"] != true then
    set out["reason"] to sf(p, "reason").
    set out["word"] to sf(p, "word").
    return out.
  end
  set out["word"] to sf(p, "word").
  set out["new_name"] to sf(p, "new_name").
  let edits be [].
  let es as List[Any] be p["edits"].
  for e in es do
    let em as Map[Any, Any] be e.
    let one as Map[Any, Any] be {"line": inf(em, "line"),
                                 "col": inf(em, "col"),
                                 "length": inf(em, "length"),
                                 "new_text": sf(em, "new_text"),
                                 "uri": sf(em, "uri")}.
    if Collections.has(em, "range") then
      set one["range"] to em["range"].
    end
    Collections.push(edits, one).
  end
  set out["edits"] to edits.
  set out["count"] to len(edits).
  return out.
end

# POST /api/symbols -> v1 LIST [{kind, name, line, col, indent, detail}]
# + additive per item {id, range, type, signature, documentation, uri,
# module}. (The list shape is the v1 contract; the engine adds fields.)
function symbols_of(r as Map[Any, Any]) as List[Any]
  let p be payload_of(r).
  let out be [].
  if Collections.has(p, "symbols") then
    let syms as List[Any] be p["symbols"].
    for s in syms do
      let sm as Map[Any, Any] be s.
      let one as Map[Any, Any] be {"kind": v1kind(sf(sm, "kind")),
                                   "name": sf(sm, "name"),
                                   "line": inf(sm, "line"),
                                   "col": inf(sm, "col"),
                                   "indent": inf(sm, "indent"),
                                   "detail": sf(sm, "detail")}.
      if Collections.has(sm, "id") then
        set one["id"] to sf(sm, "id").
      end
      if Collections.has(sm, "range") then
        set one["range"] to sm["range"].
      end
      if Collections.has(sm, "type") then
        set one["type"] to sf(sm, "type").
      end
      if Collections.has(sm, "signature") then
        set one["signature"] to sf(sm, "signature").
      end
      if Collections.has(sm, "documentation") then
        set one["documentation"] to sf(sm, "documentation").
      end
      if Collections.has(sm, "uri") then
        set one["uri"] to sf(sm, "uri").
      end
      if Collections.has(sm, "module") then
        set one["module"] to sf(sm, "module").
      end
      Collections.push(out, one).
    end
  end
  return out.
end

# POST /api/completion -> v1 {line, col, prefix, context, items:
# [{label, kind, detail, documentation, module}]} + additive
# {engine, analysis, scope} and per item {id, type, signature}.
function completion_of(r as Map[Any, Any], ln as Int, col as Int,
                       prefix as Text, context as Text) as Map[Any, Any]
  let p be payload_of(r).
  let out as Map[Any, Any] be {"line": ln, "col": col, "prefix": prefix,
                               "context": context, "items": [],
                               "engine": sf(r, "engine"),
                               "analysis": analysis_of(r)}.
  if Collections.has(r, "diagnostics") then
    set out["diagnostics"] to r["diagnostics"].
  end
  if Collections.has(p, "scope") then
    set out["scope"] to sf(p, "scope").
    if sf(p, "scope") == "member" then
      set out["context"] to "member".
    end
  end
  let items be [].
  if Collections.has(p, "items") then
    let its as List[Any] be p["items"].
    for i in its do
      let im as Map[Any, Any] be i.
      let one as Map[Any, Any] be {"label": sf(im, "label"),
                                   "kind": v1kind(sf(im, "kind")),
                                   "detail": sf(im, "detail"),
                                   "documentation": sf(im, "documentation"),
                                   "module": sf(im, "module")}.
      if Collections.has(im, "id") then
        set one["id"] to sf(im, "id").
      end
      if Collections.has(im, "type") then
        set one["type"] to sf(im, "type").
      end
      if Collections.has(im, "signature") then
        set one["signature"] to sf(im, "signature").
      end
      Collections.push(items, one).
    end
  end
  set out["items"] to items.
  return out.
end

# Identifier prefix before the cursor on its line (0-based col).
function prefix_at(source as Text, ln as Int, col as Int) as Text
  let ls be Strings.split(source, "\n").
  if ln < 0 or ln >= len(ls) then
    return "".
  end
  let text be to_text(ls[ln]).
  let n be Strings.length(text).
  let c be col.
  if c > n then
    set c to n.
  end
  if c < 0 then
    set c to 0.
  end
  let ws be c.
  while ws > 0 do
    let ch be Strings.slice(text, ws - 1, ws).
    let ok be false.
    if (ch >= "a" and ch <= "z") or (ch >= "A" and ch <= "Z") or
       (ch >= "0" and ch <= "9") or ch == "_" then
      set ok to true.
    end
    if not ok then
      break.
    end
    set ws to ws - 1.
  end
  return Strings.slice(text, ws, c).
end

# v1 parity for default-scope completion: keyword and prelude names are
# not compiler symbols, so the semantic engine does not produce them —
# the API layer merges them from its static tables (documented).
function merge_static_items(out as Map[Any, Any], prefix as Text,
                            keywords as List[Any], prelude as List[Any]) as Map[Any, Any]
  if sf(out, "context") != "default" then
    return out.
  end
  let items as List[Any] be out["items"].
  for kw in keywords do
    let kws be to_text(kw).
    if Strings.starts_with(kws, prefix) then
      Collections.push(items, {"label": kws, "kind": "keyword",
                               "detail": "", "documentation": "",
                               "module": ""}).
    end
  end
  for pr in prelude do
    let pm as Map[Any, Any] be pr.
    let name be to_text(pm["name"]).
    if Strings.starts_with(name, prefix) then
      Collections.push(items, {"label": name, "kind": "prelude",
                               "detail": sf(pm, "signature"),
                               "documentation": sf(pm, "doc"),
                               "module": ""}).
    end
  end
  return out.
end
