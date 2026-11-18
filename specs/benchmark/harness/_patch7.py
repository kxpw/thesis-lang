import io

p = r"F:\wt\3.5\specs\benchmark\reference\python\_all_solutions.py"
src = io.open(p, encoding="utf-8").read()
bad = "def solve_replace_in_file(argv, data):    source, needle, replacement = argv[0], argv[1], argv[2]"
good = "def solve_replace_in_file(argv, data):\n    source, needle, replacement = argv[0], argv[1], argv[2]"
assert bad in src
src = src.replace(bad, good)
io.open(p, "w", encoding="utf-8", newline="\n").write(src)
import ast

ast.parse(src)
print("repaired")
