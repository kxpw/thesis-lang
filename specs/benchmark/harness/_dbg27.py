import os
import sys

os.chdir(r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines")
sys.stdout.reconfigure(encoding="utf-8", newline="\n")
sys.stderr.reconfigure(encoding="utf-8", newline="\n")
src = open("main.py", encoding="utf-8").read()
src = src.replace('sys.stderr.write("no solver for task %r\\n" % task)', 'sys.stderr.write("NO SOLVER %r IN %r\\n" % (task, sorted(SOLVERS)[:3]))')
g = {"__name__": "__main__", "__file__": os.path.abspath("main.py")}
try:
    exec(compile(src, "main.py", "exec"), g)
except SystemExit as exc:
    sys.stderr.write("SystemExit %r\n" % (exc.code,))
    sys.stderr.flush()
