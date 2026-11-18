#!/usr/bin/env python3
"""判分器：跑一个任务对一份实现，按进程边界判分。

设计要点（见 specs/benchmark-design.md §2）：

1. **判分走进程边界。** 判分器只做三件事：把任务目录抄进一个临时工作区、铺好
   fixtures、起子进程跑程序、比 stdout / 退出码 / 产物文件。它**从不读实现源码**，
   所以同一个 case 定义能同时判 thesis、Python、Go 和带类型标注的 Python。
2. **隐藏测试是数据，不是代码。** 一个任务的隐藏测试是 `hidden/cases.json`
   （case 表）加上可选的 `hidden/*.py` 剧本（需要跑多步命令的 case）。
   判分器本身是唯一知道「怎么算通过」的地方，agent 看不到它怎么用这些数据。
3. **编译与运行分开计时。** `thesis run` 每次都要重新编译再链接（ROADMAP 7.1
   会修），所以适配器必须自己把这两段分开：编译一次拿到可执行文件，再对每个
   case 只跑那个可执行文件。性能相关的数字只记运行段。

只用 Python 3 标准库。命令行入口见 `README.md`。

    python judge.py --task ../../tasks/wc-basic --lang thesis --impl <实现目录>

判分结果以 JSON 打到 stdout（`--json`）或人类可读文本（默认）。
"""

from __future__ import annotations

import argparse
import fnmatch
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
BENCH_ROOT = HERE.parent
ADAPTERS = HERE / "adapters"

# 判分器对四种语言的**调用约定**（与 benchmark-design.md §3 对齐）：
#   * 程序从工作目录（= 铺好 fixtures 的 temp 目录）读输入、往这里写产物；
#   * 程序参数由 case 给；
#   * stdout 与退出码是 case 能断言的两样东西，产物文件按路径读回来比；
#   * 环境变量只给 case 点名的那些，其余继承（PATH 等）。
DEFAULT_EXIT = 0

# 判分的比较规则（benchmark-design.md §2「判分规则」）：
#   * 逐字节比 stdout，唯一放宽的是 CRLF→LF —— Windows 上把 `\n` 写成 `\r\n`
#     是平台的错，不是实现的错；
#   * 退出码按 case 声明比（默认 0）；
#   * 产物文件按 UTF-8 读回来比，同样只放宽 CRLF。
DEFAULT_NORMALIZE = {"eol": True}

# 判分器自己的超时上限。case 里写的时间更短，防止一个实现把整轮跑挂。
HARD_TIMEOUT_SEC = 300


class JudgeError(Exception):
    pass


# ---------------------------------------------------------------- 适配器


def _adapter_for(lang: str):
    if lang not in ADAPTERS_CACHE:
        path = ADAPTERS / ("%s.py" % lang.replace("-", "_"))
        if not path.is_file():
            raise JudgeError("没有 %s 的适配器：%s" % (lang, path))
        import importlib.util

        spec = importlib.util.spec_from_file_location("adapter_%s" % lang.replace("-", "_"), path)
        module = importlib.util.module_from_spec(spec)
        assert spec.loader is not None
        sys.modules[spec.name] = module
        spec.loader.exec_module(module)
        ADAPTERS_CACHE[lang] = module
    return ADAPTERS_CACHE[lang]


ADAPTERS_CACHE: dict[str, object] = {}


# ---------------------------------------------------------------- 工作区


def prepare_workspace(task_dir: Path, impl_dir: Path, lang: str, dest: Path) -> dict:
    """铺一个干净的工作区：fixtures → 工作目录，实现文件 → 另存一份。

    返回适配器需要的元信息。
    """
    work = dest / "work"
    src = dest / "src"
    work.mkdir(parents=True)
    src.mkdir(parents=True)

    # 1. 实现文件原样抄进去。抄完之后判分器再也不碰它（除了交给适配器编译）。
    for path in sorted(impl_dir.rglob("*")):
        if path.is_file():
            rel = path.relative_to(impl_dir)
            target = src / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(path, target)

    # 2. fixtures 铺进工作目录。fixtures 里的路径就是程序看到的相对路径。
    fixtures = task_dir / "fixtures"
    if fixtures.is_dir():
        for path in sorted(fixtures.rglob("*")):
            rel = path.relative_to(fixtures)
            target = work / rel
            if path.is_dir():
                target.mkdir(parents=True, exist_ok=True)
                continue
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(path, target)

    return {"work": work, "src": src}


