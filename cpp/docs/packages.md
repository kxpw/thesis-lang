# 包：`thesis.toml`、`thesis.lock`、五条命令

> 设计决定与理由在 [specs/package-manager-design.md](../specs/package-manager-design.md)；
> 验收记录在 [specs/verifications/PHASE-4.2.md](../specs/verifications/PHASE-4.2.md)。
> 这一页只讲**怎么写、怎么用**。

## 0. 先从 `thesis --version` 开始

装好之后第一件事是确认版本：

```bash
thesis --version     # 同一个答案的三种写法：--version / -V / version
```

版本身份只有一处：`cpp/CMakeLists.txt` 的 `project(thesis VERSION …)`。发行产物由
`.github/workflows/cli-release.yml` 打四个平台的单文件（附带 sha256 与冒烟测试），
安装脚本是 `thesis-website/public/install.sh` / `install.ps1`。

## 0.5 先让 `thesis new` 生成一个能跑的包

```bash
thesis new hello
cd hello
thesis test .        # 2 条 example 立刻通过
thesis run src/main.ths   # hello, thesis
```

生成的东西只有两个文件，但**已经**满足这门语言的全部基本形状：`thesis.toml`
（身份与依赖）、`src/main.ths`（`intent` + `example` + `otherwise`，`main` 收
`Console`）。不覆盖已有包；包名不合法时把刚建的目录整个删掉，不留半成品。

## 1. 一个包就是一个目录

```
myproject/
  thesis.toml          ← 包的身份、依赖
  thesis.lock          ← 取到的是哪一串字节（`thesis add` 生成，别手改）
  src/main.ths         ← 入口；别的 .ths 用 import 相对路径导入
  .thesis/packages/    ← 依赖的缓存（内容寻址，见 §4）
```

`thesis check` / `test` / `build` / `run` / `emit` 都接受**目录或 `thesis.toml`**；
给一个 `.ths` 单文件也行（它就没有包的概念了）。

## 2. `thesis.toml`

```toml
[package]
name = "github.com/kxpw/textkit"
edition = "2027"
version = "0.1.0"

[dependencies]
json = { git = "https://github.com/kxpw/thesis-json", rev = "3f2a1c0…", hash = "sha256:9c1e…" }
shared = { path = "../shared" }
```

| 段.键 | 必填 | 说明 |
|---|---|---|
| `package.name` | 是 | **带来源的全名**（像 Go 的导入路径）。字符：字母、数字、`.`, `_`, `-`, `/`；不能以 `/` 开头、不能有 `//`。短名（`alpha`）也是合法的子集 |
| `package.edition` | 否，缺省 `"2027"` | **只有一个取值**。写别的值报 `T0468` —— 「写了一个不起作用的字段」会让人以为语言版本已经能选了 |
| `package.version` | 否 | 只给 `api-diff` 和包页面当标签；**不参与任何求解** |
| `package.entry` | 否 | 默认 `src/main.ths` |
| `dependencies.<键>` | — | 三种形态之一，见下 |

### 2.1 依赖的三种形态

```toml
shared = "../shared"                                  # ① 老写法：字符串就是路径
shared = { path = "../shared" }                       # ② 显式写法，和 ① 等价
json   = { git = "…", rev = "…", hash = "sha256:…" }  # ③ git + 钉死的提交
```

- **① / ② 本地路径依赖。** 必须是 `/` 分隔的相对路径。工作区是顶层包的父目录，
  越界（`../../outside`）报错。
- **③ git 依赖。** `rev` 是 **40 位小写十六进制提交号**（不是分支、不是 tag），
  `hash` 是内容哈希。两个都是 `thesis add` 自动填的，**不要手写**。
  `git` 可以是 `https://…`、`file:///…`、或者一个本地路径。
- **注册表形态**：`thesis add --registry <包全名> --version '<区间>'` 从索引里
  挑版本，**写回的永远是形态 ③**（`git` + `rev` + `hash`），不是 `registry`。
  注册表只是「发现依赖」的方式，不是构建时的来源 —— 所以写回之后 `fetch --offline`
  照样能过。直接手写 `registry = "…"` 在 `thesis.toml` 里仍然报 `T0468`：
  那份字段只有 `add` 会消费，构建不读它。见 [specs/registry-design.md](../specs/registry-design.md)。

