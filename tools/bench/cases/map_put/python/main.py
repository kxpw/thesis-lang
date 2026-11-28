N = 10_000
KEYS = 5_000

m = {}
for i in range(N):
    k = i % KEYS
    m[k] = i

total = sum(m.values())
print(total + len(m) * 1_000_000)
