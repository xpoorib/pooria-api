# envelope.por — {ok,data} / {ok,error} JSON envelopes for the POORIA
# Language API (api/).
#
# Every response is an envelope, matching the JSON API layer contract of
# the language project (docs/language-spec.md section 12.13):
#
#   {"ok": true,  "data": ...}                          success
#   {"ok": false, "error": {"code": "...", "message": "..."}}   failure
#
# `errors()` is the Web error handler: it converts every Error raised by
# a handler, the body parser or validation into an envelope instead of
# the framework's default shape. Register it AFTER App.start_app (which
# resets the handler to the framework default).
use Web.
use App.
use Strings.
use JSON.

# Success envelope with an explicit HTTP status (200, 201).
function ok(status as Int, data as Any) as WebResponse
  return Web.json(status, {"ok": true, "data": data}).
end

# 204 with an empty body (spec 12.13 no_content).
function no_content() as WebResponse
  return Web.no_content().
end

# Error envelope: HTTP status + machine-readable code + human message.
function error(status as Int, code as Text, message as Text) as WebResponse
  return Web.json(status, {"ok": false, "error": {"code": code, "message": message}}).
end

# Map a raised Error to an envelope. Codes follow the framework kinds:
# json/fault -> 400 bad_request, validation -> 422 validation,
# not_found/conflict/... keep their kind, 5xx never leaks messages.
# Validation field maps are exposed additively as error.fields.
function errors() as Func
  return function(e as Error, req as WebRequest) as Any
    let kind be App.error_kind(e).
    let status be App.status_of(kind).
    let code be kind.
    if kind == "json" or kind == "fault" then
      set status to 400.
      set code to "bad_request".
    end
    if status >= 500 then
      return error(status, "internal", "internal server error").
    end
    # App validation faults carry a JSON field map in their message. Keep
    # the v1 code/message shape and expose that map additively as fields.
    if kind == "validation" then
      let parsed as Any be JSON.decode_or(App.error_message(e), nil).
      if type_of(parsed) == "Map" then
        return Web.json(status, {"ok": false, "error": {
          "code": code, "message": App.error_message(e), "fields": parsed
        }}).
      end
    end
    return error(status, code, App.error_message(e)).
  end.
end
