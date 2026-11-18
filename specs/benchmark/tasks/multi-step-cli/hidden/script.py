#!/usr/bin/env python3
# 由 gen_tasks.py 生成，不要手改。任务定义在 specs/benchmark/harness/gen_tasks.py。

def check(ctx):
    """跑一遍多步流程。"""
    problems = []

    def expect(cond, message):
        if not cond:
            problems.append(message)

    ctx.write("in.txt", "line one\nline two\n")

    code, out, err = ctx.run(["count", "in.txt"])
    expect(code == 0, "count 退出码 %r" % (code,))
    expect(out.replace("\r\n", "\n") == "2\n", "count 输出 %r" % (out,))

    code, out, err = ctx.run(["upper", "in.txt", "big.txt"])
    expect(code == 0, "upper 退出码 %r" % (code,))
    expect(ctx.read("big.txt") == "LINE ONE\nLINE TWO\n", "upper 产物 %r" % (ctx.read("big.txt"),))

    code, out, err = ctx.run(["append", "big.txt", "tail"])
    expect(code == 0, "append 退出码 %r" % (code,))
    expect(ctx.read("big.txt") == "LINE ONE\nLINE TWO\ntail", "append 之后 %r" % (ctx.read("big.txt"),))

    code, out, err = ctx.run(["count", "big.txt"])
    expect(out.replace("\r\n", "\n") == "3\n", "append 之后 count %r" % (out,))

    code, out, err = ctx.run(["verify", "big.txt", "3"])
    expect(code == 0, "verify 退出码 %r" % (code,))
    expect(out.replace("\r\n", "\n").strip() == "ok", "verify 输出 %r" % (out,))

    code, out, err = ctx.run(["verify", "big.txt", "9"])
    expect(out.replace("\r\n", "\n").strip() == "mismatch 3", "verify 不符 %r" % (out,))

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
