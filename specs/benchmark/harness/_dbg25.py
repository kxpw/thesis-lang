import os
import sys

os.chdir(r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines")
os.environ["BENCH_TASK"] = "wc-lines"
src = open("main.py", encoding="utf-8").read()
g = {"__name__": "__main__", "__file__": os.path.abspath("main.py")}
exec(compile(src.replace("exit_code(main(sys.argv[1:]))", "pass"), "main.py", "exec"), g)
print("entry in solvers:", "__main__" in g["SOLVERS"], file=sys.stderr)
print("main ->", repr(g["main"]([])), file=sys.stderr)
print("sys.argv ->", sys.argv, file=sys.stderr)
