import io

p = r"F:\wt\3.5\specs\benchmark\harness\tasks_files.py"
s = io.open(p, encoding="utf-8").read()

old_case = 'case("unicode-counts-codepoints", ["zh.txt", "out.txt"], files={"out.txt": "\u4f60\u597d\\n"}),'
new_case = 'case("unicode-counts-codepoints", ["zh.txt", "out.txt"], files={"out.txt": "\u4f60\u597d\u4e16\\n"}),'
assert old_case in s, "case missing"
s = s.replace(old_case, new_case)

old_fix = '"zh.txt": "\u4f60\u597d\\n\u4e16\\n",'
new_fix = '"zh.txt": "\u4f60\u597d\\n\u4e16\\n\u4f60\u597d\u4e16\\n",'
assert old_fix in s, "fixture missing"
s = s.replace(old_fix, new_fix)

io.open(p, "w", encoding="utf-8", newline="\n").write(s)
print("patched")
