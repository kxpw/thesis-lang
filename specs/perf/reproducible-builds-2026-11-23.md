# 可复现构建（2026-11-23）

> 目的：让「同一份源码 + 同一个编译器」在任何目录、任何 checkout 路径下链接出
> **逐字节相同**的 `thesis build` 产物，这样 A/B 对比只反映代码差异，而不是布局噪声。

## 1. 结论

修复后，同一份源码在三个互不相关的路径下构建出的 exe SHA-256 完全相同：

| 构建位置 | 路径特征 | exe SHA-256 |
|:--|:--|:--|
| `.scratch/repro/A/p` | 仓库内，目录名 A | `7e3f0ab4385d38b7388d650d38fd71ba98fc8004cb75ae54cc897d47b0cd9152` |
| `%TEMP%\thesis-repro-…\p` | 仓库外绝对路径 | `7e3f0ab4…0cd9152` |
| `.scratch/repro/C/q` | 不同项目目录名 | `7e3f0ab4…0cd9152` |

修复前同一对输入是 `A31D1F09…8878` 与 `71B02D34…BEB4`。同目录连续两次构建在
`THESIS_CACHE=off`（强制真出码 + 真重链）下也得到同一哈希，因此“整文件相等”排除了
任何路径、时间戳或发射顺序残留。

## 2. 两个根因

1. **产物里嵌了构建时的源路径**。`Program.file` 是调用者给的路径，被 7 个发射点
   共用（函数帧 `thesis_frame_push`、闭包帧、除零陷阱、Decimal/BigInt unwrap 陷阱、
   递归栈检查、FFI enter），`rawStringConstant` 按内容去重后汇成一个全局常量。
   同一个项目放在不同目录名下，这串字节就不同。
2. **PE 头的 `TimeDateStamp` 是链接时刻**。此前“同一目录连续两次一致”是**编译缓存
   命中**造成的假象（`cacheKeyFor` 含路径与编译器身份，第二次直接复用上次的 exe，
   没有重链）。用 `THESIS_CACHE=off` 隔一秒重链两次，会得到
   `0AB1DBF3…` 与 `B8D0E86B…`，PE 头 offset 128 的两个时间戳正好差 1 秒。

## 3. 改动

| 位置 | 改动 |
|:--|:--|
| `cpp/src/thesis/ast.h` | `Program::emitFile`：**产物用**的源路径，与诊断用的 `Program::file` 分离 |
| `cpp/src/thesis/imports.cpp` | `emittedSourcePath(entry, root)`：取相对项目根的路径（越界退回 basename），分隔符统一 `/` |
| `cpp/src/thesis/parser.cpp`、`run.cpp` | 两个入口的默认值：`emitFile = file`（诊断行为不变） |
| `cpp/src/thesis/emit_internal.h` | `Emitter::embeddedFile()`：`emitFile` 为空时退回 `file` |
| 7 处发射点 | `rawStringConstant(program_.file)` → `rawStringConstant(embeddedFile())` |
| `cpp/src/thesis/toolchain.cpp` | Windows 链接加 `-Wl,/Brepro`：时间戳换成内容哈希 |

**取舍**：运行期帧里的源路径从绝对路径变成相对项目根（`src/main.ths`），单文件脚本
退回 basename；编译期诊断（`check` / `run` / `test` 的报错位置）完全不变。为了产物
可复现牺牲了运行期帧里的绝对路径，`cpp/tests/trap.cpp` 与 `cpp/tests/observability.cpp`
各一处断言随之改成文件名。

## 4. 验证

- 跨目录 / 仓库外路径 / 不同项目名：整文件 SHA-256 相同（§1）。
- 同目录 + `THESIS_CACHE=off` 连续两次：相同（排除缓存影响）。
- IR 中唯一随目录变化的常量从完整路径变成 `c"src/main.ths\00"`。
- 多包项目（lib + app）与单文件脚本同样可复现。
- Release 下 `ctest` **84/84 通过**。
- `thesis check <绝对路径>` 仍输出完整路径的诊断（诊断路径未改）。

## 5. 还剩什么

不进入 `thesis build` 产物的三处已知项：

- `thesis test` 的临时 exe 会把 example 报告路径（缓存目录绝对路径）烘进 IR；
  这是 7.1 缓存设计的一部分，且不是 `build` 产物。
- `thesis ast` 的 JSON 仍输出诊断用的完整路径（调试 dump）。
- 编译缓存 key 仍含绝对路径：换目录会重编（保守、正确，只是慢）。

## 6. 对性能测量的影响

- 现在「同源同编译器」不再产生布局差异，A/B 只反映代码改动本身。
- 但**运行间噪声仍在**：两个完全相同的二进制交替运行，`closure` 类 1–10 ns 用例的
  中位数也能差 16%（最小值一致）。因此小差距仍应看 min/p25 或多轮交错采样，而不是
  单轮中位数。
- 建议判据：每轮 A/B 交替执行（而不是先跑完 A 再跑 B），报告 min 与中位数，
  样本 ≥ 21；对 10% 级差异用多对独立 A/B 的符号一致性做判读。
- 已提供配套工具 [`tools/bench/stdlib/ab.py`](../../tools/bench/stdlib/ab.py)：
  构建两个 Thesis AOT 二进制、按 `A,B / B,A` 交替采样，输出 min / p25 / 中位数
  与「B 更快的轮次占比」，并把原始样本写进 JSON。`--a` 与 `--b` 传同一个编译器
  就是天然的空对照（可复现构建保证两个产物相同）。

**空对照实测（同一编译器的两个产物，closure，15 轮）**：中位数比值 1.120 / 1.098 /
0.996 / 0.946，p25 比值 0.977 / 0.995 / 1.009 / 0.980，B 更快的轮次占比
40% / 40% / 47% / 53%。也就是说在这台有背景负载的机器上，1–10 ns 用例即使产物
完全相同，中位数也会有 ±12% 的偏差；**判读 10% 级差异要看「配对比值中位数 +
符号占比」，而且两者要一起看**，min 在分配密集用例上还会被单次离群值污染
（例如 `record_tree_build` 的 min 在空载/负载两轮里能差 2–3 倍）。

WSL2 并不是更安静的替代环境：同口径空对照里它的中位数偏差最大到 −32%，见
[WSL/Linux 构建与噪声](wsl-linux-build-and-noise-2026-11-24.md)。

## 7. 复现

```sh
# 跨目录可复现
mkdir -p /tmp/A /tmp/B
cp -r tools/bench/build/stdlib/closure/thesis /tmp/A/p
cp -r tools/bench/build/stdlib/closure/thesis /tmp/B/p
cpp/build/bin/thesis.exe build /tmp/A/p
cpp/build/bin/thesis.exe build /tmp/B/p
sha256sum /tmp/A/p/build/*.exe /tmp/B/p/build/*.exe
unset THESIS_CACHE
```