# ---------------------------------------------------------------- 编译


def compile_impl(lang: str, src: Path, meta: dict, scratch: Path) -> tuple[dict, dict]:
    """调适配器编译。返回 (handle, timing)。

    计时分开记：编译一次，之后每个 case 只付运行的钱。
    """
    adapter = _adapter_for(lang)
    started = time.perf_counter()
    handle = adapter.compile(src, meta, scratch)
    elapsed = time.perf_counter() - started
    return handle, {"compile_sec": round(elapsed, 4)}


# ---------------------------------------------------------------- 跑一个 case


def _norm(text: str, normalize: dict | None) -> str:
    if not text:
        return text
    if normalize is None:
        # 默认只有一条规范化：把 CRLF 看成 LF。Unix 语义的程序在 Windows 上
        # 输出 `\r\n` 是平台的错，不是实现的错——但除了这一条，别的都不放宽。
        normalize = {"eol": True}
    if normalize.get("eol"):
        text = text.replace("\r\n", "\n").replace("\r", "\n")
    if normalize.get("trailing_newline"):
        text = text.rstrip("\n")
    return text


def _read_products(work: Path, case: dict) -> dict:
    out = {}
    for rel in case.get("files") or []:
        path = work / rel
        if not path.is_file():
            out[rel] = None
            continue
        try:
            out[rel] = path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            out[rel] = None
    return out


def run_case(lang: str, handle: dict, task_dir: Path, case: dict, scratch: Path) -> dict:
    """跑一个 case，返回 {status, failures, timing}。"""
    adapter = _adapter_for(lang)
    case_dir = scratch / "case"
    if case_dir.exists():
        shutil.rmtree(case_dir)
    case_dir.mkdir(parents=True)
    work = case_dir / "work"
    # fixtures 每个 case 都重新铺一份：有的 case 会改输入文件。
    if (task_dir / "fixtures").is_dir():
        shutil.copytree(task_dir / "fixtures", work)
    else:
        work.mkdir(parents=True)

    timeout = min(int(case.get("timeout_sec") or 20), HARD_TIMEOUT_SEC)
    env = dict(os.environ)
    env.update(getattr(adapter, "run_env", lambda handle: {})(handle))
    env.update(case.get("env") or {})

    argv = [str(a) for a in (case.get("argv") or [])]
    stdin_bytes = (case.get("stdin") or "").encode("utf-8")
    started = time.perf_counter()
    try:
        proc = subprocess.run(
            adapter.run_argv(handle, argv),
            cwd=str(work),
            env=env,
            input=stdin_bytes,
            capture_output=True,
            timeout=timeout,
        )
        timed_out = False
        stdout = proc.stdout.decode("utf-8", errors="replace")
        stderr = proc.stderr.decode("utf-8", errors="replace")
        code = proc.returncode
    except subprocess.TimeoutExpired as exc:
        timed_out = True
        stdout = (exc.stdout or b"").decode("utf-8", errors="replace")
        stderr = (exc.stderr or b"").decode("utf-8", errors="replace")
        code = None
    elapsed = time.perf_counter() - started

    failures: list[dict] = []
    if timed_out:
        failures.append({"kind": "timeout", "detail": "超过 %d 秒" % timeout})

    normalize = case.get("normalize")
    if normalize is None:
        normalize = DEFAULT_NORMALIZE
    if "exit" in case:
        want = int(case["exit"])
        if code != want:
            failures.append({"kind": "exit", "expected": want, "actual": code})

    if "stdout" in case:
        want_text = _norm(case["stdout"], normalize)
        got_text = _norm(stdout, normalize)
        if want_text != got_text:
            failures.append(
                {
                    "kind": "stdout",
                    "expected": want_text,
                    "actual": got_text,
                }
            )

    for pattern in case.get("stdout_contains") or []:
        if pattern not in stdout:
            failures.append({"kind": "stdout_contains", "expected": pattern, "actual": stdout[:400]})

    for pattern in case.get("stdout_not_contains") or []:
        if pattern in stdout:
            failures.append({"kind": "stdout_not_contains", "pattern": pattern})

    if "exit_nonzero" in case and case["exit_nonzero"]:
        if not code:
            failures.append({"kind": "exit_nonzero", "actual": code})

    if "stderr_nonempty" in case and case["stderr_nonempty"] and not stderr.strip():
        failures.append({"kind": "stderr_nonempty", "actual": stderr[:200]})

    for rel, want in (case.get("files") or {}).items():
        path = work / rel
        if not path.is_file():
            failures.append({"kind": "file_missing", "path": rel})
            continue
        try:
            got = path.read_text(encoding="utf-8", errors="replace")
        except OSError as exc:
            failures.append({"kind": "file_unreadable", "path": rel, "detail": str(exc)})
            continue
        if _norm(got, normalize) != _norm(want, normalize):
            failures.append({"kind": "file", "path": rel, "expected": _norm(want, normalize),
                             "actual": _norm(got, normalize)[:2000]})

    # 产物**不存在**也要能断言：files_absent 列出不该被创建的文件。
    for rel in case.get("files_absent") or []:
        if (work / rel).exists():
            failures.append({"kind": "file_present", "path": rel})

    for glob_pat in case.get("files_match") or []:
        if not any(fnmatch.fnmatch(p.name, glob_pat) for p in work.rglob("*")):
            failures.append({"kind": "file_glob_missing", "pattern": glob_pat})

    return {
        "status": "pass" if not failures else "fail",
        "failures": failures,
        "run_sec": round(elapsed, 4),
        "stdout_head": stdout[:2000],
        "stderr_head": stderr[:2000],
        "exit": code,
    }


