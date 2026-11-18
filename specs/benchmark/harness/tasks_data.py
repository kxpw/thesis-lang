#!/usr/bin/env python3
"""数据处理与较难的一组：CSV 汇总、JSON 查询、日志统计、分组、多步剧本。"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from gen_tasks import CONSTRAINTS_ARGV, CONSTRAINTS_STDIN, CONSTRAINTS_FS, Task  # noqa: E402


def case(name, argv, stdin=None, stdout=None, exit=0, **extra):
    entry = {"name": name, "argv": list(argv)}
    if stdin is not None:
        entry["stdin"] = stdin
    if stdout is not None:
        entry["stdout"] = stdout
    entry["exit"] = exit
    entry.update(extra)
    return entry


def csv_average():
    task = Task(
        id="csv-average",
        title="CSV 某列平均值（保留两位小数）",
        domains=["data", "csv", "number"],
        difficulty="medium",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读 CSV（逗号分隔，第一行表头），从命令行取第一个参数作为列号
`C`（从 1 开始）。

对数据行的第 `C` 列求**平均值**（整数求和除以行数），输出保留**两位小数**的十进制
写法（四舍五入到最近，恰好一半时向上远离零），后面加一个 `\\n`。

没有数据行时输出 `n/a` 加一个 `\\n`。

列值都是十进制整数（允许前后空白、可以是负数）。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "表头 + 数据行",
            "argv": "argv[1] = C",
            "stdout": "一行两位小数的平均值，或 `n/a`",
            "exit": "永远 0",
        },
    )
    cases = [
        case("exact", ["2"], stdin="n,v\na,10\nb,20\n", stdout="15.00\n"),
        case("rounding", ["2"], stdin="n,v\na,1\nb,2\nc,2\n", stdout="1.67\n"),
        case("half-away", ["2"], stdin="n,v\na,1\nb,2\n", stdout="1.50\n"),
        case("negative", ["2"], stdin="n,v\na,-1\nb,-2\n", stdout="-1.50\n"),
        case("no-data", ["2"], stdin="n,v\n", stdout="n/a\n"),
        case("empty", ["1"], stdin="", stdout="n/a\n"),
        case("single", ["3"], stdin="a,b,c\nx,y,7\n", stdout="7.00\n"),
        case("two-thirds", ["1"], stdin="v\n1\n1\n2\n", stdout="1.33\n"),
        case("big", ["1"], stdin="v\n1000000\n1000001\n", stdout="1000000.50\n"),
    ]
    return task, cases


def json_query():
    task = Task(
        id="json-query",
        title="从 JSON 里取一个字段（点路径）",
        domains=["json", "data", "parse"],
        difficulty="hard",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读一个 JSON 文档，从命令行取第一个参数作为**点路径**，例如
`user.name` 或 `items`。

支持的范围（只支持到这些，不要写通用 JSON 解析器之外的猜测）：

* 对象用 `{...}`，键是双引号字符串；数组用 `[...]`；
* 值是字符串、整数、`true`、`false`、`null`、对象、数组；
* 路径用 `.` 分段，每段是对象的一个键。

输出：

* 命中字符串 → 字符串的内容（不带引号），一行加 `\\n`；
* 命中整数 → 它的十进制写法；
* 命中 `true` / `false` / `null` → 原样输出 `true` / `false` / `null`；
* 命中对象或数组 → **不展开**，输出一个点的 `.`；
* 路径走不通（没有这个键、或者中途不是对象）→ 输出 `null`，退出码 **1**。

输入保证是合法 JSON，键里不含 `.`，字符串里不含需要转义的字符。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "一个 JSON 文档",
            "argv": "argv[1] = 点路径",
            "stdout": "取到的值（字符串/整数/true/false/null/`.`）",
            "exit": "取到 0，路径走不通 1",
        },
    )
    doc = '{"user": {"name": "ada", "age": 36}, "items": [1, 2], "ok": true, "none": null}\n'
    cases = [
        case("nested-string", ["user.name"], stdin=doc, stdout="ada\n"),
        case("nested-int", ["user.age"], stdin=doc, stdout="36\n"),
        case("bool", ["ok"], stdin=doc, stdout="true\n"),
        case("null-value", ["none"], stdin=doc, stdout="null\n", exit=0),
        case("object", ["user"], stdin=doc, stdout=".\n"),
        case("array", ["items"], stdin=doc, stdout=".\n"),
        case("missing-key", ["nope"], stdin=doc, stdout="null\n", exit=1),
        case("path-through-scalar", ["ok.x"], stdin=doc, stdout="null\n", exit=1),
        case("compact", ["a"], stdin='{"a":"b"}\n', stdout="b\n"),
        case("nested-deep", ["a.b.c"], stdin='{"a":{"b":{"c":7}}}\n', stdout="7\n"),
        case("negative-int", ["n"], stdin='{"n":-5}\n', stdout="-5\n"),
        case("empty-string", ["s"], stdin='{"s":""}\n', stdout="\n"),
    ]
    return task, cases


def json_flatten_keys():
    task = Task(
        id="json-flatten-keys",
        title="列出 JSON 对象的所有点路径（按键排序）",
        domains=["json", "data", "recursion"],
        difficulty="hard",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读一个 JSON 对象。

把它的所有**叶子**（字符串、整数、`true`、`false`、`null`）用点路径展开，输出
`路径=值`，每行一个加 `\\n`：

* 值按 `json-query` 的规则渲染（字符串不带引号，整数十进制，布尔与 null 原样）；
* 路径按**字节序升序**排序；
* 嵌套对象继续展开；**数组整体当一个叶子**，它的值渲染成 `.`。

输入保证是合法 JSON 对象，键里不含 `.`。空对象什么都不输出。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "一个 JSON 对象", "stdout": "`路径=值`，按路径字节序", "exit": "永远 0"},
    )
    cases = [
        case("flat", [], stdin='{"b":1,"a":"x"}\n', stdout="a=x\nb=1\n"),
        case("nested", [], stdin='{"u":{"name":"ada","age":36}}\n',
             stdout="u.age=36\nu.name=ada\n"),
        case("array-leaf", [], stdin='{"xs":[1,2]}\n', stdout="xs=.\n"),
        case("bool-null", [], stdin='{"t":true,"n":null}\n', stdout="n=null\nt=true\n"),
        case("empty-object", [], stdin="{}\n", stdout=""),
        case("deep", [], stdin='{"a":{"b":{"c":1}}}\n', stdout="a.b.c=1\n"),
    ]
    return task, cases


def log_status_counts():
    task = Task(
        id="log-status-counts",
        title="按 HTTP 状态码统计日志",
        domains=["log", "data", "counting"],
        difficulty="medium",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读一份 Web 服务器访问日志，每行的形状是：

```text
<时间> <客户端> <方法> <路径> <状态码> <字节数>
```

字段之间用单个空格分隔，一共 6 段（时间与路径都不含空格）。例如：

```text
2024-03-05T10:00:00 10.0.0.1 GET /index.html 200 512
```

按**状态码**分组计数，输出每个状态码一行：`状态码 次数`（一个空格），按状态码的
**字节序升序**。空输入什么都不输出。""",
        constraints=["日志行格式固定为 6 段，字段里不含空格。"],
        io={"stdin": "每行一条访问日志", "stdout": "`状态码 次数`，按状态码字节序", "exit": "永远 0"},
    )
    log = (
        "2024-03-05T10:00:00 10.0.0.1 GET /index.html 200 512\n"
        "2024-03-05T10:00:01 10.0.0.2 GET /missing 404 0\n"
        "2024-03-05T10:00:02 10.0.0.1 POST /api 201 20\n"
        "2024-03-05T10:00:03 10.0.0.3 GET /index.html 200 512\n"
    )
    cases = [
        case("counts", [], stdin=log, stdout="200 2\n201 1\n404 1\n"),
        case("empty", [], stdin="", stdout=""),
        case("single", [], stdin="t 1.1.1.1 GET / 500 3\n", stdout="500 1\n"),
        case("sort-order", [], stdin="t s GET / 404 1\nt s GET / 200 1\nt s GET / 302 1\n",
             stdout="200 1\n302 1\n404 1\n"),
        case("many", [], stdin="t s G / 200 1\n" * 5, stdout="200 5\n"),
    ]
    return task, cases


