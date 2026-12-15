function fib(n as Int) as Int
  if n < 2 then return n.
  return fib(n - 1) + fib(n - 2).
end.
print(fib(10)).
