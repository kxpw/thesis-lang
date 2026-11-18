import os
import sys

here = os.getcwd()
os.chdir(os.path.join(os.path.dirname(here), "reference", "python", "wc-lines"))
src = open("main.py", encoding="utf-8").read()
src = src.replace("raise SystemExit(main(sys.argv[1:]))", "import sys as s2; s2.stderr.write('REGN=%d\\n' % len(SOLVERS))")
g = {"__name__": "__main__", "__file__": os.path.abspath("main.py")}
exec(compile(src, "main.py", "exec"), g)
sys.stderr.write("after: regn=%d task=%r has=%s\n" % (len(g["SOLVERS"]), g["task_of"](g["__file__"]), g["task_of"](g["__file__"]) in g["SOLVERS"]))
