# lsp.por — language intelligence behind the LSP-facing endpoints of
# the POORIA Language API (docs/API-SERVICE.md): completion, hover,
# signature help, definition, references, rename, document symbols,
# quick-fix code actions, symbol search and structured diagnostics.
#
# The intended consumer is an LSP server (pooria-lsp) talking plain
# HTTP: every position is 0-based and columns count UTF-8 bytes
# (positionEncoding "utf-8-bytes", see GET /api/capabilities).
#
# Analysis honesty: these helpers are structural text analysis, not
# full scope/type resolution — definition/references/rename pick the
# nearest declaration heuristically and count word-boundary matches
# (comments and strings included). Diagnostics always come from the
# real compiler (por check); formatting always from `por fmt`.
use Strings.
use Collections.

# ---- static tables (mirror src/lexer.c KEYWORDS, src/sema.c PRELUDE,
# spec 5.1 builtin types — the same lists pooria-lsp's reference data
# needs without a compiler round-trip) ------------------------------------

function keywords() as List[Any]
  return ["use", "type", "function", "native", "as",
          "let", "fix", "be", "set", "to",
          "if", "then", "else", "while", "do",
          "for", "in", "from", "by",
          "return", "break", "continue", "raise",
          "attempt", "rescue", "end",
          "and", "or", "not",
          "true", "false", "nil"].
end

function prelude_entries() as List[Any]
  return [
    {"name": "print", "signature": "print(v as Any) as Void",
     "doc": "Write v to stdout, formatted, with a trailing newline."},
    {"name": "input", "signature": "input(prompt as Text) as Text",
     "doc": "Write prompt to stdout, read one line from stdin."},
    {"name": "len", "signature": "len(v as Any) as Int",
     "doc": "Length: characters of a Text, items of a List, entries of a Map."},
    {"name": "type_of", "signature": "type_of(v as Any) as Text",
     "doc": "Name of the runtime type of v."},
    {"name": "to_text", "signature": "to_text(v as Any) as Text",
     "doc": "Canonical text formatting of v."},
    {"name": "to_int", "signature": "to_int(v as Text) as Int",
     "doc": "Parse Text as Int; raises an Error on bad input."},
    {"name": "to_num", "signature": "to_num(v as Text) as Num",
     "doc": "Parse Text as Num; raises an Error on bad input."},
    {"name": "assert", "signature": "assert(cond as Bool, msg as Text) as Void",
     "doc": "No-op when cond is true; otherwise raises an \"assertion\" error."}
  ].
end

function builtin_types() as List[Any]
  return [
    {"name": "Int", "doc": "64-bit signed integer."},
    {"name": "Num", "doc": "IEEE-754 binary64 float."},
    {"name": "Bool", "doc": "`true` / `false`."},
    {"name": "Text", "doc": "Immutable UTF-8 string."},
    {"name": "Void", "doc": "Type of functions that return nothing."},
    {"name": "Nil", "doc": "Type of `nil`."},
    {"name": "Any", "doc": "Accepts any value (top type)."},
    {"name": "Func", "doc": "Any function value."},
    {"name": "Error", "doc": "Runtime error object with `message` and `kind` fields."}
  ].
end

# ---- primitives -----------------------------------------------------------

function is_ident_char(c as Text) as Bool
  if c == "" then
    return false.
  end
  return Strings.contains("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_", c).
end

# First character of an identifier: letter or underscore (no digit).
function is_ident_start(c as Text) as Bool
  if c == "" then
    return false.
  end
  if c == "_" then
    return true.
  end
  return not Strings.contains("0123456789", c) and is_ident_char(c).
end

# Identifier starting at (or just after) `pos` in `t`.
function ident_after(t as Text, pos as Int) as Text
  let n be Strings.length(t).
  let i be pos.
  if i < 0 then
    set i to 0.
  end
  while i < n and is_ident_char(Strings.slice(t, i, i + 1)) do
    set i to i + 1.
  end
  return Strings.slice(t, pos, i).
end

# Leading-space width of a raw source line.
function indent_of(raw as Text) as Int
  let n be Strings.length(raw).
  let i be 0.
  while i < n and Strings.slice(raw, i, i + 1) == " " do
    set i to i + 1.
  end
  return i.
end

function lines(source as Text) as List[Any]
  return Strings.split(source, "\n").
end

function line_at(ls as List[Any], n as Int) as Text
  if n < 0 or n >= len(ls) then
    return "".
  end
  return to_text(ls[n]).
end

# ---- positions ------------------------------------------------------------

