#!/usr/bin/env python3
"""基准的 Python 参考实现（对照组「Python」）。

**一个文件实现全部任务**：按任务 id 找对应的 `solve_<id>` 函数；`main` 把
标准输入读成字节再解码成文本（`\\n` 不被转换），把解题函数返回的字符串写到
stdout（`newline=""` 保证 `\\n` 原样）。

`selftest.py` 会把这份文件复制成每个任务的 `reference/python/<task>/main.py`，
所以对照组的入口形状就是「一个 `main.py`」。

**刻意写成「正常人的 Python」**：用标准库、用 dict 与 list、不做花哨的缓存，
因为它的作用是对照，不是秀技。带类型标注和 doctest 的版本是
`reference/python_typed/main.py`，它与这份的差别只在标注与 docstring。
"""

from __future__ import annotations

import base64
import json
import os
import sys


# ---------------------------------------------------------------- 公共工具


def read_text() -> str:
    """从标准输入读全部内容，按 UTF-8 解码。

    **一律读 `sys.stdin.buffer`（原始字节），不用文本模式。** 两个原因：

    1. 文本模式会把 `\\r\\n` 翻译成 `\\n`（CPython for Windows 的默认行为），
       而本任务集里有几道题（`wc-bytes`、`hex-dump`、`wc-max-line-len`）就是
       按字节数/原始内容算的，翻译过就不对了；
    2. 本机是 CPython 3.15，`sys.stdin.reconfigure(newline="")` 之后
       `sys.stdin.buffer.read()` 会读到**空**（3.15.2 上实测），所以也不能靠
       reconfigure 关掉翻译。直接读 `buffer` 不受影响。
    """
    return sys.stdin.buffer.read().decode("utf-8", errors="replace")


def write_out(text: str) -> None:
    """把文本写到标准输出，`\\n` 原样写出去（不做 `\\n` → `\\r\\n` 翻译）。

    **走 `sys.stdout.buffer`，不用文本模式。** 本机是 CPython 3.15，实测：
    只要标准输入或输出接的是管道，`sys.stdout.reconfigure(newline="\\n")`
    之后写出的内容会**整段丢失**（进程退出码还是对的）。直接写 `buffer`
    一层不受影响，也不依赖平台默认的换行翻译。
    """
    sys.stdout.flush()
    sys.stdout.buffer.write(text.encode("utf-8"))
    sys.stdout.buffer.flush()


def write_err(text: str) -> None:
    """把文本写到标准错误（同样走 buffer，理由同上）。"""
    sys.stderr.flush()
    sys.stderr.buffer.write(text.encode("utf-8"))
    sys.stderr.buffer.flush()


def split_lines(text: str) -> list[str]:
    """按 `\\n` 切行；末尾没有换行的那一段也算一行，末尾有换行时不额外产生空行。"""
    if not text:
        return []
    parts = text.split("\n")
    if text.endswith("\n"):
        parts.pop()
    return parts


def out(text: str) -> int:
    write_out(text)
    return 0


def words_of(text: str) -> list[str]:
    return [w for w in text.replace("\t", " ").replace("\n", " ").split(" ") if w]


def fmt2(units: int) -> str:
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
    return hundredths(total, count)


def parse_int(text: str) -> int | None:
    s = text.strip()
    if not s:
        return None
    body = s[1:] if s[0] in "+-" else s
    if not body.isdigit():
        return None
    return int(s)


# ---------------------------------------------------------------- wc 类


def solve_wc_bytes(argv, data):
    return "%d\n" % len(data.encode("utf-8"))


def solve_wc_lines(argv, data):
    return "%d\n" % len(split_lines(data))

def solve_wc_words(argv, data):
    return "%d\n" % len(words_of(data))


def solve_wc_max_line_len(argv, data):
    lines = split_lines(data)
    if not lines:
        return "0\n"
    return "%d\n" % max(len(line.encode("utf-8")) for line in lines)


def solve_wc_chars(argv, data):
    return "%d\n" % len(data)


