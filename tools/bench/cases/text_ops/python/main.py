N = 20_000

total = 0
for i in range(N):
    row = "row-" + str(i) + ",alpha," + str(i * 7)
    parts = row.split(",")
    joined = "|".join(parts)
    found = joined.find("alpha")
    total += len(joined) + found
print(total)
