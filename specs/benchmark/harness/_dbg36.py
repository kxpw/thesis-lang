import os
import subprocess
import sys

here = r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines"
env = dict(os.environ)

tests = {
    "full": open(os.path.join(here, "main.py"), encoding="utf-8").read(),
    "no-guard-body": open(os.path.join(here, "main.py"), encoding="utf-8").read().replace(
        "raise SystemExit(main(sys.argv[1:]))", "main(sys.argv[1:])"
    ),
    "no-guard-exit0": open(os.path.join(here, "main.py"), encoding="utf-8").read().replace(
        "raise SystemExit(main(sys.argv[1:]))", "raise SystemExit(0)"
    ),
}

target = os.path.join(here, "_t8.py")
for name, body in tests.items():
    open(target, "w", encoding="utf-8", newline="\n").write(body)
    proc = subprocess.run([sys.executable, "-B", "_t8.py"], cwd=here, input=b"a\nb\n", capture_output=True, env=env)
    print(name, proc.returncode, repr(proc.stdout), repr(proc.stderr)[:120])
os.remove(target)
