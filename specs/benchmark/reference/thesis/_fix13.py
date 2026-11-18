import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")
lines = io.open(os.path.join(HERE, "_t.ths"), encoding="utf-8").read().split("\n")

# 从第 175 行（paste_pairs 开头）往前逐段截，找最小可复现截断
for cut in range(170, 200):
    body = "\n".join(lines[:cut]) + "\n" + "fn main(out: Console) -> Unit\n  intent \"n/a\"\n  otherwise → println(out, \"x\")\n"
    io.open(path, "w", encoding="utf-8", newline="\n").write(body)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    out = (proc.stdout + proc.stderr).strip().replace("\n", " | ")
    if "括号没有关上" in out or "读到了符号 [" in out:
        print(cut, "->", out[:160])
        break
