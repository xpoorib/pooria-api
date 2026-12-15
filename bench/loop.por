# Integer arithmetic loop.
let i as Int be 0.
let acc as Int be 0.
while i < 5000000 do
  set acc to acc + i * 2 - (i / 3).
  set i to i + 1.
end
print(acc).
