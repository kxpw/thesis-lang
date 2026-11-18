import os

os.chdir(r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines")
os.environ["BENCH_TASK"] = "wc-lines"
src = open("main.py", encoding="utf-8").read()
src = src.replace("exit_code(main(sys.argv[1:]))", "pass")
g = {"__name__": "__main__", "__file__": os.path.abspath("main.py")}
exec(compile(src, "main.py", "exec"), g)

main = g["main"]
print("solvers len", len(g["SOLVERS"]))
print("contains", "wc-lines" in g["SOLVERS"])
print("get", g["SOLVERS"].get("wc-lines"))
print("env", repr(os.environ.get("BENCH_TASK")))
print("task_of", g["task_of"](g["__file__"]))
print("rc", main([]))
print("after rc, solvers len", len(g["SOLVERS"]))
print("after rc, contains", "wc-lines" in g["SOLVERS"])
