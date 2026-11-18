"""离线桩（dry stub）：不调任何模型，只把「实现」放到该放的地方。

它让整条流水线（任务 → agent → 判分 → 结果 → 统计）在**没有 API key** 的
机器上跑通，并产出结构完全正确的 `results.jsonl` / `summary.json`。数字没有
意义，但管道是真的：3.6 接上真模型之后，除 `--agent-cmd` 之外不需要改任何
东西。

桩的两种模式（`echo-stub` / `echo-stub-fail`）对应设计稿 §6 的两个自测场景：

* `echo-stub`：第一次调用就把参考实现复制进工作目录，所以「一次通过」为真，
  修复轮数为 0；
* `echo-stub-fail`：永远不写实现，用来验证「跑满修复轮上限之后记为失败」这条
  路径、以及判定「更差」时统计是怎么走的。

适配器提供参考实现时（`--reference <lang>`），桩会把它抄过去；没提供时桩只
在日志里说一句「没有实现」，判分器照常判 fail。
"""

from __future__ import annotations

import argparse
import json
import shutil
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser(description="基准离线桩：不调模型，只搬运实现")
    parser.add_argument("--prompt-file", required=True)
    parser.add_argument("--workdir", required=True)
    parser.add_argument("--reference", default="", help="参考实现目录（抄进工作目录）")
    parser.add_argument("--mode", default="echo-stub", choices=["echo-stub", "echo-stub-fail"])
    parser.add_argument("--lang", default="")
    parser.add_argument("--task", default="")
    parser.add_argument("--round", default="0")
    args = parser.parse_args()

    prompt = Path(args.prompt_file).read_text(encoding="utf-8", errors="replace")
    workdir = Path(args.workdir)
    workdir.mkdir(parents=True, exist_ok=True)

    if args.mode == "echo-stub-fail":
        print("[echo-stub-fail] 第 %s 轮：故意不写实现" % args.round)
        return 0

    if not args.reference:
        print("[echo-stub] 没有参考实现可抄（lang=%s task=%s）" % (args.lang, args.task))
        return 0

    ref = Path(args.reference)
    if not ref.is_dir():
        print("[echo-stub] 参考实现目录不存在：%s" % ref)
        return 0
    for path in sorted(ref.rglob("*")):
        if not path.is_file():
            continue
        target = workdir / path.relative_to(ref)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)
    print(
        "[echo-stub] 第 %s 轮：已把 %s 抄进工作目录（提示词 %d 字符）"
        % (args.round, ref.name, len(prompt))
    )
    print(json.dumps({"mode": args.mode, "lang": args.lang, "task": args.task}, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
