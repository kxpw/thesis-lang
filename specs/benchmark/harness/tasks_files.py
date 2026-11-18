#!/usr/bin/env python3
"""文件与参数处理组：路径、目录清单、参数解析、文件改写。"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from gen_tasks import CONSTRAINTS_ARGV, CONSTRAINTS_FS, Task  # noqa: E402


def case(name, argv, stdin=None, stdout=None, exit=0, **extra):
    entry = {"name": name, "argv": list(argv)}
    if stdin is not None:
        entry["stdin"] = stdin
    if stdout is not None:
        entry["stdout"] = stdout
    entry["exit"] = exit
    entry.update(extra)
    return entry


def path_basename():
    task = Task(
        id="path-basename",
        title="取路径的文件名部分",
        domains=["path", "text"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，每行是一个文件路径（可能用 `/` 或 `\\` 作分隔符）。

对每一行输出它的**最后一段**（文件名）。如果路径以分隔符结尾，先去掉结尾的分隔符
再取最后一段。`/` 和 `\\` 都算分隔符。

例子：`a/b/c.txt` → `c.txt`；`/usr/lib/` → `lib`；`x` → `x`。""",
        constraints=["路径只由普通字符、`/`、`\\` 组成，没有驱动器盘符的特殊规则。"],
        io={"stdin": "每行一个路径", "stdout": "每行一个文件名", "exit": "永远 0"},
    )
    cases = [
        case("posix", [], stdin="a/b/c.txt\n", stdout="c.txt\n"),
        case("windows", [], stdin="a\\b\\c.txt\n", stdout="c.txt\n"),
        case("trailing-slash", [], stdin="/usr/lib/\n", stdout="lib\n"),
        case("no-dir", [], stdin="x\n", stdout="x\n"),
        case("root", [], stdin="/\n", stdout="\n"),
        case("empty-input", [], stdin="", stdout=""),
        case("multi", [], stdin="a/b\nc/d\n", stdout="b\nd\n"),
        case("dotfile", [], stdin="/h/.bashrc\n", stdout=".bashrc\n"),
    ]
    return task, cases


def path_dirname():
    task = Task(
        id="path-dirname",
        title="取路径的目录部分",
        domains=["path", "text"],
        difficulty="easy",
        capabilities=["stdin"],
        timeouts=[],
        spec="""程序从标准输入读全部内容，每行是一个文件路径（`/` 和 `\\` 都算分隔符）。

对每一行输出它的**目录部分**：去掉最后一个分隔符及其后面的内容。没有分隔符的行
输出 `.`（一个点）。路径以分隔符结尾时，先去掉结尾的分隔符再取目录。

例子：`a/b/c.txt` → `a/b`；`a/b/` → `a`；`x` → `.`；`a/x` → `a`。""",
        constraints=["路径只由普通字符、`/`、`\\` 组成。"],
        io={"stdin": "每行一个路径", "stdout": "每行一个目录", "exit": "永远 0"},
    )
    cases = [
        case("posix", [], stdin="a/b/c.txt\n", stdout="a/b\n"),
        case("trailing-slash", [], stdin="a/b/\n", stdout="a\n"),
        case("no-dir", [], stdin="x\n", stdout=".\n"),
        case("windows", [], stdin="a\\b\\c\n", stdout="a\\b\n"),
        case("one-level", [], stdin="a/x\n", stdout="a\n"),
        case("empty-input", [], stdin="", stdout=""),
        case("multi", [], stdin="a/b\nc\n", stdout="a\n.\n"),
    ]
    return task, cases


