# JSON module: parse and serialise JSON, plus URL percent-encoding.
#
# The codec is src/json.c (also used by the package manager): strict
# parsing, depth-limited, rejects trailing garbage. Values map naturally:
#   JSON object -> Map[Text, Any], array -> List[Any], string -> Text,
#   number -> Int when integral and in range else Num, true/false -> Bool,
#   null -> nil. Records serialise as objects of their fields.
#
# Errors: "fault" with the parser's message on malformed input.

use Strings.
use Collections.

native json_encode(v as Any) as Text.
native json_encode_pretty(v as Any) as Text.
native json_decode(text as Text) as Any.
native url_encode(text as Text) as Text.
native url_decode(text as Text) as Text.

# Serialise a value to compact JSON.
function encode(v as Any) as Text
  return json_encode(v).
end

# Serialise to 2-space indented JSON (for logs, files, responses).
function pretty(v as Any) as Text
  return json_encode_pretty(v).
end

# Parse JSON text. Raises Error kind "fault" on invalid input.
function decode(text as Text) as Any
  return json_decode(text).
end

# Parse JSON; return `default` when the text is malformed instead of raising.
function decode_or(text as Text, default as Any) as Any
  attempt
    return json_decode(text).
  rescue e as Error
    return default.
  end
end

# True when `text` is valid JSON.
function is_valid(text as Text) as Bool
  attempt
    let v be json_decode(text).
    return true.
  rescue e as Error
    return false.
  end
end

# RFC 3986 percent-encoding (unreserved: A-Z a-z 0-9 - . _ ~; space -> %20).
function url_encode_value(text as Text) as Text
  return url_encode(text).
end

function url_decode_value(text as Text) as Text
  return url_decode(text).
end

# Encode a Map[Text, Text] as application/x-www-form-urlencoded.
function form_encode(fields as Map[Any, Any]) as Text
  let out be "".
  let first be true.
  for k in fields do
    let ks be to_text(k).
    let vs be to_text(fields[k]).
    if not first then
      set out to out + "&".
    end
    set first to false.
    set out to out + url_encode(ks) + "=" + url_encode(vs).
  end
  return out.
end

# Decode application/x-www-form-urlencoded text to Map[Text, Text].
function form_decode(text as Text) as Map[Any, Any]
  let out be {}.
  let pairs be split_on(text, "&").
  for i from 0 to len(pairs) - 1 do
    let pair be to_text(pairs[i]).
    if Strings.length(pair) > 0 then
      let eq be -1.
      let j be 0.
      while j < Strings.length(pair) do
        if Strings.slice(pair, j, j + 1) == "=" and eq < 0 then
          set eq to j.
        end
        set j to j + 1.
      end
      if eq >= 0 then
        let k be url_decode(Strings.slice(pair, 0, eq)).
        let v be url_decode(Strings.slice(pair, eq + 1, Strings.length(pair))).
        set out[k] to v.
      end
    end
  end
  return out.
end

# Split `t` on `sep` (non-empty) into List[Text]-compatible List[Any].
function split_on(t as Text, sep as Text) as List[Any]
  let out be [].
  let cur be "".
  let i be 0.
  let n be Strings.length(t).
  let sl be Strings.length(sep).
  if sl == 0 then
    Collections.push(out, t).
    return out.
  end
  while i < n do
    if i + sl <= n and Strings.slice(t, i, i + sl) == sep then
      Collections.push(out, cur).
      set cur to "".
      set i to i + sl.
    else
      set cur to cur + Strings.slice(t, i, i + 1).
      set i to i + 1.
    end
  end
  Collections.push(out, cur).
  return out.
end