# ---------------------------------------------------------------- grep 类


def solve_grep_pattern(argv, data):
    needle = argv[0] if argv else ""
    kept = [line for line in split_lines(data) if needle in line]
    return "".join(line + "\n" for line in kept)


def solve_grep_exclude(argv, data):
    needle = argv[0] if argv else ""
    kept = [line for line in split_lines(data) if needle not in line]
    return "".join(line + "\n" for line in kept)


def solve_grep_count(argv, data):
    needle = argv[0] if argv else ""
    return "%d\n" % sum(1 for line in split_lines(data) if needle in line)


# ---------------------------------------------------------------- uniq / sort


def solve_uniq_consecutive(argv, data):
    result = []
    for line in split_lines(data):
        if not result or result[-1] != line:
            result.append(line)
    return "".join(line + "\n" for line in result)


def solve_sort_lines(argv, data):
    return "".join(line + "\n" for line in sorted(split_lines(data)))


def solve_sort_numeric(argv, data):
    values = []
    for line in split_lines(data):
        value = parse_int(line)
        if value is not None:
            values.append(value)
    values.sort(key=lambda v: (v < 0, abs(v)) if v < 0 else (False, v))
    values.sort()
    return "".join("%d\n" % v for v in values)


def solve_sort_reverse(argv, data):
    return "".join(line + "\n" for line in sorted(split_lines(data), reverse=True))


def solve_uniq_count_pairs(argv, data):
    groups = []
    for line in split_lines(data):
        if groups and groups[-1][0] == line:
            groups[-1][1] += 1
        else:
            groups.append([line, 1])
    return "".join("%d %s\n" % (count, line) for line, count in groups)


# ---------------------------------------------------------------- cut / head / tail


def solve_cut_fields(argv, data):
    which = int(argv[0])
    result = []
    for line in split_lines(data):
        fields = line.split("\t")
        result.append(fields[which - 1] if 1 <= which <= len(fields) else "")
    return "".join(item + "\n" for item in result)


def solve_cut_char_range(argv, data):
    start = int(argv[0])
    end = int(argv[1])
    result = []
    for line in split_lines(data):
        lo = max(start - 1, 0)
        hi = min(end, len(line))
        result.append(line[lo:hi] if hi > lo else "")
    return "".join(item + "\n" for item in result)


def solve_head_lines(argv, data):
    count = int(argv[0])
    if count <= 0:
        return ""
    return "".join(line + "\n" for line in split_lines(data)[:count])


def solve_tail_lines(argv, data):
    count = int(argv[0])
    if count <= 0:
        return ""
    return "".join(line + "\n" for line in split_lines(data)[-count:])


def solve_tac_lines(argv, data):
    return "".join(line + "\n" for line in reversed(split_lines(data)))


def solve_paste_lines(argv, data):
    lines = split_lines(data)
    result = []
    for index in range(0, len(lines), 2):
        if index + 1 < len(lines):
            result.append(lines[index] + "\t" + lines[index + 1])
        else:
            result.append(lines[index])
    return "".join(item + "\n" for item in result)


def solve_rev_chars(argv, data):
    return "".join(line[::-1] + "\n" for line in split_lines(data))


def solve_expand_tabs_eight(argv, data):
    result = []
    column = 0
    for char in data:
        if char == "\t":
            spaces = 8 - (column % 8)
            result.append(" " * spaces)
            column += spaces
        else:
            result.append(char)
            column = 0 if char == "\n" else column + 1
    return "".join(result)


def solve_collapse_blanks(argv, data):
    result = []
    was_blank = False
    for line in split_lines(data):
        blank = len(line) == 0
        if blank and was_blank:
            continue
        result.append(line)
        was_blank = blank
    return "".join(line + "\n" for line in result)


def solve_sum_column(argv, data):
    columns: list[int] = []
    for line in split_lines(data):
        fields = line.split("\t")
        while len(columns) < len(fields):
            columns.append(0)
        for index, field in enumerate(fields):
            value = parse_int(field)
            if value is not None:
                columns[index] += value
    return "\t".join(str(v) for v in columns) + "\n"


