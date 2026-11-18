#!/usr/bin/env python3
"""基础组：命令行核心的 20 个任务（wc / grep / sort / cut 类）。

每个 builder 返回 `(Task, cases)`：`cases` 直接进 `hidden/cases.json`，
判分器对四种语言用的是**同一份** cases。参考实现（thesis / Python / Go）
的期望值就是这个 cases 里的 stdout —— 见 `selftest.py` 的
`check_reference_examples_match_cases`。
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from gen_tasks import (  # noqa: E402
    CONSTRAINTS_ARGV,
    CONSTRAINTS_STDIN,
    STD_IN_HEAD,
    Task,
)


def case(name, argv, stdin=None, stdout=None, exit=0, **extra):
    entry = {"name": name, "argv": list(argv)}
    if stdin is not None:
        entry["stdin"] = stdin
    if stdout is not None:
        entry["stdout"] = stdout
    entry["exit"] = exit
    entry.update(extra)
    return entry


# ---------------------------------------------------------------- 1. wc 类


def wc_bytes():
    task = Task(
        id="wc-bytes",
        title="统计字节数",
        domains=["wc", "text"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec=STD_IN_HEAD
        + """
输出一个十进制整数加一个换行：输入一共多少字节（UTF-8 编码后的字节数，不是字符数）。
空输入输出 `0`。""",
        constraints=CONSTRAINTS_STDIN,
        io={
            "stdin": "任意 UTF-8 文本",
            "stdout": "一行：字节数的十进制写法",
            "exit": "永远 0",
        },
    )
    cases = [
        case("ascii", [], stdin="hello\n", stdout="6\n"),
        case("empty", [], stdin="", stdout="0\n"),
        case("no-trailing-newline", [], stdin="abc", stdout="3\n"),
        case("chinese", [], stdin="你好\n", stdout="7\n"),
        case("multi-line", [], stdin="a\nbc\n", stdout="5\n"),
        case("latin-accent", [], stdin="\u00e9\n", stdout="3\n"),
        case("emoji", [], stdin="\U0001f600\n", stdout="5\n"),
        case("tabs-and-crlf", [], stdin="a\tb\r\n", stdout="5\n"),
    ]
    return task, cases


def wc_lines():
    task = Task(
        id="wc-lines",
        title="统计行数",
        domains=["wc", "text"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，直到 EOF。

输出一个十进制整数加一个换行：输入有多少**行**。行的定义是「以 `\\n` 结尾的
一段」，最后一段即使没有 `\\n` 也算一行；空输入是 0 行。

例子：输入 `a\\nb\\n` 输出 `2`；输入 `a\\nb` 也输出 `2`；输入 `\\n` 输出 `1`。""",
        constraints=CONSTRAINTS_STDIN,
        io={
            "stdin": "任意 UTF-8 文本",
            "stdout": "一行：行数",
            "exit": "永远 0",
        },
    )
    cases = [
        case("two-lines", [], stdin="a\nb\n", stdout="2\n"),
        case("no-final-newline", [], stdin="a\nb", stdout="2\n"),
        case("empty", [], stdin="", stdout="0\n"),
        case("only-newline", [], stdin="\n", stdout="1\n"),
        case("blank-lines-counted", [], stdin="a\n\n\n", stdout="3\n"),
        case("single", [], stdin="x", stdout="1\n"),
        case("crlf", [], stdin="a\r\nb\r\n", stdout="2\n"),
        case("many", [], stdin="".join("line%d\n" % i for i in range(12)), stdout="12\n"),
    ]
    return task, cases


