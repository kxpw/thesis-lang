# 工作包 4.2：包管理

状态：**完成（2026-11-18）**。设计稿 [package-manager-design.md](../package-manager-design.md)
先行合入（`b7b401d`），然后才是实现。

## 范围

ROADMAP-DETAIL §4.2 的三行命令 + 一条验收要求的页面生成：

```text
thesis add <git 地址>      解析到一个提交，算哈希，写进 thesis.toml 和锁文件
thesis fetch               按锁文件取依赖，逐个核对哈希
thesis api-diff <旧> <新>   比较两个版本的公开签名与 example
thesis docs [<包>]         由公开函数的 intent 和 example 生成包页面
```

不做：版本求解、注册表索引（4.2 之后的那一半）、私有认证、镜像、`edition` 的多取值。
每一条的理由在设计稿 §8。

## 落地的四个决定（设计稿 §1–§7）

| | 定下来的 |
|---|---|
| `thesis.toml` schema | `[package]` = name / edition（缺省 `"2027"`，**只认这一个值**）/ version / entry；`[dependencies]` 三种形态：`"路径"`、`{ path = … }`、`{ git, rev, hash }`；`registry` 认得但不做（`T0464`） |
| `thesis.lock` | 行尾只有 LF、路径只用 `/`、依赖按键的字节序、UTF-8 无 BOM；读的时候宽容 CRLF，写的时候二进制 |
| 内容哈希 | 解包后**规范化文件树**：路径排序 + `/` + 行尾归一 LF（只对非二进制）+ 大小 → SHA-256。排除 `.git` / `.thesis` / `thesis.lock` / `build` / `node_modules` |
| 缓存 | 项目内 `.thesis/packages/<sha256>/`，**内容寻址**：有没有命中 `exists()` 一次答完；命中也要重算哈希 |

## 验收清单（对应 ROADMAP-DETAIL §4.2 测试标准）

| 标准 | 结果 |
|---|---|
| ① 同一份锁文件在三个平台上取到逐字节相同的源码 | ⚠️ **本机验证了规范化口径**，三平台实测需要 CI runner（见 §「验收①的边界」）。5 条规范化用例：LF/CRLF 同哈希、枚举顺序无关、绝对前缀不泄漏、排除表生效、二进制不被改写 |
| ② 改动依赖里的一个字节，`fetch` 拒绝 | ✅ `package_tests` 的 `add_fetch_and_hash_rejection`：真的把缓存里 `src/main.ths` 中间一个字节翻掉，`fetch` 退出码非 0，`--error-format=short` 下打 `error[T0466]`，消息是「缓存里的依赖和锁文件的哈希不符」，hint 里同时给出两个哈希和修法 |
| ③ 断网时用缓存能构建 | ✅ 两层：`fetch --offline` 命中缓存返回 0；**删掉整个 `.thesis/`** 再 `--offline` → 拒绝并报 `T0467`（不是偷偷联网）；之后再联网 `fetch` 能把它取回来 |
| ④ `api-diff` 四种情形 | ✅ 四条独立用例，结论与退出码都对：只加函数 → 0；改签名 → 1（`changed`）；改行为但签名不变 → 1（`example` + 实际值，靠旧 example 判定）；删函数 → 1（`removed`） |
| ⑤ 包页面由 intent 和 example 生成 | ✅ `docs_generate_the_package_page_from_intent_and_example`：页面里有 `# 包名`、`pub fn` 名字、`intent` 原文、`example … => …`、公开枚举；**私有函数不在页面上**；写到文件的那一份和 stdout 一致；`--output-format=html` 也能出 |

## 实测结果

### `ctest`（21 个目标）

```text
Add: package（第 21 个目标）

100% tests passed, 0 tests failed out of 21
Total Test Time (real) = 274.06 sec
```

对比基线是 **20/20**，这次是 **21/21** —— 新增的 `package` 目标 + 原有 20 个全部绿。
（期间另有一轮 298 秒的跑也是 21/21；两次都全绿。）

### `thesis test examples`

```text
585 个例子通过
```

和基线一致（这一包没有动 `examples/`，也没有动语言语义）。

### 验收①的边界（如实写）

验收原文是「同一份锁文件在**三个平台**上取到逐字节相同的源码」。本机只有
Windows，跑不了三个平台。所以本包验证的是**让它成立的那个东西**：

1. **规范化口径本身**（进程内，5 条用例）：
   - `same_content_hashes_the_same_whatever_the_line_endings` —— 同一个文件
     写成 LF 和 CRLF 的两种字节序列，`contentHash` 相同；
   - `enumeration_order_does_not_matter` —— 同一个逻辑文件树，正序和逆序喂进去，
     哈希相同（对应 NTFS / ext4 / APFS 不同的目录枚举顺序）；
   - `absolute_prefix_does_not_leak` —— 两棵内容相同的树放在不同绝对路径下，
     哈希相同；
   - `excluded_paths_do_not_count` —— `.git/`、`.thesis/`、`thesis.lock`、
     `build/` 都不进哈希；
   - `binary_content_is_never_rewritten` —— 含 NUL 的文件按二进制处理，
     `\r\n` 不当行尾归一。