```bash
thesis add --registry github.com/kxpw/textkit --version '^1.2'
# → textkit = { git = "https://github.com/kxpw/thesis-textkit", rev = "8b1d0c…", hash = "sha256:1a2b…" }
```

**依赖取到之后怎么写 `import`**：依赖包的根也算允许范围，所以从入口包出发
写相对路径就能到达依赖里的文件 —— 不必先 fetch 到 `.thesis/packages/` 再算哈希路径。

入口包是 `app`、依赖 `textkit` 在 `../libs/textkit` 时，`app/src/main.ths` 里写：

```text
import ../../libs/textkit/src/util (whisper)

fn main(out: Console) -> Unit
  intent "用依赖里的非入口文件。"
  otherwise → println(out, whisper("HEY"))
```

注意两件事：

* **依赖入口的导出本来就可见**，不用再 `import` 它；`import` 依赖里的**另一个
  文件**才需要上面那条路径。对入口再写一次 `import` 会报「名字冲突」。
* 依赖必须与入口包在**同一个工作区**（顶层包的父目录）内。跨工作区仍然报
  `包依赖越界` —— 那需要一个显式的工作区 manifest，见 `package.cpp` 的注释。

索引就是一个 JSON 文件（`https://…`、`http://…`、`file://…` 都行）：

```json
{ "name": "github.com/kxpw/textkit",
  "versions": { "1.2.0": { "git": "…", "rev": "…", "hash": "sha256:…" } } }
```

### 2.2 为什么没有版本号约束

依赖钉在提交上，没有 `^1.2` 这种写法，也没有版本求解。一个包在两个地方被要求
两个版本时，现在没有自动裁决 —— 那是下一包的事（设计稿 §8）。

## 3. 四条取件与查询命令

### `thesis add <git 地址> [--rev=<提交> | --version=<区间>]`

`--version` 从仓库的 tag 里挑满足区间的**最高**版本，然后和 `--rev` 走同一条路
（tag → 提交号 → 内容哈希），所以写进 `thesis.toml` 的仍然是钉死的提交号：

```
$ thesis add ../textkit --version '^1.2'
添加  textkit
  rev  3f2a1c0e5b7d9f2a4c6e8b0d2f4a6c8e0b2d4f6a     ← v1.2.3 的提交
  hash sha256:9c1e2a3f…
```

支持的写法（空格分隔的多个比较项是「全部满足」）：

| 写法 | 含义 |
|---|---|
| `1.2.3` / `v1.2.3` | 精确 |
| `^1.2.3` | `>=1.2.3` 且 `<2.0.0`；`^0.3.1` 是 `<0.4.0`，`^0.0.2` 是 `<0.0.3` |
| `^1.2` / `^1` | 缺的位补 0，等价于 `^1.2.0` / `^1.0.0` |
| `~1.2.3` | `>=1.2.3` 且 `<1.3.0` |
| `>=1.0 <2.0` | 两个比较项同时成立 |
| `*` | 任意稳定版本 |

**预发布版本（`1.2.3-beta.1`）不参与匹配**：SemVer §11 的额外规则（区间里显式
提到预发布才允许）还没有用例支撑，宁可不支持。没有满足的版本时 `add` 直接失败，
并把已有的 tag 列出来。

注意这是**单个依赖**的选取，不是跨包求解：两个依赖互相约束的场景要等注册表索引。

### `thesis add <git 地址> [--rev=<提交>]`

```
$ thesis add https://github.com/kxpw/thesis-json
添加  thesis-json
  git  https://github.com/kxpw/thesis-json
  rev  3f2a1c0e5b7d9f2a4c6e8b0d2f4a6c8e0b2d4f6a
  hash sha256:9c1e2a3f4b5c6d7e8f9012345678abcdef0123456789abcdef012345678abcdef0
  写进 thesis.toml 和 thesis.lock；源码在 .thesis/packages/9c1e2a3f…
```

做三件事，**每一步都能独立验证**：

1. `git ls-remote` 把提交解析成完整 40 位 SHA。`--rev=main` 这种会动的 ref 也
   在这一步变成固定值 —— 钉死的语义不能靠「用户会给固定值」。
