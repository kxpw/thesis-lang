# 远程注册表：索引格式与 `thesis add --registry`

> 状态（2026-12-03）：**本包已落地**。前一份设计稿
> [package-manager-design.md](package-manager-design.md) §8 把「注册表索引」明确划为
> 不做；本文档推翻那一条，并说明代价。验收见本文 §7。
>
> 格式照 [const-design.md](../const-design.md)：要解决的问题 → 候选方案 → 选了哪个
> → 已知不做 → 过 ROADMAP §4 两问。

---

## 0. 这一包要解决的问题

`thesis.toml` 已经能写三种依赖（[§1.2](package-manager-design.md)）：

```toml
shared = "../shared"                                   # 形态 A：路径
json   = { git = "…", rev = "…", hash = "sha256:…" }   # 形态 B：git + 钉死提交
text   = { registry = "github.com/kxpw/textkit", version = "1.2.0" }   # 形态 C：报 T0468
```

形态 C 认得、存得住、然后硬报错。它缺的**只有一件事**：给定一个名字，怎么知道
「`1.2.0` 对应哪个 git 地址、哪个提交、哪个哈希」。

答案是**索引**。这一包做索引的取法与使用，不做服务器。

### 0.1 为什么现在做

ROADMAP §1.2 判据 3（生态）要求「20 项日常清单每一项都有在维护的包」。没有注册表，
一个包被发现的唯一方式是作者之间互相传 URL —— 那不是生态，那是熟人网络。

### 0.2 为什么不做求解器

这是本包最重要的一个决定，写在前面：

**注册表提供版本，不提供多重版本。** 一个包名在一个项目里只有一个版本，由
`thesis add --registry` 写进 `thesis.lock` 时确定。要换版本就重新 `add`。

理由见 §3.3。代价在 §6。

---

## 1. 索引格式

注册表就是一个**静态文件**，HTTP GET 拿到一段 JSON：

```text
GET https://registry.thesis.dev/github.com/kxpw/textkit
→ 200 application/json
```

```json
{
  "name": "github.com/kxpw/textkit",
  "versions": {
    "1.0.0": { "git": "https://github.com/kxpw/thesis-textkit", "rev": "3f2a1c0e5b7d9f2a4c6e8b0d2f4a6c8e0b2d4f6a", "hash": "sha256:9c1e2a3f…" },
    "1.2.0": { "git": "https://github.com/kxpw/thesis-textkit", "rev": "8b1d0c2e4f6a8b0d2e4f6a8c0b2d4f6a8c0b2d4e", "hash": "sha256:1a2b3c4d…" }
  }
}
```

**三条硬规则：**

1. **每个版本都带 `rev` 与 `hash`。** 索引不给分支、不给 tag、不给「最新」。
   理由和形态 B 完全相同（[§2](package-manager-design.md)）：写进锁文件的必须是
   钉死的提交，否则「同一份锁文件在三个平台取到相同字节」这条验收就假了。
2. **`versions` 的键必须是可解析的版本号。** 解析不了的键被**跳过并计数**，
   不是整个索引失败 —— 一个坏 tag 不该让整个包不可用。
3. **`git` 可以省略。** 省略时用索引地址本身对应的仓库约定（§1.1）。

### 1.1 为什么 `git` 允许省略

一个在 GitHub 上托管的包，索引地址 `registry.thesis.dev/github.com/kxpw/textkit`
已经说明了仓库位置。要求作者把同一个 URL 再写一遍，只会产生不一致的机会。

省略时的约定：`https://<索引地址去掉 registry 主机>/<包名>`，也就是
`https://github.com/kxpw/textkit`。这条约定是**可覆盖的**：写了 `git` 就用写的。

### 1.2 为什么是 JSON 而不是 TOML

