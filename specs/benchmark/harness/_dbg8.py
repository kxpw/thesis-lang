import os
import sys

here = os.path.dirname(os.path.abspath(__file__))
path = os.path.join(os.path.dirname(here), "reference", "python", "wc-lines", "main.py")
src = open(path, encoding="utf-8").read()
print("TASK_IDS count:", src.count("_TASK_IDS = ["))
print("first id at:", src.find("_TASK_IDS"))
print("SOLVERS at:", src.find("SOLVERS: dict"))
print("def main at:", src.find("def main(argv"))
print("guard at:", src.find('if __name__'))
for line_no, line in enumerate(src.splitlines(), 1):
    if "_TASK_IDS" in line or "SOLVERS" in line:
        print(line_no, line[:90])