2. **锁文件的字节稳定性**（`lock_file_is_byte_stable`）：没有 CR、正式行里没有
   反斜杠、依赖按键排序、生成两次逐字节相同、无 BOM。这四条就是「同一份锁文件」
   在三个平台上是同一串字节的前提。
3. **真实取件**：`add` / `fetch` 走一遍真 git 仓库，算出来的哈希和写进锁文件的
   一致（`add_fetch_and_hash_rejection`）。

**没做的**：在 Linux / macOS 的 CI runner 上同一份锁文件各跑一次 `fetch`、比对
内容哈希。`.github/workflows/` 里现在没有三平台 job，这不在 4.2 的范围内
（ROADMAP 风险清单里「没有 CI」是一条单列的长期风险）。补上时要做的事已经写
在设计稿 §3.4 里：同一份 `thesis.lock`、三个 runner、`thesis fetch` + 断言缓存
目录名的哈希三家相同。

### 验收②的命令行实录

```text
$ thesis fetch
缓存  dep  sha256:e2ec295457eddf56cf8c87e3bd0a1522d3f5f1ec1bb975e184b547276087a381

1 个 git 依赖：1 个命中缓存，0 个新取

$ # 把缓存里 src/main.ths 的一个字节翻掉
$ thesis fetch
…/.thesis/packages/e2ec2954…/: 缓存里的依赖和锁文件的哈希不符：dep
  hint: 锁文件 sha256:e2ec2954…，磁盘上 sha256:e587a7bf…；删掉 … 重新 thesis fetch
$ echo $LASTEXITCODE
1
```

`--error-format=short` 下是 `error[T0466]`；`--error-format=json` 下 `code` 字段是
`"T0466"`。**拒绝，不是警告** —— 退出码非 0。

### 验收③的命令行实录

```text
$ thesis fetch --offline            # 缓存还在
缓存  dep  sha256:e2ec2954…
1 个 git 依赖：1 个命中缓存，0 个新取
$ echo $LASTEXITCODE
0

$ rm -rf .thesis                     # 彻底没有缓存
$ thesis fetch --offline
…/.thesis/packages/e2ec2954…: 离线，且缓存里没有 dep
  hint: 离线只用已经在磁盘上的东西：联网跑一次 thesis fetch
$ echo $LASTEXITCODE
1
```

为什么不用改 `GIT_ALLOW_PROTOCOL` 之类去「模拟断网」：`--offline` 是一条**显式
契约**，它保证的是「绝不联网」。测试断言的是这条契约（删掉缓存后必须失败），
比改环境变量更直接 —— 后者只能证明「某一种断网方式下不崩」。

### 验收④的命令行实录（四种情形）

```text
$ thesis api-diff v1 v2          # v2 = v1 + abs()
added     pub fn abs(n: Int) -> Int
没有破坏性变更（非破坏性 1 处）
$ echo $LASTEXITCODE
0

$ thesis api-diff v1 v3          # v3: half(n: Int) → half(n: Float)
changed   pub fn half(n: Float) -> Int
          旧  pub fn half(n: Int) -> Int
破坏性 1 处，非破坏性 0 处
$ echo $LASTEXITCODE
1

$ thesis api-diff v1 v4          # v4: half 的签名不变，但是向上取整
example   旧版本的一条例子在新版本上不通过：half(9) => 4
          实际 5
          intent 把整数折半，向下取整
破坏性 1 处，非破坏性 0 处
$ echo $LASTEXITCODE
1

$ thesis api-diff v1 v5          # v5: 删掉 twice
removed   pub fn twice(n: Int) -> Int
破坏性 1 处，非破坏性 0 处
$ echo $LASTEXITCODE
1
```

第三条是这一包最有意思的一条：**签名一模一样**，靠的是把旧版本的
 
`example half(9) => 4` 挂到新版本的 `half` 上重跑，跑出来 `5`。

## 实现要点（和设计稿有出入的地方）

1. **`api-diff` 怎么把旧 example 跑在新实现上。** 设计稿 §6.3 写的是「给每条旧
   example 各写一个只带 `example` 的空壳函数」。实测撞墙：`example` 的语法规定它
   必须调用**它所在的那个函数**（`T0306` `ExampleWrongCallee`，`checker.cpp:117`），
   所以空壳函数不成立。改成：把旧 example 的那一行**插进**新版本入口里同名函数的
   `intent` 后面、合成一份临时入口再跑。临时文件放在新版本入口同级（`import` 的相对
   路径才和原文件一致），用完立刻删。
2. **签名变了、旧例子编译不过怎么办。** 那不是一条「example 跑不过」的结论，而是
   「签名变了」的同一个事实。做法是：合成的那份入口先过一遍 `checkProgram`
   （词法 / 语法 / 规则 + 推断 + 发射，和 `thesis check` 同一条路），过了再真跑。
   过不了就把旧例子全标成「没跑成」，结论只留 `changed` / `removed` 那一类。
   为什么不直接 `catch (ThesisError&)` 包住 `loadImports`：`compileFrontend` 是一套
   前端、`loadImports` 是另一套入口，两者都不抛「example 实参类型不对」——
   那要等类型推断，而那一步在 `loadImports` 之后。
