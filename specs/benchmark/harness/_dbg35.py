import os
import subprocess
import sys

here = r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines"
env = dict(os.environ)

# 1) 把文件改成在 main 前后打标记，看流程走到哪一步
src = open(os.path.join(here, "main.py"), encoding="utf-8").read()
marker = "raise SystemExit(main(sys.argv[1:]))"
patched = src.replace(
    marker,
    'import sys as _s\n_s.stderr.write("PRE\\n")\n_r = main(sys.argv[1:])\n_s.stderr.write("POST %r\\n" % (_r,))',
)
target = os.path.join(here, "_t7.py")
open(target, "w", encoding="utf-8", newline="\n").write(patched)
proc = subprocess.run([sys.executable, "-B", "_t7.py"], cwd=here, input=b"a\nb\n", capture_output=True, env=env)
print("patched:", proc.returncode, repr(proc.stdout), repr(proc.stderr))
os.remove(target)

# 2) 逐段删除：只保留前半（到 task_of 定义为止）
cut = src[: src.find("def main(argv")]
open(target, "w", encoding="utf-8", newline="\n").write(
    cut + "\nimport sys as _s2\n_s2.stderr.write('SOLVERS=%d\\n' % len(SOLVERS))\n"
)
proc = subprocess.run([sys.executable, "-B", "_t7.py"], cwd=here, input=b"a\nb\n", capture_output=True, env=env)
print("head-only:", proc.returncode, repr(proc.stdout), repr(proc.stderr)[:200])
os.remove(target)
