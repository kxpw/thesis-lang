import os, runpy, sys
here = os.getcwd()
print("harness cwd:", here, file=sys.stderr)
os.chdir(os.path.join(os.path.dirname(here), "reference", "python", "wc-lines"))
sys.argv = ["main.py"]
sys.path.insert(0, "")
try:
    runpy.run_path("main.py", run_name="__main__")
except SystemExit as exc:
    sys.stderr.write("exit=%r\n" % (exc.code,))
