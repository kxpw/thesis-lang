import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")
lines = io.open(os.path.join(HERE, "_t.ths"), encoding="utf-8").read().split("\n")

# 逐行删掉，看是哪个函数本身触发。
head_end = next(i for i, line in enumerate(lines) if line.startswith("fn "))
starts = [i for i, line in enumerate(lines) if line.startswith("fn ") or line.startswith("enum ")]
starts.append(len(lines))
stub = ["fn main(out: Console) -> Unit", '  intent "n/a"', '  otherwise → println(out, "x")', ""]

best = None
for index in range(len(starts) - 1):
    head = lines[head_end:starts[index]]
    body = "\n".join(head + lines[starts[index]:starts[index + 1]] + stub)
    io.open(path, "w", encoding="utf-8", newline="\n").write(body)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    out = (proc.stdout + proc.stderr).strip().replace("\n", " | ")
    if "读到了符号 [" in out:
        print("CULPRIT:", lines[starts[index]])
        print(body)
        break
else:
    print("no block alone reproduces")
