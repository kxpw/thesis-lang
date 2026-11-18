import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")

variants = {
    "1-while-with-parens": (
        'fn at(xs: List<Text>, i: Int) -> Text\n'
        '  intent "x"\n'
        '  example at(["q"], 0) => "q"\n'
        '  otherwise → match list_get(xs, i)\n'
        '    Option.Some(v) → v\n'
        '    Option.None → ""\n'
        '\n'
        'fn pairs(lines: List<Text>) -> List<Text>\n'
        '  intent "y"\n'
        '  example pairs(["a"]) => ["a"]\n'
        '  let out: List<Text> = []\n'
        '  let index = 0\n'
        '  while index < len(lines)\n'
        '    out = list_append(out, at(lines, index))\n'
        '    index = index + 2\n'
        '  otherwise → out\n'
    ),
    "2-while-plain": (
        'fn pairs(lines: List<Text>) -> List<Text>\n'
        '  intent "y"\n'
        '  example pairs(["a"]) => ["a"]\n'
        '  let out: List<Text> = []\n'
        '  let index = 0\n'
        '  while index < len(lines)\n'
        '    out = list_append(out, text_at(lines, index))\n'
        '    index = index + 2\n'
        '  otherwise → out\n'
    ),
}
STUB = 'fn text_at(xs: List<Text>, i: Int) -> Text\n  intent "z"\n  example text_at(["q"], 0) => "q"\n  otherwise → ""\n\nfn main(out: Console) -> Unit\n  intent "n/a"\n  otherwise → println(out, "x")\n'
for name, text in variants.items():
    path = os.path.join(HERE, "_one.ths")
    io.open(path, "w", encoding="utf-8", newline="\n").write(text + "\n" + STUB)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:300].replace("\n", " | "))
