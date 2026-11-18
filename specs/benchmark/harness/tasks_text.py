#!/usr/bin/env python3
"""文本与格式化组：csv 汇总、分组、top-N、日期、数值格式化。"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from gen_tasks import CONSTRAINTS_ARGV, CONSTRAINTS_STDIN, Task  # noqa: E402


def case(name, argv, stdin=None, stdout=None, exit=0, **extra):
    entry = {"name": name, "argv": list(argv)}
    if stdin is not None:
        entry["stdin"] = stdin
    if stdout is not None:
        entry["stdout"] = stdout
    entry["exit"] = exit
    entry.update(extra)
    return entry


def freq_words():
    task = Task(
        id="freq-words",
        title="词频统计（按次数倒序）",
        domains=["data", "counting", "sort"],
        difficulty="medium",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容。

把文本按空白切成单词（空格、制表符、换行都是分隔符，连续空白不产生空单词）。
统计每个单词出现多少次，然后按下面的顺序输出：

1. 先按次数**从大到小**；
2. 次数相同的，按单词的**字节序升序**；
3. 每行写 `次数` 一个空格 `单词`。

区分大小写（`the` 和 `The` 是两个单词）。空输入什么都不输出。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "任意文本", "stdout": "`次数 单词`，按次数降序、并列按字节序", "exit": "永远 0"},
    )
    cases = [
        case("basic", [], stdin="a b a\n", stdout="2 a\n1 b\n"),
        case("empty", [], stdin="", stdout=""),
        case("blank-only", [], stdin="  \n\t\n", stdout=""),
        case("tie-break", [], stdin="b a c\n", stdout="1 a\n1 b\n1 c\n"),
        case("case-sensitive", [], stdin="The the the\n", stdout="2 the\n1 The\n"),
        case("multi-line", [], stdin="x\ny\nx\nx\n", stdout="3 x\n1 y\n"),
        case("chinese", [], stdin="\u4f60 \u4f60 \u597d\n", stdout="2 \u4f60\n1 \u597d\n"),
    ]
    return task, cases


def top_n():
    task = Task(
        id="top-n",
        title="取最大的前 N 个（top-N）",
        domains=["data", "sort", "args"],
        difficulty="medium",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，每行一个十进制整数；从命令行取第一个参数 `N`。

输出最大的 `N` 个数，每行一个，**从大到小**。如果不同的数不够 `N` 个就输出
全部不同的数；`N <= 0` 时什么都不输出；空输入什么都不输出。

记法：同一个数出现多次只输出一次，也不写次数。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "每行一个整数",
            "argv": "argv[1] = N",
            "stdout": "从大到小的前 N 个不同的数",
            "exit": "永远 0",
        },
    )
    cases = [
        case("two", ["2"], stdin="5\n1\n9\n3\n", stdout="9\n5\n"),
        case("all", ["9"], stdin="3\n1\n", stdout="3\n1\n"),
        case("dedupe", ["2"], stdin="3\n3\n3\n1\n", stdout="3\n1\n"),
        case("zero", ["0"], stdin="3\n1\n", stdout=""),
        case("negative", ["-1"], stdin="3\n", stdout=""),
        case("empty", ["2"], stdin="", stdout=""),
        case("single", ["1"], stdin="42\n", stdout="42\n"),
        case("negatives", ["2"], stdin="-5\n-1\n-9\n", stdout="-1\n-5\n"),
        case("unsorted-input", ["3"], stdin="1\n8\n2\n7\n3\n", stdout="8\n7\n3\n"),
    ]
    return task, cases


def dedupe_preserve():
    task = Task(
        id="dedupe-preserve",
        title="全局去重、保留首次出现的顺序",
        domains=["data", "dedupe"],
        difficulty="medium",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，按行切开。

**全局**去重（不是只去相邻的），保持每个不同的行**第一次出现**的顺序输出，
每行一个 `\\n`。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "若干行文本", "stdout": "去重后的行，首次出现序", "exit": "永远 0"},
    )
    cases = [
        case("basic", [], stdin="a\nb\na\nc\nb\n", stdout="a\nb\nc\n"),
        case("empty", [], stdin="", stdout=""),
        case("blank-line-once", [], stdin="\n\nx\n", stdout="\nx\n"),
        case("all-same", [], stdin="q\nq\nq\n", stdout="q\n"),
        case("mixed-length", [], stdin="ab\na\nab\n", stdout="ab\na\n"),
        case("no-final-newline", [], stdin="a\nb\na", stdout="a\nb\n"),
    ]
    return task, cases


def csv_sum_column():
    task = Task(
        id="csv-sum-column",
        title="CSV 某列求和",
        domains=["data", "csv"],
        difficulty="medium",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读一个 CSV（逗号分隔，没有引号，没有转义），从命令行取
第一个参数作为列号 `C`（从 1 开始）。

第一行是表头，**跳过不计算**。其余每一行取第 `C` 列，它应当是十进制整数
（允许前后空白），求和后输出一个整数加换行。

没有数据行（只有表头或完全空输入）时输出 `0`。列数不够的行——如果缺的正是
第 `C` 列——按 0 计。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "首行表头、其余为数据行的 CSV",
            "argv": "argv[1] = 列号 C（1 起）",
            "stdout": "一行：该列之和",
            "exit": "永远 0",
        },
    )
    cases = [
        case("sum", ["2"], stdin="name,amount\na,10\nb,32\n", stdout="42\n"),
        case("header-only", ["2"], stdin="name,amount\n", stdout="0\n"),
        case("empty", ["1"], stdin="", stdout="0\n"),
        case("negative", ["2"], stdin="x,y\na,-5\nb,3\n", stdout="-2\n"),
        case("short-row", ["2"], stdin="x,y\na\nb,4\n", stdout="4\n"),
        case("spaces", ["2"], stdin="x,y\na, 7 \n", stdout="7\n"),
        case("first-column", ["1"], stdin="a,b\n3,9\n4,9\n", stdout="7\n"),
    ]
    return task, cases


def csv_max_group():
    task = Task(
        id="csv-max-group",
        title="CSV 分组取最大值",
        domains=["data", "csv", "group"],
        difficulty="medium",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读 CSV（逗号分隔，三列：`类别,名称,数值`），第一行是表头。

按第 1 列（类别）分组，求每组第 3 列（整数）的**最大值**。输出每组一行：
`类别 最大值`，用一个空格隔开。组的顺序是**第一次出现**的顺序（不看字母序）。

同一组的最大值出现多次也只输出一次。空输入（或只有表头）什么都不输出。""",
        constraints=CONSTRAINTS_STDIN,
        io={
            "stdin": "表头 + `类别,名称,数值` 行",
            "stdout": "`类别 最大值`，按首次出现序",
            "exit": "永远 0",
        },
    )
    cases = [
        case("two-groups", [], stdin="cat,name,n\nx,a,1\nx,b,5\ny,c,2\n", stdout="x 5\ny 2\n"),
        case("interleaved", [], stdin="cat,name,n\nx,a,1\ny,b,2\nx,c,9\n", stdout="x 9\ny 2\n"),
        case("header-only", [], stdin="cat,name,n\n", stdout=""),
        case("empty", [], stdin="", stdout=""),
        case("negative", [], stdin="c,n,v\nx,a,-3\nx,b,-7\n", stdout="x -3\n"),
        case("single", [], stdin="c,n,v\nq,a,4\n", stdout="q 4\n"),
        case("tie", [], stdin="c,n,v\nx,a,5\nx,b,5\n", stdout="x 5\n"),
    ]
    return task, cases


