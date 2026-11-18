import json
import os
import subprocess
import sys

os.chdir(r"F:\wt\3.5\specs\benchmark")
proc = subprocess.run(
    [sys.executable, "-B", "harness/judge.py", "--task", "tasks/write-lines-filtered",
     "--lang", "python", "--impl", "reference/python/write-lines-filtered", "--json", "--keep"],
    capture_output=True, text=True, encoding="utf-8",
)
print(proc.stderr.strip().splitlines()[-1])
root = proc.stderr.strip().splitlines()[-1].split(": ", 1)[1]
work = os.path.join(root, "case1", "work")
print("work:", work)
print("files:", os.listdir(work))
env = dict(os.environ)
env["BENCH_TASK"] = "write-lines-filtered"
entry = os.path.join(root, "ws", "src", "main.py")
run = subprocess.run([sys.executable, "-B", entry, "zh.txt", "out.txt"], cwd=work, capture_output=True, env=env)
print("rc:", run.returncode, run.stdout[:100], run.stderr[:300])
out = os.path.join(work, "out.txt")
print("out exists:", os.path.exists(out))
if os.path.exists(out):
    print("out bytes:", open(out, "rb").read())
