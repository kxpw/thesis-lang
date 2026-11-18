import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")

text = (
    'fn text_at(xs: List<Text>, i: Int) -> Text\n'
    '  intent "x"\n'
    '  example text_at(["q"], 0) => "q"\n'
    '  otherwise → match list_get(xs, i)\n'
    '    Option.Some(v) → v\n'
    '    Option.None → ""\n'
    '\n'
    'fn paste_one(lines: List<Text>, i: Int) -> Text\n'
    '  intent "y"\n'
    '  example paste_one(["a", "b"], 0) => "a\\tb"\n'
    '  otherwise → match list_get(lines, i + 1)\n'
    '    Option.Some(second) → text_at(lines, i) + "\\t" + second\n'
    '    Option.None → text_at(lines, i)\n'
    '\n'
    'fn main(out: Console) -> Unit\n'
    '  intent "n/a"\n'
    '  otherwise → println(out, "x")\n'
)
path = os.path.join(HERE, "_one.ths")
io.open(path, "w", encoding="utf-8", newline="\n").write(text)
proc = subprocess.run([THESIS, "test", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
print((proc.stdout + proc.stderr)[:1500])