def csv_filter_column():
    task = Task(
        id="csv-filter-column",
        title="CSV 按某列阈值过滤（保留表头）",
        domains=["data", "csv", "filter"],
        difficulty="medium",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读 CSV（逗号分隔，没有引号），从命令行取两个参数：
列号 `C`（从 1 开始）和阈值 `T`（十进制整数）。

**表头原样输出**（第一行）。其余每一行：取第 `C` 列（允许前后空白）当成整数，
**大于等于** `T` 就原样输出这一行（一个 `\\n`），否则丢掉。

列数不够的行按「第 C 列为 0」处理：C 是 1 时这一行照常输出，否则丢掉。空输入
什么都不输出（连表头都没有）。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "首行表头 + 数据行",
            "argv": "argv[1] = C，argv[2] = T",
            "stdout": "表头 + 通过过滤的行，原样",
            "exit": "永远 0",
        },
    )
    cases = [
        case("basic", ["2", "10"], stdin="n,v\na,10\nb,3\nc,40\n", stdout="n,v\na,10\nc,40\n"),
        case("header-only", ["1", "0"], stdin="n,v\n", stdout="n,v\n"),
        case("empty", ["1", "0"], stdin="", stdout=""),
        case("none-pass", ["2", "99"], stdin="n,v\na,1\n", stdout="n,v\n"),
        case("negative-threshold", ["2", "-5"], stdin="n,v\na,-9\nb,-1\n", stdout="n,v\nb,-1\n"),
        case("short-row", ["2", "0"], stdin="n,v\na\nb,1\n", stdout="n,v\na\nb,1\n"),
    ]
    return task, cases


