import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

cases = {
    "two-empty-list-lets": 'fn a() -> List<Text>\n  intent "x"\n  example a() => []\n  let out: List<Text> = []\n  otherwise → out\n\nfn b() -> List<Text>\n  intent "y"\n  example b() => []\n  let out: List<Text> = []\n  otherwise → out\n',
    "empty-let-then-fn": 'fn a() -> List<Text>\n  intent "x"\n  example a() => []\n  let out: List<Text> = []\n  otherwise → out\n\nfn b(lines: List<Text>) -> List<Text>\n  intent "y"\n  example b([]) => []\n  otherwise → lines\n',
    "empty-let-with-param": 'fn b(lines: List<Text>) -> List<Text>\n  intent "y"\n  example b([]) => []\n  let out: List<Text> = []\n  otherwise → out\n',
}
for name, text in cases.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:220].replace("\n", " | "))
