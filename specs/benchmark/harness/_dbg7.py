import os
import sys

here = os.path.dirname(os.path.abspath(__file__))
path = os.path.join(os.path.dirname(here), "reference", "python", "wc-lines", "main.py")
src = open(path, encoding="utf-8").read()
marker = "raise SystemExit(main(sys.argv[1:]))"
target = os.environ.get("BENCH_TASK") or "from-path:" + path[-20:]
probe = (
    "print('ENV', repr(os.environ.get('BENCH_TASK')), 'TOF', task_of(__file__),"
    " 'HAS', (" + repr(target) + ") in SOLVERS, file=sys.stderr)"
)
src = src.replace(marker, probe + "\nraise SystemExit(main(sys.argv[1:]))")

g = {"__name__": "__main__", "__file__": path}
exec(compile(src, path, "exec"), g)