def format_seconds():
    task = Task(
        id="format-seconds",
        title="秒数格式化成人读时长",
        domains=["format", "number"],
        difficulty="medium",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，第一行是一个非负整数：总秒数。

把它格式化成两段：`<时>:<分>:<秒>`，每段**两位**，不足两位左补 0（小时不封顶，
可以是三位以上）。输出一行加换行。

例子：`0` → `00:00:00`；`3661` → `01:01:01`；`86400` → `24:00:00`；
`360000` → `100:00:00`。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "一行非负整数", "stdout": "一行 `HH:MM:SS`", "exit": "永远 0"},
    )
    cases = [
        case("zero", [], stdin="0\n", stdout="00:00:00\n"),
        case("one-minute", [], stdin="61\n", stdout="00:01:01\n"),
        case("hour", [], stdin="3661\n", stdout="01:01:01\n"),
        case("day", [], stdin="86400\n", stdout="24:00:00\n"),
        case("three-digit-hours", [], stdin="360000\n", stdout="100:00:00\n"),
        case("seconds-only", [], stdin="59\n", stdout="00:00:59\n"),
        case("no-newline", [], stdin="12345", stdout="03:25:45\n"),
        case("exactly-hour", [], stdin="3600\n", stdout="01:00:00\n"),
    ]
    return task, cases


def date_parse():
    task = Task(
        id="date-parse",
        title="日期规范化（ISO 与欧洲写法互相转换）",
        domains=["date", "format"],
        difficulty="medium",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，每行是一个日期，有两种写法：

* `YYYY-MM-DD`（ISO），例如 `2024-03-05`；
* `DD.MM.YYYY`（欧洲写法），例如 `05.03.2024`。

每行统一输出成 `DD.MM.YYYY` 的写法，年、月、日都补齐两位（四位年份原样）。
输入里只有这两种形状，不需要校验日期是否存在（`2024-02-31` 也照样转换）。

输出每行一个 `\\n`。空输入什么都不输出。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "每行一个日期", "stdout": "每行 `DD.MM.YYYY`", "exit": "永远 0"},
    )
    cases = [
        case("iso", [], stdin="2024-03-05\n", stdout="05.03.2024\n"),
        case("european", [], stdin="05.03.2024\n", stdout="05.03.2024\n"),
        case("mixed", [], stdin="2024-12-31\n01.01.2000\n", stdout="31.12.2024\n01.01.2000\n"),
        case("empty", [], stdin="", stdout=""),
        case("no-final-newline", [], stdin="2024-01-02", stdout="02.01.2024\n"),
        case("invalid-day-kept", [], stdin="2024-02-31\n", stdout="31.02.2024\n"),
        case("leap", [], stdin="2000-02-29\n", stdout="29.02.2000\n"),
    ]
    return task, cases


def date_shift():
    task = Task(
        id="date-shift",
        title="日期加天数（含闰年）",
        domains=["date", "algorithm"],
        difficulty="hard",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读第一行，形状是 `YYYY-MM-DD`；从命令行取第一个参数 `D`
（十进制整数，可以是负数，表示往后/往前挪多少天）。

输出挪完之后的日期，形状仍是 `YYYY-MM-DD`（月、日补齐两位，年份四位）。
需要正确处理闰年（能被 4 整除但不能被 100 整除的是闰年；能被 400 整除的也是
闰年）和跨月、跨年。

例子：`2024-02-28` 加 1 天是 `2024-02-29`；`2023-02-28` 加 1 天是
`2023-03-01`；`2024-01-01` 加 -1 天是 `2023-12-31`。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "一行 `YYYY-MM-DD`",
            "argv": "argv[1] = 要挪的天数（可负）",
            "stdout": "一行新的 `YYYY-MM-DD`",
            "exit": "永远 0",
        },
    )
    cases = [
        case("leap-forward", ["1"], stdin="2024-02-28\n", stdout="2024-02-29\n"),
        case("non-leap-forward", ["1"], stdin="2023-02-28\n", stdout="2023-03-01\n"),
        case("backwards", ["-1"], stdin="2024-01-01\n", stdout="2023-12-31\n"),
        case("zero", ["0"], stdin="2024-06-15\n", stdout="2024-06-15\n"),
        case("month-end", ["1"], stdin="2024-01-31\n", stdout="2024-02-01\n"),
        case("big-jump", ["365"], stdin="2024-01-01\n", stdout="2024-12-31\n"),
        case("leap-century", ["1"], stdin="2000-02-28\n", stdout="2000-02-29\n"),
        case("non-leap-century", ["1"], stdin="1900-02-28\n", stdout="1900-03-01\n"),
        case("cross-year-back", ["-31"], stdin="2024-01-01\n", stdout="2023-12-01\n"),
        case("no-newline", ["1"], stdin="2024-12-31", stdout="2025-01-01\n"),
    ]
    return task, cases


