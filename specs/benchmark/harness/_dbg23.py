import os
import sys

os.chdir(r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines")
os.environ["BENCH_TASK"] = "wc-lines"
src = open("main.py", encoding="utf-8").read()
p = src.find("def task_of")
print("task_of at", p, "line", src.count("\n", 0, p) + 1)
seg = src[p:p + 400]
print(repr(seg))
q = src.find("for _task_id in _TASK_IDS")
print("registry at", q, "line", src.count("\n", 0, q) + 1)
print(repr(src[q:q + 200]))