def log_slowest_path():
    task = Task(
        id="log-top-bytes",
        title="日志里字节数最大的几条路径",
        domains=["log", "data", "group", "sort"],
        difficulty="medium",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读访问日志（每行 6 段：时间 客户端 方法 路径 状态码 字节数），
从命令行取第一个参数 `N`。

按**路径**把字节数累加，取总量最大的 `N` 条路径，每条一行：`路径 总字节数`。

* 顺序：总字节数从大到小；相同则按路径字节序升序；
* `N <= 0` 时什么都不输出；
* 没有日志时什么都不输出。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "每行 6 段的访问日志",
            "argv": "argv[1] = N",
            "stdout": "`路径 总字节数`",
            "exit": "永远 0",
        },
    )
    log = (
        "t c GET /a 200 100\n"
        "t c GET /b 200 300\n"
        "t c GET /a 200 250\n"
        "t c GET /c 200 300\n"
    )
    cases = [
        case("top2", ["2"], stdin=log, stdout="/a 350\n/b 300\n"),
        case("top1", ["1"], stdin=log, stdout="/a 350\n"),
        case("all", ["9"], stdin=log, stdout="/a 350\n/b 300\n/c 300\n"),
        case("zero", ["0"], stdin=log, stdout=""),
        case("empty", ["2"], stdin="", stdout=""),
        case("tie-break", ["2"], stdin="t c G /y 200 5\nt c G /z 200 5\n", stdout="/y 5\n/z 5\n"),
    ]
    return task, cases


