import io
import os
import subprocess

THESIS = r"F:\thesis-lang\cpp\build\bin\thesis.exe"
HERE = os.path.join(r"F:\wt\3.5\specs\benchmark\reference\thesis", "_frag", "")
path = os.path.join(HERE, "_one.ths")

cases = {
    "one-param-fn": 'fn g(lines: List<Text>) -> List<Text>\n  intent "x"\n  example g([]) => []\n  otherwise → lines\n',
    "one-param-fn-with-stub": 'fn g(lines: List<Text>) -> List<Text>\n  intent "x"\n  example g([]) => []\n  otherwise → lines\n\nfn main(out: Console) -> Unit\n  intent "n/a"\n  otherwise → println(out, "x")\n',
    "nonempty-arg": 'fn g(xs: List<Text>) -> List<Text>\n  intent "x"\n  example g(["a"]) => ["a"]\n  otherwise → xs\n\nfn main(out: Console) -> Unit\n  intent "n/a"\n  otherwise → println(out, "x")\n',
    "empty-arg-listret": 'fn g(xs: List<Text>) -> List<Text>\n  intent "x"\n  example g([]) => []\n  otherwise → xs\n\nfn main(out: Console) -> Unit\n  intent "n/a"\n  otherwise → println(out, "x")\n',
}
for name, text in cases.items():
    io.open(path, "w", encoding="utf-8", newline="\n").write(text)
    proc = subprocess.run([THESIS, "check", path], capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(name, "->", (proc.stdout + proc.stderr).strip()[:200].replace("\n", " | "))