3. **git 只经子进程调。** 认证、凭据存储、代理全归 git（设计稿 §8）。`rev` 一律先
   经 `ls-remote` 解析成完整 40 位 SHA —— 不这样的话 `--rev main` 会把一个**会动
   的东西**写进锁文件，「钉死」就不成立了。
4. **`docs` 的格式选项叫 `--output-format`。** `--format` 已经是诊断的渲染格式
   （`--format=human|short|json`），而 `stripFlags` 在分派到子命令之前就把它摘走了。
   两个不同的东西共用一个选项名，读的人迟早会写出 `thesis docs --format=json`。
5. **`thesis add` 明确拒绝 `--offline`。** 一开始实现成「接受但忽略」，后来发现
   那是最坏的一种：`thesis add --offline <地址>` 看起来像一个合法的组合，静默忽略
   会让人以为「加了、而且没联网」。改成报 `T0467` + 一条改法。
   `--offline` 只对 `fetch` 有意义，`--help` 里也这么写。

## 实现过程中修掉的两个既存缺陷

这两个都不是 4.2 引入的，是这一包第一次撞到：

1. **`captureProcess` 的空实参。** `toolchain.cpp` 的 `quoteArg` 对空串直接返回
   空串，拼出来的命令行会让**后面的实参整体左移一位**。症状是 git 报
   `fatal: empty string is not a valid pathspec` —— 一个和参数表完全对不上的错。
   `git checkout --detach <rev>` 是第一个会传空实参的调用点。改成写 `""`。
2. **`thesis add "C:\Users\…\dep"` 写出自己读不回来的 `thesis.toml`。**
   Windows 路径原样写进 `thesis.toml` 之后，`\U` 被下一个解析器当成非法转义。
   两处修：`manifestText` 对 `\` 和 `"` 做转义；`add` 先把路径里的 `\` 转成 `/`
   （存下来的形式里不该有反斜杠 —— 一份 `thesis.toml` 在三个平台上该是同一个样子）。
   回归用例 `backslashes_survive_a_round_trip`。

## 顺带要说清的三件事

1. **`golden` 的码覆盖规则。** 1.11 标准②要求「每条诊断码都有能触发它的夹具」，
   扫的是 `fixtures/{,phase0/,phase1/}*.ths`。4.2 的五条码（T0464–T0468）**不可能**
   由这条路触发：那几个目录里只有 `.ths`，而 `check` 根本不读 `thesis.toml`。
   所以把它们加进 `kInlineOnlyCodes`（那条清单本来就是给「只在别的输入面上触发的码」
   用的，现有一条 `T0419` 同理），每一条在 `package_tests` 里都有断言。**没有降低
   规则**：是这条规则不适用于「manifest / 锁文件 / git」这一面。
2. **`thesis.toml` 有两份解析器。** `thesis test` / `build` / `emit` 走原来的最小
   解析器（`resolvePackage` 那一层，只认本地路径依赖）；包管理命令走新的
   `parseManifest`。这不是重复 —— 前者是「构建依赖图」，后者是「读写包的身份」，
   而 `resolvePackage` 的依赖边界（越界检查、循环检查、workspace 规则）一条都没动。
   最小解析器补了两处：认 `edition` / `version` 这两个元数据键，以及对 4.2 的
   `{ git = … }` 值给一句「用 thesis fetch」，而不是「值必须是双引号字符串」。
3. **`thesis test examples` 的 585 条不变。** 这一包没有动 `examples/`，也没有动
   语言语义 —— 输入面全在 `thesis.toml` / `thesis.lock` / git 上。

## 改了哪些文件

| 文件 | 改动 |
|---|---|
| `cpp/src/thesis/package.h` | 新：`Dependency` / `Manifest` / `parseManifest` / `HashEntry` / 内容哈希 / `LockFile` / `manifestText` |
| `cpp/src/thesis/package.cpp` | 原来的最小解析器 + `visit` + `resolvePackage` 原样保留，后面追加三节：完整 manifest、内容哈希（自己写的 SHA-256）、锁文件 |
| `cpp/src/thesis/cli.cpp` | 新增一整节「4.2 包管理」+ 四条命令；`runCli` 分派；`kUsage`；`stripFlags` 放行 `--offline` / `--rev=` / `--output-format=` / `--out` |
| `cpp/src/thesis/codes.h` | 末尾追加 T0464–T0468 |
| `cpp/src/thesis/toolchain.cpp` | `quoteArg` 对空实参写 `""` |
| `cpp/CMakeLists.txt` | 末尾追加 `package_tests` 目标 + `add_test` |
| `cpp/tests/package.cpp` | 新：19 组用例 |
| `cpp/tests/golden.cpp` | `kInlineOnlyCodes` 加 T0464–T0468（理由见上一节） |
| `cpp/docs/packages.md` | 新：`thesis.toml` / `thesis.lock` / 四条命令 |
| `specs/package-manager-design.md` | 新：设计稿 |
