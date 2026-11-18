import os
import sys

here = os.path.dirname(os.path.abspath(__file__))
path = os.path.join(os.path.dirname(here), "reference", "python", "wc-lines", "main.py")
src = open(path, encoding="utf-8").read()
marker = "raise SystemExit(main(sys.argv[1:]))"
src = src.replace(marker, "print('RESULT', main(sys.argv[1:]), file=sys.stderr)")

g = {"__name__": "__main__", "__file__": path}
body = src + "\nprint('ALIVE', len(SOLVERS), file=sys.stderr)\n"
exec(compile(body, path, "exec"), g)
