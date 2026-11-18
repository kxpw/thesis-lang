import os
import sys

sys.stdin.reconfigure(encoding="utf-8", errors="replace", newline="")
sys.stdout.reconfigure(encoding="utf-8", newline="\n")

g = {"__name__": "probe", "__file__": os.environ["REF_PATH"]}
src = open(os.environ["REF_PATH"], encoding="utf-8").read()
src = src.replace('raise SystemExit(main(sys.argv[1:]))', "pass")
exec(compile(src, "main.py", "exec"), g)
print("solvers", len(g["SOLVERS"]), flush=True)
print("keys", [k for k in g["SOLVERS"] if "wc" in k][:6], flush=True)
print("task", g["task_of"](os.environ["REF_PATH"]), flush=True)
print("env", repr(os.environ.get("BENCH_TASK")), flush=True)
