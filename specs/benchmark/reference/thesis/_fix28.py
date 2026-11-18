import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

cases = {
    "empty-example-and-let-list": 'fn f(xs: List<Text>) -> List<Text>\n  intent "x"\n  example f([]) => []\n  let out: List<Text> = []\n  otherwise → out\n',
    "empty-example-and-let-list-second-fn": 'fn g(a: Int) -> Int\n  intent "z"\n  example g(1) => 1\n  otherwise → a\n\nfn f(xs: List<Text>) -> List<Text>\n  intent "x"\n  example f([]) => []\n  let out: List<Text> = []\n  otherwise → out\n',
    "empty-example-and-let-int": 'fn f(xs: List<Text>) -> List<Int>\n  intent "x"\n  example f([]) => []\n  let out: List<Int> = []\n  otherwise → out\n',
    "nonempty-example-and-let-list": 'fn f(xs: List<Text>) -> List<Text>\n  intent "x"\n  example f(["a"]) => ["a"]\n  let out: List<Text> = []\n  otherwise → out\n',
}
for name, text in cases.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:170].replace("\n", " | "))