# ---------------------------------------------------------------- 文本与数据


def solve_freq_words(argv, data):
    counts: dict[str, int] = {}
    order: list[str] = []
    for word in words_of(data):
        if word not in counts:
            counts[word] = 0
            order.append(word)
        counts[word] += 1
    keys = sorted(counts, key=lambda w: (-counts[w], w.encode("utf-8")))
    return "".join("%d %s\n" % (counts[w], w) for w in keys)


def solve_top_n(argv, data):
    count = int(argv[0])
    if count <= 0:
        return ""
    values = sorted({int(line.strip()) for line in split_lines(data) if line.strip()}, reverse=True)
    return "".join("%d\n" % v for v in values[:count])


def solve_dedupe_preserve(argv, data):
    seen = set()
    result = []
    for line in split_lines(data):
        if line in seen:
            continue
        seen.add(line)
        result.append(line)
    return "".join(line + "\n" for line in result)


def solve_csv_sum_column(argv, data):
    column = int(argv[0])
    total = 0
    lines = split_lines(data)
    for line in lines[1:]:
        fields = line.split(",")
        if column <= len(fields):
            value = parse_int(fields[column - 1])
            if value is not None:
                total += value
    return "%d\n" % total


def solve_csv_max_group(argv, data):
    best: dict[str, int] = {}
    order: list[str] = []
    for line in split_lines(data)[1:]:
        fields = line.split(",")
        if len(fields) < 3:
            continue
        key, raw = fields[0], fields[2]
        value = parse_int(raw)
        if value is None:
            continue
        if key not in best:
            best[key] = value
            order.append(key)
        elif value > best[key]:
            best[key] = value
    return "".join("%s %d\n" % (k, best[k]) for k in order)


def solve_csv_filter_column(argv, data):
    column = int(argv[0])
    threshold = int(argv[1])
    lines = split_lines(data)
    if not lines:
        return ""
    result = [lines[0]]
    for line in lines[1:]:
        fields = line.split(",")
        raw = fields[column - 1] if column <= len(fields) else ""
        value = parse_int(raw)
        if value is None:
            value = 0
        if value >= threshold:
            result.append(line)
    return "".join(line + "\n" for line in result)


def solve_format_seconds(argv, data):
    total = int(data.strip() or "0")
    hours = total // 3600
    minutes = (total % 3600) // 60
    seconds = total % 60
    return "%02d:%02d:%02d\n" % (hours, minutes, seconds)


def solve_date_parse(argv, data):
    result = []
    for line in split_lines(data):
        if "." in line:
            day, month, year = line.split(".")
        else:
            year, month, day = line.split("-")
        result.append("%02d.%02d.%s" % (int(day), int(month), year))
    return "".join(item + "\n" for item in result)


MONTH_DAYS = [31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31]


def is_leap(year: int) -> bool:
    return year % 4 == 0 and (year % 100 != 0 or year % 400 == 0)


def days_in_month(year: int, month: int) -> int:
    if month == 2 and is_leap(year):
        return 29
    return MONTH_DAYS[month - 1]


def solve_date_shift(argv, data):
    shift = int(argv[0])
    year, month, day = (int(part) for part in data.strip().split("-"))
    step = 1 if shift >= 0 else -1
    for _ in range(abs(shift)):
        day += step
        if day > days_in_month(year, month):
            day = 1
            month += 1
            if month > 12:
                month = 1
                year += 1
        elif day < 1:
            month -= 1
            if month < 1:
                month = 12
                year -= 1
            day = days_in_month(year, month)
    return "%04d-%02d-%02d\n" % (year, month, day)


def solve_gcd_sum(argv, data):
    result = []
    for line in split_lines(data):
        parts = line.split()
        a, b = int(parts[0]), int(parts[1])
        while b:
            a, b = b, a % b
        result.append("%d\n" % abs(a))
    return "".join(result)


