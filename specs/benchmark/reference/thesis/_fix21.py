import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

cases = {
    "param-index-let-index": 'fn a(out: List<Text>, index: Int) -> List<Text>\n  intent "x"\n  example a([], 0) => []\n  let index2 = index\n  otherwise → out\n',
    "param-index-let-same": 'fn a(out: List<Text>, index: Int) -> List<Text>\n  intent "x"\n  example a([], 0) => []\n  let index = 0\n  otherwise → out\n',
    "no-conflict": 'fn a(lines: List<Text>) -> List<Text>\n  intent "x"\n  example a([]) => []\n  let index = 0\n  otherwise → lines\n',
}
for name, text in cases.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:200].replace("\n", " | "))
