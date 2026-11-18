import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")

lines = io.open(os.path.join(HERE, "_t.ths"), encoding="utf-8").read().split("\n")
head_end = next(i for i, line in enumerate(lines) if line.startswith("fn "))
start = next(i for i, line in enumerate(lines) if line.startswith("fn take_last"))
end = next(i for i, line in enumerate(lines) if line.startswith("fn paste_pairs"))
block = lines[start:end]
stub = [
    "fn main(out: Console) -> Unit",
    '  intent "n/a"',
    '  otherwise → println(out, "x")',
    "",
]
text = "\n".join(lines[:head_end] + [""] + block + stub)
path = os.path.join(HERE, "_one.ths")
io.open(path, "w", encoding="utf-8", newline="\n").write(text)
proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
print((proc.stdout + proc.stderr)[:800])
print("---- block:")
print("\n".join(block))
