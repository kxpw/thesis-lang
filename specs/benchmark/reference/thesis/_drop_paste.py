"""把 text.ths 里的 paste_pairs / paste_one 去掉，然后整份重试。"""

import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "text.ths")
lines = io.open(path, encoding="utf-8").read().split("\n")

starts = [i for i, line in enumerate(lines) if line.startswith("fn ")]
drop = set()
for index, name in enumerate(starts):
    if lines[name] in ("fn paste_pairs(lines: List<Text>) -> List<Text>", "fn paste_one(lines: List<Text>, index: Int) -> Text"):
        drop.add(name)

out = []
for index, line in enumerate(lines):
    if index in drop:
        continue
    out.append(line)
io.open(os.path.join(HERE, "_x.ths"), "w", encoding="utf-8", newline="\n").write("\n".join(out))
print("dropped:", drop)