2. `git clone --no-checkout` + `git checkout --detach <rev>` 取那个提交，
   算内容哈希（口径见 §5）。
3. 写 `thesis.toml`、写 `thesis.lock`、把源码放进缓存。

依赖键 = 地址的最后一段去掉 `.git`（`…/thesis-json` → `thesis-json`）。
键**不是**全名：键是这个项目里的别名，全名在值里（设计稿 §5.1）。

认证交给 git 自己（凭据助手、SSH key、CI 里的 token）。`thesis` 不接管。

### `thesis fetch [--offline]`

```
$ thesis fetch
缓存  thesis-json  sha256:9c1e2a3f…

1 个 git 依赖：1 个命中缓存，0 个新取
```

按 `thesis.lock` 取依赖，**逐个核对哈希**。三条规矩：

- **命中缓存也重新算一遍哈希。** 缓存目录被人动过、磁盘坏了，只有这一步能发现。
- **不符就是拒绝**（`T0470`），不是警告：先把内容取到临时目录核对，通过了才落进
  缓存 —— 缓存目录一旦存在就是「这些字节可信」。
- **`--offline` 只用磁盘上已有的东西。** 没命中就报 `T0471`，**不会**偷偷联网。
  回退会让「这次构建到底用了哪些字节」变得不可知，而锁文件存在的意义正是不让它不可知。

`thesis.toml` 和 `thesis.lock` 对同一个依赖说的不一样时，也拒绝（`T0469`）。

### `thesis api-diff <旧> <新>`

```
$ thesis api-diff ../v1 ../v2
added     pub fn abs(n: Int) -> Int
changed   pub fn half(n: Float) -> Int
          旧  pub fn half(n: Int) -> Int
example   旧版本的一条例子在新版本上不通过：half(9) => 4
          实际 5
          intent 把整数折半，向下取整
removed   pub fn twice(n: Int) -> Int

破坏性 3 处，非破坏性 1 处
```

**四种情形 → 结论**：

| 情形 | 结论 | 靠什么判 |
|---|---|---|
| 只加函数 | 不破坏 | 签名表里多了键 |
| 改签名 | **破坏** | 同名键的签名文本不同 |
| 改行为但签名不变 | **破坏** | 旧版本的 example 在新版本上跑不过 |
| 删函数 | **破坏** | 旧签名表里有、新签名表里没有 |

**什么是「公开签名」**（`pub fn` 的完整签名）：

```text
pub fn name<T: Trait>(参数名: 类型 …, …) -> 返回类型
```

形参**名字**不算签名（调用点是位置实参，改名不影响任何调用）；默认值只算
「有没有」；`intent` 和 `example` **不是**签名的一部分（它们是规格，不是形状 ——
改了错字不该算破坏性变更）。`pub` 一个都没有的文件按旧约定**全部导出**
——**加第一个 `pub` 就切换成「只导出 pub 的」**，其余名字立刻不可见。给一个全导出模块补 API 时要么继续不写 `pub`，要么把要导出的全部标上；只标新加的那一个会让所有老调用方编译失败（`examples/tabular.ths` 踩过）。
（LANGUAGE.md §3.5）。

**「旧 example 在新版本上跑」怎么跑**：把旧版本的每一条 `example` 按函数名插进
新版本入口里同名函数的 `intent` 后面（`example` 的语法要求它调用自己所在的函数，
`T0306`），合成一份临时入口跑一遍。签名变了导致旧例子编译不过时，结论落在
「改签名」那一类里，不重复报一次。

机器读（`--format=json`，一行一个对象）：

```json
{"schema_version":1,"kind":"change","change":"added","symbol":"abs","signature":"pub fn abs(n: Int) -> Int"}
{"schema_version":1,"kind":"example","function":"half","call":"half(9)","expected":"4","actual":"5","status":"fail","intent":"把整数折半，向下取整"}
{"schema_version":1,"kind":"summary","breaking":1,"compatible":1,"examples_rerun":4}
```

**退出码**：有破坏性变更 → `1`；没有 → `0`。CI 里一行就够，不需要解析输出。
没有 clang 时跳过「重跑旧 example」那一半，并在输出里明说。

