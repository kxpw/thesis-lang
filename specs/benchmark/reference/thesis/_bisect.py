"""把 _t.ths 按函数声明切段，找出哪一段单独拿出来就报「括号没有关上」。"""

import io
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = r"F:\wt\3.5\specs\benchmark\reference\thesis\_frag"

lines = io.open(HERE + r"\_t.ths", encoding="utf-8").read().split("\n")
starts = [i for i, line in enumerate(lines) if line.startswith("fn ") or line.startswith("enum ")]
starts.append(len(lines))
head = lines[: starts[0]]

STUB = ['fn main(out: Console) -> Unit', '  intent "n/a"', '  otherwise → println(out, "x")', ""]

for index in range(len(starts) - 1):
    block = lines[starts[index]: starts[index + 1]]
    text = "\n".join(head + block + STUB)
    path = HERE + r"\_one.ths"
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "test", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    output = proc.stdout + proc.stderr
    if "括号没有关上" in output or "FAIL" in output:
        print("BLOCK", block[0])
        print(output[:600])
        break
