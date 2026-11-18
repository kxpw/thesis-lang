import io
import os
import sys

os.chdir(r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines")
os.environ["BENCH_TASK"] = "wc-lines"
src = open("main.py", encoding="utf-8").read()
src = src.replace("exit_code(main(sys.argv[1:]))", "pass")
g = {"__name__": "__main__", "__file__": os.path.abspath("main.py")}
exec(compile(src, "main.py", "exec"), g)
read_text = g["read_text"]
data = read_text()
print("data", repr(data), file=sys.stderr)
r = g["solve_wc_lines"]([], data)
print("direct", repr(r), file=sys.stderr)
r2 = g["SOLVERS"]["wc-lines"]([], data)
print("via dict", repr(r2), file=sys.stderr)
print("main", g["main"]([]), file=sys.stderr)
