"""生成 2.9 性能预算用的两个样本文件（一次性工具，产物随仓库提交）。

    python cpp/tests/bench/make_samples.py

产物：
  cpp/tests/bench/sample40.ths    40 个函数（`check`/`test` 单文件预算用）
  cpp/tests/bench/sample10k.ths   1 万行（`check` 大文件预算用）

两个文件都必须是**合法**的 thesis 源：预算量的是「真编译」，不是「怎么报错得快」。
"""

import pathlib

HERE = pathlib.Path(__file__).resolve().parent


def sample40() -> str:
    """40 个一行的函数，每个带两个 example。"""
    out = []
    for i in range(40):
        out.append(f"fn f{i:02d}(n: Int) -> Int")
        out.append(f'  intent "第 {i} 个函数：把入参加上 {i}。"')
        out.append(f"  example f{i:02d}(0) => {i}")
        out.append(f"  example f{i:02d}(10) => {10 + i}")
        out.append(f"  otherwise → n + {i}")
        out.append("")
    return "\n".join(out)


def sample10k(rows: int = 10000) -> str:
    """凑够至少 `rows` 行的单文件：全是小函数，没有顶层常量表。

    不是为了某个具体语义，只为让前端有真实的一万行代码要扫。按**整个函数**
    截断，不切半个，所以实际行数会略多于 `rows`。
    """
    # 每个函数 5 行（fn / intent / example / example / otherwise）。
    out = []
    i = 0
    while len(out) < rows:
        out.append(f"fn g{i:04d}(n: Int) -> Int")
        out.append(f'  intent "第 {i} 个填充函数：把入参加上 {i}。"')
        out.append(f"  example g{i:04d}(1) => {1 + i}")
        out.append(f"  example g{i:04d}(2) => {2 + i}")
        out.append(f"  otherwise → n + {i}")
        i += 1
    return "\n".join(out) + "\n"


def main() -> None:
    (HERE / "sample40.ths").write_text(sample40(), encoding="utf-8", newline="\n")
    (HERE / "sample10k.ths").write_text(sample10k(), encoding="utf-8", newline="\n")
    for name in ("sample40.ths", "sample10k.ths"):
        text = (HERE / name).read_text(encoding="utf-8")
        print(f"{name}: {text.count(chr(10))} 行")


if __name__ == "__main__":
    main()
