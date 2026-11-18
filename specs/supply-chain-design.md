# 供应链：`thesis audit` 与升级时的能力提示（设计稿，5.5）

状态：**设计稿，先于实现（5.5）**。本文只定工具层的一件事：**一个包（以及它依赖的包）
能从公开签名里拿到哪些能力**，以及**升级一个依赖时新增了能力要不要说、怎么说**。
它不改语言语义，也不改 `thesis.toml` / `thesis.lock` 的格式。

测试标准（ROADMAP-DETAIL §7）：

> `thesis audit` 列出每个依赖用到的能力；一个依赖新增了能力（比如开始用 `Net`）时，
> 升级命令明确提示。

## 0. 一句话

能力是**形参类型**（`specs/capability-design.md` §1）。所以一个包的公开函数签名里
出现了哪些能力类型，就是这个包**能从外部拿到**的全部授权。`audit` 把这张表按包图
列出来；`add` 更新同一个依赖时，用旧版本的签名表和新版本比一下，新增的能力逐条提示。

## 1. 命令形状

```text
thesis audit [<包路径>] [--format=json]
```

- `<包路径>` 省略时是当前目录。给目录、`thesis.toml` 或包里的 `.ths` 文件都可以
  —— 和 `docs` 用的是同一个 `projectRoot`。
- 不带 `--format=json` 时是人读输出（§4.1）。
- `--format=json` 走全局的**诊断格式**开关，和 `api-diff` 一样：它同时是机器可读
  输出的开关。`stripFlags` 在分派之前就把它摘走，`cmdAudit` 看到的是
  `ErrorFormat::Json`。所以 `thesis audit --format=json` 和
  `thesis --format=json audit` 是同一件事。
- 没有 `--offline`：审计只读磁盘上已有的源码；git 依赖不在缓存里就是**没法审计**，
  不是「联网去取」（§5）。

## 2. 能力从哪里来

### 2.1 只看公开函数签名里的形参

对一个包的入口（`package.entry`，缺省 `src/main.ths`）：

1. `compileFrontend` 过一遍前端（词法 / 语法 / 规则），拿到 `Program`；
2. 用和 `thesis docs` / `api-diff` **同一套导出规则**决定哪些声明是公开的：
   文件里至少有一个 `pub` 声明时只认 `pub`，一个都没有时按旧模块约定全部导出
   （LANGUAGE.md §3.5）；
3. 对每个公开 `fn`，只看**顶层形参**的类型名是不是能力：
   `Console` / `Fs` / `Env` / `Clock` / `Net` / `Process` / `Foreign`。

能力只可能作为顶层形参出现：`specs/capability-design.md` §2 规则二（容器、枚举负载、
返回值、闭包捕获全部报 `T0461`）。所以不需要递归遍历类型参数、返回类型或函数体。

### 2.2 为什么公开签名就够覆盖依赖能碰的东西

能力只有两个来源：**形参**，或者 `main` 入口由运行时交付。没有能力形参的函数是纯的
（`T0462` 让它在编译期就调不了 I/O / 外部函数）。因此：

- 一个依赖如果想碰文件、网络、环境变量、时钟、子进程或 C 库，它必须从某个**公开
  函数的能力形参**接过来；私有函数只能被公开函数调用，能力也只能顺着参数传下去。
- 一个公开函数带了 `Fs` 但函数体里没用 `fs_*`，审计仍会列出 `Fs`。这是**有意的
  上界**：签名承诺了「我可以碰」，调用方就该按这个授权来评估。误报的方向是
  「多列」，不是「漏列」；「多列」不会让读者低估风险。
- 依赖内部通过 `import` 引用的其它 `.ths` 不在包边界里：包的公开面由入口文件定义，
  `docs` / `api-diff` 也是同一条边界。审计和它们保持一致。

### 2.3 证据

每条能力都记下**是哪个公开函数要求的**，以及那个函数的签名文本（和 `api-diff`
的 `functionSignature` 同一个渲染器，形参名在内、默认值只记 `= …`）。人读输出和
JSON 读的是同一份证据，不会一边有一个函数、另一边没有。

