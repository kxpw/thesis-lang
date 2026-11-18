import sys

sys.argv = ["main.py"]
path = sys.argv[0]
src = open(r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines\main.py", encoding="utf-8").read()
g = {"__name__": "notmain", "__file__": r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines\main.py"}
exec(compile(src, "main.py", "exec"), g)
print("solvers", len(g["SOLVERS"]))
print("task_of", g["task_of"](g["__file__"]))
print(g["SOLVERS"].get("wc-lines"))
