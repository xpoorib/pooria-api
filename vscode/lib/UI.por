# UI module: retained-mode widget tree with a real terminal renderer and a
# deterministic snapshot renderer.
#
# A UI is a tree of nodes attached to a tree handle:
#   let ui be UI.create("My App").
#   let root be UI.root(ui).
#   let panel be UI.box(ui, root, {"border": true, "pad": 1}).
#   let title be UI.text(ui, panel, "Hello").
#   let name be UI.input(ui, panel, "ada", {"placeholder": "your name"}).
#   let go be UI.button(ui, panel, "Greet", {"action": "greet"}).
#   UI.render(ui).                        # draws to the terminal
#   let grid be UI.snapshot(ui).          # same layout as a Text grid
#
# Rendering backends (ext/ui_ext.c), both driven by the same layout code:
#   - TERMINAL: writes the laid-out text (box-drawing borders, wrapped
#     labels, [ Button ] and [ input___ ] widgets) to stdout or a file;
#     with ANSI enabled it clears the screen and prints the title.
#   - SNAPSHOT: returns the grid as Text for tests and headless use.
#
# Events come from the terminal when stdin is a TTY (arrow keys, enter,
# tab, backspace, escape, printable characters decoded from raw bytes via
# ui_pump). Without a TTY pump returns an empty list: no synthetic events.
# Applications are a loop: pump -> update state -> render.
#
# This is a terminal toolkit, not a GUI toolkit: there are no pixels,
# windows or fonts. The node kinds are box, text, button, input, spacer
# and progress; modals stack over the root; focus is explicit.

use Strings.
use Collections.

native ui_new(title as Text) as Int.
native ui_close(tree as Int) as Void.
native ui_add(tree as Int, parent as Int, kind as Text, label as Any, opts as Map[Any, Any]) as Int.
native ui_set(tree as Int, node as Int, key as Text, value as Any) as Void.
native ui_get(tree as Int, node as Int, key as Text) as Any.
native ui_find(tree as Int, id as Text) as Int.
native ui_clear(tree as Int) as Void.
native ui_focus(tree as Int, node as Int) as Void.
native ui_focused(tree as Int) as Int.
native ui_size(tree as Int, width as Int, height as Int) as Void.
native ui_ansi(tree as Int, enabled as Bool) as Void.
native ui_snapshot(tree as Int, width as Int) as Text.
native ui_render(tree as Int, path as Any) as Text.
native ui_pump(tree as Int) as List[Any].
native ui_modal_push(tree as Int, title as Text) as Int.
native ui_modal_pop(tree as Int) as Void.
native ui_modal_depth(tree as Int) as Int.

type UiEvent {
  kind as Text,
  key as Text,
  ch as Text
}

type UiTheme {
  ansi as Bool,
  width as Int
}

# ---- lifecycle -------------------------------------------------------------

# Create a UI tree with a root vertical box. Returns the tree handle.
function create(title as Text) as Int
  return ui_new(title).
end

# Root node serial (0 means "the current root": the top modal if any).
function root(tree as Int) as Int
  return 0.
end

function close(tree as Int) as Void
  ui_close(tree).
end

# ---- widget constructors ---------------------------------------------------

# Add a box (container). Options: border: Bool, pad: Int, horizontal: Bool, id: Text.
function box(tree as Int, parent as Int, opts as Map[Any, Any]) as Int
  return ui_add(tree, parent, "box", nil, opts).
end

# Add a wrapped text label.
function text(tree as Int, parent as Int, label as Text) as Int
  return ui_add(tree, parent, "text", label, {}).
end

function text_opts(tree as Int, parent as Int, label as Text, opts as Map[Any, Any]) as Int
  return ui_add(tree, parent, "text", label, opts).
end

# Add a button. Options: action: Text, id: Text.
function button(tree as Int, parent as Int, label as Text) as Int
  return ui_add(tree, parent, "button", label, {}).
end

