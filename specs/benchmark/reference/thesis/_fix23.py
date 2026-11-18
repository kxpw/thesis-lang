import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

cases = {
    "empty-example-then-index": (
        'fn paste_pairs(lines: List[Text]) -> List[Text]\n'
        '  intent "x"\n'
        '  example paste_pairs([]) => []\n'
        '  let out: List<Text> = []\n'
        '  let index = 0\n'
        '  otherwise → out\n'
    ),
    "empty-example-then-list": (
        'fn paste_pairs(lines: List<Text>) -> List[Text]\n'
        '  intent "x"\n'
        '  example paste_pairs([]) => []\n'
        '  let out: List<Text> = []\n'
        '  otherwise → out\n'
    ),
    "empty-arg-only": (
        'fn paste_pairs(lines: List<Text>) -> List<Text>\n'
        '  intent "x"\n'
        '  example paste_pairs([]) => []\n'
        '  otherwise → lines\n'
    ),
    "empty-arg-and-empty-ret": (
        'fn f(lines: List<Text>) -> List<Text>\n'
        '  intent "x"\n'
        '  example f([]) => []\n'
        '  let out: List<Text> = []\n'
        '  otherwise → out\n'
    ),
}
for name, text in cases.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:200].replace("\n", " | "))