def solve_luhn_check(argv, data):
    result = []
    for line in split_lines(data):
        digits = [int(c) for c in line.strip()]
        total = 0
        for index, digit in enumerate(reversed(digits)):
            if index % 2 == 1:
                digit *= 2
                if digit > 9:
                    digit -= 9
            total += digit
        result.append("valid\n" if total % 10 == 0 else "invalid\n")
    return "".join(result)


def solve_wrap_text(argv, data):
    width = int(argv[0])
    lines = []
    current = ""
    for word in words_of(data):
        if not current:
            current = word
        elif len(current) + 1 + len(word) <= width:
            current = current + " " + word
        else:
            lines.append(current)
            current = word
    if current:
        lines.append(current)
    return "".join(line + "\n" for line in lines)


def solve_ini_get(argv, data):
    section, key = argv[0], argv[1]
    current = None
    for line in split_lines(data):
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        if stripped.startswith("[") and stripped.endswith("]"):
            current = stripped[1:-1]
            continue
        if current != section or "=" not in stripped:
            continue
        name, _, value = stripped.partition("=")
        if name.strip() == key:
            # 找到就输出值，退出码 0。**不要**用 `write_out(...) or 0` 那种写法：
            # 那会把返回值当成真值参与比较，退出码永远是 1。
            write_out(value.strip() + "\n")
            return 0
    write_out("NOT FOUND\n")
    return 1


def solve_trim_lines(argv, data):
    result = [line.strip(" \t\r") for line in split_lines(data)]
    return "".join(line + "\n" for line in result if line)


# ---------------------------------------------------------------- 路径与文件


def solve_path_basename(argv, data):
    result = []
    for line in split_lines(data):
        path = line
        while path and path[-1] in "/\\":
            path = path[:-1]
        index = max(path.rfind("/"), path.rfind("\\"))
        result.append(path[index + 1:])
    return "".join(item + "\n" for item in result)


def solve_path_dirname(argv, data):
    result = []
    for line in split_lines(data):
        path = line
        while path and path[-1] in "/\\":
            path = path[:-1]
        index = max(path.rfind("/"), path.rfind("\\"))
        result.append(path[:index] if index >= 0 else ".")
    return "".join(item + "\n" for item in result)


def normalize_posix(path: str) -> str:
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
        parts.append(part)
    body = "/".join(parts)
    if absolute:
        return "/" + body
    return body if body else "."


def solve_join_paths(argv, data):
    directory, relative = argv[0], argv[1]
    if relative.startswith("/"):
        return normalize_posix(relative) + "\n"
    joined = (directory + "/" + relative) if directory else relative
    return normalize_posix(joined) + "\n"


def list_dir(dirname: str):
    try:
        entries = os.listdir(dirname)
    except OSError:
        return []
    files = [name for name in entries if os.path.isfile(os.path.join(dirname, name))]
    files.sort()
    return files


def solve_list_dir_sorted(argv, data):
    directory, suffix = argv[0], (argv[1] if len(argv) > 1 else "")
    files = [name for name in list_dir(directory) if name.endswith(suffix)]
    return "".join(name + "\n" for name in files)


def walk_files(root: str, prefix: str = ""):
    """返回 (相对路径, 绝对路径) 列表，递归。"""
    result = []
    try:
        entries = sorted(os.listdir(root))
    except OSError:
        return result
    for name in entries:
        full = os.path.join(root, name)
        rel = prefix + "/" + name if prefix else name
        if os.path.isdir(full):
            result.extend(walk_files(full, rel))
        elif os.path.isfile(full):
            result.append((rel, full))
    return result


def solve_word_count_file(argv, data):
    path = argv[0]
    try:
        with open(path, "rb") as handle:
            raw = handle.read()
    except OSError:
        write_err("no such file\n")
        return 1
    text = raw.decode("utf-8", errors="replace")
    return "%d %d %d\n" % (len(split_lines(text)), len(words_of(text)), len(raw))


