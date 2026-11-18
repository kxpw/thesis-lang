import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")
lines = io.open(os.path.join(HERE, "_t.ths"), encoding="utf-8").read().split("\n")

# 用第 175 行的截断作为起点，逐行删掉前面的行来缩小
base = lines[:175]
for drop in range(100, 175):
    body = base[droplines:] if False else None

# 依次尝试「丢掉前 N 行」的若干候选
best = None
for start in range(0, 175, 5):
    body = "\n".join(base[start:]) + "\nfn main(out: Console) -> Unit\n  intent \"n/a\"\n  otherwise → println(out, \"x\")\n"
    io.open(path, "w", encoding="utf-8", newline="\n").write(body)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    out = (proc.stdout + proc.stderr).strip().replace("\n", " | ")
    if "读到了符号 [" in out:
        best = start
        print("start", start, "->", out[:140])
        break
    if "括号没有关上" in out:
        print("start", start, "->", out[:140])
        best = start
        break
if best is None:
    print("no repro")
