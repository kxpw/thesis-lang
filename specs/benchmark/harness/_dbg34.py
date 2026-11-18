import os
import subprocess
import sys

here = r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines"
src = open(os.path.join(here, "main.py"), encoding="utf-8").read()
env = dict(os.environ)
env["BENCH_TASK"] = "wc-lines"

target = os.path.join(here, "_t5.py")
open(target, "w", encoding="utf-8", newline="\n").write(
    src + "\nimport os as _o2\n_o2.environ.pop('BENCH_TASK', None)\n"
)
proc = subprocess.run([sys.executable, "-B", "_t5.py"], cwd=here, input=b"a\nb\n", capture_output=True, env=env)
print(proc.returncode, repr(proc.stdout), repr(proc.stderr))
os.remove(target)
