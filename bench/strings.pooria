use Strings.
use Collections.
# String building and inspection.
let parts be [].
let i as Int be 0.
while i < 20000 do
  let xs be [i, i + 1, i + 2].
  let s be Strings.join(xs, ",").
  set parts to Collections.push(parts, s).
  set i to i + 1.
end
print(len(parts) + Strings.length(Collections.pop(parts))).
