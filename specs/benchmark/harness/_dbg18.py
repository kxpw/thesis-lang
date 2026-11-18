import os

os.chdir(r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines")
os.environ["BENCH_TASK"] = "wc-lines"
src = open("main.py", encoding="utf-8").read()
src = src.replace("exit_code(main(sys.argv[1:]))", "pass")
g = {"__name__": "__main__", "__file__": os.path.abspath("main.py")}
exec(compile(src, "main.py", "exec"), g)
print("solvers", len(g["SOLVERS"]))
print("task_of", g["task_of"](g["__file__"]))
g["BENCH_TASK"] = os.environ.get("BENCH_TASK")
print("rc", g["main"]([]))
