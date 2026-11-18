import io
import os
import sys

os.environ.pop("BENCH_TASK", None)
path = os.path.join("F:\\wt", "3.5", "specs", "benchmark", "reference", "python", "wc-lines", "main.py")
src = open(path, encoding="utf-8").read()
g = {"__name__": "__main__", "__file__": path}

real_stdin = sys.stdin
sys.stdin = io.TextIOWrapper(io.BytesIO(b"ab\ncd\n"), encoding="utf-8", newline="")
try:
    exec(compile(src, "main.py", "exec"), g)
except SystemExit as exc:
    print("exit", exc.code)
except BaseException as exc:  # noqa: BLE001
    import traceback

    traceback.print_exc()
finally:
    sys.stdin = real_stdin