def solve_cat_files(argv, data):
    chunks = []
    for path in argv:
        try:
            with open(path, "rb") as handle:
                chunks.append(handle.read().decode("utf-8", errors="replace"))
        except OSError:
            continue
    return "".join(chunks)


def solve_replace_in_file(argv, data):
    source, needle, replacement = argv[0], argv[1], argv[2]
    try:
        with open(source, "rb") as handle:
            text = handle.read().decode("utf-8", errors="replace")
    except OSError:
        write_err("no such file\n")
        return 1
    if needle:
        text = text.replace(needle, replacement)
    target = os.path.join(os.path.dirname(source), "out.txt") if os.path.dirname(source) else "out.txt"
    with open(target, "wb") as handle:
        handle.write(text.encode("utf-8"))
    return 0


def solve_write_lines_filtered(argv, data):
    source, target = argv[0], argv[1]
    try:
        with open(source, "rb") as handle:
            text = handle.read().decode("utf-8", errors="replace")
    except OSError:
        write_err("no such file\n")
        return 1
    kept = [line for line in split_lines(text) if len(line) >= 3]
    payload = "".join(line + "\n" for line in kept).encode("utf-8")
    # 用二进制写：文本模式会把 `\n` 翻成平台换行，产物就不是要的字节了。
    with open(target, "wb") as handle:
        handle.write(payload)
    return 0


def solve_count_by_ext(argv, data):
    directory = argv[0]
    counts: dict[str, int] = {}
    for name in list_dir(directory):
        dot = name.rfind(".")
        ext = "(none)" if dot < 0 else name[dot:]
        counts[ext] = counts.get(ext, 0) + 1
    return "".join("%s %d\n" % (ext, counts[ext]) for ext in sorted(counts))


def solve_total_bytes_recursive(argv, data):
    total = 0
    for _, full in walk_files(argv[0]):
        total += os.path.getsize(full)
    return "%d\n" % total


def solve_find_by_suffix(argv, data):
    suffix = argv[1] if len(argv) > 1 else ""
    hits = [rel for rel, _ in walk_files(argv[0]) if rel.endswith(suffix)]
    hits.sort()
    return "".join(rel + "\n" for rel in hits)


def solve_args_flags(argv, data):
    options = [arg for arg in argv if arg.startswith("--") and "=" in arg]
    positions = [arg for arg in argv if not (arg.startswith("--") and "=" in arg)]
    # 按**名字**排序，名字相同的保持命令行里的先后（稳定排序）。
    options.sort(key=lambda item: item.split("=", 1)[0])
    result = ["%s\n" % item for item in options]
    result += ["%s\n" % item for item in positions]
    return "".join(result)


def read_file_text(path: str):
    try:
        with open(path, "rb") as handle:
            return handle.read().decode("utf-8", errors="replace")
    except OSError:
        return None


def solve_csv_average(argv, data):
    column = int(argv[0])
    total = 0
    count = 0
    for line in split_lines(data)[1:]:
        fields = line.split(",")
        if column <= len(fields):
            value = parse_int(fields[column - 1])
            if value is not None:
                total += value
                count += 1
    if count == 0:
        return "n/a\n"
    return fmt2(hundredths(total, count)) + "\n"