def euclid_gcd_sum():
    task = Task(
        id="gcd-sum",
        title="每行的两个数求最大公约数",
        domains=["number", "algorithm"],
        difficulty="medium",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，每行是两个用空格分隔的十进制非负整数 `a` 和 `b`
（`0 <= a, b <= 10^12`，可以有多个空格）。

对每一行输出 `a` 和 `b` 的最大公约数，每行一个 `\\n`。约定 `gcd(0, 0) = 0`、
`gcd(a, 0) = a`。

例子：`12 18` → `6`；`7 0` → `7`；`0 0` → `0`。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "每行两个整数", "stdout": "每行一个最大公约数", "exit": "永远 0"},
    )
    cases = [
        case("basic", [], stdin="12 18\n", stdout="6\n"),
        case("coprime", [], stdin="7 13\n", stdout="1\n"),
        case("zero", [], stdin="7 0\n", stdout="7\n"),
        case("both-zero", [], stdin="0 0\n", stdout="0\n"),
        case("multi-line", [], stdin="4 6\n9 12\n", stdout="2\n3\n"),
        case("equal", [], stdin="5 5\n", stdout="5\n"),
        case("multiple-spaces", [], stdin="12   18\n", stdout="6\n"),
        case("no-final-newline", [], stdin="8 12", stdout="4\n"),
        case("big", [], stdin="1000000000000 999999999999\n", stdout="1\n"),
    ]
    return task, cases


def luhn_check():
    task = Task(
        id="luhn-check",
        title="信用卡号校验（Luhn）",
        domains=["number", "validation"],
        difficulty="medium",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，每行一个只由数字组成的字符串（口令/卡号）。

对每一行判断它是否通过 Luhn 校验，输出 `valid` 或 `invalid`，每行一个 `\\n`。

Luhn 算法：从**最右**一位往左数，偶数位（第 2、4、6…位，从右起 1 开始数）的
数字乘以 2，乘完如果大于 9 就把两位数字相加（等价于减 9）；奇数位不变。
把所有数字加起来，总和能被 10 整除就通过。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "每行一个数字串", "stdout": "每行 `valid` 或 `invalid`", "exit": "永远 0"},
    )
    cases = [
        case("valid-visa", [], stdin="4111111111111111\n", stdout="valid\n"),
        case("invalid", [], stdin="4111111111111112\n", stdout="invalid\n"),
        case("valid-mastercard", [], stdin="5500005555555559\n", stdout="valid\n"),
        case("single-zero", [], stdin="0\n", stdout="valid\n"),
        case("single-nonzero", [], stdin="7\n", stdout="invalid\n"),
        case("multi-line", [], stdin="4111111111111111\n1234567812345678\n",
             stdout="valid\ninvalid\n"),
        case("empty", [], stdin="", stdout=""),
        case("long", [], stdin="79927398713\n", stdout="valid\n"),
    ]
    return task, cases


