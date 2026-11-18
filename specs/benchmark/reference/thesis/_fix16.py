import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")
lines = io.open(os.path.join(HERE, "_t.ths"), encoding="utf-8").read().split("\n")
base = lines[:175]

lo, hi = 0, 175
while hi - lo > 1:
    mid = (lo + hi) // 2
    body = "\n".join(base[mid:]) + "\nfn main(out: Console) -> Unit\n  intent \"n/a\"\n  otherwise → println(out, \"x\")\n"
    io.open(path, "w", encoding="utf-8", newline="\n").write(body)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    out = proc.stdout + proc.stderr
    if "读到了符号 [" in out or "括号没有关上" in out:
        lo = mid
    else:
        hi = mid
print("minimal start line (0-based):", lo)
print("\n".join(base[lo:]))