class JsonText:
    """最小的 JSON 解析器：只要够取字段，不处理 `\\uXXXX` 以外的花活。"""

    def __init__(self, text: str) -> None:
        self.text = text
        self.index = 0

    def skip(self) -> None:
        while self.index < len(self.text) and self.text[self.index] in " \t\r\n":
            self.index += 1

    def value(self):
        self.skip()
        char = self.text[self.index]
        if char == "{":
            return self.object()
        if char == "[":
            return self.array()
        if char == '"':
            return self.string()
        if self.text.startswith("true", self.index):
            self.index += 4
            return True
        if self.text.startswith("false", self.index):
            self.index += 5
            return False
        if self.text.startswith("null", self.index):
            self.index += 4
            return None
        return self.number()

    def object(self) -> dict:
        self.index += 1
        result = {}
        self.skip()
        if self.text[self.index] == "}":
            self.index += 1
            return result
        while True:
            self.skip()
            key = self.string()
            self.skip()
            self.index += 1  # ':'
            result[key] = self.value()
            self.skip()
            if self.text[self.index] == ",":
                self.index += 1
                continue
            self.index += 1  # '}'
            return result

    def array(self) -> list:
        self.index += 1
        result = []
        self.skip()
        if self.text[self.index] == "]":
            self.index += 1
            return result
        while True:
            result.append(self.value())
            self.skip()
            if self.text[self.index] == ",":
                self.index += 1
                continue
            self.index += 1  # ']'
            return result

    def string(self) -> str:
        self.index += 1
        chunks = []
        while True:
            char = self.text[self.index]
            if char == "\\":
                nxt = self.text[self.index + 1]
                chunks.append({"n": "\n", "t": "\t", "r": "\r", '"': '"', "\\": "\\", "/": "/"}.get(nxt, nxt))
                self.index += 2
                continue
            if char == '"':
                self.index += 1
                return "".join(chunks)
            chunks.append(char)
            self.index += 1

    def number(self) -> int:
        start = self.index
        if self.text[self.index] in "+-":
            self.index += 1
        while self.index < len(self.text) and self.text[self.index].isdigit():
            self.index += 1
        return int(self.text[start:self.index])


def json_render(value) -> str:
    if value is None:
        return "null"
    if value is True:
        return "true"
    if value is False:
        return "false"
    if isinstance(value, (dict, list)):
        return "."
    return str(value)


def solve_json_query(argv, data):
    document = JsonText(data).value()
    current = document
    for part in argv[0].split("."):
        if not isinstance(current, dict) or part not in current:
            write_out("null\n")
            return 1
        current = current[part]
    return out(json_render(current) + "\n") or 0


def flatten(value, prefix: str, result: list[tuple[str, object]]) -> None:
    if isinstance(value, dict):
        for key in value:
            path = prefix + "." + key if prefix else key
            flatten(value[key], path, result)
        return
    result.append((prefix, value))


def solve_json_flatten_keys(argv, data):
    document = json.loads(data)
    pairs: list[tuple[str, object]] = []
    flatten(document, "", pairs)
    pairs.sort(key=lambda item: item[0].encode("utf-8"))
    return "".join("%s=%s\n" % (path, json_render(value)) for path, value in pairs)


def solve_log_status_counts(argv, data):
    counts: dict[str, int] = {}
    for line in split_lines(data):
        fields = line.split(" ")
        if len(fields) < 6:
            continue
        counts[fields[4]] = counts.get(fields[4], 0) + 1
    return "".join("%s %d\n" % (code, counts[code]) for code in sorted(counts))


def solve_log_top_bytes(argv, data):
    limit = int(argv[0])
    if limit <= 0:
        return ""
    totals: dict[str, int] = {}
    for line in split_lines(data):
        fields = line.split(" ")
        if len(fields) < 6:
            continue
        path, raw = fields[3], fields[5]
        value = parse_int(raw)
        if value is None:
            value = 0
        totals[path] = totals.get(path, 0) + value
    keys = sorted(totals, key=lambda p: (-totals[p], p.encode("utf-8")))
    return "".join("%s %d\n" % (path, totals[path]) for path in keys[:limit])


def solve_summary_stats(argv, data):
    values = []
    for line in split_lines(data):
        value = parse_int(line)
        if value is not None:
            values.append(value)
    if not values:
        return "0 0 0 0 0.00\n"
    total = sum(values)
    count = len(values)
    return "%d %d %d %d %s\n" % (count, total, min(values), max(values), fmt2(hundredths(total, count)))