# The maximal identifier run at/next to (ln, col).
# -> {found, word, start, stop} with start/stop as byte offsets in the line.
function word_at(source as Text, ln as Int, col as Int) as Map[Any, Any]
  let text be line_at(lines(source), ln).
  let n be Strings.length(text).
  let c be col.
  if c > n then
    set c to n.
  end
  if c < 0 then
    set c to 0.
  end
  let start be c.
  while start > 0 and is_ident_char(Strings.slice(text, start - 1, start)) do
    set start to start - 1.
  end
  let stop be c.
  while stop < n and is_ident_char(Strings.slice(text, stop, stop + 1)) do
    set stop to stop + 1.
  end
  if start == stop then
    return {"found": false, "word": "", "start": start, "stop": stop}.
  end
  return {"found": true, "word": Strings.slice(text, start, stop),
          "start": start, "stop": stop}.
end

# Receiver of a member context: the text before `start` ends with `Ident.`
# -> {found, name}
function receiver_before(text as Text, start as Int) as Map[Any, Any]
  let before be Strings.slice(text, 0, start).
  let b be Strings.length(before).
  while b > 0 and (Strings.slice(before, b - 1, b) == " " or Strings.slice(before, b - 1, b) == "\t") do
    set b to b - 1.
  end
  if b == 0 or Strings.slice(before, b - 1, b) != "." then
    return {"found": false, "name": ""}.
  end
  let e be b - 1.
  let s be e.
  while s > 0 and is_ident_char(Strings.slice(before, s - 1, s)) do
    set s to s - 1.
  end
  if s == e then
    return {"found": false, "name": ""}.
  end
  return {"found": true, "name": Strings.slice(before, s, e)}.
end

# True when the text before `start` ends with the `use` keyword.
function after_use(text as Text, start as Int) as Bool
  let before be Strings.slice(text, 0, start).
  let b be Strings.length(before).
  while b > 0 and (Strings.slice(before, b - 1, b) == " " or Strings.slice(before, b - 1, b) == "\t") do
    set b to b - 1.
  end
  if b < 3 then
    return false.
  end
  if Strings.slice(before, b - 3, b) != "use" then
    return false.
  end
  if b == 3 then
    return true.
  end
  let c be Strings.slice(before, b - 4, b - 3).
  return not is_ident_char(c).
end

# ---- document declarations ------------------------------------------------

# Every declaration line: [{kind, name, line, col, detail, indent}]
# kind: function | type | native | variable | import
function decls(source as Text) as List[Any]
  let out be [].
  let ls as List[Any] be lines(source).
  let i be 0.
  while i < len(ls) do
    let raw as Text be to_text(ls[i]).
    let t be Strings.trim(raw).
    let kind be "".
    let kw be 0.
    # NOTE: `else if` chains share ONE trailing `end` in this grammar;
    # flat guarded ifs keep every block self-contained.
    if kind == "" and Strings.starts_with(t, "function ") then
      set kind to "function".
      set kw to 9.
    end
    if kind == "" and Strings.starts_with(t, "type ") then
      set kind to "type".
      set kw to 5.
    end
    if kind == "" and Strings.starts_with(t, "native ") then
      set kind to "native".
      set kw to 7.
    end
    if kind == "" and Strings.starts_with(t, "let ") then
      set kind to "variable".
      set kw to 4.
    end
    if kind == "" and Strings.starts_with(t, "use ") then
      set kind to "import".
      set kw to 4.
    end
    if kind != "" then
      let name be ident_after(t, kw).
      # `use "path".` imports carry no identifier — skip them.
      if name != "" then
        let ind be indent_of(raw).
        Collections.push(out, {"kind": kind, "name": name, "line": i,
                               "col": ind + kw, "detail": t, "indent": ind}).
      end
    end
    set i to i + 1.
  end
  return out.
end

# Doc comment (`#` lines) directly above declaration line `decl_line`.
function doc_above(ls as List[Any], decl_line as Int) as Text
  let parts be [].
  let i be decl_line - 1.
  while i >= 0 do
    let t be Strings.trim(to_text(ls[i])).
    if not Strings.starts_with(t, "#") then
      break.
    end
    let body be Strings.slice(t, 1, Strings.length(t)).
    if Strings.starts_with(body, " ") then
      set body to Strings.slice(body, 1, Strings.length(body)).
    end
    Collections.insert(parts, 0, body).
    set i to i - 1.
  end
  return Strings.join(parts, "\n").
end

