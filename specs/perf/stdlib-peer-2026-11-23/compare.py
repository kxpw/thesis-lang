#!/usr/bin/env python3
"""独立比较两组三轮 stdlib 原始样本；不编译、不启动采样。"""
import argparse
import hashlib
import json
from fractions import Fraction as F
from pathlib import Path
from statistics import median

LANGS = ('thesis', 'rust', 'go', 'python')
N = 11


def require(ok, message):
    if not ok:
        raise ValueError(message)


def unique(pairs):
    obj = {}
    for key, value in pairs:
        require(key not in obj, f'重复 JSON 字段：{key}')
        obj[key] = value
    return obj


def read_run(path):
    raw = path.read_bytes()
    run = json.loads(raw, object_pairs_hook=unique)
    rows = {}

    def metadata(obj, location):
        require(type(obj['samples']) is int and obj['samples'] == N, f'{location}: 期望 {N} 次采样')
        require(type(obj['warmup']) is int and obj['warmup'] == 2, f'{location}: 期望 2 次预热')
        langs = obj['langs']
        require(isinstance(langs, list) and sorted(langs) == sorted(LANGS), f'{location}: 四语言集合不符')

    metadata(run, '全套')
    for module, block in run['modules'].items():
        require(module == block['module'] and block['cases'], f'{module}: 模块名不符或为空')
        metadata(block, module)
        for name, data in block['cases'].items():
            where = f'{module}/{name}'
            ops, kind, check = (data[k] for k in ('operations', 'ops_kind', 'checksum'))
            require(type(ops) is int and ops > 0 and isinstance(kind, str) and kind and type(check) is int,
                    f'{where}: ops、操作类型或校验和无效')
            samples = data['samples_ns']
            require(set(samples) == set(LANGS), f'{where}: 四语言原始样本不完整')
            for lang, series in samples.items():
                require(isinstance(series, list) and len(series) == N and all(type(v) is int and v > 0 for v in series),
                        f'{where}/{lang}: 期望 {N} 个正整数 samples_ns')
            rows[module, name] = ((ops, kind, check), samples)
    require(len(rows) == 75, f'需要 75 项，实际 {len(rows)} 项')
    return rows, hashlib.sha256(raw).hexdigest()


def metrics(runs, key):
    ops = runs[0][key][0][0]
    # Fraction prevents rounding from changing a pass/fail decision at 1.00×.
    ns = [median([F(v, ops) for run in runs for v in run[key][1][lang]]) for lang in LANGS]
    return ns, ns[0] / median(ns[1:])


def spread(values):
    return (max(values) - min(values)) / median(values)


def cell(value):
    return str(value).replace('|', '\\|').replace('\n', ' ').replace('\r', ' ')


def pair(a, b, places):
    return f'{float(a):.{places}f}→{float(b):.{places}f}'