## 3. 包图：直接与传递依赖

从根包的 `thesis.toml` 出发做深度优先遍历：

- **path 依赖**：`path` 相对**声明它的那个包**的根目录解析。根包与 path 依赖继承
  同一个工作区（根包的父目录），越界（`../../outside`）报错 —— 和 `resolvePackage`
  的边界一致。git 缓存包内部的 path 依赖必须留在那个缓存目录里。
- **git 依赖**：源码在**根项目**的 `.thesis/packages/<hash>/`（4.2 的内容寻址缓存；
  hash 来自声明它的 manifest 的 `hash` 字段）。传递的 git 依赖也在同一个缓存根下找：
  缓存是内容寻址的，一份字节在哪里都是那一份。
- git 依赖不在缓存里时，`audit` **失败**并提示先 `thesis fetch`：不能把「没取到源码」
  静默写成「没有能力」。path 依赖目录或 `thesis.toml` 不存在同样失败。
- 同一个包（按规范化后的绝对 `thesis.toml` 路径去重）只出现一次。如果它既被直接
  依赖又被传递依赖，标记为**直接**。
- 依赖循环、深度超过 64、包数超过 256 都报错（和 `resolvePackage` 的上限一致）。

每个节点记：依赖键、`package.name`、来源（root / path / git）、是否直接依赖、
相对根项目的 `location`、git 的 `rev` / `hash`、以及能力集合。

## 4. 输出

### 4.1 人读

```text
root  github.com/kxpw/app  .
  Console  ← fn main(out: Console) -> Unit

直接依赖  dep  (github.com/kxpw/dep · git · .thesis/packages/9c1e…)
  Fs  ← pub fn read_all(fs: Fs) -> Option<Text>

传递依赖  shared  (github.com/kxpw/shared · path · ../shared)
  （没有公开能力）

合计 2 项能力：Console, Fs
```

- 根包也列出，标 `root`；依赖标「直接依赖」/「传递依赖」。
- 能力按固定顺序：`Console`、`Fs`、`Env`、`Clock`、`Net`、`Process`、`Foreign`
  （和 `capability-design.md` §1 的表一致），同一能力下按函数出现顺序列证据。
- 没有能力的包写一行「（没有公开能力）」，不留空段。
- 最后的合计是整张包图的并集；没有能力时写「合计 0 项能力：没有」。

### 4.2 JSON

一行一个对象（和 `api-diff` 的机器输出同一个风格），字段名固定：

```json
{"schema_version":1,"root":{"name":"github.com/kxpw/app","edition":"2027","entry":"src/main.ths","location":".","capabilities":[{"name":"Console","required_by":[{"symbol":"main","signature":"fn main(out: Console) -> Unit"}]}]},"dependencies":[{"key":"dep","name":"github.com/kxpw/dep","source":"git","direct":true,"location":".thesis/packages/9c1e…","rev":"3f2a…","hash":"sha256:9c1e…","capabilities":[{"name":"Fs","required_by":[{"symbol":"read_all","signature":"pub fn read_all(fs: Fs) -> Option<Text>"}]}]}],"total_capabilities":["Console","Fs"]}
```

- `root` 固定有 `name` / `edition` / `entry` / `location` / `capabilities`。
- `dependencies` 的元素固定有 `key` / `name` / `source` / `direct` / `location` /
  `capabilities`；`source` 是 `git` 时另有 `rev` / `hash`，path 依赖没有这两个字段。
- `capabilities` 的元素固定有 `name` / `required_by`；`required_by` 的元素固定有
  `symbol` / `signature`。
- `total_capabilities` 是并集，按 §4.1 的固定顺序。
- 空集合写成 `[]`，不省略字段。测试逐键断言，不靠「大概包含」。

## 5. 退出码