# Nearest `function` header above line `ln` declaring `name` as a
# parameter (`name as T`), else {found: false}.
function param_above(ls as List[Any], ln as Int, name as Text) as Map[Any, Any]
  let nlen be Strings.length(name).
  let i be ln - 1.
  while i >= 0 do
    let t be Strings.trim(to_text(ls[i])).
    if Strings.starts_with(t, "function ") then
      let pos be 0.
      let hit be -1.
      while pos < Strings.length(t) do
        let rel be Strings.find(Strings.slice(t, pos, Strings.length(t)), name).
        if rel < 0 then
          break.
        end
        let s be pos + rel.
        let e be s + nlen.
        let before_ok be false.
        if s == 0 then
          set before_ok to true.
        else
          let b be Strings.slice(t, s - 1, s).
          set before_ok to b == " " or b == "(" or b == ",".
        end
        let after_ok be false.
        if e + 4 <= Strings.length(t) and Strings.slice(t, e, e + 4) == " as " then
          set after_ok to true.
        end
        if before_ok and after_ok then
          set hit to s.
          break.
        end
        set pos to s + 1.
      end
      if hit >= 0 then
        return {"found": true, "line": i, "col": hit}.
      end
      return {"found": false, "line": -1, "col": -1}.
    end
    set i to i - 1.
  end
  return {"found": false, "line": -1, "col": -1}.
end

# ---- stdlib cache lookups -------------------------------------------------
# `modules` is the cached GET /api/modules shape:
#   [{name, source, functions:[{name, signature, doc, line}],
#     types:[{name, signature, doc, line}]}] with 0-based lines.
# An empty list means no cache (exec disabled / probe failed).

# Every stdlib function/type named `name`:
# [{module, source, kind, item}]
function stdlib_members(modules as List[Any], name as Text) as List[Any]
  let out be [].
  for m in modules do
    let mm as Map[Any, Any] be m.
    let mname be to_text(mm["name"]).
    let msrc be to_text(mm["source"]).
    let groups be [mm["functions"], mm["types"]].
    let kinds be ["function", "type"].
    let g be 0.
    while g < 2 do
      let items as List[Any] be groups[g].
      for it in items do
        let im as Map[Any, Any] be it.
        if to_text(im["name"]) == name then
          Collections.push(out, {"module": mname, "source": msrc,
                                 "kind": to_text(kinds[g]), "item": im}).
        end
      end
      set g to g + 1.
    end
  end
  return out.
end

# The stdlib module named `name`, or {} when absent.
function stdlib_module_named(modules as List[Any], name as Text) as Map[Any, Any]
  for m in modules do
    let mm as Map[Any, Any] be m.
    if to_text(mm["name"]) == name then
      return mm.
    end
  end
  return {}.
end

function str_field(m as Map[Any, Any], k as Text) as Text
  if not Collections.has(m, k) then
    return "".
  end
  return to_text(m[k]).
end

function int_field(m as Map[Any, Any], k as Text) as Int
  if not Collections.has(m, k) then
    return -1.
  end
  return to_int(to_text(m[k])).
end

# ---- resolution -----------------------------------------------------------

