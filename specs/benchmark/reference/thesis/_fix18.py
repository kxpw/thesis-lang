import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

# 候选 1：完整片段 + paste_pairs 的签名行（截断在签名处）
candidates = {
    "truncated-at-signature": (
        'fn take_last(lines: List<Text>, count: Int) -> List<Text>\n'
        '  intent "y"\n'
        '  example take_last(["a"], 0) => []\n'
        '  otherwise → lines\n'
        '\n'
        'fn paste_pairs(lines: List<Text>) -> List[Text]\n'
    ),
    "cut_char_range-pattern": (
        'fn cut_char_range(text: Text, start: Int, stop: Int) -> List<Text>\n'
        '  intent "y"\n'
        '  example cut_char_range("", 1, 2) => []\n'
        '  let out: List<Text> = []\n'
        '  so far so bad\n'
    ),
    "dash-in-intent": (
        'fn g(lines: List<Text>) -> List<Text>\n'
        '  intent "a — b"\n'
        '  example g([]) => []\n'
        '  otherwise → lines\n'
    ),
}
for name, text in candidates.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:220].replace("\n", " | "))
