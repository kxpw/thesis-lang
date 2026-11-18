import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

lines = [
    'fn paste_pairs(lines: List<Text>) -> List<Text>',
    '  intent "x"',
    '  example paste_pairs([]) => []',
    '  let out: List<Text> = []',
    '  let index = 0',
    '  while index < len(lines)',
    '    out = append_line(out, paste_one(lines, index))',
    '    index = index + 2',
    '  otherwise → out',
]
for n in range(1, len(lines) + 1):
    text = "\n".join(lines[:n]) + "\n"
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    out = (proc.stdout + proc.stderr).strip().replace("\n", " | ")
    print(n, "->", out[:120])