# Resolve `name` (optionally after `receiver`) at line `ln` to a
# language entity. Result:
#   {found, word, kind, signature, documentation, module,
#    source, line, col, receiver}
# kind: function | type | native | variable | parameter | module |
#       prelude | builtinType | keyword | "" (not found).
# source: "<document>" | "lib/X.por" | "" (no navigable location).
# line/col are 0-based; -1 when there is no location.
function resolve_name(modules as List[Any], source as Text, ln as Int,
                      name as Text, receiver as Text) as Map[Any, Any]
  let base be {"found": false, "word": name, "kind": "", "signature": "",
               "documentation": "", "module": "", "source": "",
               "line": -1, "col": -1, "receiver": receiver}.
  if name == "" then
    return base.
  end

  # Member context: only a stdlib module receiver resolves.
  if receiver != "" then
    let mod be stdlib_module_named(modules, receiver).
    if len(mod) == 0 then
      return base.
    end
    let groups be [mod["functions"], mod["types"]].
    let kinds be ["function", "type"].
    let g be 0.
    while g < 2 do
      let items as List[Any] be groups[g].
      for it in items do
        let im as Map[Any, Any] be it.
        if to_text(im["name"]) == name then
          return {"found": true, "word": name, "kind": to_text(kinds[g]),
                  "signature": str_field(im, "signature"),
                  "documentation": str_field(im, "doc"),
                  "module": receiver, "source": str_field(mod, "source"),
                  "line": int_field(im, "line"), "col": 0,
                  "receiver": receiver}.
        end
      end
      set g to g + 1.
    end
    return base.
  end

  let ls as List[Any] be lines(source).

  # 1. a declaration in this document (nearest at/above the cursor,
  #    else the first one — a heuristic, not scope analysis).
  let decl be decls(source).
  let best_line be -1.
  let best be {}.
  for d in decl do
    let dm as Map[Any, Any] be d.
    if to_text(dm["name"]) == name and to_text(dm["kind"]) != "import" then
      let dl as Int be to_int(to_text(dm["line"])).
      if dl <= ln and dl > best_line then
        set best_line to dl.
        set best to dm.
      end
      if best_line < 0 then
        set best to dm.
      end
    end
  end
  if len(best) > 0 then
    let kind be str_field(best, "kind").
    let docs be doc_above(ls, int_field(best, "line")).
    return {"found": true, "word": name, "kind": kind,
            "signature": str_field(best, "detail"), "documentation": docs,
            "module": "", "source": "<document>",
            "line": int_field(best, "line"), "col": int_field(best, "col"),
            "receiver": ""}.
  end

  # 2. a parameter of the enclosing function.
  let p be param_above(ls, ln, name).
  if p["found"] == true then
    let pl as Int be to_int(to_text(p["line"])).
    return {"found": true, "word": name, "kind": "parameter",
            "signature": Strings.trim(line_at(ls, pl)),
            "documentation": "", "module": "", "source": "<document>",
            "line": pl, "col": int_field(p, "col"), "receiver": ""}.
  end

  # 3. prelude (spec 7.1).
  for pr in prelude_entries() do
    let prm as Map[Any, Any] be pr.
    if to_text(prm["name"]) == name then
      return {"found": true, "word": name, "kind": "prelude",
              "signature": str_field(prm, "signature"),
              "documentation": str_field(prm, "doc"),
              "module": "", "source": "", "line": -1, "col": -1,
              "receiver": ""}.
    end
  end

  # 4. builtin type.
  for bt in builtin_types() do
    let btm as Map[Any, Any] be bt.
    if to_text(btm["name"]) == name then
      return {"found": true, "word": name, "kind": "builtinType",
              "signature": name, "documentation": str_field(btm, "doc"),
              "module": "", "source": "", "line": -1, "col": -1,
              "receiver": ""}.
    end
  end

  # 5. stdlib member in any module (best-effort: first match).
  let mem be stdlib_members(modules, name).
  if len(mem) > 0 then
    let hit as Map[Any, Any] be mem[0].
    let im as Map[Any, Any] be hit["item"].
    return {"found": true, "word": name, "kind": str_field(hit, "kind"),
            "signature": str_field(im, "signature"),
            "documentation": str_field(im, "doc"),
            "module": str_field(hit, "module"),
            "source": str_field(hit, "source"),
            "line": int_field(im, "line"), "col": 0, "receiver": ""}.
  end

  # 6. a stdlib module name itself.
  let mod2 be stdlib_module_named(modules, name).
  if len(mod2) > 0 then
    return {"found": true, "word": name, "kind": "module",
            "signature": "", "documentation": "", "module": name,
            "source": str_field(mod2, "source"), "line": 0, "col": 0,
            "receiver": ""}.
  end

  # 7. keyword.
  if Collections.contains(keywords(), name) then
    return {"found": true, "word": name, "kind": "keyword",
            "signature": "", "documentation": "", "module": "",
            "source": "", "line": -1, "col": -1, "receiver": ""}.
  end

  return base.
end

# ---- endpoint builders ----------------------------------------------------