def solve_histogram_buckets(argv, data):
    width = int(argv[0])
    counts: dict[int, int] = {}
    for line in split_lines(data):
        value = parse_int(line)
        if value is None:
            continue
        bucket = value // width  # Python 的 // 就是向负无穷取整
        counts[bucket] = counts.get(bucket, 0) + 1
    return "".join(
        "%d %d %s\n" % (bucket * width, counts[bucket], "#" * counts[bucket])
        for bucket in sorted(counts)
    )


def solve_run_length_encode(argv, data):
    result = []
    for line in split_lines(data):
        encoded = []
        index = 0
        while index < len(line):
            char = line[index]
            run = 1
            while index + run < len(line) and line[index + run] == char:
                run += 1
            encoded.append("%s%d" % (char, run))
            index += run
        result.append("".join(encoded) + "\n")
    return "".join(result)


def decode_run(line: str) -> str | None:
    result = []
    index = 0
    if line == "":
        return ""
    while index < len(line):
        char = line[index]
        if char.isdigit():
            return None
        index += 1
        start = index
        while index < len(line) and line[index].isdigit():
            index += 1
        if start == index:
            return None
        count = int(line[start:index])
        if count == 0:
            return None
        result.append(char * count)
    return "".join(result)


def solve_run_length_decode(argv, data):
    decoded = []
    for number, line in enumerate(split_lines(data), start=1):
        text = decode_run(line)
        if text is None:
            write_err("bad line %d\n" % number)
            return 1
        decoded.append(text)
    return "".join(item + "\n" for item in decoded)


def solve_merge_sorted(argv, data):
    left = read_file_text(argv[0])
    right = read_file_text(argv[1])
    if left is None or right is None:
        write_err("no such file\n")
        return 1
    a = split_lines(left)
    b = split_lines(right)
    merged = []
    i = j = 0
    while i < len(a) and j < len(b):
        if a[i].encode() <= b[j].encode():
            merged.append(a[i])
            i += 1
        else:
            merged.append(b[j])
            j += 1
    merged.extend(a[i:])
    merged.extend(b[j:])
    return "".join(line + "\n" for line in merged)


def solve_diff_lines(argv, data):
    first = read_file_text(argv[0])
    if first is None:
        write_err("no such file\n")
        return 1
    second = read_file_text(argv[1])
    excluded = set(split_lines(second)) if second is not None else set()
    result = []
    seen = set()
    for line in split_lines(first):
        if line in excluded or line in seen:
            continue
        seen.add(line)
        result.append(line)
    return "".join(line + "\n" for line in result)


def solve_base64_encode(argv, data):
    return base64.b64encode(data.encode("utf-8")).decode("ascii") + "\n"


def solve_hex_dump(argv, data):
    raw = data.encode("utf-8")
    lines = []
    for start in range(0, len(raw), 8):
        chunk = raw[start:start + 8]
        lines.append(" ".join("%02x" % byte for byte in chunk) + "\n")
    return "".join(lines)


# ---------------------------------------------------------------- 入口

_TASK_IDS = [
    "wc-bytes",
    "wc-lines",
    "wc-words",
    "wc-max-line-len",
    "wc-chars",
    "grep-pattern",
    "grep-exclude",
    "grep-count",
    "uniq-consecutive",
    "sort-lines",
    "sort-numeric",
    "sort-reverse",
    "uniq-count-pairs",
    "cut-fields",
    "cut-char-range",
    "head-lines",
    "tail-lines",
    "tac-lines",
    "paste-lines",
    "rev-chars",
    "expand-tabs-eight",
    "collapse-blanks",
    "sum-column",
    "freq-words",
    "top-n",
    "dedupe-preserve",
    "csv-sum-column",
    "csv-max-group",
    "csv-filter-column",
    "format-seconds",
    "date-parse",
    "date-shift",
    "gcd-sum",
    "luhn-check",
    "wrap-text",
    "ini-get",
    "trim-lines",
    "path-basename",
    "path-dirname",
    "join-paths",
    "list-dir-sorted",
    "word-count-file",
    "cat-files",
    "replace-in-file",
    "write-lines-filtered",
    "count-by-ext",
    "total-bytes-recursive",
    "find-by-suffix",
    "args-flags",
    "csv-average",
    "json-query",
    "json-flatten-keys",
    "log-status-counts",
    "log-top-bytes",
    "summary-stats",
    "histogram-buckets",
    "run-length-encode",
    "run-length-decode",
    "merge-sorted",
    "diff-lines",
    "base64-encode",
    "hex-dump",
]