`thesis.toml` 之所以是 TOML，是因为它人手写、一行一个依赖（[§1.3](package-manager-design.md)）。
索引没有人手写，它由 `thesis publish`（后续）生成，所以选**解析器已经存在**的那种：
JSON 的解析与编码在 `cpp/runtime/json.cpp` 里，`derive Json` 在语言层也能用。

不选 TOML 的另一个理由：TOML 的 inline table 表达「版本号 → 对象」这种映射需要
把版本号当键，而版本号里有 `.` —— 在 TOML 里那是分隔键的路径分隔符。JSON 没有
这个问题。

---

## 2. 索引地址的解析

`dependencies.<键>.registry` 的值是**包全名**，不是 URL：

```toml
text = { registry = "github.com/kxpw/textkit", version = "^1.2" }
```

| 形状 | 解析成 |
|---|---|
| `github.com/kxpw/textkit` | `<默认注册表>/github.com/kxpw/textkit` |
| `https://reg.example/pkg` | 原样使用（自带协议头 = 自己指定索引） |

**默认注册表**由环境变量 `THESIS_REGISTRY` 覆盖，缺省是 `https://registry.thesis.dev`。

为什么允许全 URL：内网镜像、本地 `file://`、测试用的临时服务都需要它。这也是
**唯一**让本机可测的通道 —— 测试里起一个只读 HTTP 服务，或者指向一个 `file://` 索引。

### 2.1 `file://` 是一等公民

索引协议只有「取一段 JSON」这一件事，所以 `file://` 与 `https://` 走同一条路，
没有任何分支。这条让**离线开发**与**测试**都不需要网络：

```toml
text = { registry = "file:///srv/thesis-index/textkit.json", version = "^1.2" }
```

---

## 3. 选择哪个版本

### 3.1 复用 `semver.h`

区间语法、比较、`highestSatisfying` 都是现成的
（[semver.h](../cpp/src/thesis/semver.h)，本轮补了 173 行测试）。
`thesis add --version '^1.2'` 已经在 git tags 上做同一件事，本包只把候选集
从「tags」换成「索引的 `versions` 键」。

### 3.2 选择是确定性的

同一份索引 + 同一个区间 → 同一个版本。没有「优先选已缓存的那个」，没有
「优先选最新的」。理由与 `thesis fetch` 不带 `--offline` 回退相同：
让「这次构建用了什么」保持可知。

### 3.3 不做多重版本

设计稿 §8 原先写的是「菱形依赖里两个包要求不同版本时，只有两份都装、看谁先撞名字
这一种可能」。本包把这个情况**变成错误**，而不是变成一个机制：

```text
$ thesis add --registry github.com/x/a
错误：a 需要 textkit ^1.0，b 需要 textkit ^2.0
hint: 两个区间没有交集；升级其中一个依赖，或者等它们兼容
```

理由：两份都装会让「同一个名字」在同一个程序里指向两份源码，而这条语言没有
模块前缀隔离同一包名的两个版本（`$mN$` 前缀是**导入顺序**决定的，不是版本决定的）。
假装支持会在第一次运行时炸，且炸的地方离原因很远。

**代价**：一个包暂时无法同时依赖某库的 1.x 与 2.x。这条写进 §6，不藏。

---

## 4. 取件：复用 git 那条路

索引给出 `git` + `rev` + `hash` 之后，**后面的事一个字节都不变**：

1. `resolveGitRev` 把 `rev` 验成完整提交号（索引里的应该已经是，但验一遍）。
2. `fetchGitVerifyOnly` 取内容。
3. 算出的内容哈希必须**等于索引给的 `hash`**。不等就报错，不降级、不警告后继续。

第 3 条是本包的信任边界：索引是**不可信输入**（可能被镜像改过、可能是别人的服务）。
哈希是作者对自己那份字节的承诺，`thesis` 只负责核对。核对失败时：

```text
错误：github.com/kxpw/textkit 1.2.0 的内容哈希不符
      索引说 sha256:1a2b…，取到的是 sha256:9c1e…
hint: 索引和仓库不一致；换一个镜像（THESIS_REGISTRY），或者用 --rev 直接钉提交
```

