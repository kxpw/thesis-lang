"""逐行二分：找出 main.py 里哪个导入导致 stdout 丢失。"""

import os
import subprocess
import sys

base = os.path.dirname(r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines\main.py")
env = dict(os.environ)
env["BENCH_TASK"] = "wc-lines"

bodies = {
    "only-sys": "import sys\n",
    "sys+os": "import sys, os\n",
    "sys+base64": "import sys, base64\n",
    "sys+json": "import sys, json\n",
    "all-imports": "import sys, os, base64, json\n",
}
tail = "sys.stdout.buffer.write(b'GOT\\n')\nsys.stderr.buffer.write(b'E\\n')\nraise SystemExit(5)\n"

for name, head in bodies.items():
    target = os.path.join(base, "_t.py")
    open(target, "w", encoding="utf-8", newline="\n").write(head + tail)
    proc = subprocess.run([sys.executable, "-B", target], input=b"x\n", capture_output=True, env=env)
    print(name, "rc=", proc.returncode, "out=", proc.stdout, "err=", proc.stderr[:80])
    os.remove(target)
