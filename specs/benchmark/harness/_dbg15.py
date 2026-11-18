import sys

src = open(r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines\main.py", encoding="utf-8").read()
print("count:", src.count("S" + "OLVERS"))
print("lens:", [len(line) for line in src.splitlines() if "_TASK_IDS = [" in line or "SOLVERS" in line])
for line in src.splitlines():
    if "SOLVERS" in line or "_TASK_IDS" in line:
        print(repr(line))
