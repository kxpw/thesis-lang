import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

cases = {
    "empty-arg-list-let": 'fn f(xs: List<Text>) -> List<Text>\n  intent "x"\n  example f([]) => []\n  let out: List<Text> = []\n  otherwise → out\n',
    "empty-arg-let-int": 'fn f(xs: List<Text>) -> List<Text>\n  intent "x"\n  example f([]) => []\n  let n = 0\n  otherwise → xs\n',
    "other-empty-arg": 'fn f(xs: List<Int>) -> List<Int>\n  intent "x"\n  example f([]) => []\n  let out: List<Int> = []\n  otherwise → out\n',
    "empty-arg-let-empty-other": 'fn f(xs: List<Text>) -> Text\n  intent "x"\n  example f([]) => ""\n  let out: List<Text> = []\n  otherwise → ""\n',
}
for name, text in cases.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:180].replace("\n", " | "))
