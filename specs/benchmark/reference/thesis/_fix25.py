import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

cases = {
    "two-empty-examples-then-let": 'fn f(xs: List<Text>) -> List<Text>\n  intent "x"\n  example f([]) => []\n  example f(["a"]) => ["a"]\n  let out: List<Text> = []\n  otherwise → out\n',
    "one-empty-example-then-let": 'fn f(xs: List<Text>) -> List<Text>\n  intent "x"\n  example f(["a"]) => ["a"]\n  example f([]) => []\n  let out: List<Text> = []\n  otherwise → out\n',
    "empty-example-let-same-name": 'fn f(xs: List<Text>) -> List<Text>\n  intent "x"\n  example f([]) => []\n  let xs2: List<Text> = []\n  otherwise → xs2\n',
    "empty-example-let-out": 'fn f(xs: List<Text>) -> List<Text>\n  intent "x"\n  example f([]) => []\n  let out: List<Text> = []\n  otherwise → out\n',
}
for name, text in cases.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:170].replace("\n", " | "))