# ---------------------------------------------------------------- 剧本 case


def run_script_case(lang: str, handle: dict, task_dir: Path, case: dict, scratch: Path) -> dict:
    """跑 `hidden/*.py` 剧本。

    剧本拿到一个 `ctx` 对象：`ctx.run(argv, stdin="") -> (code, stdout, stderr)`、
    `ctx.read(rel)`、`ctx.write(rel, text)`、`ctx.exists(rel)`、`ctx.sub(rel)`，
    最后返回一个 `(ok: bool, detail: str)`。
    """
    adapter = _adapter_for(lang)
    script = task_dir / "hidden" / case["script"]
    if not script.is_file():
        return {"status": "fail", "failures": [{"kind": "script_missing", "path": case["script"]}]}

    case_dir = scratch / ("script-" + script.stem)
    if case_dir.exists():
        shutil.rmtree(case_dir)
    case_dir.mkdir(parents=True)
    work = case_dir / "work"
    if (task_dir / "fixtures").is_dir():
        shutil.copytree(task_dir / "fixtures", work)
    else:
        work.mkdir(parents=True)

    env = dict(os.environ)
    env.update(getattr(adapter, "run_env", lambda handle: {})(handle))
    env.update(case.get("env") or {})
    timeout = min(int(case.get("timeout_sec") or 30), HARD_TIMEOUT_SEC)

    class Ctx:
        def __init__(self) -> None:
            self.work = work
            self.calls = 0
            self.budget = time.perf_counter() + timeout

        def run(self, argv=None, stdin=""):
            self.calls += 1
            remaining = self.budget - time.perf_counter()
            if remaining <= 0:
                return (None, "", "剧本超时")
            proc = subprocess.run(
                adapter.run_argv(handle, [str(a) for a in (argv or [])]),
                cwd=str(work),
                env=env,
                input=stdin.encode("utf-8"),
                capture_output=True,
                timeout=max(1.0, remaining),
            )
            return (
                proc.returncode,
                proc.stdout.decode("utf-8", errors="replace"),
                proc.stderr.decode("utf-8", errors="replace"),
            )

        def read(self, rel):
            path = work / rel
            return path.read_text(encoding="utf-8", errors="replace") if path.is_file() else None

        def write(self, rel, text):
            path = work / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")

        def exists(self, rel):
            return (work / rel).exists()

        def sub(self, rel):
            return work / rel

    namespace: dict = {}
    code = compile(script.read_text(encoding="utf-8"), str(script), "exec")
    exec(code, namespace)  # noqa: S102  剧本是我们自己提交进仓库的
    check = namespace.get("check")
    if check is None:
        return {"status": "fail", "failures": [{"kind": "script_no_check", "path": case["script"]}]}
    ctx = Ctx()
    started = time.perf_counter()
    try:
        result = check(ctx)
    except Exception as exc:  # noqa: BLE001  剧本自己炸了也是 fail，不是崩溃
        return {
            "status": "fail",
            "failures": [{"kind": "script_error", "detail": "%s: %s" % (type(exc).__name__, exc)}],
            "run_sec": round(time.perf_counter() - started, 4),
        }
    elapsed = time.perf_counter() - started
    if isinstance(result, tuple) and len(result) == 2:
        ok, detail = result
    elif isinstance(result, str):
        ok, detail = False, result
    else:
        ok, detail = bool(result), ""
    return {
        "status": "pass" if ok else "fail",
        "failures": [] if ok else [{"kind": "scenario", "detail": detail}],
        "run_sec": round(elapsed, 4),
    }