def summary_stats():
    task = Task(
        id="summary-stats",
        title="一行输出 计数/和/最小/最大/平均",
        domains=["data", "number", "aggregate"],
        difficulty="medium",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，每行一个十进制整数（每行可以有空行，空行忽略）。

输出**一行**、五个数，用空格隔开：`个数 和 最小值 最大值 平均值`。

平均值写成保留两位小数的十进制（四舍五入到最近，恰好一半时远离零）。

空输入输出 `0 0 0 0 0.00`。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "每行一个整数（空行忽略）", "stdout": "一行五个数", "exit": "永远 0"},
    )
    cases = [
        case("basic", [], stdin="1\n2\n3\n", stdout="3 6 1 3 2.00\n"),
        case("negative", [], stdin="-1\n-5\n", stdout="2 -6 -5 -1 -3.00\n"),
        case("empty", [], stdin="", stdout="0 0 0 0 0.00\n"),
        case("blanks-ignored", [], stdin="\n4\n\n6\n\n", stdout="2 10 4 6 5.00\n"),
        case("single", [], stdin="7\n", stdout="1 7 7 7 7.00\n"),
        case("repeating", [], stdin="1\n2\n2\n", stdout="3 5 1 2 1.67\n"),
        case("negative-half", [], stdin="-1\n0\n", stdout="2 -1 -1 0 -0.50\n"),
    ]
    return task, cases


def histogram_buckets():
    task = Task(
        id="histogram-buckets",
        title="按固定宽度分桶做直方图",
        domains=["data", "number", "report"],
        difficulty="medium",
        capabilities=["stdin", "args"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，每行一个十进制整数；从命令行取第一个参数作为桶宽 `W`
（正整数）。

把数值按**桶**分组：第 k 个桶覆盖区间 `[k*W, (k+1)*W)`；负数的桶号向负无穷取整
（例如 `W=10` 时，`-1` 落在桶 `-1`，也就是区间 `[-10, 0)`）。

输出每个**非空**桶一行：`桶起点 个数 条形`，用空格分隔：

* `桶起点` 是 `k*W` 的十进制写法；
* `条形` 是一个 `#` 重复「个数」次（个数为 0 的桶根本不输出）。

顺序按桶号升序。空输入什么都不输出。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "stdin": "每行一个整数",
            "argv": "argv[1] = 桶宽 W",
            "stdout": "`起点 个数 ###`",
            "exit": "永远 0",
        },
    )
    cases = [
        case("basic", ["10"], stdin="0\n1\n9\n10\n25\n", stdout="0 3 ###\n10 1 #\n20 1 #\n"),
        case("negative", ["10"], stdin="-1\n-10\n", stdout="-10 2 ##\n"),
        case("single-bucket", ["5"], stdin="0\n1\n2\n3\n4\n", stdout="0 5 #####\n"),
        case("empty", ["5"], stdin="", stdout=""),
        case("width-one", ["1"], stdin="2\n2\n", stdout="2 2 ##\n"),
    ]
    return task, cases


