import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")

variants = {
    "chinese-reverse": (
        'fn reverse_chars(line: Text) -> Text\n'
        '  intent "x"\n'
        '  example reverse_chars("abc") => "cba"\n'
        '  example reverse_chars("\u4f60\u597d") => "\u597d\u4f60"\n'
        '  otherwise → text_join(list_reverse(text_chars(line)), "")\n'
    ),
    "chinese-reverse-no-join": (
        'fn reverse_chars(line: Text) -> Text\n'
        '  intent "x"\n'
        '  example reverse_chars("abc") => "cba"\n'
        '  example reverse_chars("\u4f60\u597d") => "\u597d\u4f60"\n'
        '  otherwise → text_at(text_chars(line), 0)\n'
    ),
}
STUB = 'fn text_at(xs: List<Text>, i: Int) -> Text\n  intent "z"\n  example text_at(["q"], 0) => "q"\n  otherwise → ""\n\nfn main(out: Console) -> Unit\n  intent "n/a"\n  otherwise → println(out, "x")\n'
for name, text in variants.items():
    path = os.path.join(HERE, "_one.ths")
    io.open(path, "w", encoding="utf-8", newline="\n").write(text + "\n" + STUB)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:300].replace("\n", " | "))
