import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

# 最小化：只有 take_last 里那两条 + paste_pairs 一个函数
cases = {
    "minus-in-example": 'fn take_last(lines: List[Text], count: Int) -> List[Text]\n  intent "y"\n  example take_last(["a"], -1) => []\n  when count < 1 → []\n  otherwise → lines\n\nfn z(lines: List[Text]) -> List[Text]\n  intent "q"\n  example z(["a"]) => ["a"]\n  otherwise → lines\n',
    "minus-removed": 'fn take_last(lines: List[Text], count: Int) -> List[Text]\n  intent "y"\n  example take_last(["a"], 1) => []\n  when count < 1 → []\n  otherwise → lines\n\nfn z(lines: List[Text]) -> List[Text]\n  intent "q"\n  example z(["a"]) => ["a"]\n  otherwise → lines\n',
    "minus-in-int-example-simple": 'fn g(n: Int) -> Int\n  intent "y"\n  example g(-1) => 0\n  otherwise → n\n\nfn z(lines: List<Text>) -> List<Text>\n  intent "q"\n  example z(["a"]) => ["a"]\n  otherwise → lines\n',
}
for name, text in cases.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:250].replace("\n", " | "))
