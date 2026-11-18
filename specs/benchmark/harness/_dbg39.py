import io
import os
import subprocess
import sys

here = r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines"
src = io.open(os.path.join(here, "main.py"), encoding="utf-8").read()
env = dict(os.environ)
target = os.path.join(here, "_tb.py")
io.open(target, "w", encoding="utf-8", newline="\n").write(src)
proc = subprocess.run([sys.executable, "-B", target], cwd=here, input=b"a\nb\n", capture_output=True, env=env)
print(proc.returncode, repr(proc.stdout), repr(proc.stderr))
os.remove(target)

proc = subprocess.run([sys.executable, "-c", "print(1)"], cwd=here, capture_output=True, env=env)
print("plain python -c:", proc.returncode, repr(proc.stdout))
proc = subprocess.run([sys.executable, "-B", "-c", "import sys; print(2)"], cwd=here, capture_output=True, env=env)
print("python -B -c:", proc.returncode, repr(proc.stdout))
