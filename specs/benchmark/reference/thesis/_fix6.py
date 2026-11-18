import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")

cases = {
    "list-literal-ok": 'fn f(xs: List<Text>) -> List<Text>\n  intent "x"\n  example f(["a"]) => ["a"]\n  otherwise → xs\n',
    "list-literal-tab": 'fn f(xs: List<Text>) -> List<Text>\n  intent "x"\n  example f(["a", "b"]) => ["a\\tb", "c\\td"]\n  otherwise → xs\n',
    "list-literal-two": 'fn f(xs: List<Text>) -> List<Text>\n  intent "x"\n  example f(["a"]) => ["a", "b"]\n  otherwise → xs\n',
    "list-literal-three-elems": 'fn f(xs: List<Text>) -> List<Text>\n  intent "x"\n  example f(["a","b","c","d"]) => ["a", "b", "c", "d"]\n  otherwise → xs\n',
}
path = os.path.join(HERE, "_one.ths")
for name, text in cases.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:200].replace("\n", " | "))