# POST /api/completion
function completion(modules as List[Any], source as Text, ln as Int, col as Int) as Map[Any, Any]
  let ls as List[Any] be lines(source).
  let text be line_at(ls, ln).
  let n be Strings.length(text).
  let c be col.
  if c > n then
    set c to n.
  end
  if c < 0 then
    set c to 0.
  end
  let prefix be Strings.slice(text, 0, c).
  let ws be c.
  while ws > 0 and is_ident_char(Strings.slice(prefix, ws - 1, ws)) do
    set ws to ws - 1.
  end
  let word be Strings.slice(prefix, ws, c).
  let context be "default".
  let items be [].
  let seen be [].
  let rc be receiver_before(text, ws).
  let is_use be false.
  if rc["found"] == false and after_use(text, ws) then
    set is_use to true.
  end

  # Branch dispatch uses flat guarded ifs: `else if` chains share a
  # single `end` in this grammar, which is easy to get wrong inline.

  if rc["found"] == true then
    set context to "member".
    let rname be to_text(rc["name"]).
    let mod be stdlib_module_named(modules, rname).
    if len(mod) > 0 then
      let groups be [mod["functions"], mod["types"]].
      let kinds be ["function", "type"].
      let g be 0.
      while g < 2 do
        let items0 as List[Any] be groups[g].
        for it in items0 do
          let im as Map[Any, Any] be it.
          let lab be to_text(im["name"]).
          if Strings.starts_with(lab, word) and len(items) < 200 then
            let key be lab + "/" + to_text(kinds[g]).
            if not Collections.contains(seen, key) then
              Collections.push(seen, key).
              Collections.push(items, {"label": lab, "kind": to_text(kinds[g]),
                                       "detail": str_field(im, "signature"),
                                       "documentation": str_field(im, "doc"),
                                       "module": rname}).
            end
          end
        end
        set g to g + 1.
      end
    end
  end

  if rc["found"] == false and is_use then
    set context to "use".
    for m in modules do
      let mm as Map[Any, Any] be m.
      let lab be to_text(mm["name"]).
      if Strings.starts_with(lab, word) and len(items) < 200 then
        let key be lab + "/module".
        if not Collections.contains(seen, key) then
          Collections.push(seen, key).
          Collections.push(items, {"label": lab, "kind": "module",
                                   "detail": str_field(mm, "source"),
                                   "documentation": "", "module": lab}).
        end
      end
    end
  end

  if rc["found"] == false and not is_use then
    for kw in keywords() do
      let lab be to_text(kw).
      if Strings.starts_with(lab, word) and len(items) < 200 then
        Collections.push(items, {"label": lab, "kind": "keyword",
                                 "detail": "keyword", "documentation": "",
                                 "module": ""}).
      end
    end
    for pr in prelude_entries() do
      let prm as Map[Any, Any] be pr.
      let lab be to_text(prm["name"]).
      if Strings.starts_with(lab, word) and len(items) < 200 then
        let key be lab + "/prelude".
        if not Collections.contains(seen, key) then
          Collections.push(seen, key).
          Collections.push(items, {"label": lab, "kind": "prelude",
                                   "detail": str_field(prm, "signature"),
                                   "documentation": str_field(prm, "doc"),
                                   "module": ""}).
        end
      end
    end
    for bt in builtin_types() do
      let btm as Map[Any, Any] be bt.
      let lab be to_text(btm["name"]).
      if Strings.starts_with(lab, word) and len(items) < 200 then
        let key be lab + "/type".
        if not Collections.contains(seen, key) then
          Collections.push(seen, key).
          Collections.push(items, {"label": lab, "kind": "type",
                                   "detail": "builtin type",
                                   "documentation": str_field(btm, "doc"),
                                   "module": ""}).
        end
      end
    end
    for d in decls(source) do
      let dm as Map[Any, Any] be d.
      let dk be str_field(dm, "kind").
      if dk != "import" then
        let lab be str_field(dm, "name").
        if Strings.starts_with(lab, word) and len(items) < 200 then
          let key be lab + "/" + dk.
          if not Collections.contains(seen, key) then
            Collections.push(seen, key).
            Collections.push(items, {"label": lab, "kind": dk,
                                     "detail": str_field(dm, "detail"),
                                     "documentation": "", "module": ""}).
          end
        end
      end
    end
    for m in modules do
      let mm as Map[Any, Any] be m.
      let lab be to_text(mm["name"]).
      if Strings.starts_with(lab, word) and len(items) < 200 then
        let key be lab + "/module".
        if not Collections.contains(seen, key) then
          Collections.push(seen, key).
          Collections.push(items, {"label": lab, "kind": "module",
                                   "detail": str_field(mm, "source"),
                                   "documentation": "", "module": lab}).
        end
      end
    end
  end

  return {"line": ln, "col": col, "prefix": word, "context": context,
          "items": items}.
end

# POST /api/hover
function hover(modules as List[Any], source as Text, ln as Int, col as Int) as Map[Any, Any]
  let w be word_at(source, ln, col).
  if w["found"] == false then
    return {"found": false, "word": "", "kind": "", "signature": "",
            "documentation": "", "module": "", "source": "",
            "line": -1, "col": -1}.
  end
  let text be line_at(lines(source), ln).
  let rc be receiver_before(text, int_field(w, "start")).
  let rname be "".
  if rc["found"] == true then
    set rname to to_text(rc["name"]).
  end
  let r be resolve_name(modules, source, ln, to_text(w["word"]), rname).
  return {"found": r["found"], "word": r["word"], "kind": r["kind"],
          "signature": r["signature"], "documentation": r["documentation"],
          "module": r["module"], "source": r["source"],
          "line": r["line"], "col": r["col"]}.
end

# ---- signature help: locate the call around the cursor --------------------

