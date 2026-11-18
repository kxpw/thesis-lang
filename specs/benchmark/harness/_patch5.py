import io

# ---- Python 参考实现
p = r"F:\wt\3.5\specs\benchmark\reference\python\_all_solutions.py"
src = io.open(p, encoding="utf-8").read()

# 1) 两位小数的四舍五入（负数也要「一半远离零」）。原来的写法对负数取整方向反了：
#    (-300*1 + (-1))/... 那样算出来的 -3.01 是因为先对 |units| 做了 floor。
old_fmt = '''def fmt2(units: int) -> str:
    """把「百分之一」为单位的整数写成两位小数（一半远离零，与 C 的 printf 一致）。"""
    sign = "-" if units < 0 else ""
    value = abs(units)
    return "%s%d.%02d" % (sign, value // 100, value % 100)'''
new_fmt = '''def fmt2(units: int) -> str:
    """把「百分之一」为单位的整数写成两位小数（一半远离零，与 C 的 printf 一致）。"""
    sign = "-" if units < 0 else ""
    value = abs(units)
    return "%s%d.%02d" % (sign, value // 100, value % 100)


def hundredths(total: int, count: int) -> int:
    """total/count 的「百分之一」表示，四舍五入、一半远离零。"""
    if count == 0:
        return 0
    scaled = abs(total) * 100
    rounded = (scaled * 2 + count) // (2 * count)
    return -rounded if total < 0 else rounded


def round_hundredths(total: int, count: int) -> int:
    """别名，保持可读性（csv-average / summary-stats 都走它）。"""
    return hundredths(total, count)'''
assert old_fmt in src
src = src.replace(old_fmt, new_fmt)

# csv-average 与 summary-stats 换成 hundredths
src = src.replace(
    "    hundredths = (total * 200 + (count if total >= 0 else -count)) // (2 * count)\n    return fmt2(hundredths) + \"\\n\"",
    "    return fmt2(hundredths(total, count)) + \"\\n\"",
)
src = src.replace(
    "    hundredths = (total * 200 + (count if total >= 0 else -count)) // (2 * count)\n    return \"%d %d %d %d %s\\n\" % (count, total, min(values), max(values), fmt2(hundredths))",
    "    return \"%d %d %d %d %s\\n\" % (count, total, min(values), max(values), fmt2(hundredths(total, count)))",
)

# 2) join-paths：绝对路径的 `..` 越过根之后要保留（POSIX 也是这样）
old_norm = '''def normalize_posix(path: str) -> str:
    absolute = path.startswith("/")
    parts: list[str] = []
    for part in path.split("/"):
        if part in ("", "."):
            continue
        if part == ".." and parts and parts[-1] != "..":
            parts.pop()
            continue
        if part == ".." and absolute:
            continue
        parts.append(part)'''
new_norm = '''def normalize_posix(path: str) -> str:
    """按 POSIX 规则规范化：合掉多余的 `/`、删掉 `.`、消掉 `..`。

    `..` 越过根之后**保留**（`/../x` → `/../x`），这也是 eglibc 的
    `realpath` 之外最直接的解释；任务正文里写的是「已经没有上一段时保留 `..`」。
    """
    absolute = path.startswith("/")
    parts: list[str] = []
    for part in path.split("/"):
        if part in ("", "."):
            continue
        if part == ".." and parts and parts[-1] != "..":
            parts.pop()
            continue
        parts.append(part)'''
assert old_norm in src
src = src.replace(old_norm, new_norm)

# 3) replace-in-file：改名报错时的 stderr 文案保持；重叠替换用 str.replace 已经正确
# 4) list-dir-sorted 的空目录：fixtures 里的 .keep 是我自己加的占位，改成在 gen 里处理
io.open(p, "w", encoding="utf-8", newline="\n").write(src)
print("python ref patched")
