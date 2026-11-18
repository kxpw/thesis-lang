"""thesis 适配器：调本机编译器把一份实现编成一个可执行文件。

**编译一次，跑很多次。** `thesis run` 每次都要重新编译 + 链接（0.5–4 秒，
ROADMAP 7.1 会修），如果每个 case 都走 `thesis run`，判分时间会被编译时间
淹没，而且记下来的「运行时间」根本不是程序的。所以：

1. 把实现目录摆成 thesis 的包形状（`thesis.toml` + `src/main.ths`）；
2. 用一次 `thesis build .` 拿到可执行文件；
3. 之后每个 case 直接跑那个 exe。

编译器与 clang 的路径按下面的顺序找：

* 环境变量 `THESIS_BIN`（编译器可执行文件全路径）；
* `F:\\thesis-lang\\cpp\\build\\bin\\thesis.exe`（本机默认位置）；
* `PATH` 里的 `thesis`。

链接要 clang：`PATH` 里没有 clang 时会尝试把
``F:\\thesis-lang\\.llvm\\clang+llvm-*\\bin`` 加进去（本机工具链的位置）。
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
from pathlib import Path

DEFAULT_THESIS = Path(r"F:\thesis-lang\cpp\build\bin\thesis.exe")
LLVM_GLOB_ROOT = Path(r"F:\thesis-lang\.llvm")

ENTRY_CANDIDATES = ("main.ths", "solution.ths", "src/main.ths")


def _find_thesis() -> str:
    env = os.environ.get("THESIS_BIN")
    if env:
        if not Path(env).is_file():
            raise RuntimeError("THESIS_BIN 指向的文件不存在：%s" % env)
        return env
    if DEFAULT_THESIS.is_file():
        return str(DEFAULT_THESIS)
    found = shutil.which("thesis")
    if found:
        return found
    raise RuntimeError(
        "找不到 thesis 编译器。设置 THESIS_BIN，或把编译器放到 %s。" % DEFAULT_THESIS
    )


def _ensure_clang_on_path() -> None:
    """链接要 clang。已经能 `clang --version` 就什么都不做。"""
    if shutil.which("clang"):
        return
    if not LLVM_GLOB_ROOT.is_dir():
        return
    for candidate in sorted(LLVM_GLOB_ROOT.glob("clang+llvm-*"), reverse=True):
        bindir = candidate / "bin"
        if (bindir / "clang.exe").is_file() or (bindir / "clang").is_file():
            os.environ["PATH"] = str(bindir) + os.pathsep + os.environ.get("PATH", "")
            return


def _locate_entry(src: Path) -> Path:
    for name in ENTRY_CANDIDATES:
        path = src / name
        if path.is_file():
            return path
    # 兜底：目录里唯一一个 .ths 就是入口。
    files = sorted(src.glob("*.ths"))
    if len(files) == 1:
        return files[0]
    raise RuntimeError(
        "实现目录里找不到入口：期望 %s 之一，实际有 %s"
        % (" / ".join(ENTRY_CANDIDATES), ", ".join(p.name for p in sorted(src.iterdir())))
    )


def compile(src: Path, meta: dict, scratch: Path) -> dict:
    """把 `src` 摆成包并 `thesis build`。返回 {"exe": 路径}。"""
    thesis = _find_thesis()
    _ensure_clang_on_path()

    entry = _locate_entry(src)
    package = scratch / "package"
    if package.exists():
        shutil.rmtree(package)
    (package / "src").mkdir(parents=True)

    # 整个实现目录抄进去：入口可能在子目录（import 本地模块），单文件实现也照抄。
    for path in sorted(src.rglob("*")):
        if not path.is_file():
            continue
        rel = path.relative_to(src)
        target = package / "src" / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)

    entry_rel = entry.relative_to(src).as_posix()
    (package / "thesis.toml").write_text(
        '[package]\nname = "bench"\nentry = "src/%s"\n' % entry_rel, encoding="utf-8"
    )

    proc = subprocess.run(
        [thesis, "build", "."],
        cwd=str(package),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=600,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            "thesis build 失败（退出码 %d）\n%s\n%s"
            % (proc.returncode, proc.stdout[-3000:], proc.stderr[-3000:])
        )

    built = list((package / "build").glob("*.exe")) if os.name == "nt" else list((package / "build").glob("*"))
    built = [p for p in built if p.is_file() and os.access(p, os.X_OK)]
    if not built:
        raise RuntimeError("thesis build 成功但没有产物：%s" % proc.stdout[-1000:])
    return {"exe": str(built[0])}


def run_argv(handle: dict, argv: list[str]) -> list[str]:
    return [handle["exe"], *argv]


if __name__ == "__main__":  # 自测入口：python adapters/thesis.py <实现目录>
    import tempfile

    target = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as tmp:
        info = compile(target, {}, Path(tmp))
        print(info["exe"])
