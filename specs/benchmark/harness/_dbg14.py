import os
import sys

here = os.getcwd()
os.chdir(os.path.join(os.path.dirname(here), "reference", "python", "wc-lines"))
sys.argv = ["main.py"]
sys.stdin.reconfigure(encoding="utf-8", errors="replace", newline="")
sys.stdout.reconfigure(encoding="utf-8", newline="\n")
sys.stderr.reconfigure(encoding="utf-8", newline="\n")
src = open("main.py", encoding="utf-8").read()
src = src.replace("raise SystemExit(main(sys.argv[1:]))", "print('main->', main([]), file=sys.stderr)")
g = {"__name__": "__main__", "__file__": os.path.abspath("main.py")}
exec(compile(src, "main.py", "exec"), g)
sys.stderr.write("has=%s\n" % (g["task_of"](g["__file__"]) in g["SOLVERS"]))