def wc_words():
    task = Task(
        id="wc-words",
        title="统计单词数",
        domains=["wc", "text"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，直到 EOF。

输出一个十进制整数加一个换行：输入里有多少个**单词**。单词的定义是「以空白
（空格、制表符、换行）分隔的非空片段」。连续空白只算一次分隔，首尾空白不产生
空单词。空输入输出 `0`。""",
        constraints=CONSTRAINTS_STDIN,
        io={
            "stdin": "任意 UTF-8 文本",
            "stdout": "一行：单词数",
            "exit": "永远 0",
        },
    )
    cases = [
        case("simple", [], stdin="a b c\n", stdout="3\n"),
        case("extra-spaces", [], stdin="  a   b  \n", stdout="2\n"),
        case("empty", [], stdin="", stdout="0\n"),
        case("only-spaces", [], stdin="   \n\t\n", stdout="0\n"),
        case("tabs", [], stdin="a\tb\tc\n", stdout="3\n"),
        case("newline-separated", [], stdin="a\nb\nc\n", stdout="3\n"),
        case("chinese-word", [], stdin="\u4f60\u597d \u4e16\u754c\n", stdout="2\n"),
        case("one", [], stdin="hello", stdout="1\n"),
    ]
    return task, cases


def wc_max_line_len():
    task = Task(
        id="wc-max-line-len",
        title="最长一行的字节数",
        domains=["wc", "text"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，直到 EOF。

输出一个十进制整数加一个换行：最长那一行有多少**字节**（不含换行符本身）。
行以 `\\n` 分隔；末尾没有 `\\n` 的最后一段也算一行。空输入输出 `0`。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "任意 UTF-8 文本", "stdout": "一行：最长行的字节数", "exit": "永远 0"},
    )
    cases = [
        case("plain", [], stdin="a\nabc\nab\n", stdout="3\n"),
        case("empty", [], stdin="", stdout="0\n"),
        case("chinese", [], stdin="\u4f60\u597d\nab\n", stdout="6\n"),
        case("no-final-newline", [], stdin="abc\nde", stdout="3\n"),
        case("blank-lines", [], stdin="\n\n\n", stdout="0\n"),
        case("single-long", [], stdin="abcdefghij", stdout="10\n"),
    ]
    return task, cases


def wc_chars():
    task = Task(
        id="wc-chars",
        title="统计字符数（码点）",
        domains=["wc", "text", "unicode"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，直到 EOF。

输出一个十进制整数加一个换行：输入有多少个**字符**（Unicode 码点，不是字节）。
换行符也算一个字符。空输入输出 `0`。

例子：`你好\\n` 是 3 个字符（虽然 7 个字节）。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "任意 UTF-8 文本", "stdout": "一行：码点数", "exit": "永远 0"},
    )
    cases = [
        case("ascii", [], stdin="hello\n", stdout="6\n"),
        case("chinese", [], stdin="\u4f60\u597d\n", stdout="3\n"),
        case("empty", [], stdin="", stdout="0\n"),
        case("emoji", [], stdin="\U0001f600\n", stdout="2\n"),
        case("accent", [], stdin="\u00e9\n", stdout="2\n"),
        case("mixed", [], stdin="a\u4f60b\n", stdout="4\n"),
        case("no-newline", [], stdin="\u4f60\u597d", stdout="2\n"),
    ]
    return task, cases


# ---------------------------------------------------------------- 2. grep 类


def grep_pattern():
    task = Task(
        id="grep-pattern",
        title="按子串过滤行",
        domains=["grep", "text"],
        difficulty="easy",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读全部内容（行以 `\\n` 分隔），并从命令行取**第一个参数**
作为要查找的子串。

逐行处理：凡**包含**这个子串的行，原样输出（保留原来的顺序，每行跟一个
`\\n`）。不包含的行跳过。子串匹配**区分大小写**，按字节比较。

第一行 `hello world`、参数 `wor` 时输出 `hello world`。参数为空字符串时等
于「匹配所有行」，也就是把输入原样输出（注意：末尾没有换行的那一行输出时也
补上换行）。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "若干行文本",
            "argv": "argv[1] = 要查找的子串",
            "stdout": "命中的行，原样，每行一个换行",
            "exit": "永远 0（命中 0 行也是 0）",
        },
    )
    cases = [
        case("hit", ["wor"], stdin="hello world\nbye\n", stdout="hello world\n"),
        case("no-hit", ["zzz"], stdin="hello world\nbye\n", stdout=""),
        case("empty-pattern", [""], stdin="a\n\nb", stdout="a\n\nb\n"),
        case("case-sensitive", ["Wor"], stdin="hello world\n", stdout=""),
        case("every-line", ["a"], stdin="alpha\nbeta\ngamma\n", stdout="alpha\nbeta\ngamma\n"),
        case("empty-input", ["a"], stdin="", stdout=""),
        case("chinese", ["\u4e16"], stdin="\u4f60\u597d\u4e16\u754c\n\u518d\u89c1\n",
             stdout="\u4f60\u597d\u4e16\u754c\n"),
        case("substring-inside-word", ["ell"], stdin="hello\nhelp\n", stdout="hello\n"),
    ]
    return task, cases


def grep_exclude():
    task = Task(
        id="grep-exclude",
        title="去掉包含某子串的行（反向过滤）",
        domains=["grep", "text"],
        difficulty="easy",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，并从命令行取**第一个参数**作为子串。

逐行处理：**不包含**这个子串的行原样输出（每行一个 `\\n`），包含的丢掉。
区分大小写。子串为空字符串时它包含在任何一行里，所以什么也不输出。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "若干行文本",
            "argv": "argv[1] = 要排除的子串",
            "stdout": "没命中的行，原样",
            "exit": "永远 0",
        },
    )
    cases = [
        case("exclude", ["skip"], stdin="keep\nskip me\nkeep too\n", stdout="keep\nkeep too\n"),
        case("nothing-matches", ["zzz"], stdin="a\nb\n", stdout="a\nb\n"),
        case("empty-pattern", [""], stdin="a\nb\n", stdout=""),
        case("empty-input", ["x"], stdin="", stdout=""),
        case("last-line-no-newline", ["b"], stdin="a\nb", stdout="a\n"),
    ]
    return task, cases


def grep_count():
    task = Task(
        id="grep-count",
        title="数命中的行数（grep -c）",
        domains=["grep", "text"],
        difficulty="easy",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，并从命令行取**第一个参数**作为子串。

输出一个十进制整数加一个换行：有多少行**包含**这个子串。区分大小写。
空输入输出 `0`。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "若干行文本",
            "argv": "argv[1] = 子串",
            "stdout": "一行：命中行数",
            "exit": "永远 0",
        },
    )
    cases = [
        case("two", ["a"], stdin="a\nb\nab\n", stdout="2\n"),
        case("none", ["z"], stdin="a\nb\n", stdout="0\n"),
        case("empty-input", ["a"], stdin="", stdout="0\n"),
        case("empty-pattern", [""], stdin="a\nb\n", stdout="2\n"),
        case("case-sensitive", ["A"], stdin="a\nA\naa\n", stdout="1\n"),
    ]
    return task, cases


# ---------------------------------------------------------------- 3. sort / uniq 类


def uniq_consecutive():
    task = Task(
        id="uniq-consecutive",
        title="去掉相邻重复行（uniq）",
        domains=["uniq", "text"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容。

相邻的完全相同的行只保留一行，不改变顺序。**不相邻**的相同行各自保留
（这正是 `uniq` 的语义，不是「全局去重」）。

例子：输入 `a\\na\\nb\\na\\n` 输出 `a\\nb\\na\\n`。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "若干行文本", "stdout": "去掉相邻重复后的行", "exit": "永远 0"},
    )
    cases = [
        case("basic", [], stdin="a\na\nb\na\n", stdout="a\nb\na\n"),
        case("all-same", [], stdin="x\nx\nx\n", stdout="x\n"),
        case("no-dups", [], stdin="a\nb\n", stdout="a\nb\n"),
        case("empty", [], stdin="", stdout=""),
        case("blank-lines", [], stdin="\n\n\na\n", stdout="\na\n"),
        case("no-final-newline", [], stdin="a\na", stdout="a\n"),
    ]
    return task, cases


def sort_lines():
    task = Task(
        id="sort-lines",
        title="按字节序排序（不带参数的 sort）",
        domains=["sort", "text"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，按行切开（末尾没有 `\\n` 的最后一段也算一行）。

把这些行按**字节序升序**排序后逐行输出（每行一个 `\\n`）。字节序就是逐字节比较
UTF-8 编码：大写字母排在小写字母之前（`B` < `a`），ASCII 排在非 ASCII 之前，
同样前缀的短行排在前面。

**不需要稳定**：完全相同的行谁先谁后看不出来。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "若干行文本", "stdout": "排序后的行", "exit": "永远 0"},
    )
    cases = [
        case("basic", [], stdin="b\na\nc\n", stdout="a\nb\nc\n"),
        case("case", [], stdin="a\nB\n", stdout="B\na\n"),
        case("prefix", [], stdin="ab\na\n", stdout="a\nab\n"),
        case("empty", [], stdin="", stdout=""),
        case("one", [], stdin="only\n", stdout="only\n"),
        case("dups", [], stdin="b\na\nb\n", stdout="a\nb\nb\n"),
        case("numbers-as-text", [], stdin="10\n9\n2\n", stdout="10\n2\n9\n"),
        case("no-final-newline", [], stdin="b\na", stdout="a\nb\n"),
    ]
    return task, cases


def sort_numeric():
    task = Task(
        id="sort-numeric",
        title="按数值排序（sort -n）",
        domains=["sort", "text", "number"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，按行切开。

每一行是一个十进制整数（可以带前导负号、可以有多余的前后空白、可能有前导零）。
按**数值**升序排序，输出每个整数**规范化**后的十进制写法（去掉前导零和空白，
`-0` 输出 `0`），每行一个 `\\n`。数值相同的行输出同样多份。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "每行一个整数", "stdout": "按数值升序的整数，每行一个", "exit": "永远 0"},
    )
    cases = [
        case("basic", [], stdin="10\n9\n2\n", stdout="2\n9\n10\n"),
        case("negative", [], stdin="3\n-1\n-10\n0\n", stdout="-10\n-1\n0\n3\n"),
        case("leading-zeros", [], stdin="007\n7\n", stdout="7\n7\n"),
        case("spaces", [], stdin="  5 \n 3\n", stdout="3\n5\n"),
        case("negative-zero", [], stdin="-0\n1\n", stdout="0\n1\n"),
        case("one", [], stdin="42\n", stdout="42\n"),
        case("dup", [], stdin="2\n2\n1\n", stdout="1\n2\n2\n"),
        case("big", [], stdin="1000000\n999999\n-1000000\n", stdout="-1000000\n999999\n1000000\n"),
    ]
    return task, cases


def sort_reverse():
    task = Task(
        id="sort-reverse",
        title="倒序输出（sort -r）",
        domains=["sort", "text"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，按行切开。

按**字节序降序**排好再逐行输出（每行一个 `\\n`）。等价于把升序结果整个反过来。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "若干行文本", "stdout": "降序后的行", "exit": "永远 0"},
    )
    cases = [
        case("basic", [], stdin="b\na\nc\n", stdout="c\nb\na\n"),
        case("case", [], stdin="a\nB\n", stdout="a\nB\n"),
        case("empty", [], stdin="", stdout=""),
        case("prefix", [], stdin="a\nab\n", stdout="ab\na\n"),
        case("dups", [], stdin="a\nb\na\n", stdout="b\na\na\n"),
    ]
    return task, cases


def uniq_count_pairs():
    task = Task(
        id="uniq-count-pairs",
        title="相邻重复计数（uniq -c）",
        domains=["uniq", "text", "counting"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容。

把**相邻**的相同行并成一组，每组输出一行：`次数` 一个空格 `行内容`。
次数是十进制正整数。组的顺序就是它们第一次出现的顺序（不做全局合并）。

例子：输入 `a\\na\\nb\\n` 输出：
```text
2 a
1 b
```""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "若干行文本", "stdout": "`次数 行内容`，每行一个", "exit": "永远 0"},
    )
    cases = [
        case("basic", [], stdin="a\na\nb\n", stdout="2 a\n1 b\n"),
        case("single", [], stdin="x\n", stdout="1 x\n"),
        case("empty", [], stdin="", stdout=""),
        case("blank-lines", [], stdin="\n\na\n", stdout="2 \n1 a\n"),
        case("all-same", [], stdin="q\nq\nq\n", stdout="3 q\n"),
        case("no-final-newline", [], stdin="a\nb\nb", stdout="1 a\n2 b\n"),
        case("spaces-in-line", [], stdin="x y\nx y\n", stdout="2 x y\n"),
    ]
    return task, cases


# ---------------------------------------------------------------- 4. cut / head / tail / tac


def cut_fields():
    task = Task(
        id="cut-fields",
        title="取制表符分隔的第 N 段（cut -f）",
        domains=["cut", "text"],
        difficulty="easy",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，并从命令行取第一个参数作为段号 `N`
（十进制整数，从 1 开始）。

每行按制表符（`\\t`）切成若干段，输出第 `N` 段，每行一个 `\\n`。
如果某一行没有那么多段，或者 `N` 小于 1，输出**空行**（不是跳过这一行）。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "每行若干制表符分隔的字段",
            "argv": "argv[1] = 段号 N（从 1 开始）",
            "stdout": "每行一段",
            "exit": "永远 0",
        },
    )
    cases = [
        case("second", ["2"], stdin="a\tb\tc\n", stdout="b\n"),
        case("first", ["1"], stdin="a\tb\nc\td\n", stdout="a\nc\n"),
        case("missing-field", ["3"], stdin="a\tb\n", stdout="\n"),
        case("zero", ["0"], stdin="a\tb\n", stdout="\n"),
        case("empty-input", ["1"], stdin="", stdout=""),
        case("empty-fields", ["2"], stdin="a\t\tb\n", stdout="\n"),
        case("no-final-newline", ["1"], stdin="a\tb\nc", stdout="a\nc\n"),
    ]
    return task, cases


def cut_char_range():
    task = Task(
        id="cut-char-range",
        title="取一段字符（cut -c m-n）",
        domains=["cut", "text", "unicode"],
        difficulty="easy",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，并从命令行取两个参数 `m` 和 `n`（十进制整数，
都是从 1 开始的**字符**下标，闭区间 `[m, n]`）。

每行输出它第 m 到第 n 个字符（按 Unicode 码点计，不是字节）。区间按行的实际
长度**夹紧**：行比 m 短就输出空行，行比 n 短就取到行尾。每行一个 `\\n`。

例子：一行 `abcdef`、参数 `2 4` 输出 `bcd`；一行 `你好世界`、参数 `1 2` 输出 `你好`。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "若干行文本",
            "argv": "argv[1] = m，argv[2] = n（1 起，闭区间）",
            "stdout": "每行取出的那一段",
            "exit": "永远 0",
        },
    )
    cases = [
        case("ascii", ["2", "4"], stdin="abcdef\n", stdout="bcd\n"),
        case("clamp-end", ["2", "99"], stdin="abc\n", stdout="bc\n"),
        case("past-end", ["5", "9"], stdin="abc\n", stdout="\n"),
        case("unicode", ["1", "2"], stdin="\u4f60\u597d\u4e16\u754c\n", stdout="\u4f60\u597d\n"),
        case("single-char", ["2", "2"], stdin="xyz\n", stdout="y\n"),
        case("empty-input", ["1", "1"], stdin="", stdout=""),
        case("multi-line", ["1", "1"], stdin="ab\ncd\n", stdout="a\nc\n"),
        case("blank-line", ["1", "3"], stdin="\n", stdout="\n"),
    ]
    return task, cases


def head_lines():
    task = Task(
        id="head-lines",
        title="取前 N 行（head -n）",
        domains=["head", "text"],
        difficulty="easy",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，并从命令行取第一个参数作为行数 `N`。

输出前 `N` 行（每行一个 `\\n`）。行数不够时输出全部；`N` 为 0 时什么都不输出；
`N` 大于行数时输出全部行。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "若干行文本",
            "argv": "argv[1] = N",
            "stdout": "前 N 行",
            "exit": "永远 0",
        },
    )
    cases = [
        case("two", ["2"], stdin="a\nb\nc\n", stdout="a\nb\n"),
        case("zero", ["0"], stdin="a\nb\n", stdout=""),
        case("more-than-available", ["9"], stdin="a\nb\n", stdout="a\nb\n"),
        case("empty-input", ["3"], stdin="", stdout=""),
        case("no-final-newline", ["1"], stdin="a\nb", stdout="a\n"),
        case("negative", ["-1"], stdin="a\nb\n", stdout=""),
    ]
    return task, cases


def tail_lines():
    task = Task(
        id="tail-lines",
        title="取最后 N 行（tail -n）",
        domains=["tail", "text"],
        difficulty="easy",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，并从命令行取第一个参数作为行数 `N`。

输出最后 `N` 行（每行一个 `\\n`），保持原来的顺序。行数不够时输出全部；
`N` 为 0 或负数时什么都不输出。末尾没有换行的那一行输出时补上换行。""",
        constraints=CONSTRAINTS_ARGV,
        io={"stdin": "若干行文本", "argv": "argv[1] = N", "stdout": "最后 N 行", "exit": "永远 0"},
    )
    cases = [
        case("two", ["2"], stdin="a\nb\nc\n", stdout="b\nc\n"),
        case("zero", ["0"], stdin="a\nb\n", stdout=""),
        case("all", ["9"], stdin="a\nb\n", stdout="a\nb\n"),
        case("empty-input", ["1"], stdin="", stdout=""),
        case("no-final-newline", ["1"], stdin="a\nb", stdout="b\n"),
        case("negative", ["-2"], stdin="a\nb\n", stdout=""),
        case("exact", ["2"], stdin="a\nb\n", stdout="a\nb\n"),
    ]
    return task, cases


def tac_lines():
    task = Task(
        id="tac-lines",
        title="按行倒着输出（tac）",
        domains=["text", "reorder"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，按行切开。

把行的顺序倒过来输出（每行一个 `\\n`）。行内容本身不改。空输入输出空。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "若干行文本", "stdout": "倒序的行", "exit": "永远 0"},
    )
    cases = [
        case("basic", [], stdin="a\nb\nc\n", stdout="c\nb\na\n"),
        case("one", [], stdin="only\n", stdout="only\n"),
        case("empty", [], stdin="", stdout=""),
        case("no-final-newline", [], stdin="a\nb", stdout="b\na\n"),
        case("blank", [], stdin="\n\n", stdout="\n\n"),
    ]
    return task, cases


def paste_lines():
    task = Task(
        id="paste-lines",
        title="相邻两行拼成一行（paste - -）",
        domains=["text", "join"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，按行切开。

把第 1、2 行用制表符拼成一行，第 3、4 行拼成一行，依此类推。行数是奇数时最后
那一行原样输出（不带制表符）。每行输出后面跟 `\\n`。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "若干行文本", "stdout": "每两行拼成一行", "exit": "永远 0"},
    )
    cases = [
        case("even", [], stdin="a\nb\nc\nd\n", stdout="a\tb\nc\td\n"),
        case("odd", [], stdin="a\nb\nc\n", stdout="a\tb\nc\n"),
        case("one", [], stdin="a\n", stdout="a\n"),
        case("empty", [], stdin="", stdout=""),
        case("no-final-newline", [], stdin="a\nb", stdout="a\tb\n"),
    ]
    return task, cases


def rev_chars():
    task = Task(
        id="rev-chars",
        title="每行内部字符倒序（rev）",
        domains=["text", "unicode"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，按行切开。

每一行的**字符**顺序倒过来（按 Unicode 码点，不是字节），行的顺序不变。
每行输出跟一个 `\\n`。

例子：`abc` → `cba`；`你好` → `好你`。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "若干行文本", "stdout": "每行字符倒序", "exit": "永远 0"},
    )
    cases = [
        case("ascii", [], stdin="abc\n", stdout="cba\n"),
        case("unicode", [], stdin="\u4f60\u597d\n", stdout="\u597d\u4f60\n"),
        case("two-lines", [], stdin="abc\ndef\n", stdout="cba\nfed\n"),
        case("empty", [], stdin="", stdout=""),
        case("blank", [], stdin="\n", stdout="\n"),
        case("one", [], stdin="x", stdout="x\n"),
        case("mixed", [], stdin="a\u4f60b\n", stdout="b\u4f60a\n"),
    ]
    return task, cases


def expand_tabs_eight():
    task = Task(
        id="expand-tabs-eight",
        title="制表符展开成空格（expand，8 列）",
        domains=["text"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容。

把每个制表符（`\\t`）展开成空格，让下一个字符落在**下一个 8 的倍数**那一列上
（列从 0 起，按**码点**计数）。制表符在已经对齐的位置（列是 8 的倍数）也要前进
到下一档，也就是补 8 个空格。换行把列号归零。除制表符外所有字符原样输出。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "任意文本", "stdout": "制表符展开后的文本", "exit": "永远 0"},
    )
    cases = [
        case("simple", [], stdin="a\tb\n", stdout="a       b\n"),
        case("at-zero", [], stdin="\tx\n", stdout="        x\n"),
        case("at-eight", [], stdin="12345678\tx\n", stdout="12345678        x\n"),
        case("empty", [], stdin="", stdout=""),
        case("no-tabs", [], stdin="abc\n", stdout="abc\n"),
        case("two-tabs", [], stdin="a\tb\tc\n", stdout="a       b       c\n"),
        case("unicode-column", [], stdin="\u4f60\tx\n", stdout="\u4f60       x\n"),
        case("reset-per-line", [], stdin="ab\tc\nd\te\n", stdout="ab      c\nd       e\n"),
    ]
    return task, cases


def collapse_blanks():
    task = Task(
        id="collapse-blanks",
        title="把连续空行压成一行（cat -s）",
        domains=["text"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，按行切开。

把**连续**的空行（长度为 0 的行）压成一行空行；非空行原样保留。行顺序不变。
每行输出跟一个 `\\n`。开头的空行也算在这一组里。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "若干行文本", "stdout": "压过空行的文本", "exit": "永远 0"},
    )
    cases = [
        case("two-blanks", [], stdin="a\n\n\nb\n", stdout="a\n\nb\n"),
        case("leading-blanks", [], stdin="\n\na\n", stdout="\na\n"),
        case("none", [], stdin="a\nb\n", stdout="a\nb\n"),
        case("empty", [], stdin="", stdout=""),
        case("all-blank", [], stdin="\n\n\n", stdout="\n"),
        case("trailing-blanks", [], stdin="a\n\n\n", stdout="a\n\n"),
        case("no-final-newline", [], stdin="a\n\n\nb", stdout="a\n\nb\n"),
    ]
    return task, cases


def append_until_eof():
    task = Task(
        id="sum-column",
        title="按列求和（数字表格）",
        domains=["data", "number", "table"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，每行是按制表符分隔的若干列。

**每一列**单独求和（列里都是十进制整数，可以带负号）。输出一行：每列的和用
一个制表符隔开。各行的列数不要求相同：短行缺的那些列按 0 计，所以输出的列数
等于输入里出现过的最大列数。空输入输出一个空行（就是一个 `\\n`）。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "制表符分隔的整数表格", "stdout": "一行：各列之和，制表符分隔", "exit": "永远 0"},
    )
    cases = [
        case("two-cols", [], stdin="1\t2\n3\t4\n", stdout="4\t6\n"),
        case("negative", [], stdin="1\t-1\n", stdout="1\t-1\n"),
        case("ragged", [], stdin="1\t2\n3\n", stdout="4\t2\n"),
        case("single", [], stdin="5\n", stdout="5\n"),
        case("empty", [], stdin="", stdout="\n"),
        case("one-row", [], stdin="7\t8\t9\n", stdout="7\t8\t9\n"),
        case("spaces", [], stdin=" 1 \t 2\n", stdout="1\t2\n"),
    ]
    return task, cases


BUILDERS = [
    wc_bytes,
    wc_lines,
    wc_words,
    wc_max_line_len,
    wc_chars,
    grep_pattern,
    grep_exclude,
    grep_count,
    uniq_consecutive,
    sort_lines,
    sort_numeric,
    sort_reverse,
    uniq_count_pairs,
    cut_fields,
    cut_char_range,
    head_lines,
    tail_lines,
    tac_lines,
    paste_lines,
    rev_chars,
    expand_tabs_eight,
    collapse_blanks,
    append_until_eof,
]
