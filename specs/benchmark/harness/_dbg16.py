import os
import sys

path = os.path.join("F:\\wt", "3.5", "specs", "benchmark", "reference", "python", "wc-lines", "main.py")
g = {"__name__": "notmain", "__file__": path}
exec(compile(open(path, encoding="utf-8").read(), "main.py", "exec"), g)
print("solvers", len(g["SOLVERS"]))
print("has", "wc-lines" in g["SOLVERS"])
print("task", g["task_of"](path))
print("rc", g["main"]([]))
