N = 10_000
KEYS = 5_000

s = set()
for i in range(N):
    k = i % KEYS
    s.add(k)

print(len(s))
