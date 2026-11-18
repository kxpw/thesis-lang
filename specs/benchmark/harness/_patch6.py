import io

p = r"F:\wt\3.5\specs\benchmark\reference\python\_all_solutions.py"
src = io.open(p, encoding="utf-8").read()

# 1) args-flags：排序要稳定（同名选项保持命令行顺序）—— Python 的 sorted 本来稳定，
#    但键用了整串会让 "--k=1" 排到 "--k=2" 前面。按名字排序、名字相同保持原序。
old = '''    result = ["%s\\n" % item for item in sorted(options)]'''
new = '''    # 按**名字**排序，名字相同的保持命令行里的先后（稳定排序）。
    options.sort(key=lambda item: item.split("=", 1)[0])
    result = ["%s\\n" % item for item in options]'''
assert old in src, "args-flags block"
src = src.replace(old, new)

# 2) csv-filter-column：列数不够时第 C 列为缺失 → 视为 0；C=1 时字段总是存在。
#    原来的写法用 fields[column-1]，短行时走 "0"，但随后又输出整行——问题在
#    期望值写错，实现是对的。这里改成严格按「缺失即 0」判断，并保留整行。
old2 = '''        raw = fields[column - 1] if column <= len(fields) else "0"'''
new2 = '''        raw = fields[column - 1] if column <= len(fields) else ""'''
assert old2 in src, "csv-filter block"
src = src.replace(old2, new2)

# 3) replace-in-file：错误行写成 stderr；overlapping 用 str.replace 正确。
#    真正的缺陷：把结果写到 dirname(source) 时，source 没目录 → dirname 为空 → "out.txt"。
#    这条其实对；留注释。
# 4) write-lines-filtered：换行写法过重，改成先把内容拼好再写（Windows 上
#    write_text 会做换行翻译，用字节写避免）。
old4 = '''    kept = [line for line in split_lines(text) if len(line) >= 3]
    with open(target, "wb") as handle:
        handle.write("".join(line + "\\n" for line in kept).encode("utf-8"))
    return 0'''
new4 = '''    kept = [line for line in split_lines(text) if len(line) >= 3]
    payload = "".join(line + "\\n" for line in kept).encode("utf-8")
    # 用二进制写：文本模式会把 `\\n` 翻成平台换行，产物就不是要的字节了。
    with open(target, "wb") as handle:
        handle.write(payload)
    return 0'''
assert old4 in src, "write-lines block"
src = src.replace(old4, new4)

io.open(p, "w", encoding="utf-8", newline="\n").write(src)
print("patched")
