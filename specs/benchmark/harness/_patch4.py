import io
import os

path = r"F:\wt\3.5\specs\benchmark\reference\python\_all_solutions.py"
src = io.open(path, encoding="utf-8").read()

old_main = '''def main(argv: list[str]) -> int:
    task = os.environ.get("BENCH_TASK") or task_of(__file__)
    data = read_text()
    if task == MULTI_STEP:
        return run_multi_step(argv)
    solver = SOLVERS.get(task)
    if solver is None:
        write_err("no solver for task %r\\n" % task)
        return 3
    code = solver(argv, data)
    return 0 if code is None else code'''

new_main = '''def main(argv: list[str]) -> int:
    """解一道题并把结果写到标准输出，返回退出码。

    注意**不要**把「谁写谁」搞混：解题函数返回的是要输出的字符串（或 None），
    `main` 负责把它写出去、并把它翻译成退出码。早先的写法是
    `return 0 if code is None else code` —— 解题函数成功时返回的是字符串
    `"3\\n"`，于是 main 返回 `"3\\n"` 当退出码，`SystemExit("3\\n")` 把
    `3` 打到 stderr、进程以 1 退出，标准输出却是空的。这里改成显式的两件事。
    """
    task = os.environ.get("BENCH_TASK") or task_of(__file__)
    data = read_text()
    if task == MULTI_STEP:
        return run_multi_step(argv)
    solver = SOLVERS.get(task)
    if solver is None:
        write_err("no solver for task %r\\n" % task)
        return 3
    result = solver(argv, data)
    if isinstance(result, str):
        write_out(result)
        return 0
    if result is None:
        return 0
    return int(result)'''
assert old_main in src
src = src.replace(old_main, new_main)
io.open(path, "w", encoding="utf-8", newline="\n").write(src)
print("main rewritten")
