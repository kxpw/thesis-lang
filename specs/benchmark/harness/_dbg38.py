import io
import os
import subprocess
import sys

here = r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines"
src = io.open(os.path.join(here, "main.py"), encoding="utf-8").read()
env = dict(os.environ)
target = os.path.join(here, "_ta.py")


def run(body, data=b"a\nb\n"):
    io.open(target, "w", encoding="utf-8", newline="\n").write(body)
    proc = subprocess.run([sys.executable, "-B", "_ta.py"], cwd=here, input=data, capture_output=True, env=env)
    return proc.returncode, proc.stdout[:120], proc.stderr[:200]


# 变体 1：只留 main 与守卫（删掉所有 solve_ 函数体，只保留一个）
head_cut = src.find('def solve_wc_bytes')
guard = src[src.find('def main(argv'):]
solver_one = src[src.find('def solve_wc_lines'):src.find('def solve_wc_words')]
minimal = (
    'import os\nimport sys\n\n\n'
    + solver_one
    + '\n\n_TASK_IDS = ["wc-lines"]\nSOLVERS = {}\nfor _t in _TASK_IDS:\n    SOLVERS[_t] = globals()["solve_" + _t.replace("-", "_")]\n\n\ndef task_of(entry):\n    return "wc-lines"\n\n\n'
    + guard.replace('main(sys.argv[1:])', 'main(["_t"])')
)
print("minimal:", run(minimal))

# 变体 2：原文件里把 main 换成直接写死 task
patched = src.replace(
    'task = os.environ.get("BENCH_TASK") or task_of(__file__)', 'task = "wc-lines"'
)
print("hardcoded task:", run(patched))

os.remove(target)