---

## 5. `thesis add --registry` 的用法

```bash
thesis add --registry github.com/kxpw/textkit --version '^1.2'
```

写进 `thesis.toml` 的是**钉死的形式**，不是区间：

```toml
[dependencies]
textkit = { git = "https://github.com/kxpw/thesis-textkit", rev = "8b1d0c2e…", hash = "sha256:1a2b…" }
```

**为什么写回的是形态 B 而不是形态 C**：

* 形态 C 的「哪个版本」依赖索引的**当时内容**。索引变一次，同一个 `thesis.toml`
  就指向不同的字节 —— 而 `thesis.toml` 是进版本库的。
* 形态 B 已经能表达同一件事，且不需要网络就能 `fetch`。
* 于是「注册表」退化成**发现机制**，不是构建时的依赖来源。这与 npm 的
  `package-lock.json` 同一个思路，也让离线构建天然成立（验收③）。

代价：`thesis.toml` 里看不出「这是从注册表加的」。这是有意的 —— 依赖的来源是
git，注册表只是找到它的方式之一。

---

## 6. 已知不做

- **注册表服务端。** 本包只写客户端。服务端是 ROADMAP 阶段 6 的出口（「注册表服务端
  用 thesis 写」），归那一包。本包的测试用 `file://` 索引和临时 HTTP 服务。
- **多重版本 / 求解 / 回溯。** 见 §3.3。菱形冲突是错误，不是机制。
- **发布。** 没有 `thesis publish`。索引由作者手写或由 CI 生成 —— 格式在 §1，够用。
- **认证 / 私有注册表 / token。** 与 git 那条路一致：认证归传输层（git 凭据、
  `http_proxy`），`thesis` 不处理。
- **索引缓存。** 每次 `add --registry` 都取一次。理由同 §3.2：让「这次用了什么」可知。
  `fetch` 完全不走注册表，所以构建不受影响。
- **语义化版本之外的形式。** `versions` 的键必须能被 `parseSemVer` 接受；
  预发布键会被 `highestSatisfying` 跳过（这是 `semver.h` 已有的决定，不改）。
- **`registry` 与 `path`/`git` 同时出现。** 仍按「三选一」报错（已有规则）。

---

## 7. 验收

1. **索引解析**：三条硬规则逐条有用例 —— 缺 `rev`/`hash` 被拒、坏版本键被跳过并计数、
   `git` 省略时按 §1.1 推导。
2. **版本选择**：`^1.2` 在 `{1.0.0, 1.2.0, 1.10.0, 2.0.0}` 里选 `1.10.0`；
   没有满足时报错并列出索引里有的版本。
3. **哈希核对**：索引给的 `hash` 与取到的内容不符时**拒绝**，错误信息同时给出两个哈希。
4. **写回形态**：`add --registry` 写进 `thesis.toml` 的是形态 B（`git` + `rev` + `hash`），
   不是形态 C；`thesis fetch` 之后不需要网络。
5. **离线**：`file://` 索引不碰网络；`https://` 索引在 `--offline` 下明确报错。

---

## 8. 过 ROADMAP §4 的两问

**问一：这个决定让哪一类程序写不出来了？**
同时依赖同一个库的两个不兼容版本的程序（§3.3）。这类程序本来就该先解决依赖冲突，
而不是在语言里给它一个「两个同名包」的逃生口。

**问二：这个决定在两年后还改得动吗？**
索引格式改得动（它是外部文件，不是语言的一部分）；「写回形态 B」改得动
（`thesis.toml` 里就是 git 依赖，换成别的来源是另一包）；**「不做多重版本」改不动**
—— 它一旦要支持，就要先给语言加「同名包按版本区分」的语义，那是语言层的事，
不是包管理器的事。所以这条**现在就要写下来**，而不是等有需求时临时决定。
