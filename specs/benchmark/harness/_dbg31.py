"""在 main.py 本体上做增量缩减，找出丢输出的那一段。"""

import os
import subprocess
import sys

path = r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines\main.py"
env = dict(os.environ)
env["BENCH_TASK"] = "wc-lines"
src = open(path, encoding="utf-8").read()

variants = {
    "full": src,
    "no-guard": src.replace("raise SystemExit(main(sys.argv[1:]))", "pass")
    + "\nsys.stdout.buffer.write(b'END\\n')\nsys.stderr.buffer.write(b'EEND\\n')\nraise SystemExit(6)\n",
    "no-guard-no-finally": src.replace("raise SystemExit(main(sys.argv[1:]))", "pass"),
}

for name, body in variants.items():
    target = os.path.join(os.path.dirname(path), "_t2.py")
    open(target, "w", encoding="utf-8", newline="\n").write(body)
    proc = subprocess.run([sys.executable, "-B", target], input=b"ab\ncd\n", capture_output=True, env=env)
    print(name, "rc=", proc.returncode, "out=", proc.stdout[:80], "err=", proc.stderr[:120])
    os.remove(target)