| 退出码 | 什么时候 |
|---|---|
| `0` | 包图完整、每个包都编译过并读出了公开签名 |
| `1` | 任何一个包读不到（manifest / 入口 / git 缓存缺失）、前端报错、依赖循环或越界 |

`audit` **不是门禁**：它不因为「某个包有能力」而返回 1。要拦「新增能力」用升级提示
（§6）或 `api-diff` 的签名变更。返回 1 只表示**这次审计没有完成**。

## 6. 升级提示

### 6.1 何时比较

`thesis add <git 地址> [--rev=<提交>]` 对**已存在的同一个依赖**（同一个键、同一个
git 地址、来源都是 git）更新时：

1. 先按 4.2 的流程取到新版本、算出新内容哈希；
2. **在覆盖缓存 / 写 `thesis.toml` / 写 `thesis.lock` 之前**，从
   `.thesis/packages/<旧 hash>/` 读旧版本的公开签名；
3. 新旧能力集合比较。

新 hash 和旧 hash 相同（同一个版本）时不做比较，也不打印提示。

### 6.2 旧版本不在缓存里

旧 hash 目录不存在、或者目录内容与旧 hash 不符、或者旧版本编译不过时：

```text
无法比较旧版本能力：缓存里没有旧版本 <hash>
  （不阻断；先 thesis fetch 旧版本再 add，或者直接看 thesis audit）
```

**明确说无法比较，不静默当作「没有新增」**。不阻断：升级仍然完成，退出码 0。
本地 path 依赖不走 `add`，所以没有特殊处理。

### 6.3 新增能力

新集合是旧集合的超集（有新增）时，打印新增的每一条能力及证据函数：

```text
能力变化  dep：新增能力（提示，不阻断）
  Net  ← pub fn fetch(net: Net) -> Result<Text, Text>
```

- **不阻断**：`add` 仍然成功、退出码 0。供应链审阅是人的决定，工具只负责把事实摆出来。
- 只报「新增」；能力被移除不在这里报（`api-diff` 会把签名变化算成破坏性变更）。
- 证据来自**新版本**的公开签名。
- 没有新增时打印一行「能力集合：没有新增（旧 → 新）」，不出现「新增能力」字样，
  避免测试和读者把「没有变化」误读成警告。

### 6.4 比较范围

升级提示只比较**被更新的那个依赖自己的公开面**，不展开它的传递依赖。理由：

- 旧版本的传递依赖源码不一定还在缓存里（4.2 不要求依赖的依赖被单独取件）；
- 传递依赖的变化会在它们自己的升级里提示；
- 把「这个包新增了什么授权」说准，比给一个可能不完整的全图更有用。

全图由 `thesis audit` 回答。

## 7. 已知不做

- **不做运行时沙箱**：`audit` 读签名，不拦截调用。能力是真的授权标记，不是安全边界。
- **不做注册表索引**：和 4.2 的划界一致；`audit` 只认 path 与缓存里的 git 依赖。
- **不改 `thesis.lock` / `thesis.toml` 格式**：不新增字段，不新增文件；4.2 写出的锁文件
  逐字节不变。旧版本能力从已有的内容寻址缓存重算，不需要新元数据。
- **不做版本求解**：一个依赖在两个地方被要求两个版本时仍然没有裁决。
- **不审计包里被 `import` 的其它文件**：包的公开面就是入口文件的公开签名，和
  `docs` / `api-diff` 同一条边界。

## 8. 落地位置

- `cpp/src/thesis/supply.h` / `supply.cpp`：公开签名渲染（从 `cli.cpp` 挪出来，供
  `docs` / `api-diff` / `audit` 共用）、能力收集、包图解析。这一层只依赖
  `package.cpp` 的 manifest 解析和 `run.h` 的前端，不调度 git、不打印。
- `cpp/src/thesis/cli.cpp`：`cmdAudit` 的输出与 `cmdAdd` 的升级比较。
- `cpp/tests/supply.cpp`：进程内的能力收集 / 包图，加起真 `thesis` 的端到端用例
  （临时本地 git 仓库；git 不在 PATH 上时跳过）。
