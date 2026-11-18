import io
import os
import subprocess
import sys

here = r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines"
src = io.open(os.path.join(here, "main.py"), encoding="utf-8").read()
env = dict(os.environ)
target = os.path.join(here, "_tc.py")

variants = [
    ("orig", src),
    ("pop-bench-task", src + "\nimport os as _o\n_o.environ.pop('BENCH_TASK', None)\n"),
    ("stderr-flush-before", src.replace('raise SystemExit(main(sys.argv[1:]))', 'sys.stderr.write("X\\n")\nraise SystemExit(main(sys.argv[1:]))')),
    ("os-exit", src.replace('raise SystemExit(main(sys.argv[1:]))', 'import os as _o\n_o._exit(main(sys.argv[1:]))')),
]
for name, body in variants:
    io.open(target, "w", encoding="utf-8", newline="\n").write(body)
    proc = subprocess.run([sys.executable, "-B", "_tc.py"], cwd=here, input=b"a\nb\n", capture_output=True, env=env)
    print(name, proc.returncode, repr(proc.stdout), repr(proc.stderr))
os.remove(target)
