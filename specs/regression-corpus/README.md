# 回归语料（工作包 5.1 ④）

> 状态：**已冻结（2026-11-20）**。`ctest -R corpus` 遍历本目录 `files/` 下的每个
> `.ths`，用 `thesis check` 编译；[compatibility.md](../compatibility.md) 的 **T4**
> 就是这条测试：**只保证旧代码还能编译**，不跑 example、不比输出。

---

## 0. 它是什么，不是什么

**是**：1.0 那一刻所有公开 thesis 代码的**字节快照**。以后每个版本都必须让它编译通过；
编不过就是命中 B1，是破坏性变更。

**不是**：

- 不是 example 测试。`example` 的行为由 `thesis test`（T3）与 `api-diff`（T1）管；
  这里**不执行**任何函数。
- 不是性能基线。编译耗时不在本目录的判据里（I5）。
- 不是反例夹具。**故意报错的 `.ths` 一律不放**：本目录的断言是「每个文件退出码 0」，
  放一个该失败的文件会把两种信号混在一起。

---

## 1. 里面有什么（47 个文件）

| 来源 | 落在 | 个数 | 为什么收 |
|---|---|---:|---|
| `examples/**/*.ths` | `files/examples/` | 45 | 仓库里最完整的公开代码，覆盖每个语言特性；保留 `lib/math.ths` 与原相对 import 结构 |
| `tools/*.ths` | `files/tools/` | 1 | 7.6 的真实自动化脚本，用的是 7.2 / 7.6 的组合写法 |
| `specs/benchmark/reference/thesis/wc-lines/solution.ths` | `files/benchmark/wc-lines-solution.ths` | 1 | 基准包里唯一的**完整程序**（片段 + 入口已经拼好），是独立可编译的样本 |

### 1.1 没有收的，以及为什么

- **`specs/benchmark/thesis-src/fragments/*.ths` 与 `mains/*.ths`**：它们是
  基准打包器的**输入片段**，不是独立模块。实测（2026-11-20，本机 thesis）：
  66 个文件里只有 `fragments/common.ths` 能单独通过 `thesis check`；
  其余 65 个要么缺依赖（`wc.ths` 引用 `bigger`，而它在 `common.ths` 里），
  要么是按拼接后缩进写的（`io.ths` 单独解析报 DEDENT）。收进来只会得到一堆
  「语料坏了」的假信号。**打包后的** `reference/thesis/<task>/solution.ths` 才是
  完整程序，所以只收了已有的那一份 `wc-lines`；将来 3.5 补齐 63 份参考实现时，
  再按「新增」把它们追加进来（见 §3）。
- **`examples/` 之外的 `.ths`**（`cpp/tests/probes/`、`specs/archive/evidence-*` 等）：
  前者是测试夹具、后者被 gitignore，都不是「公开代码」。
- **故意报错的 fixtures**：见 §0。

---

## 2. 冻结政策：只增不改

1. **已有文件的字节不许改。** `manifest.json` 记着每个文件的 sha256；测试会重算并
   比较。任何修改（哪怕只改一个空格、只改行尾）都会让 `ctest -R corpus` 失败，
   失败信息会写「语料是冻结快照，不要改它」。
2. **可以追加。** 新的公开 `.ths` 用新路径放进 `files/`，在 `manifest.json` 的
   `files` 数组里加一项，再跑测试。追加不改旧文件的哈希。
3. **不许删。** 删一个文件等于删掉一条兼容承诺的证据。哪怕那个 example 在
   `examples/` 里被删了，语料里那一份仍然保留——它代表**当时**公开过什么。
4. **路径就是导入结构。** `files/examples/lib/math.ths` 与
   `files/examples/import.ths` 的相对位置必须保持，否则 `import lib/math` 失效。
   追加时照原目录结构放，不要平铺。
5. **不含生成物。** 只收 `.ths` 源文件；不把 `.ll`、`.obj`、`.thesis-cache/` 放进来。

---

## 3. 怎么新增一个文件

