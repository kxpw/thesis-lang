import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

cases = {
    "result-int": 'fn g(lines: List<Text>) -> Result<Int, IoError>\n  intent "x"\n  example g([]) => Ok(0)\n  otherwise → Ok(0)\n',
    "dash-in-intent": 'fn g(a: List<Text>) -> List<Text>\n  intent "a — b"\n  example g([]) => []\n  otherwise → a\n',
    "nonempty + dash intent": 'fn g(a: List<Text>) -> List<Text>\n  intent "a — b"\n  example g(["x"]) => ["x"]\n  otherwise → a\n',
    "second fn identity": 'fn first(x: Int) -> Int\n  intent "x"\n  example first(1) => 1\n  otherwise → x\n\nfn g(a: List<Text>) -> List<Text>\n  intent "y"\n  example g([]) => []\n  otherwise → a\n',
}
for name, text in cases.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:180].replace("\n", " | "))
