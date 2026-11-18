import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

full = (
    'fn paste_pairs(lines: List<Text>) -> List[Text]\n'
    '  intent "\u6bcf\u4e24\u884c\u7528\u5236\u8868\u7b26\u62fc\u6210\u4e00\u884c\uff1b\u5947\u6570\u884c\u65f6\u6700\u540e\u4e00\u884c\u539f\u6837\u3002"\n'
    '  example paste_pairs(["a", "b", "c", "d"]) => ["a\\tb", "c\\td"]\n'
    '  example paste_pairs(["a", "b", "c"]) => ["a\\tb", "c"]\n'
    '  example paste_pairs([]) => []\n'
    '  let out: List<Text> = []\n'
    '  let index = 0\n'
    '  while index < len(lines)\n'
    '    out = append_line(out, paste_one(lines, index))\n'
    '    index = index + 2\n'
    '  otherwise → out\n'
)
variants = {"full": full}
# 去掉 while 体
variants["no-while-body"] = full.replace("  while index < len(lines)\n    out = append_line(out, paste_one(lines, index))\n    index = index + 2\n", "")
# 去掉 intent
variants["no-intent"] = "\n".join(line for line in full.split("\n") if "intent" not in line)
# 去掉第一个 tab example
variants["no-first-tab-example"] = "\n".join(
    line for line in full.split("\n") if '["a", "b", "c", "d"]' not in line
)
for name, text in variants.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:150].replace("\n", " | "))
