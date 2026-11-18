import os
import sys

here = os.path.dirname(os.path.abspath(__file__))
path = os.path.join(os.path.dirname(here), "reference", "python", "wc-lines", "main.py")
print(path)
print(os.path.exists(path))
src = open(path, encoding="utf-8").read()
print("len", len(src))
print("has _TASK_IDS", "_TASK_IDS = [" in src)
print("has SOLVERS", "SOLVERS: dict[str, object] = {}" in src)
print("solve_wc_lines", "def solve_wc_lines" in src)