# ---------------------------------------------------------------- 一个任务


def load_cases(task_dir: Path) -> list[dict]:
    path = task_dir / "hidden" / "cases.json"
    if not path.is_file():
        raise JudgeError("任务没有隐藏测试：%s" % path)
    data = json.loads(path.read_text(encoding="utf-8"))
    cases = data.get("cases")
    if not isinstance(cases, list) or not cases:
        raise JudgeError("cases.json 里没有 cases：%s" % path)
    return cases


def judge_task(task_dir: Path, impl_dir: Path, lang: str, keep_workspace: bool = False) -> dict:
    task_dir = task_dir.resolve()
    impl_dir = impl_dir.resolve()
    meta = json.loads((task_dir / "meta.json").read_text(encoding="utf-8"))

    root = Path(tempfile.mkdtemp(prefix="thesis-judge-"))
    try:
        ws = prepare_workspace(task_dir, impl_dir, lang, root / "ws")
        try:
            handle, compile_timing = compile_impl(lang, ws["src"], meta, root / "build")
        except Exception as exc:  # 适配器/编译器自己的失败也是 fail
            return {
                "task": meta["id"],
                "language": lang,
                "status": "fail",
                "stage": "compile",
                "failures": [{"kind": "compile_error", "detail": str(exc)[-3000:]}],
                "compile_sec": None,
                "cases": [],
            }

        results = []
        for index, case in enumerate(load_cases(task_dir)):
            if case.get("script"):
                outcome = run_script_case(lang, handle, task_dir, case, root / ("case%d" % index))
            else:
                outcome = run_case(lang, handle, task_dir, case, root / ("case%d" % index))
            outcome["name"] = case.get("name") or ("case-%d" % index)
            results.append(outcome)

        passed = sum(1 for r in results if r["status"] == "pass")
        total = len(results)
        return {
            "task": meta["id"],
            "language": lang,
            "status": "pass" if passed == total else "fail",
            "stage": "run",
            "passed": passed,
            "total": total,
            "compile_sec": compile_timing["compile_sec"],
            "run_sec": round(sum(r.get("run_sec") or 0 for r in results), 4),
            "cases": results,
        }
    finally:
        if keep_workspace:
            print("workspace kept: %s" % root, file=sys.stderr)
        else:
            shutil.rmtree(root, ignore_errors=True)


# ---------------------------------------------------------------- CLI


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="跑一个任务对一份实现，判 pass / fail")
    parser.add_argument("--task", required=True, help="任务目录（含 meta.json / hidden/）")
    parser.add_argument("--lang", required=True, help="thesis | python | python-typed | go")
    parser.add_argument("--impl", required=True, help="实现目录（该语言的源文件）")
    parser.add_argument("--json", action="store_true", help="输出 JSON")
    parser.add_argument("--keep", action="store_true", help="保留临时工作区（调试用）")
    args = parser.parse_args(argv)

    try:
        result = judge_task(Path(args.task), Path(args.impl), args.lang, keep_workspace=args.keep)
    except JudgeError as exc:
        print("judge: %s" % exc, file=sys.stderr)
        return 2

    if args.json:
        json.dump(result, sys.stdout, ensure_ascii=False, indent=2)
        sys.stdout.write("\n")
    else:
        head = "%s [%s] %s" % (result["task"], result["language"], result["status"].upper())
        if result["stage"] == "compile":
            print(head + "（编译失败）")
            for failure in result.get("failures") or []:
                print("  " + failure.get("detail", "")[-1500:])
        else:
            print("%s  %d/%d 例通过  编译 %.3fs  运行 %.3fs"
                  % (head, result.get("passed", 0), result.get("total", 0),
                     result.get("compile_sec") or 0, result.get("run_sec") or 0))
            for case in result["cases"]:
                if case["status"] == "pass":
                    continue
                print("  FAIL %s" % case["name"])
                for failure in case["failures"]:
                    detail = json.dumps(failure, ensure_ascii=False)
                    print("    " + (detail if len(detail) < 800 else detail[:800] + "…"))
    return 0 if result.get("status") == "pass" else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
