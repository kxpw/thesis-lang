import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

cases = {
    "only-sig": 'fn paste_pairs(lines: List<Text>) -> List<Text>\n  intent "x"\n  example paste_pairs([]) => []\n  otherwise → lines\n',
    "with-param-list": 'fn paste_pairs(lines: List<Text>) -> List<Text>\n  intent "x"\n  example paste_pairs(["a"]) => ["a"]\n  otherwise → lines\n',
    "index-in-body": 'fn paste_pairs(lines: List<Text>) -> List<Text>\n  intent "x"\n  example paste_pairs([]) => []\n  let index = 0\n  otherwise → lines\n',
    "two-tab-example": 'fn paste_pairs(lines: List<Text>) -> List<Text>\n  intent "x"\n  example paste_pairs(["a", "b"]) => ["a\\tb", "c\\td"]\n  otherwise → lines\n',
}
for name, text in cases.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:180].replace("\n", " | "))
