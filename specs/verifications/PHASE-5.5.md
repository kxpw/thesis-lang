# 工作包 5.5：供应链

状态：**完成（2026-11-19）**。设计稿 [supply-chain-design.md](../supply-chain-design.md)
先行合入（`7e6be29`），实现与测试是 `d08f46e`，使用文档是 `373cf71`。

## 范围

ROADMAP-DETAIL §7 的两条测试标准：

> `thesis audit` 列出每个依赖用到的能力；一个依赖新增了能力（比如开始用 `Net`）时，
> 升级命令明确提示。

落成一条命令和一个附加提示：

```text
thesis audit [<包路径>] [--format=json]   按包图列出公开签名里的能力
thesis add <git 地址> [--rev=<提交>]     更新同一依赖时提示新增能力（不阻断）
```

不改语言语义，不改 `thesis.toml` / `thesis.lock` 的格式，不联网取件。

## 验收清单（对应 ROADMAP-DETAIL §7）

| 标准 | 结果 |
|---|---|
| ① `thesis audit` 列出每个依赖用到的能力 | ✅ 人读输出按包分组：根包标 `root`，依赖标「直接依赖」/「传递依赖」；每条能力带证据函数签名。path 依赖的端到端用例断言了 `Fs ← read_all`、合计 `1 项能力：Fs`；git 依赖用例断言了 `Fs ← read_all`，升级后断言 `Net` 出现。进程内用例覆盖直接 + 传递、去重、既直接又传递标直接、path 越界拒绝 |
| ② 依赖新增能力时升级命令明确提示 | ✅ 本地 git 夹具 v1（只有 `Fs`）→ v2（新增 `Net`）→ v3（只多一个也用 `Fs` 的函数）。v1→v2 输出含「新增能力」「Net」「fetch」「不阻断」；v2→v3 输出「能力集合：没有新增（旧：Fs, Net；新：Fs, Net）」，不含「新增能力」——没有误报 |

设计稿里另外几条可检验的承诺：

| 承诺 | 结果 |
|---|---|
| JSON schema 固定、逐键可断言 | ✅ `audit --format=json` 断言 `schema_version`、`root`、`key` / `source` / `direct`、完整的能力证据数组、`total_capabilities`；path 依赖没有 `rev` / `hash`，git 依赖有 |
| 旧版本不在缓存里要明说「无法比较」 | ✅ 用例删掉旧版本的缓存目录后再升级：`add` 退出码 0，输出「无法比较旧版本能力：缓存里没有旧版本 sha256:…（不阻断）」 |
| 能力是签名级上界，不误报「没有新增」 | ✅ v2→v3 只增加一个同样要求 `Fs` 的公开函数，新增集合为空，输出「没有新增」 |
| git 依赖不在缓存里时 `audit` 失败，不静默当成无能力 | ✅ 手工实录见下；退出码 1，提示先 `thesis fetch` |
| 不改锁文件格式、不破坏 4.2 | ✅ 未改 `package.h` / `package.cpp`；`package` 测试通过，全量 ctest 31/31 |
| 不联网 | ✅ 所有 git 夹具都是本机临时仓库；`audit` 只读 `.thesis/packages/<hash>/` |

## 实测结果

### 构建

```text
$ cmd //c "set LLVM_ROOT=F:\thesis-lang\.llvm\clang+llvm-23.1.5-x86_64-pc-windows-msvc&& build.cmd"
…
[2/2] Linking CXX executable bin\supply_tests.exe
```

### `ctest -R "supply|package"`

```text
Start 22: package
1/2 Test #22: package ..........................   Passed   13.55 sec
    Start 23: supply
2/2 Test #23: supply ...........................   Passed    7.61 sec

100% tests passed, 0 tests failed out of 2
```

### 全量 `ctest`

```text
100% tests passed, 0 tests failed out of 31
Total Test time (real) = 568.95 sec
```

这一包新增 1 个 `supply` 目标，全量从 30 个变成 31 个；原有的 `package` 与其余
30 个目标全部通过。

### `thesis audit` 人读实录（path 依赖）

项目里 `app` 依赖 `../lib`，`lib` 的公开函数分别要求 `Fs`、`Net`、`Clock`，
`app` 的 `main` 要求 `Console`：