def wrap_text():
    task = Task(
        id="wrap-text",
        title="按宽度折行（懒加载段落）",
        domains=["text", "format"],
        difficulty="medium",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，从命令行取第一个参数 `W`（十进制整数，宽度，
按**码点**算）。

把输入当成一段文字：先把它按空白切开成单词（连续空白算一个，首尾空白忽略），
然后把单词尽量往一行里塞——加下一个单词（前面加一个空格）之后长度**不超过** `W`
就加进去，否则另起一行。单个单词本身比 `W` 长时，独占一行（不强行断开）。

每行输出加 `\\n`。输入没有单词时什么都不输出。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "一段文字",
            "argv": "argv[1] = 行宽 W",
            "stdout": "折好的行",
            "exit": "永远 0",
        },
    )
    cases = [
        case("simple", ["5"], stdin="aa bb cc\n", stdout="aa bb\ncc\n"),
        case("exact", ["5"], stdin="aa bb\n", stdout="aa bb\n"),
        case("long-word", ["3"], stdin="abcdef gh\n", stdout="abcdef\ngh\n"),
        case("empty", ["10"], stdin="", stdout=""),
        case("spaces", ["3"], stdin="  a   b  c  d \n", stdout="a b\nc d\n"),
        case("newlines-as-spaces", ["4"], stdin="ab\ncd\nef\n", stdout="ab\ncd\nef\n"),
        case("one-word", ["1"], stdin="hi\n", stdout="hi\n"),
        case("unicode-width", ["3"], stdin="\u4f60\u597d \u4e16\u754c\n",
             stdout="\u4f60\u597d\n\u4e16\u754c\n"),
    ]
    return task, cases


def ini_get():
    task = Task(
        id="ini-get",
        title="读 INI 配置的某个键",
        domains=["config", "text", "args"],
        difficulty="medium",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读一个 INI 文件，从命令行取两个参数：`段名` 和 `键名`。

INI 的规则（本任务只认这三条）：

* 段头是方括号括起来的一行，例如 `[server]`；
* 键值行是 `键 = 值`，`=` 两边可以有空白，值保留内部的空格，**去掉两边空白**；
* 以 `#` 开头的行是注释，整行忽略；空行忽略。

在指定的段里找指定的键：找到就输出值（一行加 `\\n`）；段不存在或键不存在就
输出 `NOT FOUND`（一行加 `\\n`），并以退出码 **1** 结束。

同一个键出现多次时取**第一次**。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "INI 配置文件内容",
            "argv": "argv[1] = 段名（不带方括号），argv[2] = 键名",
            "stdout": "值，或 `NOT FOUND`",
            "exit": "找到是 0，找不到是 1",
        },
    )
    cases = [
        case("found", ["server", "port"], stdin="[server]\nport = 8080\n",
             stdout="8080\n", exit=0),
        case("missing-key", ["server", "host"], stdin="[server]\nport = 8080\n",
             stdout="NOT FOUND\n", exit=1),
        case("missing-section", ["db", "port"], stdin="[server]\nport = 8080\n",
             stdout="NOT FOUND\n", exit=1),
        case("comments", ["a", "k"],
             stdin="# c\n[a]\n# x\nk = v\n", stdout="v\n", exit=0),
        case("empty-value", ["a", "k"], stdin="[a]\nk =\n", stdout="\n", exit=0),
        case("first-wins", ["a", "k"], stdin="[a]\nk = one\nk = two\n", stdout="one\n", exit=0),
        case("empty-input", ["a", "k"], stdin="", stdout="NOT FOUND\n", exit=1),
        case("trim-value", ["a", "k"], stdin="[a]\n  k   =   spaced value  \n",
             stdout="spaced value\n", exit=0),
        case("section-scope", ["b", "k"], stdin="[a]\nk = 1\n[b]\nj = 2\n",
             stdout="NOT FOUND\n", exit=1),
    ]
    return task, cases


def trim_words_per_line():
    task = Task(
        id="trim-lines",
        title="逐行去两端空白并去掉空行",
        domains=["text"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，按行切开。

每一行去掉两端的空白（空格、制表符、回车 `\\r`）。去掉之后**长度为 0 的行不输出**。
剩下的行每行加一个 `\\n`。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "若干行文本", "stdout": "去空白后的非空行", "exit": "永远 0"},
    )
    cases = [
        case("basic", [], stdin="  a  \n b\n", stdout="a\nb\n"),
        case("drops-blanks", [], stdin="\n  \na\n\n", stdout="a\n"),
        case("crlf", [], stdin="a\r\nb\r\n", stdout="a\nb\n"),
        case("empty", [], stdin="", stdout=""),
        case("inner-spaces", [], stdin="  a b  \n", stdout="a b\n"),
        case("tabs", [], stdin="\ta\t\n", stdout="a\n"),
    ]
    return task, cases


BUILDERS = [
    freq_words,
    top_n,
    dedupe_preserve,
    csv_sum_column,
    csv_max_group,
    csv_filter_column,
    format_seconds,
    date_parse,
    date_shift,
    euclid_gcd_sum,
    luhn_check,
    wrap_text,
    ini_get,
    trim_words_per_line,
]
