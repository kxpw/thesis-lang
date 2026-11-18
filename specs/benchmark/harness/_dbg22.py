import os
import sys

os.chdir(r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines")
os.environ["BENCH_TASK"] = "wc-lines"
src = open("main.py", encoding="utf-8").read()
old = """    code = solver(argv, data)
    return 0 if code is None else code"""
new = """    code = solver(argv, data)
    sys.stderr.write("TASK %r IN %r CODE %r\\n" % (task, task in SOLVERS, code))
    return 0 if code is None else code"""
assert old in src
src = src.replace(old, new).replace("exit_code(main(sys.argv[1:]))", "pass")
g = {"__name__": "__main__", "__file__": os.path.abspath("main.py")}
exec(compile(src, "main.py", "exec"), g)
print("rc", g["main"]([]), file=sys.stderr)