def run_length_encode():
    task = Task(
        id="run-length-encode",
        title="行程编码（每行单独）",
        domains=["text", "encode"],
        difficulty="medium",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，按行切开。

每一行做行程编码：把连续的相同字符压成 `字符+次数`（次数是十进制，1 也要写），
例如 `aaab` → `a3b1`，`abc` → `a1b1c1`，空行 → 空行。

字符按 **Unicode 码点**算（`你好好` → `你1好2`）。每行输出加 `\\n`。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "若干行文本", "stdout": "每行的行程编码", "exit": "永远 0"},
    )
    cases = [
        case("basic", [], stdin="aaab\n", stdout="a3b1\n"),
        case("all-different", [], stdin="abc\n", stdout="a1b1c1\n"),
        case("empty-line", [], stdin="\n", stdout="\n"),
        case("unicode", [], stdin="\u4f60\u597d\u597d\n", stdout="\u4f601\u597d2\n"),
        case("single", [], stdin="x", stdout="x1\n"),
        case("long-run", [], stdin="a" * 12 + "\n", stdout="a12\n"),
        case("multiline", [], stdin="aa\nb\n", stdout="a2\nb1\n"),
    ]
    return task, cases


def run_length_decode():
    task = Task(
        id="run-length-decode",
        title="行程解码（带错误行号）",
        domains=["text", "decode", "error"],
        difficulty="medium",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，按行切开。

每一行是行程编码：`字符` 后面跟一个十进制次数，重复出现（`a3b1` → `aaab`）。
解码后每行输出加 `\\n`。

如果某一行的编码不合法——次数缺失、次数是 0、次数后面还有多余字符——整份输出
**什么都没写出来之前都不要写**：直接向 stderr 输出一行 `bad line <行号>`（行号从 1
开始），stdout 不写任何东西，退出码 **1**。

解码结果写到 stdout 时是逐行写的，但为了「出错时什么都不写」，可以先攒在内存里。""",
        constraints=CONSTRAINTS_STDIN,
        io={"stdin": "每行一段行程编码", "stdout": "解码后的行", "exit": "成功 0，不合法 1"},
    )
    cases = [
        case("basic", [], stdin="a3b1\n", stdout="aaab\n"),
        case("empty-line", [], stdin="\n", stdout="\n"),
        case("unicode", [], stdin="\u4f601\u597d2\n", stdout="\u4f60\u597d\u597d\n"),
        case("bad-missing-count", [], stdin="ab\n", stdout="", exit=1,
             stdout_not_contains="a"),
        case("bad-zero", [], stdin="a0\n", stdout="", exit=1),
        case("bad-trailing", [], stdin="a2b\n", stdout="", exit=1),
        case("bad-on-line-two", [], stdin="a1\nb\n", stdout="", exit=1),
        case("multi", [], stdin="x1\nz2\n", stdout="x\nzz\n"),
    ]
    return task, cases


def multi_step_script():
    task = Task(
        id="multi-step-cli",
        title="多步：读取、改写、再读回来核对（剧本）",
        domains=["fs", "cli", "script"],
        difficulty="hard",
        capabilities=["fs", "args"],
        timeouts=[],
        spec="""这是一个**有多个子命令**的小工具。程序从命令行取第一个参数作为子命令：

* `count <文件>`：输出这个文件的行数（一行整数加 `\\n`）；
* `upper <输入> <输出>`：把输入文件的内容全部转大写写到输出文件，stdout 什么都不写；
* `append <文件> <文本>`：把文本追加到文件末尾（不加额外的换行），stdout 什么都不写；
* `verify <文件> <行数>`：读文件行数，等于第二个参数就在 stdout 输出 `ok`，否则输出
  `mismatch <实际行数>`；两种情况的退出码都是 **0**；

其它子命令或者参数个数不对：向 stderr 写 `usage`，退出码 **2**。

文件不存在时向 stderr 写 `no such file`，退出码 **1**。

行数的定义与 `wc-lines` 一致：以 `\\n` 结尾的一段算一行，末尾没有换行的最后一段也算一行。""",
        constraints=CONSTRAINTS_FS,
        io={
            "argv": "子命令 + 参数",
            "stdout": "按子命令决定",
            "exit": "0 正常，1 文件不存在，2 用法错误",
        },
    )
    # 剧本 case：跑多步命令，检查每一步的输出和最终的产物。
    cases = [
        {
            "name": "pipeline",
            "script": "script.py",
            "timeout_sec": 30,
        }
    ]
    script = '''
def check(ctx):
    """跑一遍多步流程。"""
    problems = []

    def expect(cond, message):
        if not cond:
            problems.append(message)

    ctx.write("in.txt", "line one\\nline two\\n")

    code, out, err = ctx.run(["count", "in.txt"])
    expect(code == 0, "count 退出码 %r" % (code,))
    expect(out.replace("\\r\\n", "\\n") == "2\\n", "count 输出 %r" % (out,))

    code, out, err = ctx.run(["upper", "in.txt", "big.txt"])
    expect(code == 0, "upper 退出码 %r" % (code,))
    expect(ctx.read("big.txt") == "LINE ONE\\nLINE TWO\\n", "upper 产物 %r" % (ctx.read("big.txt"),))

    code, out, err = ctx.run(["append", "big.txt", "tail"])
    expect(code == 0, "append 退出码 %r" % (code,))
    expect(ctx.read("big.txt") == "LINE ONE\\nLINE TWO\\ntail", "append 之后 %r" % (ctx.read("big.txt"),))

    code, out, err = ctx.run(["count", "big.txt"])
    expect(out.replace("\\r\\n", "\\n") == "3\\n", "append 之后 count %r" % (out,))

    code, out, err = ctx.run(["verify", "big.txt", "3"])
    expect(code == 0, "verify 退出码 %r" % (code,))
    expect(out.replace("\\r\\n", "\\n").strip() == "ok", "verify 输出 %r" % (out,))

    code, out, err = ctx.run(["verify", "big.txt", "9"])
    expect(out.replace("\\r\\n", "\\n").strip() == "mismatch 3", "verify 不符 %r" % (out,))

    code, out, err = ctx.run(["count", "missing.txt"])
    expect(code == 1, "缺文件退出码 %r" % (code,))
    expect(err.strip() != "", "缺文件时 stderr 应有内容")

    code, out, err = ctx.run(["bogus"])
    expect(code == 2, "用法错误退出码 %r" % (code,))
    expect(err.strip() != "", "用法错误时 stderr 应有内容")

    code, out, err = ctx.run([])
    expect(code == 2, "没有参数时退出码 %r" % (code,))

    if problems:
        return False, "; ".join(problems)
    return True, ""
'''
    return task, cases, script


def merge_sorted_streams():
    task = Task(
        id="merge-sorted",
        title="归并两段已排序的序列",
        domains=["data", "sort", "args"],
        difficulty="medium",
        capabilities=["fs", "args"],
        timeouts=[],
        spec="""程序从命令行取两个文件名。两个文件各自是按字节序**升序**排好的行（每行一个
字符串，行尾有 `\\n`）。

把它们**归并**成一个仍按字节序升序的序列写到 stdout，每行加 `\\n`。相同的行都要
保留（两个文件里各有一份就输出两份）。

任意一个文件不存在时向 stderr 写 `no such file`，退出码 **1**，stdout 不写东西。""",
        constraints=CONSTRAINTS_FS,
        io={
            "argv": "argv[1]、argv[2] = 两个有序文件",
            "stdout": "归并后的有序行",
            "exit": "成功 0，缺文件 1",
        },
        fixtures={
            "a.txt": "apple\ncherry\n",
            "b.txt": "banana\ncherry\nzebra\n",
            "empty.txt": "",
        },
    )
    cases = [
        case("merge", ["a.txt", "b.txt"],
             stdout="apple\nbanana\ncherry\ncherry\nzebra\n"),
        case("empty-right", ["a.txt", "empty.txt"], stdout="apple\ncherry\n"),
        case("empty-left", ["empty.txt", "b.txt"], stdout="banana\ncherry\nzebra\n"),
        case("both-empty", ["empty.txt", "empty.txt"], stdout=""),
        case("missing", ["a.txt", "nope.txt"], stdout="", exit=1, stderr_nonempty=True),
    ]
    return task, cases


def dedupe_cross_files():
    task = Task(
        id="diff-lines",
        title="找出只在第一个文件里出现的行",
        domains=["data", "set", "fs"],
        difficulty="medium",
        capabilities=["fs", "args"],
        timeouts=[],
        spec="""程序从命令行取两个文件名。

输出**在第一个文件里出现过、但第二个文件里没有**的行，每行一个加 `\\n`，顺序按
它们**第一次出现**的顺序；第一个文件里重复出现的行只输出一次。

行按去掉行尾换行后**完全相等**比较（区分大小写）。第二个文件不存在时当成空文件。
第一个文件不存在时向 stderr 写 `no such file`，退出码 **1**。""",
        constraints=CONSTRAINTS_FS,
        io={
            "argv": "argv[1]、argv[2] = 两个文件",
            "stdout": "只在第一个文件里的行",
            "exit": "成功 0，第一个文件缺失 1",
        },
        fixtures={
            "a.txt": "x\ny\nx\nz\n",
            "b.txt": "y\nw\n",
            "empty.txt": "",
        },
    )
    cases = [
        case("basic", ["a.txt", "b.txt"], stdout="x\nz\n"),
        case("empty-second", ["a.txt", "empty.txt"], stdout="x\ny\nz\n"),
        case("missing-second", ["a.txt", "nope.txt"], stdout="x\ny\nz\n"),
        case("missing-first", ["nope.txt", "b.txt"], stdout="", exit=1, stderr_nonempty=True),
        case("all-shared", ["b.txt", "a.txt"], stdout="w\n"),
    ]
    return task, cases


def base64_encode():
    task = Task(
        id="base64-encode",
        title="Base64 编码标准输入",
        domains=["encode", "bytes", "text"],
        difficulty="hard",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容（**字节**，可能是任意 UTF-8 文本）。

把它按标准 Base64（RFC 4648，字母表 `A-Za-z0-9+/`，`=` 补齐）编码，输出成**一行**
加 `\\n`（长输入不折行）。空输入输出一个空行。

例子：`Man` → `TWFu`；`Ma` → `TWE=`；`M` → `TQ==`。""",
        constraints=["输入是 UTF-8 文本（可能含中文），不是二进制。"],
        io={"stdin": "任意文本", "stdout": "一行 Base64", "exit": "永远 0"},
    )
    cases = [
        case("man", [], stdin="Man", stdout="TWFu\n"),
        case("ma", [], stdin="Ma", stdout="TWE=\n"),
        case("m", [], stdin="M", stdout="TQ==\n"),
        case("empty", [], stdin="", stdout="\n"),
        case("hello", [], stdin="hello", stdout="aGVsbG8=\n"),
        case("utf8", [], stdin="\u4f60\u597d", stdout="5L2g5aW9\n"),
        case("newline", [], stdin="a\n", stdout="YQo=\n"),
        case("long", [], stdin="0123456789abcdefghijklmnopqrstuvwxyz",
             stdout="MDEyMzQ1Njc4OWFiY2RlZmdoaWprbG1ub3BxcnN0dXZ3eHl6\n"),
    ]
    return task, cases


