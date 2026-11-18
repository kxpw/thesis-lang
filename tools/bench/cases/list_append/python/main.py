N = 1_000_000

xs = []
for i in range(N):
    xs.append(i * 7)

total = 0
for x in xs:
    total += x
print(total + len(xs))