### `thesis docs [<包路径>] [--output-format=markdown|html] [--out <文件>]`

```
$ thesis docs --out API.md
```

由**公开函数的 `intent` 和 `example`** 生成包页面 —— 不需要另写文档：

```markdown
# github.com/kxpw/textkit

edition 2027 · version 0.1.0

## pub fn half(n: Int) -> Int

把整数折半，向下取整

    example half(9) => 4
```

（上面那一段是 `thesis docs` 输出的**样子**；真正生成出来的 example 写在
` ```thesis ` 代码块里，那样它自己也能被 `check` 跑。）

每个公开 `fn` 一节（签名 + intent + example），每个公开 `enum` 一行（变体表），
每个公开 `const` 一行。顺序按源码出现顺序。**没有 intent 的函数会写一行
「（没有 intent）」** —— 页面上留一个看得见的洞，比悄悄少一段好。

格式选项叫 `--output-format` 而不是 `--format`：后者是**诊断**的渲染格式
（`--format=human|short|json`），两个东西共用一个名字迟早出岔。

## 4. 缓存：`.thesis/packages/<hash>/`

- 目录名 = 内容哈希（去掉 `sha256:`）。**有没有命中，`exists()` 一次就答完。**
- 里面是依赖的**包根目录内容**：没有 `.git`、没有 `.thesis`、没有 `thesis.lock`。
- 只在项目内，不做用户级全局缓存：把项目目录拷到另一台机器上就能构建，
  而 `--offline` 的语义就是「这个目录里有东西」。全局缓存会让「离线能过」
  变成「我机器上碰巧有」，不可复现。
- 删掉 `.thesis/` 不会丢任何信息 —— 重新 `fetch` 会按锁文件再取一遍，取到的
  字节和上一次**逐字节相同**（这就是内容哈希的意义）。

## 5. 内容哈希算什么

```text
hash = "sha256:" + sha256(MANIFEST)

MANIFEST = 每个文件一条，按相对路径的字节序：
    相对路径（"/" 分隔，UTF-8）  '\0'
    规范化后的内容大小（十进制） '\0'
    规范化后的内容              '\0'
```

规范化只做一件事：**行尾统一成 `\n`**，而且**只对文本文件**（含 NUL 字节的按
二进制处理，一个字节都不动）。判定依据是内容里有没有 NUL，不看扩展名。

**不算**：`.git/`、`.thesis/`、`thesis.lock`、`build/`、`node_modules/`。

所以：

- 同一个提交在 Windows（`core.autocrlf=true`，检出来是 CRLF）和 Linux（LF）上
  算出的哈希**相同** —— 行尾在算的时候归一了。
- 目录枚举顺序不同、绝对路径不同，都不影响结果。
- 改任何一个字节（文本的话，改的不是纯行尾差异），哈希就变。

## 6. 诊断码

| 码 | 什么时候 |
|---|---|
| `T0468` `ManifestField` | `thesis.toml` 的字段不合法（edition 多取值、缺 rev/hash、未知键…），或手写了 `registry`（只有 `thesis add --registry` 消费它） |
| `T0469` `LockFileInvalid` | `thesis.lock` 读不懂、版本不对、或者和 `thesis.toml` 说的不一样 |
| `T0470` `HashMismatch` | 取到的源码（或缓存里的）与锁文件里的哈希不符 —— **拒绝**，不是警告 |
| `T0471` `OfflineCacheMiss` | `--offline` 且缓存里没有这个依赖 |
| `T0472` `GitUnavailable` | 取不到 git 依赖（地址错、没网络、私有仓库没凭据…） |

`thesis explain T0470` 看某一条的完整说明。

## 7. 从零走一遍

```bash
# 1. 造一个库
mkdir jsonkit && cd jsonkit
mkdir src
cat > thesis.toml <<'EOF'
[package]
name = "github.com/you/jsonkit"
edition = "2027"
EOF
cat > src/main.ths <<'EOF'
pub fn half(n: Int) -> Int
  intent "把整数折半，向下取整"
  example half(9) => 4
  otherwise → n / 2
EOF
git init && git add -A && git commit -m init