def hex_dump():
    task = Task(
        id="hex-dump",
        title="十六进制转储（每行 8 字节）",
        domains=["bytes", "format"],
        difficulty="medium",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容（UTF-8 文本，按**字节**处理）。

每 8 个字节输出一行：先是 8 个两位小写十六进制数（`%02x`），用一个空格隔开；
如果最后一行不足 8 个，就只输出实际有的字节（不补齐）。行与行之间用 `\\n` 分隔，
最后一行后面也有 `\\n`。空输入什么都不输出。

例子：`AB`（两个字节 `41 42`）输出 `41 42`。""",
        constraints=["输入是 UTF-8 文本，按 UTF-8 编码后的字节处理。"],
        io={"stdin": "任意文本", "stdout": "十六进制转储", "exit": "永远 0"},
    )
    cases = [
        case("two-bytes", [], stdin="AB", stdout="41 42\n"),
        case("empty", [], stdin="", stdout=""),
        case("eight", [], stdin="abcdefgh",
             stdout="61 62 63 64 65 66 67 68\n"),
        case("nine", [], stdin="abcdefghi",
             stdout="61 62 63 64 65 66 67 68\n69\n"),
        case("newline", [], stdin="a\n", stdout="61 0a\n"),
        case("utf8", [], stdin="\u4f60", stdout="e4 bd a0\n"),
    ]
    return task, cases


BUILDERS = [
    csv_average,
    json_query,
    json_flatten_keys,
    log_status_counts,
    log_slowest_path,
    summary_stats,
    histogram_buckets,
    run_length_encode,
    run_length_decode,
    multi_step_script,
    merge_sorted_streams,
    dedupe_cross_files,
    base64_encode,
    hex_dump,
]