# -> {found, name, receiver, active_parameter}
function call_at(modules as List[Any], source as Text, ln as Int, col as Int) as Map[Any, Any]
  let ls as List[Any] be lines(source).
  # Bounded window of text before the cursor (last 20 lines).
  let lo be ln - 20.
  if lo < 0 then
    set lo to 0.
  end
  let parts be [].
  let i be lo.
  while i < ln do
    Collections.push(parts, line_at(ls, i)).
    set i to i + 1.
  end
  let here be line_at(ls, ln).
  let c be col.
  if c > Strings.length(here) then
    set c to Strings.length(here).
  end
  if c < 0 then
    set c to 0.
  end
  Collections.push(parts, Strings.slice(here, 0, c)).
  let text be Strings.join(parts, "\n").
  let cur be Strings.length(text).
  # Walk back for the innermost unmatched '('.
  let depth be 0.
  let open be -1.
  let j be cur - 1.
  while j >= 0 do
    let ch be Strings.slice(text, j, j + 1).
    if ch == ")" then
      set depth to depth + 1.
    end
    if ch == "(" then
      if depth == 0 then
        set open to j.
        break.
      end
      set depth to depth - 1.
    end
    set j to j - 1.
  end
  if open < 0 then
    return {"found": false, "name": "", "receiver": "", "active_parameter": 0}.
  end
  # Callee: identifier (with optional `Mod.`) immediately before '('.
  let k be open - 1.
  while k >= 0 and (Strings.slice(text, k, k + 1) == " " or Strings.slice(text, k, k + 1) == "\t") do
    set k to k - 1.
  end
  let e2 be k + 1.
  while k >= 0 and (is_ident_char(Strings.slice(text, k, k + 1)) or Strings.slice(text, k, k + 1) == ".") do
    set k to k - 1.
  end
  let callee be Strings.slice(text, k + 1, e2).
  if callee == "" or Strings.slice(text, k + 1, k + 2) == "." then
    return {"found": false, "name": "", "receiver": "", "active_parameter": 0}.
  end
  # Split `Mod.fn`.
  let receiver be "".
  let fname be callee.
  let dot be Strings.find(callee, ".").
  if dot >= 0 then
    set receiver to Strings.slice(callee, 0, dot).
    set fname to Strings.slice(callee, dot + 1, Strings.length(callee)).
  end
  if fname == "" then
    return {"found": false, "name": "", "receiver": "", "active_parameter": 0}.
  end
  # Count depth-0 commas between '(' and the cursor.
  let active be 0.
  let d2 be 0.
  let p2 be open + 1.
  while p2 < cur do
    let ch2 be Strings.slice(text, p2, p2 + 1).
    if ch2 == "(" or ch2 == "[" or ch2 == "{" then
      set d2 to d2 + 1.
    end
    if ch2 == ")" or ch2 == "]" or ch2 == "}" then
      set d2 to d2 - 1.
    end
    if ch2 == "," and d2 == 0 then
      set active to active + 1.
    end
    set p2 to p2 + 1.
  end
  return {"found": true, "name": fname, "receiver": receiver,
          "active_parameter": active}.
end

# POST /api/signature
function signature_help(modules as List[Any], source as Text, ln as Int, col as Int) as Map[Any, Any]
  let call be call_at(modules, source, ln, col).
  if call["found"] == false then
    return {"found": false, "name": "", "signature": "", "documentation": "",
            "module": "", "active_parameter": 0}.
  end
  let res be resolve_name(modules, source, ln, to_text(call["name"]),
                          to_text(call["receiver"])).
  if res["found"] == false then
    return {"found": false, "name": call["name"], "signature": "",
            "documentation": "", "module": "", "active_parameter": 0}.
  end
  return {"found": true, "name": call["name"],
          "signature": res["signature"], "documentation": res["documentation"],
          "module": res["module"], "active_parameter": call["active_parameter"]}.
end

# POST /api/definition
function definition(modules as List[Any], source as Text, ln as Int, col as Int) as Map[Any, Any]
  let w be word_at(source, ln, col).
  if w["found"] == false then
    return {"found": false, "word": "", "kind": "", "source": "",
            "line": -1, "col": -1}.
  end
  let text be line_at(lines(source), ln).
  let rc be receiver_before(text, int_field(w, "start")).
  let rname be "".
  if rc["found"] == true then
    set rname to to_text(rc["name"]).
  end
  let r be resolve_name(modules, source, ln, to_text(w["word"]), rname).
  return {"found": r["found"], "word": r["word"], "kind": r["kind"],
          "source": r["source"], "line": r["line"], "col": r["col"]}.
end

# Word-boundary occurrences of `word` across the document.
function occurrences(source as Text, word as Text) as List[Any]
  let out be [].
  let wlen be Strings.length(word).
  if wlen == 0 then
    return out.
  end
  let ls as List[Any] be lines(source).
  let li be 0.
  while li < len(ls) do
    let text as Text be to_text(ls[li]).
    let n be Strings.length(text).
    let pos be 0.
    while pos < n do
      let rel be Strings.find(Strings.slice(text, pos, Strings.length(text)), word).
      if rel < 0 then
        break.
      end
      let s be pos + rel.
      let e be s + wlen.
      let ok be true.
      if s > 0 and is_ident_char(Strings.slice(text, s - 1, s)) then
        set ok to false.
      end
      if e < n and is_ident_char(Strings.slice(text, e, e + 1)) then
        set ok to false.
      end
      if ok then
        Collections.push(out, {"line": li, "col": s}).
      end
      set pos to s + 1.
    end
    set li to li + 1.
  end
  return out.
