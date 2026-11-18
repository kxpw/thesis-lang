"""把 _t.ths 逐段缩小，找出第一个「括号没有关上」的最小片段。"""

import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")

lines = io.open(os.path.join(HERE, "_t.ths"), encoding="utf-8").read().split("\n")
starts = [i for i, line in enumerate(lines) if line.startswith("fn ") or line.startswith("enum ")]
starts.append(len(lines))

STUB = ['fn main(out: Console) -> Unit', '  intent "n/a"', '  otherwise → println(out, "x")', ""]

path = os.path.join(HERE, "_one.ths")
for index in range(len(starts) - 1):
    block = lines[starts[index]: starts[index + 1]]
    text = "\n".join(block + STUB)
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    output = proc.stdout + proc.stderr
    if "括号没有关上" in output:
        print("CULPRIT:", block[0])
        print(text)
        break

# 再对整份文件逐行截断，看错误位置是否随内容移动
for cut in (60, 120, 180, 196):
    io.open(path, "w", encoding="utf-8", newline="\n").write("\n".join(lines[:cut]) + "\n")
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(cut, "->", (proc.stdout + proc.stderr).strip()[:120].replace("\n", " | "))
