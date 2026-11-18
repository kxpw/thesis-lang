import os
import subprocess
import sys

here = r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines"
src = open(os.path.join(here, "main.py"), encoding="utf-8").read()
env = dict(os.environ)
env["BENCH_TASK"] = "wc-lines"

# 方案：把 main(...) 的结果先打出来，再原样 SystemExit
marker = "raise SystemExit(main(sys.argv[1:]))"
replacement = "import sys as _s; _s.stderr.write('RC=%r\\n' % (main(sys.argv[1:]),))"
target = os.path.join(here, "_t4.py")
open(target, "w", encoding="utf-8", newline="\n").write(src.replace(marker, replacement))
proc = subprocess.run([sys.executable, "-B", "_t4.py"], cwd=here, input=b"a\nb\n", capture_output=True, env=env)
print(proc.returncode, repr(proc.stdout), repr(proc.stderr))
os.remove(target)
