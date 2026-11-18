import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")

cases = {
    "A-middle-arm-paren": 'fn g(xs: List<Text>, i: Int) -> Text\n  intent "x"\n  example g(["a"], 0) => "a"\n  otherwise → match list_get(xs, i)\n    Option.Some(v) → text_at(xs, i) + "\\t" + v\n    Option.None → text_at(xs, i)\n\nfn h(xs: List<Text>, i: Int) -> Text\n  intent "y"\n  example h(["a"], 0) => "a"\n  otherwise → text_at(xs, i)\n',
    "B-middle-arm-plain": 'fn g(xs: List<Text>, i: Int) -> Text\n  intent "x"\n  example g(["a"], 0) => "a"\n  otherwise → match list_get(xs, i)\n    Option.Some(v) → v\n    Option.None → text_at(xs, i)\n\nfn h(xs: List<Text>, i: Int) -> Text\n  intent "y"\n  example h(["a"], 0) => "a"\n  otherwise → text_at(xs, i)\n',
}
for name, text in cases.items():
    path = os.path.join(HERE, "_one.ths")
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:400].replace("\n", " | "))