function button_opts(tree as Int, parent as Int, label as Text, opts as Map[Any, Any]) as Int
  return ui_add(tree, parent, "button", label, opts).
end

# Add an editable input showing `value` (may be ""). Options: placeholder, id.
function input(tree as Int, parent as Int, value as Text, opts as Map[Any, Any]) as Int
  return ui_add(tree, parent, "input", value, opts).
end

# Add a blank line / vertical gap.
function spacer(tree as Int, parent as Int) as Int
  return ui_add(tree, parent, "spacer", nil, {}).
end

# Add a progress bar showing `percent` (0..100).
function progress(tree as Int, parent as Int, percent as Num) as Int
  let opts be {"percent": percent}.
  return ui_add(tree, parent, "progress", nil, opts).
end

# ---- updates ---------------------------------------------------------------

# Set a node's value: key is "text" | "value" | "placeholder" | "percent".
function set_value(tree as Int, node as Int, key as Text, value as Any) as Void
  ui_set(tree, node, key, value).
end

function get(tree as Int, node as Int, key as Text) as Any
  return ui_get(tree, node, key).
end

# Find a node by its "id" option; returns its serial or 0.
function find(tree as Int, id as Text) as Int
  return ui_find(tree, id).
end

function clear(tree as Int) as Void
  ui_clear(tree).
end

function focus(tree as Int, node as Int) as Void
  ui_focus(tree, node).
end

function focused(tree as Int) as Int
  return ui_focused(tree).
end

function size(tree as Int, width as Int, height as Int) as Void
  ui_size(tree, width, height).
end

function ansi(tree as Int, enabled as Bool) as Void
  ui_ansi(tree, enabled).
end

# ---- rendering -------------------------------------------------------------

# Render to stdout (or to the file at `path` when given) and return the
# rendered text.
function render(tree as Int) as Text
  return ui_render(tree, nil).
end

function render_to(tree as Int, path as Text) as Text
  return ui_render(tree, path).
end

# The rendered grid as Text, at the tree's width (or `width` when > 0).
function snapshot(tree as Int, width as Int) as Text
  if width > 0 then
    return ui_snapshot(tree, width).
  end
  return ui_snapshot(tree, 0).
end

# ---- modals ----------------------------------------------------------------

# Push a modal box; nodes added with parent 0 go into it. Returns its serial.
function modal_push(tree as Int, title as Text) as Int
  return ui_modal_push(tree, title).
end

function modal_pop(tree as Int) as Void
  ui_modal_pop(tree).
end

function modal_depth(tree as Int) as Int
  return ui_modal_depth(tree).
end

# ---- events ----------------------------------------------------------------

# Non-blocking read of pending key events. Returns List[UiEvent]; empty when
# stdin is not a terminal or nothing is waiting.
function pump(tree as Int) as List[UiEvent]
  let raw be ui_pump(tree).
  let out be [].
  for item in raw do
    let em as Map[Any, Any] be item.
    Collections.push(out, UiEvent {
      kind: to_text(em["kind"]),
      key: to_text(em["key"]),
      ch: safe_text(em, "ch")
    }).
  end
  return out.
end

function safe_text(m as Map[Any, Any], key as Text) as Text
  for k in m do
    if to_text(k) == key then
      return to_text(m[k]).
    end
  end
  return "".
end

# Apply a text-editing key to an input node's value. Returns the new value.
function edit_input(tree as Int, node as Int, ev as UiEvent) as Text
  let cur be to_text(ui_get(tree, node, "value")).
  if ev.kind != "key" then
    return cur.
  end
  if ev.key == "char" then
    let nextv be cur + ev.ch.
    ui_set(tree, node, "value", nextv).
    return nextv.
  end
  if ev.key == "backspace" then
    let n be len(cur).
    if n > 0 then
      let nextv be slice_text(cur, 0, n - 1).
      ui_set(tree, node, "value", nextv).
      return nextv.
    end
  end
  return cur.
end

function slice_text(t as Text, start as Int, stop as Int) as Text
  return Strings.slice(t, start, stop).
end