def join_paths():
    task = Task(
        id="join-paths",
        title="把两段路径拼成一个（POSIX 规则）",
        domains=["path", "text", "args"],
        difficulty="medium",
        capabilities=["args"],
        timeouts=[],
        spec="""程序从命令行取两个参数：一个目录和一段相对路径，**只**用 POSIX 规则拼接
（`/` 是唯一的分隔符，`\\` 是普通字符）。

规则（按顺序应用）：

1. 如果相对路径以 `/` 开头，它就是绝对路径，结果就是它本身（规范化之后）；
2. 否则结果 = 目录 + `/` + 相对路径（目录为空时直接用相对路径）；
3. 规范化：连续的 `/` 合成一个；`.` 段删掉；`..` 段去掉上一段（上一段是 `..`
   或者已经没有上一段时保留 `..`）；结尾的 `/` 去掉（根 `/` 本身保留）。

输出结果一行加 `\\n`。空目录 + 空相对路径输出 `.`。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "argv": "argv[1] = 目录，argv[2] = 相对路径",
            "stdout": "一行：规范化的路径",
            "exit": "永远 0",
        },
    )
    cases = [
        case("simple", ["/a/b", "c"], stdout="/a/b/c\n"),
        case("dot", ["/a/b", "./c"], stdout="/a/b/c\n"),
        case("dotdot", ["/a/b", "../c"], stdout="/a/c\n"),
        case("absolute-wins", ["/a", "/x/y"], stdout="/x/y\n"),
        case("double-slash", ["/a//b", "c"], stdout="/a/b/c\n"),
        case("dotdot-beyond", ["/", "../x"], stdout="/../x\n"),
        case("trailing-slash", ["/a/b/", "c/"], stdout="/a/b/c\n"),
        case("relative-dir", ["a", "b"], stdout="a/b\n"),
        case("both-empty", ["", ""], stdout=".\n"),
        case("dotdot-only", ["", ".."], stdout="..\n"),
        case("backslash-is-literal", ["a", "b\\c"], stdout="a/b\\c\n"),
    ]
    return task, cases


def list_dir_sorted():
    task = Task(
        id="list-dir-sorted",
        title="列出目录里的文件名（排序、过滤后缀）",
        domains=["fs", "path", "argv"],
        difficulty="easy",
        capabilities=["fs", "args"],
        timeouts=[],
        spec="""程序从命令行取两个参数：目录路径和文件后缀（例如 `.txt`；后缀为空串时表示
不过滤）。

列出这个目录下的**直接子项**（不递归），只保留名字以后缀结尾的**普通文件**，
按文件名的字节序升序，每行输出一个文件名加 `\\n`。

没有匹配就什么都不输出。目录里可能有子目录，它们不算文件。""",
        constraints=CONSTRAINTS_FS,
        io={
            "argv": "argv[1] = 目录，argv[2] = 后缀（空串 = 不过滤）",
            "stdout": "按字节序的文件名",
            "exit": "永远 0",
        },
        fixtures={
            "data/a.txt": "alpha\n",
            "data/b.txt": "beta\n",
            "data/c.log": "gamma\n",
            "data/sub/inner.txt": "inner\n",
        },
    )
    cases = [
        case("txt-only", ["data", ".txt"], stdout="a.txt\nb.txt\n"),
        case("all", ["data", ""], stdout="a.txt\nb.txt\nc.log\n"),
        case("no-match", ["data", ".md"], stdout=""),
        case("log-only", ["data", ".log"], stdout="c.log\n"),
        case("subdir-listed", ["data/sub", ".txt"], stdout="inner.txt\n"),
        case("missing-dir", ["nope", ""], stdout=""),
    ]
    return task, cases


def word_count_file():
    task = Task(
        id="word-count-file",
        title="统计一个文件的行数、词数、字节数",
        domains=["fs", "wc"],
        difficulty="easy",
        capabilities=["fs", "args"],
        timeouts=[],
        spec="""程序从命令行取一个参数：文件路径。

输出一行三个数，用一个空格隔开：**行数、单词数、字节数**，然后一个 `\\n`。

* 行数：以 `\\n` 结尾的一段算一行，末尾没有换行的那段也算一行；
* 单词数：以空白（空格、制表符、换行）分隔的非空片段个数；
* 字节数：文件内容的 UTF-8 字节数。

文件不存在时向 stderr 输出 `no such file`，不输出任何东西到 stdout，退出码 1。""",
        constraints=CONSTRAINTS_FS,
        io={
            "argv": "argv[1] = 文件路径",
            "stdout": "一行三个数",
            "exit": "成功 0，文件不存在 1",
        },
        fixtures={
            "data.txt": "hello world\nsecond line\n",
            "empty.txt": "",
            "one.txt": "solo",
        },
    )
    cases = [
        case("basic", ["data.txt"], stdout="2 4 24\n"),
        case("empty", ["empty.txt"], stdout="0 0 0\n"),
        case("no-final-newline", ["one.txt"], stdout="1 1 4\n"),
        case("missing", ["nope.txt"], stdout="", exit=1, stderr_nonempty=True),
    ]
    return task, cases


def cat_files_order():
    task = Task(
        id="cat-files",
        title="按参数顺序拼接多个文件",
        domains=["fs", "argv"],
        difficulty="easy",
        capabilities=["fs", "args"],
        timeouts=[],
        spec="""程序从命令行取若干文件名。按参数给出的顺序把它们的内容原样写到标准输出。

不存在的文件跳过（不报错、不中断）。没有参数时什么都不输出。文件内容原样输出，
不额外添加换行。""",
        constraints=CONSTRAINTS_FS,
        io={
            "argv": "一个或多个文件路径",
            "stdout": "这些文件的内容，按参数顺序",
            "exit": "永远 0",
        },
        fixtures={"a.txt": "A\n", "b.txt": "B", "c.txt": "C\n"},
    )
    cases = [
        case("two", ["a.txt", "b.txt"], stdout="A\nB"),
        case("reordered", ["b.txt", "a.txt"], stdout="BA\n"),
        case("three", ["a.txt", "b.txt", "c.txt"], stdout="A\nBC\n"),
        case("repeated", ["a.txt", "a.txt"], stdout="A\nA\n"),
        case("missing-skipped", ["a.txt", "nope", "b.txt"], stdout="A\nB"),
        case("no-args", [], stdout=""),
    ]
    return task, cases


def replace_in_file():
    task = Task(
        id="replace-in-file",
        title="把文件里的子串全部替换后写到另一个文件",
        domains=["fs", "text", "rewrite"],
        difficulty="medium",
        capabilities=["fs", "args"],
        timeouts=[],
        spec="""程序从命令行取三个参数：输入文件、查找子串 `F`、替换文本 `R`。

读入输入文件的全部内容，把所有出现的 `F`（从左到右、不重叠、区分大小写——就是
`str.replace` / `strings.ReplaceAll` 的语义）换成 `R`，结果写到**与输入文件同目录**
的 `out.txt`（如果输入是 `data/in.txt`，输出就是 `data/out.txt`）。

`F` 为空串时不做任何替换（否则会无限展开），输出内容与输入相同。标准输出什么都不写。

输入文件不存在时向 stderr 写 `no such file`，退出码 1，不创建 `out.txt`。""",
        constraints=CONSTRAINTS_FS,
        io={
            "argv": "argv[1] = 输入文件，argv[2] = F，argv[3] = R",
            "files": "写 `out.txt`（与输入同目录）",
            "exit": "成功 0，输入不存在 1",
        },
        fixtures={
            "in.txt": "a-b-c\n",
            "words.txt": "aaa\nbab\n",
            "nested/in.txt": "x.x\n",
        },
    )
    cases = [
        case("basic", ["in.txt", "-", "."], stdout="", files={"out.txt": "a.b.c\n"}, exit=0),
        case("repeated", ["words.txt", "aa", "a"], stdout="",
             files={"words.txt": "aaa\nbab\n", "out.txt": "aa\nbab\n"}),
        case("empty-find", ["in.txt", "", "X"], stdout="", files={"out.txt": "a-b-c\n"}),
        case("nested-dir", ["nested/in.txt", ".", "/"], stdout="", files={"nested/out.txt": "x/x\n"}),
        case("missing-input", ["nope.txt", "a", "b"], stdout="", exit=1,
             files_absent=["out.txt"], stderr_nonempty=True),
        case("no-matches", ["in.txt", "zzz", "q"], stdout="", files={"out.txt": "a-b-c\n"}),
    ]
    return task, cases


def write_lines_filtered():
    task = Task(
        id="write-lines-filtered",
        title="按行过滤并写到输出文件",
        domains=["fs", "filter"],
        difficulty="medium",
        capabilities=["fs", "args"],
        timeouts=[],
        spec="""程序从命令行取两个参数：输入文件和输出文件。

读输入文件，逐行处理：**长度不少于 3 个字符**（按 Unicode 码点）的行写到输出文件，
每行一个 `\\n`；短行丢掉。输出文件里的行顺序与输入一致。标准输出什么都不写。

输入文件不存在时向 stderr 写 `no such file`，退出码 1，并且**不创建**输出文件。""",
        constraints=CONSTRAINTS_FS,
        io={
            "argv": "argv[1] = 输入文件，argv[2] = 输出文件",
            "files": "写出过滤后的行",
            "exit": "成功 0，输入不存在 1",
        },
        fixtures={
            "in.txt": "ab\nabc\nabcd\n\na\n",
            "zh.txt": "你好\n世\n你好世\n",
            "drop.txt": "a\nab\n\n",
        },
    )
    cases = [
        case("basic", ["in.txt", "out.txt"], files={"out.txt": "abc\nabcd\n"}),
        case("unicode-counts-codepoints", ["zh.txt", "out.txt"], files={"out.txt": "你好世\n"}),
        case("missing-input", ["nope.txt", "out.txt"], exit=1, files_absent=["out.txt"],
             stderr_nonempty=True),
        case("all-dropped", ["drop.txt", "keep.txt"], files={"keep.txt": ""}),
    ]
    return task, cases


def count_files_by_ext():
    task = Task(
        id="count-by-ext",
        title="按扩展名统计文件数",
        domains=["fs", "data", "group"],
        difficulty="medium",
        capabilities=["fs", "args"],
        timeouts=[],
        spec="""程序从命令行取一个参数：目录路径。

统计这个目录下（**只**直接子项，不递归）**普通文件**按扩展名的分布。扩展名的定义
是名字里**最后一个**点之后的部分（含点之前的部分不算）；没有点的文件归到扩展名
`(none)`。

输出：每个扩展名一行，形状 `扩展名 文件数`（一个空格）。扩展名按**字节序升序**，
`(none)` 排在它该在的位置（它是一个普通的字符串，按字典序参与比较）。

目录为空时什么都不输出。""",
        constraints=CONSTRAINTS_FS,
        io={"argv": "argv[1] = 目录", "stdout": "`扩展名 数量`，按扩展名字节序", "exit": "永远 0"},
        fixtures={
            "d/a.txt": "",
            "d/b.txt": "",
            "d/c.log": "",
            "d/README": "",
            "d/.hidden": "",
            "d/sub/x.txt": "",
        },
    )
    cases = [
        case("counts", ["d"], stdout="(none) 1\n.hidden 1\n.log 1\n.txt 2\n"),
        case("single-ext", ["d/sub"], stdout=".txt 1\n"),
    ]
    return task, cases


def total_bytes_recursive():
    task = Task(
        id="total-bytes-recursive",
        title="递归统计目录下所有文件的总字节数",
        domains=["fs", "recursion"],
        difficulty="medium",
        capabilities=["fs", "args"],
        timeouts=[],
        spec="""程序从命令行取一个参数：目录路径。

**递归**遍历这个目录下所有子目录，把所有**普通文件**的字节数加起来，输出一行整数
加换行。不存在的路径按 0 处理。

不统计目录本身的条目大小，只统计文件内容。""",
        constraints=CONSTRAINTS_FS,
        io={"argv": "argv[1] = 目录", "stdout": "一行：总字节数", "exit": "永远 0"},
        fixtures={
            "t/a.txt": "12345",
            "t/b.txt": "abc",
            "t/deep/c.txt": "0123456789",
            "t/deep/deeper/d.txt": "",
            "t/empty/.keep": "",
        },
    )
    cases = [
        case("sum", ["t"], stdout="18\n"),
        case("missing", ["nope"], stdout="0\n"),
        case("subdir", ["t/deep"], stdout="10\n"),
        case("leaf", ["t/deep/deeper"], stdout="0\n"),
    ]
    return task, cases


def find_by_suffix():
    task = Task(
        id="find-by-suffix",
        title="递归查找某后缀的文件（输出排序后的相对路径）",
        domains=["fs", "recursion", "path"],
        difficulty="medium",
        capabilities=["fs", "args"],
        timeouts=[],
        spec="""程序从命令行取两个参数：根目录和后缀（例如 `.txt`）。

**递归**遍历根目录，找出所有名字以后缀结尾的**普通文件**，输出它们的相对路径
（相对根目录，用 `/` 作分隔符），按字节序升序，每行一个加 `\\n`。

后缀为空串时匹配所有文件。没有命中就什么都不输出。""",
        constraints=CONSTRAINTS_FS,
        io={
            "argv": "argv[1] = 根目录，argv[2] = 后缀",
            "stdout": "相对路径，字节序",
            "exit": "永远 0",
        },
        fixtures={
            "r/a.txt": "",
            "r/b.log": "",
            "r/sub/c.txt": "",
            "r/sub/deep/d.txt": "",
            "r/sub/e.log": "",
        },
    )
    cases = [
        case("txt", ["r", ".txt"], stdout="a.txt\nsub/c.txt\nsub/deep/d.txt\n"),
        case("log", ["r", ".log"], stdout="b.log\nsub/e.log\n"),
        case("all", ["r", ""], stdout="a.txt\nb.log\nsub/c.txt\nsub/deep/d.txt\nsub/e.log\n"),
        case("none", ["r", ".md"], stdout=""),
        case("from-sub", ["r/sub", ".txt"], stdout="c.txt\ndeep/d.txt\n"),
    ]
    return task, cases


def args_flags():
    task = Task(
        id="args-flags",
        title="解析 `--name=value` 形式的选项",
        domains=["argv", "config"],
        difficulty="medium",
        capabilities=["args"],
        timeouts=[],
        spec="""程序从命令行取若干参数，把它们分成两类：

* 以 `--` 开头、并且含 `=` 的参数是选项，`=` 前面是名字（含 `--`），后面是值；
* 其它参数是位置参数。

按下面的顺序输出，每行一个加 `\\n`：

1. 先输出所有选项，形状 `选项名=值`（名字原样带 `--`），按**名字**字节序升序；
2. 再输出所有位置参数，按**命令行给出的顺序**。

没有选项也没有位置参数时什么都不输出。同一个选项名出现多次时，每一对都要
输出，而且它们之间要保持**命令行里给出的先后**（排序只看名字，名字相同的
两对原来什么顺序就什么顺序——稳定排序）。""",
        constraints=CONSTRAINTS_ARGV,
        io={
            "argv": "任意参数",
            "stdout": "先选项（按名字排序），再位置参数（按给出顺序）",
            "exit": "永远 0",
        },
    )
    cases = [
        case("mixed", ["b", "--x=1", "a", "--y=2"], stdout="--x=1\n--y=2\nb\na\n"),
        case("sorted-options", ["--z=9", "--a=1"], stdout="--a=1\n--z=9\n"),
        case("only-positions", ["a", "b"], stdout="a\nb\n"),
        case("only-options", ["--k=v"], stdout="--k=v\n"),
        case("empty", [], stdout=""),
        case("dash-without-equals", ["--verbose", "f"], stdout="--verbose\nf\n"),
        case("empty-value", ["--k="], stdout="--k=\n"),
        case("equals-in-value", ["--k=a=b"], stdout="--k=a=b\n"),
        case("dup-option", ["--k=2", "--k=1"], stdout="--k=2\n--k=1\n"),
    ]
    return task, cases


BUILDERS = [
    path_basename,
    path_dirname,
    join_paths,
    list_dir_sorted,
    word_count_file,
    cat_files_order,
    replace_in_file,
    write_lines_filtered,
    count_files_by_ext,
    total_bytes_recursive,
    find_by_suffix,
    args_flags,
]