# 2. 用它
mkdir ../app && cd ../app
mkdir src
cat > thesis.toml <<'EOF'
[package]
name = "github.com/you/app"
edition = "2027"
EOF
echo 'fn main() -> Unit
  otherwise → ()' > src/main.ths
thesis add ../jsonkit        # → thesis.toml / thesis.lock / .thesis/packages/<hash>/
thesis fetch --offline       # 断网也能构建
thesis docs --out API.md     # 库的页面（在 jsonkit 里跑）

# 3. 改库之前先问工具
cd ../jsonkit
# …改点什么…
git commit -am change
cd ../app
thesis api-diff <旧提交> <新提交>   # 退出码 1 = 有破坏性变更
```

## 8. 供应链审计：`thesis audit`

```text
$ thesis audit
root  github.com/you/app  .
  Console  ← fn main(out: Console) -> Unit

直接依赖  jsonkit  (github.com/you/jsonkit · git · .thesis/packages/9c1e…)
  Fs  ← pub fn read_all(fs: Fs) -> Option<Text>

传递依赖  shared  (github.com/you/shared · path · ../shared)
  （没有公开能力）

合计 2 项能力：Console, Fs
```

能力是**形参类型**（[capability-design.md](../specs/capability-design.md) §1），所以一个包的
公开签名里出现了哪些能力形参，就是它**能从外部拿到**的授权。`audit` 从根包出发，把
直接与传递依赖（path 与缓存里的 git 依赖）都列出来；没有能力形参的函数由编译器保证是
纯的，不需要读函数体。

- `<包路径>` 省略时是当前目录；给目录、`thesis.toml` 或 `.ths` 文件都行。
- git 依赖必须已经在 `.thesis/packages/<hash>/` 里（先 `thesis fetch`）；不在缓存里
  就报错，**不会**静默写成「没有能力」。
- 能力顺序固定：`Console`、`Fs`、`Env`、`Clock`、`Net`、`Process`、`Foreign`。
- 退出码：`0` = 审计完成；`1` = 有包读不到 / 编译不过 / 依赖循环。**不因为「有危险
  能力」返回 1** —— 它是一张表，不是门禁。

机器读用 `--format=json`（和 `api-diff` 同一个全局开关）：

```json
{"schema_version":1,"root":{"name":"…","edition":"2027","entry":"src/main.ths","location":".","capabilities":[{"name":"Console","required_by":[{"symbol":"main","signature":"fn main(out: Console) -> Unit"}]}]},"dependencies":[{"key":"jsonkit","name":"…","source":"git","direct":true,"location":".thesis/packages/9c1e…","rev":"3f2a…","hash":"sha256:9c1e…","capabilities":[{"name":"Fs","required_by":[{"symbol":"read_all","signature":"pub fn read_all(fs: Fs) -> Option<Text>"}]}]}],"total_capabilities":["Console","Fs"]}
```

### 升级时的新增能力提示

`thesis add` 更新**同一个依赖**（同一个键、同一个 git 地址）时，会在覆盖缓存之前从
旧 hash 的缓存目录重算旧版本能力，再把新版本和它比一下：

```text
添加  dep
  git  …
  rev  …
  hash …
  写进 thesis.toml 和 thesis.lock；源码在 .thesis/packages/…

能力变化  dep：新增能力（提示，不阻断）
  Net  ← pub fn fetch(net: Net) -> Result<Text, Text>
```

- **不阻断**：`add` 仍然成功，退出码 `0`。看不看新增的授权是人的决定。
- 没有新增时写「能力集合：没有新增（旧：…；新：…）」，不出现「新增能力」。
- 旧版本不在缓存里（或缓存被改过、旧版本编译不过）时写
  「无法比较旧版本能力：…（不阻断）」——**明确说无法比较**，不静默当成没有变化。
- 只比较被更新的那个依赖**自己的**公开面；整张图用 `thesis audit` 看。
- 本地 path 依赖不经 `add`，没有这个提示。

设计决定与理由在 [specs/supply-chain-design.md](../specs/supply-chain-design.md)。

## 9. 已知不做

版本求解、注册表索引、私有认证、镜像/代理、`edition` 的多取值迁移、
用户级全局缓存。每一条的理由在
[设计稿 §8](../specs/package-manager-design.md)。
