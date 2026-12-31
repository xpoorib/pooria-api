# Map insert and lookup churn.
let m as Map[Text, Int] be {}.
let i as Int be 0.
while i < 100000 do
  let k be "k" + to_text(i).
  set m[k] to i.
  set i to i + 1.
end
let total as Int be 0.
set i to 0.
while i < 100000 do
  let k be "k" + to_text(i).
  set total to total + m[k].
  set i to i + 1.
end
print(len(m) + total / 100000).
