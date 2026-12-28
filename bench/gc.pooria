use Collections.
# Allocation churn: short-lived objects force the collector to work.
let keep be [].
let i as Int be 0.
while i < 20000 do
  let chunk be [].
  let j as Int be 0.
  while j < 50 do
    set chunk to Collections.push(chunk, [j, j + 1, j + 2]).
    set j to j + 1.
  end
  set keep to [len(chunk)].
  set i to i + 1.
end
print(keep[0]).
