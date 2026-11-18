"""Go 适配器：对照组的「Go」。

实现目录里是 `main.go`（单文件，避免 go.mod 的网络依赖）：

1. `go vet` 先跑一遍，不通过算编译失败；
2. `go build -o <scratch>/app` 一次；
3. 之后每个 case 直接跑 `<scratch>/app`。

`GOFLAGS` 里固定 `-mod=mod`、`GOPROXY=off`：任务不引入第三方包，编译过程
不许访问网络。Go 找不到时给出可以照着做的提示。
"""

from __future__ import annotations

import os
import shutil
import subprocess
from pathlib import Path

ENTRY = "main.go"


def _go() -> str:
    found = os.environ.get("BENCH_GO") or shutil.which("go")
    if not found:
        raise RuntimeError(
            "找不到 go 编译器。装 Go，或设置 BENCH_GO 指向 go 可执行文件。"
        )
    return found


def compile(src: Path, meta: dict, scratch: Path) -> dict:
    if not (src / ENTRY).is_file():
        raise RuntimeError("Go 实现目录里没有 %s" % ENTRY)
    go = _go()
    env = dict(os.environ)
    env.setdefault("GOPROXY", "off")
    env.setdefault("GOFLAGS", "-mod=mod")
    env.setdefault("CGO_ENABLED", "0")

    # 实现目录可能只是一堆 .go 文件（没有 go.mod），所以先在旁边造一个最小的
    # go.mod：`go vet ./...` 与 `go build .` 都要有模块边界，否则报
    # "directory prefix . does not contain main module"。
    module = src / "go.mod"
    if not module.is_file():
        module.write_text("module benchimpl\n\ngo 1.21\n", encoding="utf-8")

    vet = subprocess.run(
        [go, "vet", "./..."],
        cwd=str(src),
        env=env,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=300,
    )
    if vet.returncode != 0:
        raise RuntimeError("go vet 失败：\n%s\n%s" % (vet.stdout[-2000:], vet.stderr[-3000:]))

    exe = scratch / "app"
    build = subprocess.run(
        [go, "build", "-o", str(exe), "."],
        cwd=str(src),
        env=env,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=600,
    )
    if build.returncode != 0:
        raise RuntimeError("go build 失败：\n%s\n%s" % (build.stdout[-2000:], build.stderr[-3000:]))
    return {"exe": str(exe), "task": meta.get("id", "")}


def run_argv(handle: dict, argv: list[str]) -> list[str]:
    return [handle["exe"], *argv]


def run_env(handle: dict) -> dict:
    return {"BENCH_TASK": handle["task"]} if handle.get("task") else {}
