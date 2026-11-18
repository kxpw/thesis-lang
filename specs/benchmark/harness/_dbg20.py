import os
os.chdir(r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines")
os.environ["BENCH_TASK"] = "wc-lines"
src = open("main.py", encoding="utf-8").read()
src = src.replace("exit_code(main(sys.argv[1:]))", "pass")
g = {"__name__": "__main__", "__file__": os.path.abspath("main.py")}
exec(compile(src, "main.py", "exec"), g)
main = g["main"]
real_get = g["SOLVERS"].get
def traced_get(key, default=None):
    print("GET", repr(key), "found", key in g["SOLVERS"])
    return real_get(key, default)
g["SOLVERS"].get = traced_get
print("rc", main([]))