```text
$ thesis audit /tmp/thesis-supply-demo-J1RRjE/app
root  github.com/demo/app  .
  Console  ← fn main(out: Console) -> Unit

直接依赖  lib  (github.com/demo/lib · path · ../lib)
  Fs  ← pub fn read_all(fs: Fs) -> Option<Text>
  Clock  ← pub fn now(clock: Clock) -> Int
  Net  ← pub fn fetch(net: Net) -> Unit

合计 4 项能力：Console, Fs, Clock, Net
```

能力顺序是固定的 `Console` / `Fs` / `Env` / `Clock` / `Net` / `Process` / `Foreign`；
同一能力下按源码里函数出现的顺序列证据。

### `thesis audit --format=json` 实录

同一个项目：

```json
{"schema_version":1,"root":{"name":"github.com/demo/app","edition":"2027","entry":"src/main.ths","location":".","capabilities":[{"name":"Console","required_by":[{"symbol":"main","signature":"fn main(out: Console) -> Unit"}]}]},"dependencies":[{"key":"lib","name":"github.com/demo/lib","source":"path","direct":true,"location":"../lib","capabilities":[{"name":"Fs","required_by":[{"symbol":"read_all","signature":"pub fn read_all(fs: Fs) -> Option<Text>"}]},{"name":"Clock","required_by":[{"symbol":"now","signature":"pub fn now(clock: Clock) -> Int"}]},{"name":"Net","required_by":[{"symbol":"fetch","signature":"pub fn fetch(net: Net) -> Unit"}]}]}],"total_capabilities":["Console","Fs","Clock","Net"]}
```

git 依赖的 JSON 另带 `rev` / `hash` 两个字段；path 依赖没有这两个键。

### 升级提示实录（本地 git 仓库）

v1 只有 `Fs`，v2 增加 `Net`：

```text
$ thesis add /tmp/thesis-supply-git-AB0PcG/dep --rev=<v1>
添加  dep
  git  …
  rev  9d7026478eb3872faf06f2a0bdd84eccce69cb24
  hash sha256:cf5119933a3e902fdfddea91d284fcdf770db2dd54697104035dc3012f925e14
  写进 thesis.toml 和 thesis.lock；源码在 .thesis/packages/cf5119933…

$ thesis add /tmp/thesis-supply-git-AB0PcG/dep --rev=<v2>
添加  dep
  …
  hash sha256:873409dc6fb416f16160ca638d7208246f5db6f65e3e5b57a3da58adc9ee14f3

能力变化  dep：新增能力（提示，不阻断）
  Net  ← pub fn fetch(net: Net) -> Unit
```

`add` 的退出码是 0。没有新增时不出现警告字样：

```text
$ thesis add /tmp/thesis-supply-git-AB0PcG/dep --rev=<v3>
…
能力集合：没有新增（旧：Fs, Net；新：Fs, Net）
```

旧版本的缓存被删掉时，明确说无法比较，升级仍然完成：

```text
$ rm -rf .thesis/packages/cf5119933a3e902fdfddea91d284fcdf770db2dd54697104035dc3012f925e14
$ thesis add /tmp/thesis-supply-git-AB0PcG/dep --rev=<v2>
…
无法比较旧版本能力：缓存里没有旧版本 sha256:cf5119933…（不阻断）
  先取到旧版本再 add，或者直接跑 thesis audit 看当前这张图。
```

### git 缓存缺失时 `audit` 的实录

```text
$ thesis audit /tmp/thesis-supply-git-AB0PcG/app
…/.thesis/packages/53a859d5…: 依赖 dep 的源码不在缓存里: …\.thesis\packages\53a859d5…
  hint: thesis audit 只读磁盘上已有的源码；先跑一次 thesis fetch
exit=1
```

**失败，不是「这个依赖没有能力」**。

## 测试覆盖

`cpp/tests/supply.cpp` 共 9 组：

进程内（不需要 git，每次都跑）：

1. `only_public_functions_count` —— 只有公开 `fn` 的顶层能力形参算数，私有函数不进集合；证据签名是 `pub fn read_all(fs: Fs) -> Unit`。
2. `old_convention_exports_everything` —— 文件里没有 `pub` 时按旧模块约定全部导出，`main(out: Console)` 的 `Console` 被列出。
3. `duplicate_capability_parameter_is_one_evidence` —— `fn two(a: Fs, b: Fs)` 只留一条 `Fs` 证据。
4. `audit_graph_walks_path_dependencies` —— root + 直接 path + 传递 path；同一个包既直接又传递时标为直接；path 依赖没有 `rev`。
5. `audit_graph_rejects_escaping_path` —— `../../outside` 被拒绝。

