use Math.
# Num (double) arithmetic and native math calls.
let x as Num be 1.0.
let i as Int be 0.
while i < 1000000 do
  set x to x + Math.sqrt(x + 1.0) * 0.5.
  set i to i + 1.
end
print(x > 0.0).