def report(paths):
    runs, hashes = [], []
    for path in paths:
        try:
            rows, digest = read_run(path)
            if runs:
                ref = runs[0]
                require(rows.keys() == ref.keys(), f'用例集合不同：{sorted(rows.keys() ^ ref.keys())}')
                for key in ref:
                    require(ref[key][0] == rows[key][0], f'{key}: ops/类型/校验和不同：{ref[key][0]} vs {rows[key][0]}')
        except (ValueError, KeyError, TypeError, AttributeError) as err:
            raise ValueError(f'{path}: {err}') from err
        runs.append(rows)
        hashes.append(digest)
    before, after = runs[:3], runs[3:]
    old = new = gained = lost = fast = slow = 0
    table = []
    for key in sorted(runs[0]):
        ns0, r0 = metrics(before, key)
        ns1, r1 = metrics(after, key)
        old += r0 <= 1
        new += r1 <= 1
        gained += r1 <= 1 < r0
        lost += r0 <= 1 < r1
        rounds = [metrics([run], key) for run in runs]
        t0, t1 = [x[0][0] for x in rounds[:3]], [x[0][0] for x in rounds[3:]]
        p0, p1 = [x[1] for x in rounds[:3]], [x[1] for x in rounds[3:]]
        diff = [b / a - 1 for a, b in zip(t0, t1)]
        delta = ns1[0] / ns0[0] - 1
        noise = max(spread(t0), spread(t1))
        peer_noise = max(spread(p0), spread(p1))
        flags = []
        if all(x == 0 for x in diff):
            flags.append('持平')
        elif all(x < 0 for x in diff) or all(x > 0 for x in diff):
            faster = all(x < 0 for x in diff)
            flags.append('三轮均快' if faster else '三轮均慢')
            if abs(delta) > noise and (delta < 0 if faster else delta > 0):
                fast += faster
                slow += not faster
            else:
                flags.append('未超波动，待复测')
        else:
            flags.append('方向不一，待复测')
        if peer_noise > F(1, 2):
            flags.append('peer 高波动')
        if min(p1) <= 1 < max(p1):
            flags.append('后三轮跨线')
        flags.append('保持达标' if max(r0, r1) <= 1 else '新达标' if r1 <= 1 else '失守' if r0 <= 1 else '未达标')
        values = [*key, *(pair(a,b,3) for a,b in zip(ns0, ns1)), pair(r0,r1,4),
                  ' / '.join(pair(a,b,3) for a,b in zip(p0,p1)),
                  ' / '.join(f'{float(x):+.1%}' for x in diff), f'{float(delta):+.1%}',
                  f'{float(noise):.1%} / {float(peer_noise):.1%}', '；'.join(flags)]
        table.append('| ' + ' | '.join(map(cell, values)) + ' |')
    header = ['模块','用例','Thesis ns/op','Rust ns/op','Go ns/op','Python ns/op','合并倍数','三轮倍数（前→后）','三轮 Thesis 变化','合并 Thesis 变化','相对极差 T / 倍数','判读']
    return '\n'.join(['# 标准库 75 项独立验收数据', '',
        f'**合并达标：改前 {old}/75，改后 {new}/75；新达标 {gained} 项，失守 {lost} 项。**',
        f'三轮方向一致且合并变化超过本次轮间波动：Thesis 提速 {fast} 项，减速 {slow} 项。这与是否快于 peer 是两个判据。', '',
        '六份文件均含相同的 75 组模块/用例、operations、ops_kind 和记录的 checksum；不等于重新执行了正确性测试。每轮每项每语言预热声明为 2，实有 11 个计时样本；每阶段每项每语言合并 33 个样本。', '',
        '- ns/op = 该语言原始 samples_ns 合集的中位数 ÷ operations；倍数 = Thesis ns/op ÷ Rust、Go、Python 三项 ns/op 的中位数。按未舍入的合并倍数 ≤1 判达标。箭头均为改前→改后。',
        '- 三轮按编号对应，变化 = 改后 Thesis ns/op ÷ 改前 − 1，负值表示更快。相对极差 =（三轮最大 − 最小）÷ 三轮中位数，表列改前与改后两组极差的较大值，分别计算 Thesis 耗时和 peer 倍数。',
        '- “均快/均慢”只表示三对同向；若合并变化幅度不超过 Thesis 相对极差，仍待复测。peer 倍数相对极差 >50% 标高波动。三轮仅作筛查，不是显著性检验；peer 自身漂移也能改变倍数。', '',
        '| ' + ' | '.join(header) + ' |', '|'+'---|'*len(header), *table, '', '## 输入指纹（SHA-256）', '',
        *(f'- `{path.name}`：`{digest}`' for path, digest in zip(paths,hashes)), ''])


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('output_path', nargs='?', type=Path, help='输出 Markdown 路径')
    cli.add_argument('--output', type=Path, help='输出 Markdown 路径（亦可作位置参数）')
    cli.add_argument('--input-dir', type=Path, default=Path(__file__).resolve().parent, help='默认读取本脚本所在目录')
    args = cli.parse_args()
    if bool(args.output) == bool(args.output_path):
        cli.error('请提供一个输出 Markdown 路径')
    output = args.output or args.output_path
    paths = [args.input_dir / f'{stage}-{i}.json' for stage in ('before','after') for i in range(1,4)]
    try:
        require(output.suffix.lower() in ('.md','.markdown'), '输出文件须为 Markdown（.md 或 .markdown）')
        require(not output.exists() or not any(output.samefile(p) for p in paths), '拒绝覆盖原始输入')
        text = report(paths)
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(text, encoding='utf-8')
    except (ValueError, OSError) as err:
        cli.exit(1, f'验收失败：{err}\n')
    print(output)


if __name__ == '__main__':
    main()
