#!/usr/bin/env python3
"""大输入回归：数组与对象都不再栈溢出（ROADMAP 2.6 / 2.11 的残留）。

背景：`json.ths` 早期把数组元素和对象成员都写成函数互递归，于是每多一个元素就
多几层栈帧。实测 **2000 个元素**就撞上 `thesis: 栈溢出`（退出码 70），而这是任何
真实数据都会超过的量级。改成「循环推进、只对嵌套递归」之后，30000 项也能跑完。

这个测试钉的就是那条线：**几千个元素必须正常结束**。它不检查耗时 —— O(n²) 的
常量因子是另一个问题（`specs/last-use-design.md` §3 记录的「枚举持集合在循环里
更新拿不到转移」），在这里被刻意排除，否则一次性能回归会混进正确性回归。

退出码：全部通过 0，有失败 1。
"""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
from pathlib import Path

# 2000 是修复前的崩溃阈值；取它两倍以上，留出余量。
ELEMENTS = 5000


def run_format(thesis: Path, source: Path) -> subprocess.CompletedProcess:
    return subprocess.run(
        [str(thesis), "run", "examples/json_tool.ths", "format", str(source)],
        capture_output=True,
        timeout=600,
    )


def check(thesis: Path, label: str, payload: object) -> bool:
    with tempfile.TemporaryDirectory(prefix="thesis-jsonl-scale-") as directory:
        source = Path(directory) / f"{label}.json"
        source.write_text(json.dumps(payload, separators=(",", ":")), encoding="utf-8")
        result = run_format(thesis, source)
    text = (result.stdout + result.stderr).decode(errors="replace")
    if result.returncode == 0:
        return True
    # 栈溢出是这一条要抓的那一类；把它单独说出来，免得和别的失败混在一起。
    if "栈溢出" in text:
        reason = "栈溢出（栈帧耗尽）"
    else:
        tail = text.strip().splitlines()
        reason = tail[-1] if tail else "（没有输出）"
    print(f"  FAIL {label}: exit {result.returncode} {reason}")
    return False


def main() -> int:
    if len(sys.argv) < 2:
        print("用法: json_scale.py <thesis 可执行文件>")
        return 2
    thesis = Path(sys.argv[1]).resolve()
    ok = True
    # 数组：修复前 2000 项就崩。
    ok &= check(thesis, "array", [{"id": i} for i in range(ELEMENTS)])
    # 对象：同一个量级的成员数。两个形状走的是两段不同的代码。
    ok &= check(thesis, "object", {f"k{i}": i for i in range(ELEMENTS)})
    # 嵌套：外层数组套内层数组，验证「只对嵌套递归」那条边界没被改坏。
    ok &= check(thesis, "nested", [[i, [i]] for i in range(ELEMENTS // 10)])
    if ok:
        print(f"json_scale: {ELEMENTS} 项的数组、对象与嵌套都不再栈溢出")
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
