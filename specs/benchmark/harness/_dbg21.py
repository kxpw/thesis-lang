import io
import os
import sys

os.chdir(r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines")
os.environ["BENCH_TASK"] = "wc-lines"
src = open("main.py", encoding="utf-8").read()
replacement = "sys.stderr.write('TASK %r IN %r RC %r\\n' % (task, task in SOLVERS, solver(argv, data)))\n    return 0"
src = src.replace("    code = solver(argv, data)\n    return 0 if code is None else code", replacement)
src = src.replace("exit_code(main(sys.argv[1:]))", "pass")
g = {"__name__": "__main__", "__file__": os.path.abspath("main.py")}
exec(compile(src, "main.py", "exec"), g)
print("rc", g["main"]([]), file=sys.stderr)