end

# POST /api/references
function references(source as Text, ln as Int, col as Int) as Map[Any, Any]
  let w be word_at(source, ln, col).
  if w["found"] == false then
    return {"word": "", "count": 0, "references": []}.
  end
  let word be to_text(w["word"]).
  let refs be occurrences(source, word).
  return {"word": word, "count": len(refs), "references": refs}.
end

# POST /api/rename -> {ok, reason?, word?, new_name?, count?, edits?}
# edits: [{line, col, length, new_text}] (LSP TextEdit shape; the whole
# identifier is replaced).
function rename_edits(source as Text, ln as Int, col as Int, new_name as Text) as Map[Any, Any]
  let w be word_at(source, ln, col).
  if w["found"] == false then
    return {"ok": false, "reason": "no identifier at the given position"}.
  end
  if not is_ident_start(Strings.slice(new_name, 0, 1)) then
    return {"ok": false, "reason": "new_name must be an identifier"}.
  end
  let i be 1.
  while i < Strings.length(new_name) do
    if not is_ident_char(Strings.slice(new_name, i, i + 1)) then
      return {"ok": false, "reason": "new_name must be an identifier"}.
    end
    set i to i + 1.
  end
  let word be to_text(w["word"]).
  let refs be occurrences(source, word).
  let edits be [].
  for r in refs do
    let rm as Map[Any, Any] be r.
    Collections.push(edits, {"line": rm["line"], "col": rm["col"],
                             "length": Strings.length(word),
                             "new_text": new_name}).
  end
  return {"ok": true, "word": word, "new_name": new_name,
          "count": len(edits), "edits": edits}.
end

# POST /api/symbols — document outline (imports excluded; the client
# nests children by `indent` if it wants a tree).
function document_symbols(source as Text) as List[Any]
  let out be [].
  for d in decls(source) do
    let dm as Map[Any, Any] be d.
    if str_field(dm, "kind") != "import" then
      Collections.push(out, {"kind": str_field(dm, "kind"),
                             "name": str_field(dm, "name"),
                             "line": int_field(dm, "line"),
                             "col": int_field(dm, "col"),
                             "indent": int_field(dm, "indent"),
                             "detail": str_field(dm, "detail")}).
    end
  end
  return out.
end

# ---- quick fixes ----------------------------------------------------------

function undefined_name_of(msg as Text) as Text
  let marker be "undefined name '".
  let s be Strings.find(msg, marker).
  if s < 0 then
    return "".
  end
  let rest be Strings.slice(msg, s + Strings.length(marker), Strings.length(msg)).
  let e be Strings.find(rest, "'").
  if e <= 0 then
    return "".
  end
  return Strings.slice(rest, 0, e).
end

# POST /api/code_actions — quick fixes for compiler diagnostics the API
# can solve from the stdlib index: an `undefined name 'X'` that some
# stdlib module provides becomes `Add 'use M.'`.
function code_actions(modules as List[Any], source as Text,
                      diagnostics as List[Any]) as List[Any]
  let actions be [].
  let used_modules be [].
  let last_import be -1.
  for d in decls(source) do
    let dm as Map[Any, Any] be d.
    if str_field(dm, "kind") == "import" then
      let il as Int be int_field(dm, "line").
      if il > last_import then
        set last_import to il.
      end
      Collections.push(used_modules, str_field(dm, "name")).
    end
  end
  let insert_line be last_import + 1.
  for d in diagnostics do
    if type_of(d) == "Map" then
      let dm as Map[Any, Any] be d.
      let name be undefined_name_of(str_field(dm, "message")).
      if name != "" then
        # Candidate providers: the name itself as a module, or every
        # stdlib module exposing a function/type of that name.
        let providers be [].
        if len(stdlib_module_named(modules, name)) > 0 then
          Collections.push(providers, name).
        end
        for m in modules do
          let mm as Map[Any, Any] be m.
          if str_field(mm, "name") != name then
            if len(stdlib_members([mm], name)) > 0 then
              Collections.push(providers, str_field(mm, "name")).
            end
          end
        end
        for prov in providers do
          let pname be to_text(prov).
          if not Collections.contains(used_modules, pname) then
            if not Collections.contains(used_modules, pname + "!") then
              Collections.push(used_modules, pname + "!").
              Collections.push(actions, {
                "title": "Add 'use " + pname + ".'",
                "kind": "quickfix",
                "message": str_field(dm, "message"),
                "edits": [{"line": insert_line, "col": 0, "length": 0,
                           "new_text": "use " + pname + ".\n"}]}).
            end
          end
        end
      end
    end
  end
  return actions.
