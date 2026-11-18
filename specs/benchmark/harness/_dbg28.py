import os
import subprocess
import sys

path = r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines\main.py"
env = dict(os.environ)
env["BENCH_TASK"] = "wc-lines"
tests = [
    ([sys.executable, "-B", path], b"ab\ncd\n"),
    ([sys.executable, path], b"ab\ncd\n"),
    ([sys.executable, "-B", "-c", "import sys; sys.stdout.buffer.write(b'ok\\n')"], b"x\n"),
]
for cmd, data in tests:
    proc = subprocess.run(cmd, input=data, capture_output=True, env=env)
    print(cmd[-2:], "rc=", proc.returncode, "out=", proc.stdout[:60], "err=", proc.stderr[:200])
