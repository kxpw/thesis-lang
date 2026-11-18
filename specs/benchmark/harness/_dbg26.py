import os
import sys

os.chdir(r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines")
print("BENCH_TASK env:", repr(os.environ.get("BENCH_TASK")), file=sys.stderr)
sys.stdout.reconfigure(encoding="utf-8", newline="\n")
sys.stderr.reconfigure(encoding="utf-8", newline="\n")
g = {"__name__": "__main__", "__file__": os.path.abspath("main.py")}
try:
    exec(compile(open("main.py", encoding="utf-8").read(), "main.py", "exec"), g)
except SystemExit as exc:
    sys.stderr.write("SystemExit %r\n" % (exc.code,))
    sys.stderr.flush()
