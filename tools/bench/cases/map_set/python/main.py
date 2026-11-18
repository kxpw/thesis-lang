N = 10_000
KEYS = 5_000

m = {}
s = set()
for i in range(N):
    k = i % KEYS
    m[k] = i
    s.add(k)

total = sum(m.values())
print(total + len(m) * 1_000_000 + len(s))
