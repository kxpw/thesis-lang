import io

# 修两处任务正文（不是实现）：替换算法说明与 fixtures，以及按码点判长的备注。
t = r"F:\wt\3.5\specs\benchmark\harness\tasks_files.py"
src = io.open(t, encoding="utf-8").read()

old = '''读入输入文件的全部内容，把所有出现的 `F`（从左到右、不重叠、区分大小写）换成
`R`，结果写到**与输入文件同目录**的 `out.txt`（如果输入是 `data/in.txt`，输出
就是 `data/out.txt`）。'''
new = '''读入输入文件的全部内容，把所有出现的 `F`（从左到右、不重叠、区分大小写——就是
`str.replace` / `strings.ReplaceAll` 的语义）换成 `R`，结果写到**与输入文件同目录**
的 `out.txt`（如果输入是 `data/in.txt`，输出就是 `data/out.txt`）。'''
assert old in src
src = src.replace(old, new)

old2 = '''        case("overlapping", ["words.txt", "aa", "a"], stdout="",
             files={"words.txt": "aaa\\nbab\\n", "out.txt": "a\\nbab\\n"}),'''
new2 = '''        case("repeated", ["words.txt", "aa", "a"], stdout="",
             files={"words.txt": "aaa\\nbab\\n", "out.txt": "aa\\nbab\\n"}),'''
assert old2 in src
src = src.replace(old2, new2)

io.open(t, "w", encoding="utf-8", newline="\n").write(src)
print("tasks patched")
