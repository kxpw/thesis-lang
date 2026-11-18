import os
import sys

here = os.path.dirname(os.path.abspath(__file__))
path = os.path.join(os.path.dirname(here), "reference", "python", "wc-lines", "main.py")
if not os.path.exists(path):
    path = os.path.join(os.path.dirname(here), "reference", "python_typed", "wc-lines", "main.py")
print("USING", path, flush=True)
src = open(path, encoding="utf-8").read()
print("TASK_IDS", src.count("_TASK_IDS = ["), flush=True)
print("SOLVERS", src.count("SOLVERS: dict[str, object] = {}"), flush=True)
g = {"__name__": "__main__", "__file__": path}
src = src.replace("raise SystemExit(main(sys.argv[1:]))", "print('SOLVERS', len(SOLVERS), file=sys.stderr)\nraise SystemExit(main(sys.argv[1:]))")
exec(compile(src, path, "exec"), g)
