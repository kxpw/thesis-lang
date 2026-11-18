ROUNDS = 3
N = 30


def fib(n):
    if n < 2:
        return n
    return fib(n - 1) + fib(n - 2)


total = 0
for _ in range(ROUNDS):
    total += fib(N)
print(total)
