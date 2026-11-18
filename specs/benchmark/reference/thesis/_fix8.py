import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

cases = {
    "param-named-lines": 'fn g(lines: List<Text>) -> List<Text>\n  intent "y"\n  example g(["a"]) => ["a"]\n  otherwise → lines\n',
    "param-named-lines-plus-other": 'fn h(x: Int) -> Int\n  intent "y"\n  example h(1) => 1\n  otherwise → x\n\nfn g(lines: List<Text>) -> List<Text>\n  intent "y"\n  example g(["a"]) => ["a"]\n  otherwise → lines\n',
    "param-named-count": 'fn g(count: Int) -> Int\n  intent "y"\n  example g(1) => 1\n  otherwise → count\n\nfn z(lines: List<Text>) -> List<Text>\n  intent "q"\n  example z(["a"]) => ["a"]\n  otherwise → lines\n',
    "no-hint": 'fn g(lines: List<Text>, count: Int) -> List<Text>\n  intent "y"\n  example g(["a"], 1) => ["a"]\n  otherwise → lines\n\nfn z(lines: List<Text>) -> List<Text>\n  intent "q"\n  example z(["a"]) => ["a"]\n  otherwise → lines\n',
}
for name, text in cases.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:200].replace("\n", " | "))
