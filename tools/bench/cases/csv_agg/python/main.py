import sys

# 与 thesis / Go 版本同一个算法：按 \n 切行、按 , 切列，
# 第 0 列与第 2 列解析成整数后聚合。

with open(sys.argv[1], encoding="utf-8", newline="") as f:
    text = f.read()

lines = text.split("\n")
total = 0
count = 0
peak = 0
for line in lines:
    parts = line.split(",")
    id_value = int(parts[0])
    value = int(parts[2])
    total += id_value + value
    count += 1
    if value > peak:
        peak = value
print(total + count * 1_000_000 + peak)
