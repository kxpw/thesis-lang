import io

path = r"F:\wt\3.5\specs\benchmark\reference\python\_all_solutions.py"
src = io.open(path, encoding="utf-8").read()
src = src.replace("sys.stdout.write(", "write_out(").replace("sys.stderr.write(", "write_err(")
old = '''if __name__ == "__main__":
    # 只把输出改成「不翻译换行」：`\\n` 原样写出去。标准输入不动（见 read_text）。
    sys.stdout.reconfigure(encoding="utf-8", newline="\\n")
    sys.stderr.reconfigure(encoding="utf-8", newline="\\n")
    exit_code(main(sys.argv[1:]))'''
new = '''if __name__ == "__main__":
    # 输出与退出码都交给解释器收尾：write_out / write_err 已经把内容写进
    # `sys.stdout.buffer`，`raise SystemExit` 再带出退出码。
    raise SystemExit(main(sys.argv[1:]))'''
assert old in src, src[src.find("if __name__"):]
src = src.replace(old, new)
io.open(path, "w", encoding="utf-8", newline="\n").write(src)
print("patched:", src.count("write_out("), src.count("write_err("), src.count("raise SystemExit"))
