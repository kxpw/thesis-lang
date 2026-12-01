#!/usr/bin/env python3
"""生成 docs/stdlib/ 下的标准库参考。

两个来源，两种生成方式：

  1. `docs/stdlib/<库名>.md` —— 由 `thesis docs` 生成。五个用 thesis 自己写的
     库（json / tabular / matrix / traits / math）本身是单文件示例，不是包；
     脚本为每个库临时搭一个 `thesis.toml` + `src/main.ths` 的包目录，跑
     `thesis docs`，再把页面的 ```thesis 围栏换成 ```text。
     为什么换围栏：`thesis docs` 的围栏里是裸的 `example 调用 => 期望` 行，
     不是完整文件，而 `docs_blocks` 会对仓库里每个 ```thesis 块跑 check。
  2. `docs/stdlib/builtins.md` —— 由 `docs/stdlib/builtins.json` 生成。那是
     内建函数的唯一事实来源，`cpp/tests/stdlib_docs.cpp` 会核对它覆盖了编译器
     认识的每个名字，并把每条 example 真的跑一遍。

用法：

    python tools/gen_stdlib_docs.py            # 重新生成（写文件）
    python tools/gen_stdlib_docs.py --check    # 只比对，不写；不一致退出 1

`--check` 适合放进 CI / 验收：生成结果是逐字节比对的，CRLF 也会被当成不一致。
脚本本身不联网、不依赖第三方包。
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
STDLIB_DIR = ROOT / "docs" / "stdlib"

# 库名 -> 单文件源码。顺序就是生成顺序。
LIBRARIES = [
    ("json", "examples/json.ths"),
    ("tabular", "examples/tabular.ths"),
    ("matrix", "examples/matrix.ths"),
    ("traits", "examples/traits.ths"),
    ("math", "examples/lib/math.ths"),
    ("codec", "examples/lib/codec.ths"),
    ("random", "examples/lib/random.ths"),
    ("dates", "examples/lib/dates.ths"),
    ("cli", "examples/lib/cli.ths"),
    ("binary", "examples/lib/binary.ths"),
]

CAPABILITY_PARAMETERS = {
    "Console": "out",
    "Fs": "fs",
    "Env": "env",
    "Clock": "clock",
    "Process": "proc",
    "Net": "net",
    "Foreign": "ffi",
}


def find_thesis() -> Path:
    """按 THESIS_BIN、构建产物、PATH 的顺序找 thesis 可执行文件。"""
    env = os.environ.get("THESIS_BIN")
    if env:
        path = Path(env)
        if path.is_file():
            return path
        sys.exit(f"THESIS_BIN 指向的文件不存在: {path}")
    for candidate in ("cpp/build/bin/thesis.exe", "cpp/build/bin/thesis"):
        path = ROOT / candidate
        if path.is_file():
            return path
    found = shutil.which("thesis")
    if found:
        return Path(found)
    sys.exit(
        "找不到 thesis 可执行文件。先构建（cpp/build.cmd），"
        "或设置 THESIS_BIN=/path/to/thesis。"
    )


def normalize(text: str) -> str:
    """统一的换行与空白，保证生成结果跨平台逐字节一致。"""
    text = text.replace("\r\n", "\n").replace("\r", "\n")
    lines = [line.rstrip() for line in text.split("\n")]
    out: list[str] = []
    blank = 0
    for line in lines:
        if line:
            blank = 0
            out.append(line)
        else:
            blank += 1
            if blank == 1:
                out.append("")
    while out and not out[-1]:
        out.pop()
    return "\n".join(out) + "\n"


def run_docs(thesis: Path, name: str, relative: str) -> str:
    """在临时包目录里跑 `thesis docs`，返回规范化后的 markdown。"""
    source = ROOT / relative
    text = source.read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix=f"thesis-docs-{name}-") as tmp:
        root = Path(tmp)
        (root / "src").mkdir()
        (root / "src" / "main.ths").write_text(text, encoding="utf-8")
        (root / "thesis.toml").write_text(
            f'[package]\nname = "{name}"\nedition = "2027"\n', encoding="utf-8"
        )
        result = subprocess.run(
            [str(thesis), "docs", str(root)],
            capture_output=True,
            text=True,
            encoding="utf-8",
        )
        if result.returncode != 0:
            sys.exit(
                f"`thesis docs {name}` 失败（退出码 {result.returncode}）:\n"
                f"{result.stderr}"
            )
        page = result.stdout
    page = normalize(page)
    # 围栏里是裸 example 行，不是完整文件；换成 text，docs_blocks 才会跳过。
    page = re.sub(r"^```thesis$", "```text", page, flags=re.MULTILINE)
    notice = (
        f"<!-- 由 tools/gen_stdlib_docs.py 生成：{relative} 的 intent 与 example。"
        "不要手改。 -->\n\n"
    )
    return notice + page


def render_builtins(data: dict) -> str:
    """builtins.json -> builtins.md。顺序沿用 JSON（作者排过版）。"""
    out: list[str] = []
    out.append("<!-- 由 tools/gen_stdlib_docs.py 从 docs/stdlib/builtins.json 生成。不要手改。 -->")
    out.append("")
    out.append("# 内建函数参考")
    out.append("")
    out.append(data["about"].strip())
    out.append("")
    out.append(
        "每条给出签名、能力、一句话说明，以及至少一条 `调用 => 期望`。"
        "例子里的 `=>` 右边是**跑出来的值**：`cpp/tests/stdlib_docs.cpp` 会把每条例子"
        "放进合成的 `.ths` 里过 `thesis check` 与 `thesis test`。"
        "能力函数用 `fake_*` 代替真实环境（`fake_console()` / `fake_fs()` / "
        "`fake_env()` / `fake_clock(0)` / `fake_process()` / `fake_net()`）。"
        "返回资源句柄（`Listener` / `Connection`）或 `Bytes` 的条目写成 `Ok(<Listener>)` / "
        "`Ok(<Bytes>)` 这种形状：它们没有可打印的字面量（`T0475`；`Bytes` 没有字面量语法），"
        "那一格只是它在类型上的样子，具体断言由条目的 `probe` 把 `Result` 折成可打印的值完成。"
    )
    out.append("")
    out.append(f"共 {len(data['builtins'])} 条正文、{len(data['excluded'])} 个显式排除的名字。")
    out.append("")
    for entry in data["builtins"]:
        name = entry["name"]
        out.append(f"## {name}")
        out.append("")
        out.append(f"**签名**：`{entry['signature']}`")
        out.append("")
        capabilities = entry.get("capabilities") or ([entry["capability"]] if entry.get("capability") else [])
        if len(capabilities) == 1:
            capability = capabilities[0]
            parameter = CAPABILITY_PARAMETERS[capability]
            out.append(
                f"**能力**：`{capability}`。以参数 `{parameter}: {capability}` 传入，"
                f"调用方决定用真实环境还是 `fake_{capability.lower()}()`。"
            )
        elif capabilities:
            parameters = ", ".join(f"{CAPABILITY_PARAMETERS[capability]}: {capability}" for capability in capabilities)
            out.append(
                f"**能力**：`{', '.join(capabilities)}`。以参数 `{parameters}` 传入，"
                "调用方决定用真实环境还是对应的假能力。"
            )
        else:
            out.append("**能力**：无（纯函数）。")
        out.append("")
        out.append(f"**做什么**：{entry['intent']}")
        out.append("")
        if entry.get("example_type"):
            out.append(f"**例子的静态类型**：`{entry['example_type']}`")
            out.append("")
        out.append("**例子**：")
        out.append("")
        out.append("```text")
        for example in entry["examples"]:
            out.append(f"{example['call']} => {example['expected']}")
        out.append("```")
        out.append("")
    out.append("## 不收录的名字")
    out.append("")
    out.append(
        "下面这些名字编译器也认识，但**不是**给用户调用的标准库函数。"
        "排除表在 `builtins.json` 里，覆盖门要求每个名字要么有正文、要么在这里有理由。"
    )
    out.append("")
    out.append("| 名字 | 理由 |")
    out.append("| --- | --- |")
    for entry in data["excluded"]:
        reason = entry["reason"].replace("|", "\\|")
        out.append(f"| `{entry['name']}` | {reason} |")
    out.append("")
    return "\n".join(out)


def generated_pages(data: dict) -> dict[str, str]:
    return {"builtins.md": render_builtins(data)}


def write_or_check(pages: dict[str, str], check: bool) -> int:
    mismatches = []
    for name, content in pages.items():
        path = STDLIB_DIR / name
        if check:
            old = path.read_text(encoding="utf-8") if path.is_file() else None
            if old != content:
                mismatches.append(name)
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content, encoding="utf-8", newline="\n")
    if mismatches:
        print("以下生成页与生成器不一致（重新运行 python tools/gen_stdlib_docs.py）:")
        for name in mismatches:
            print(f"  docs/stdlib/{name}")
        return 1
    if check:
        print(f"生成页一致：{len(pages)} 个文件")
    else:
        print(f"已生成：{len(pages)} 个文件")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="生成 docs/stdlib/ 标准库参考")
    parser.add_argument("--check", action="store_true", help="只比对，不写文件；不一致退出 1")
    args = parser.parse_args()

    thesis = find_thesis()
    data = json.loads((STDLIB_DIR / "builtins.json").read_text(encoding="utf-8"))
    pages = generated_pages(data)
    for name, relative in LIBRARIES:
        pages[f"{name}.md"] = run_docs(thesis, name, relative)
    return write_or_check(pages, args.check)


if __name__ == "__main__":
    sys.exit(main())
