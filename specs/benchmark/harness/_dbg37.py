import io
import os
import subprocess
import sys

here = r"F:\wt\3.5\specs\benchmark\reference\python\wc-lines"
src = io.open(os.path.join(here, "main.py"), encoding="utf-8").read()
env = dict(os.environ)

variants = {
    "A-docstring-sys": '"""迷你复现。"""\n\nimport sys\n\n\ndef solve_wc_lines(argv, data):\n    return "%d\\n" % len(data.split("\\n"))\n\n\n_TASK_IDS = ["wc-lines"]\nSOLVERS = {}\nfor _t in _TASK_IDS:\n    SOLVERS[_t] = globals()["solve_" + _t.replace("-", "_")]\n\n\ndef main(argv):\n    task = "wc-lines"\n    data = sys.stdin.buffer.read().decode("utf-8")\n    sys.stdout.buffer.write(SOLVERS[task](argv, data).encode())\n    return 0\n\n\nif __name__ == "__main__":\n    raise SystemExit(main(sys.argv[1:]))\n',
    "B-no-docstring": 'import sys\n\n\ndef solve_wc_lines(argv, data):\n    return "%d\\n" % len(data.split("\\n"))\n\n\n_TASK_IDS = ["wc-lines"]\nSOLVERS = {}\nfor _t in _TASK_IDS:\n    SOLVERS[_t] = globals()["solve_" + _t.replace("-", "_")]\n\n\ndef main(argv):\n    task = "wc-lines"\n    data = sys.stdin.buffer.read().decode("utf-8")\n    sys.stdout.buffer.write(SOLVERS[task](argv, data).encode())\n    return 0\n\n\nif __name__ == "__main__":\n    raise SystemExit(main(sys.argv[1:]))\n',
}

target = os.path.join(here, "_t9.py")
for name, body in variants.items():
    io.open(target, "w", encoding="utf-8", newline="\n").write(body)
    proc = subprocess.run([sys.executable, "-B", "_t9.py"], cwd=here, input=b"a\nb\n", capture_output=True, env=env)
    print(name, proc.returncode, repr(proc.stdout), repr(proc.stderr)[:100])
os.remove(target)
