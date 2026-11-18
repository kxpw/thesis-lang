import os
import subprocess
import sys

here = r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines"
src = open(os.path.join(here, "main.py"), encoding="utf-8").read()
marker = "raise SystemExit(main(sys.argv[1:]))"
replacement = 'sys.stdout.write("MARKER\\n")\nsys.stderr.write("ERRMARK\\n")'
assert marker in src
target = os.path.join(here, "_t3.py")
open(target, "w", encoding="utf-8", newline="\n").write(src.replace(marker, replacement))
env = dict(os.environ)
env["BENCH_TASK"] = "wc-lines"
proc = subprocess.run([sys.executable, "-B", "_t3.py"], cwd=here, input=b"a\nb\n", capture_output=True, env=env)
print(proc.returncode, repr(proc.stdout), repr(proc.stderr))
os.remove(target)
