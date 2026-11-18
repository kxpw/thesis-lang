import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

cases = {
    "empty-list-arg-in-example": 'fn f(xs: List<Text>) -> List<Text>\n  intent "x"\n  example f([]) => []\n  otherwise → xs\n',
    "empty-list-arg-second-fn": 'fn g(a: Int) -> Int\n  intent "y"\n  example g(1) => 1\n  otherwise → a\n\nfn f(xs: List<Text>) -> List<Text>\n  intent "x"\n  example f([]) => []\n  otherwise → xs\n',
    "empty-list-arg-only-value": 'fn f(xs: List<Text>) -> Int\n  intent "x"\n  example f([]) => 0\n  otherwise → len(xs)\n',
}
for name, text in cases.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:200].replace("\n", " | "))
