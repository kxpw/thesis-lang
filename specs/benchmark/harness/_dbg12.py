import os
import runpy
import sys

here = os.getcwd()
os.chdir(os.path.join(os.path.dirname(here), "reference", "python", "wc-lines"))
print("cwd", os.getcwd(), file=sys.stderr)
print("exists", os.path.exists("main.py"), file=sys.stderr)
src = open("main.py", encoding="utf-8").read()
print("bytes", len(src), "TOF?", "def task_of" in src, "REG?", "for _task_id in _TASK_IDS" in src, file=sys.stderr)
sys.argv = ["main.py"]
g = runpy.run_path("main.py", run_name="__main__")
