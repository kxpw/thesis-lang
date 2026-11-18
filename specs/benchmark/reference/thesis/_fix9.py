import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

body_variants = {
    "A-below": 'fn take_last(lines: List<Text>, count: Int) -> List<Text>\n  intent "y"\n  example take_last(["a"], 1) => []\n  when count < 1 → []\n  otherwise → lines\n',
    "B-no-when": 'fn take_last(lines: List<Text>, count: Int) -> List<Text>\n  intent "y"\n  example take_last(["a"], 1) => []\n  otherwise → lines\n',
    "C-nonempty-example": 'fn take_last(lines: List<Text>, count: Int) -> List<Text>\n  intent "y"\n  example take_last(["a"], 1) => ["a"]\n  when count < 1 → []\n  otherwise → lines\n',
    "D-no-empty-list": 'fn take_last(lines: List<Text>, count: Int) -> List<Text>\n  intent "y"\n  example take_last(["a"], 1) => lines\n  when count < 1 → lines\n  otherwise → lines\n',
}
TAIL = '\n\nfn z(lines: List<Text>) -> List<Text>\n  intent "q"\n  example z(["a"]) => ["a"]\n  otherwise → lines\n'
for name, text in body_variants.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text + TAIL)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:180].replace("\n", " | "))
