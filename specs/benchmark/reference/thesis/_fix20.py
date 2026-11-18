import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_t.ths")

lines = io.open(os.path.join(HERE, "_t.ths"), encoding="utf-8").read().split("\n")
candidates = {}
start_names = [i for i, line in enumerate(lines) if line.startswith("fn ") or line.startswith("enum ")]
for index in range(len(start_names) - 1):
    head = start_names[index]
    tail = start_names[index + 1]
    name = lines[head].split("(")[0].replace("fn ", "")
    candidates[name] = "\n".join(lines[head:tail]) + "\n"
print("blocks:", len(candidates))

path_one = os.path.join(HERE, "_one.ths")
for name, text in candidates.items():
    io.open(path_one, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path_one], capture_output=True, text=True, encoding="utf-8", errors="replace")
    out = (proc.stdout + proc.stderr).strip().replace("\n", " | ")
    if "读到了符号 [" in out:
        print("FOUND:", name)
        print(out[:200])
        print(text)
        break
else:
    print("none reproduced")
