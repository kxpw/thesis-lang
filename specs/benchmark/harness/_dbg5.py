import io
import os
import sys
import traceback

here = os.path.dirname(os.path.abspath(__file__))
path = os.path.join(os.path.dirname(here), "reference", "python", "wc-lines", "main.py")
src = open(path, encoding="utf-8").read()
marker = "raise SystemExit(main(sys.argv[1:]))"
assert marker in src, "marker missing"
src = src.replace(marker, "print('RESULT', main(sys.argv[1:]), file=sys.stderr)")

g = {"__name__": "__main__", "__file__": path}
try:
    exec(compile(src, path, "exec"), g)
except BaseException:
    traceback.print_exc(file=sys.stderr)
