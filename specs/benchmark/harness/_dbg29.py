import os
import subprocess
import sys

path = r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines\main.py"
env = dict(os.environ)
env["BENCH_TASK"] = "wc-lines"
for label, cmd in [
    ("baseline", [sys.executable, "-B", path]),
    ("grep-main", [sys.executable, "-B", "-X", "no_site", path]),
]:
    proc = subprocess.run(cmd, input=b"ab\ncd\n", capture_output=True, env=env)
    print(label, "rc=", proc.returncode, "out=", proc.stdout[:80], "err=", proc.stderr[:300])

# 直接把 main.py 复制成极简版本，看是不是文件本身的问题
simple = os.path.join(os.path.dirname(path), "_simple.py")
open(simple, "w", encoding="utf-8", newline="\n").write(
    "import sys\n"
    "sys.stdout.buffer.write(b'plain\\n')\n"
    "sys.stderr.buffer.write(b'err\\n')\n"
    "raise SystemExit(4)\n"
)
proc = subprocess.run([sys.executable, "-B", simple], input=b"ab\n", capture_output=True)
print("simple rc=", proc.returncode, "out=", proc.stdout, "err=", proc.stderr)
os.remove(simple)