1. 把文件按原相对结构复制进 `files/`（例如
   `files/benchmark/csv-average-solution.ths`）。
2. 算 sha256：
   - Git Bash / Linux / macOS：`sha256sum <文件>`
   - PowerShell：`Get-FileHash -Algorithm SHA256 <文件>`（输出是大写，抄成小写）
3. 在 `manifest.json` 的 `files` 数组里**追加**一项（保持按 `path` 排序）：
   ```json
   { "path": "files/benchmark/csv-average-solution.ths", "sha256": "<64 位小写十六进制>" }
   ```
4. 跑 `ctest -R corpus`。它会重新数文件、重算哈希、逐个 `thesis check`。
5. 提交说明里写清「语料新增」与来源。

**不要**图省事重新生成整份 manifest 去覆盖旧项——那会把「旧文件被改过」洗成
「哈希跟着改了」，冻结就失效了。重新生成只允许在**追加**之后、且旧项的哈希一个
都没变的前提下使用。

---

## 4. 测试失败怎么办

先看失败信息属于哪一类，**不要**先改语料：

| 失败信息 | 含义 | 正确的处理 |
|---|---|---|
| `语料是冻结快照，不要改它`（sha256 不一致） | 有人改了 `files/` 里的文件 | 恢复那个文件的原始字节（`git checkout -- specs/regression-corpus/files/...`）。要新增就按 §3 追加，不要改旧的 |
| 某个文件 `thesis check` 非零 | 新编译器**编译不过旧代码** | 这是 **B1 破坏**。按 [compatibility.md](../compatibility.md) 判：如果新行为是想要的，走提案流程并说明为什么不等到下一个 `edition`；**不许**把语料里的文件改到能编过来 |
| 文件数不对 / manifest 解析失败 | 快照被移动或 manifest 被手改坏 | 对照 `git log` 恢复；测试会打印期望与实际的条数 |
| 找不到 `specs/regression-corpus` | 测试的 cwd 不是 `cpp/` | 用 CTest 跑（`cd cpp/build && ctest -R corpus`）；不要从仓库根直接跑测试可执行文件 |

**一条硬规矩**：语料的红不是「测试要更新」，是「语言要解释」。唯一允许改已有语料
字节的情形是**冻结当时就录错了**（例如收进了一个本来就编译不过的文件），这时要在
验收记录里写清是录入错误、改了什么、为什么不是语言变更。

---

## 5. 怎么跑

```sh
# CTest（工作目录是 cpp/）
cd cpp/build
ctest -R corpus --output-on-failure

# 手工等价物（在仓库根）
for f in $(find specs/regression-corpus/files -name '*.ths'); do
  cpp/build/bin/thesis.exe check "$f" || echo "FAIL $f"
done
```

`cpp/tests/corpus.cpp` 的断言顺序：

1. `manifest.json` 能解析，`files` 非空（防止空转）；
2. 磁盘上的 `.ths` 数量与 manifest 一致；
3. 每个文件的 sha256 与 manifest 一致；
4. 每个文件 `thesis check` 退出码 0。

它不依赖网络，不需要 clang 起子进程以外的工具，在 Windows / Linux / macOS 上
用同一份语料。

---

## 6. 与其它承诺的关系

| 判据 | 由谁判 | 本目录的角色 |
|---|---|---|
| **B1**（旧代码编译不过） | `ctest -R corpus` + `api-diff` | 本目录是 B1 在**源码层**的守卫 |
| **B2**（行为变了） | `thesis test`（T3）、`api-diff` 的 example 重跑（T1） | **判不了**：只编译，不执行 |
| **G1 / G2 / G7**（删产生式、改关键字角色、收紧） | 本目录 + `ctest -R reserved` | 语法层收紧会先在这里红 |
| **L2 / L3**（库签名 / 返回类型） | `api-diff`（T1） | 调用点编译不过时也会在这里红 |

发布前按 [compatibility.md](../compatibility.md) §6 的动作清单跑一遍：
`api-diff` → `thesis test examples` → **`ctest -R corpus`** → 在 CHANGELOG 写明类别。