end

# ---- search ---------------------------------------------------------------

# GET /api/symbols/search — case-insensitive substring search over the
# stdlib index and the programs stored in this API (cap 100).
function search_symbols(modules as List[Any], programs as List[Any],
                        q as Text) as List[Any]
  let out be [].
  let needle be Strings.lower(Strings.trim(q)).
  if needle == "" then
    return out.
  end
  for m in modules do
    let mm as Map[Any, Any] be m.
    let mname be str_field(mm, "name").
    if Strings.contains(Strings.lower(mname), needle) and len(out) < 100 then
      Collections.push(out, {"name": mname, "kind": "module",
                             "module": mname, "source": str_field(mm, "source"),
                             "line": 0, "detail": str_field(mm, "source")}).
    end
    let groups be [mm["functions"], mm["types"]].
    let kinds be ["function", "type"].
    let g be 0.
    while g < 2 do
      let items as List[Any] be groups[g].
      for it in items do
        let im as Map[Any, Any] be it.
        let iname be str_field(im, "name").
        if Strings.contains(Strings.lower(iname), needle) and len(out) < 100 then
          Collections.push(out, {"name": iname, "kind": to_text(kinds[g]),
                                 "module": mname, "source": str_field(mm, "source"),
                                 "line": int_field(im, "line"),
                                 "detail": str_field(im, "signature")}).
        end
      end
      set g to g + 1.
    end
  end
  for p in programs do
    if type_of(p) == "Map" and len(out) < 100 then
      let pm as Map[Any, Any] be p.
      for d in decls(str_field(pm, "source")) do
        let dm as Map[Any, Any] be d.
        if str_field(dm, "kind") != "import" and len(out) < 100 then
          if Strings.contains(Strings.lower(str_field(dm, "name")), needle) then
            Collections.push(out, {"name": str_field(dm, "name"),
                                   "kind": str_field(dm, "kind"),
                                   "module": "program " + str_field(pm, "name"),
                                   "source": "program:" + str_field(pm, "id"),
                                   "line": int_field(dm, "line"),
                                   "detail": str_field(dm, "detail")}).
          end
        end
      end
    end
  end
  return out.
end

# ---- diagnostics ----------------------------------------------------------

# One `por check` line -> structured diagnostic (0-based coordinates).
#   <path>:<line>:<col>: error|warning: <message>
function parse_diagnostic(line as Text) as Map[Any, Any]
  let raw be line.
  let severity be "error".
  let marker be ": error: ".
  let mi be Strings.find(line, marker).
  if mi < 0 then
    set marker to ": warning: ".
    set mi to Strings.find(line, marker).
    set severity to "warning".
  end
  if mi < 0 then
    return {"line": 0, "col": 0, "severity": severity,
            "message": line, "raw": raw, "parsed": false}.
  end
  let head be Strings.slice(line, 0, mi).
  let msg be Strings.slice(line, mi + Strings.length(marker), Strings.length(line)).
  let parts as List[Any] be Strings.split(head, ":").
  if len(parts) < 3 then
    return {"line": 0, "col": 0, "severity": severity,
            "message": msg, "raw": raw, "parsed": false}.
  end
  let col_s be to_text(parts[len(parts) - 1]).
  let line_s be to_text(parts[len(parts) - 2]).
  let ln1 be 0.
  let col1 be 0.
  let ok be true.
  attempt
    set ln1 to to_int(line_s).
    set col1 to to_int(col_s).
  rescue e as Error
    set ok to false.
  end
  if not ok or ln1 < 1 then
    return {"line": 0, "col": 0, "severity": severity,
            "message": msg, "raw": raw, "parsed": false}.
  end
  return {"line": ln1 - 1, "col": col1 - 1, "severity": severity,
          "message": msg, "raw": raw, "parsed": true}.
end

# Combined job output -> structured diagnostics (the compiler's OK line
# is dropped when the job succeeded).
function parse_check_output(out_text as Text, err_text as Text, ok as Bool) as List[Any]
  let all as List[Any] be Strings.split(out_text + "\n" + err_text, "\n").
  let diags be [].
  for ln in all do
    let line be Strings.trim(to_text(ln)).
    if Strings.length(line) > 0 then
      if not (ok and Strings.contains(line, ": OK (")) then
        Collections.push(diags, parse_diagnostic(line)).
      end
    end
  end
  return diags.
end