# 任务 id → 解题函数。**写成普通循环 + 显式 id 清单，不用推导式**：
# 模块级推导式有独立作用域（PEP 709 之后连 `globals()` 都不是模块的），
# 那种写法会让注册表静默变成空的 —— 表现成「没有这个任务的解」→ 退出码 3，
# 排查很久。显式清单还有一个好处：任务集里少一个/多一个任务，selftest 能对照出来。
SOLVERS: dict[str, object] = {}
for _task_id in _TASK_IDS:
    SOLVERS[_task_id] = globals()["solve_" + _task_id.replace("-", "_")]


def task_of(entry: str) -> str:
    """从实现文件的位置推出任务 id：`.../reference/python/<task>/main.py`。"""
    parts = os.path.normpath(os.path.abspath(entry)).split(os.sep)
    return parts[-2] if len(parts) >= 2 else ""


MULTI_STEP = "multi-step-cli"


def run_multi_step(argv: list[str]) -> int:
    if not argv:
        write_err("usage\n")
        return 2
    command = argv[0]
    if command == "count" and len(argv) == 2:
        text = read_file_text(argv[1])
        if text is None:
            write_err("no such file\n")
            return 1
        write_out("%d\n" % len(split_lines(text)))
        return 0
    if command == "upper" and len(argv) == 3:
        text = read_file_text(argv[1])
        if text is None:
            write_err("no such file\n")
            return 1
        with open(argv[2], "wb") as handle:
            handle.write(text.upper().encode("utf-8"))
        return 0
    if command == "append" and len(argv) == 3:
        try:
            with open(argv[1], "ab") as handle:
                handle.write(argv[2].encode("utf-8"))
        except OSError:
            write_err("no such file\n")
            return 1
        return 0
    if command == "verify" and len(argv) == 3:
        text = read_file_text(argv[1])
        if text is None:
            write_err("no such file\n")
            return 1
        actual = len(split_lines(text))
        if actual == int(argv[2]):
            write_out("ok\n")
        else:
            write_out("mismatch %d\n" % actual)
        return 0
    write_err("usage\n")
    return 2


def task_of(entry: str) -> str:
    """从实现文件的位置推出任务 id：`.../reference/python/<task>/main.py`。"""
    parts = os.path.normpath(os.path.abspath(entry)).split(os.sep)
    return parts[-2] if len(parts) >= 2 else ""



def main(argv: list[str]) -> int:
    """解一道题并把结果写到标准输出，返回退出码。

    注意**不要**把「谁写谁」搞混：解题函数返回的是要输出的字符串（或 None），
    `main` 负责把它写出去、并把它翻译成退出码。早先的写法是
    `return 0 if code is None else code` —— 解题函数成功时返回的是字符串
    `"3\n"`，于是 main 返回 `"3\n"` 当退出码，`SystemExit("3\n")` 把
    `3` 打到 stderr、进程以 1 退出，标准输出却是空的。这里改成显式的两件事。
    """
    task = os.environ.get("BENCH_TASK") or task_of(__file__)
    data = read_text()
    if task == MULTI_STEP:
        return run_multi_step(argv)
    solver = SOLVERS.get(task)
    if solver is None:
        write_err("no solver for task %r\n" % task)
        return 3
    result = solver(argv, data)
    if isinstance(result, str):
        write_out(result)
        return 0
    if result is None:
        return 0
    return int(result)


if __name__ == "__main__":
    # 输出与退出码都交给解释器收尾：write_out / write_err 已经把内容写进
    # `sys.stdout.buffer`，`raise SystemExit` 再带出退出码。
    raise SystemExit(main(sys.argv[1:]))