起真 `thesis` 可执行文件：

6. `audit_lists_path_dependency_capabilities` —— path 依赖的人读与 JSON 输出，逐字段断言。
7. `git_upgrade_reports_only_new_capabilities` —— v1 只有 `Fs`；升级 v2 提示新增 `Net` 和证据 `fetch`；升级 v3 不误报。git 不在 PATH 上时跳过，其余用例照跑。
8. `git_upgrade_without_old_cache_says_it_cannot_compare` —— 删旧缓存后升级，输出「无法比较旧版本能力」，退出码 0。
9. `usage_lists_audit` —— `--help` 里有 `audit` 和它的 `--format=json` 形态。

## 实现要点

1. **签名渲染挪进 `supply.cpp`。** `docs` / `api-diff` / `audit` 共用同一个
   `functionSignature`，避免三个命令各写一份、时间一长就对不上。这次只是搬家，
   `api-diff` 的既有测试仍通过。
2. **能力比较是「集合」不是「计数」。** 新旧都先收成能力名集合（`Fs` 出现两次
   仍然是一项），再算新集合减旧集合；证据只取新版本里要求该能力的公开函数。
3. **比较发生在覆盖之前。** `cmdAdd` 先 `fetchGitVerifyOnly` 到 `.incoming`，此时
   旧缓存和 `thesis.toml` 都还没动，读旧 hash 的缓存目录；旧缓存内容哈希和旧
   `hash` 不符时也归入「无法比较」，不拿一份被改过的字节当旧版本。
4. **同一个版本不比。** 新 hash 等于旧 hash 时既不提示新增，也不打印「没有新增」，
   避免 `add` 同一个 `--rev` 时多一行无意义输出。
5. **包图只认入口文件。** 和 `docs` / `api-diff` 的边界一致：包的公开面由入口的
   公开声明定义，`import` 进来的其它 `.ths` 不单独展开。

## 已知边界（如实写）

- **只验证了 Windows。** 本机没有 Linux / macOS runner；路径大小写、分隔符相关的
  用例（`location` 用 `/`、path 越界）在 Windows 上验证。
- **git 用例依赖 PATH 上的 `git`。** 没有 git 时这三组会跳过，进程内的能力收集和
  path 包图仍必须通过。本次环境有 git，三组都实际跑了。
- **能力是签名上界，不是实际调用。** 公开函数写了 `fs: Fs` 但函数体没用文件 API，
  `audit` 仍列 `Fs`。这是有意为之：签名承诺了能力，读者按授权评估；不会漏列。
- **只看入口公开签名。** 不扫描被 `import` 的文件，也不做跨文件调用图。
- **升级提示只比较被升级的那个依赖自己。** 不展开它的传递依赖，理由见设计稿 §6.4；
  整张图用 `thesis audit` 看。
- **path 依赖没有升级提示。** `thesis add` 只处理 git 依赖；改 path 依赖的代码不需要
  「升级」这个动作。
- **不做运行时沙箱、不做注册表索引、不做版本求解。** 与设计稿 §7 一致。
- **`audit` 不是门禁。** 有 `Net` / `Process` 也返回 0；它只回答「谁能拿到什么」，
  拦不拦是人的决定。

## 改了哪些文件

| 文件 | 改动 |
|---|---|
| `specs/supply-chain-design.md` | 新：命令形状、能力来源、包图、JSON、退出码、升级提示语义、非目标 |
| `cpp/src/thesis/supply.h` | 新：公开签名渲染、`CapabilityUse` / `CapabilitySet`、`AuditNode`、`resolveAuditGraph` |
| `cpp/src/thesis/supply.cpp` | 新：能力收集与包图 DFS（path / git 缓存、去重、越界、循环、深度/包数上限） |
| `cpp/src/thesis/cli.cpp` | 新增 `cmdAudit`；`cmdAdd` 的升级比较；`audit` 分派与 `--help`；签名渲染改为引用 `supply.h` |
| `cpp/CMakeLists.txt` | `supply.cpp` 加入前端库；新增 `supply_tests` 目标与 `supply` 测试 |
| `cpp/tests/supply.cpp` | 新：9 组用例（5 组进程内 + 4 组端到端） |
| `cpp/docs/packages.md` | 新增 §8「供应链审计」，含人读 / JSON / 升级提示；原「已知不做」改为 §9 |
