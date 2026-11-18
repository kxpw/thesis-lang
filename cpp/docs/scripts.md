# 单文件脚本：`#!dep` 头、`thesis run`、`thesis scripts`

> 设计决定与理由在 [specs/single-file-script-design.md](../../specs/single-file-script-design.md)；
> 验收记录在 [specs/verifications/PHASE-7.2.md](../../specs/verifications/PHASE-7.2.md)。
> 这一页只讲**怎么写、怎么用**。

## 1. 一个脚本就是一个 `.ths` 文件

```thesis-sketch
#!dep https://github.com/kxpw/thesis-textkit rev=3f2a1c0e5b7d9f2a4c6e8b0d2f4a6c8e0b2d4f6a hash=sha256:08bc0fa5e0fe299794f35c5f726f326e34bbb7c1174c982162c8c82f9a312042

fn main(out: Console) -> Unit
  intent "算一下：half(9) + triple(4)。"
  otherwise → println(out, text_from_int(half(9) + triple(4)))
```

```
$ thesis run tool.ths
16
```

一条命令。没有 `thesis.toml`，没有 `thesis.lock`，没有 `src/` 目录。

**脚本不是第二种程序形态。** 它仍然是「`main` 加函数」——`#!dep` 是**注释**，
词法层对 `#` 的处理就是「吃到行尾」，所以这门语言的文法一个字节都没改。
没有顶层语句，也没有「脚本专用的写法」。

## 2. `#!dep` 的确切形状

```text
#!dep <git 地址> rev=<40 位小写十六进制> hash=sha256:<64 位小写十六进制> [as <键名>]
```

| 字段 | 必填 | 说明 |
|---|---|---|
| git 地址 | 是 | `https://…`、`file:///…`、或者一个本地路径（`/` 分隔）。**不能有空格**（空格是字段分隔符） |
| `rev=` | 是 | 40 位**小写**十六进制提交号。分支名和 tag 不行 —— 它们会动，而依赖必须钉死 |
| `hash=` | 是 | `sha256:` + 64 位小写十六进制。内容哈希的口径和包一样（[packages.md](packages.md) §5） |
| `as <键名>` | 否 | 两个依赖的地址最后一段同名时用来区分（见 §5） |

**一行一条，字段之间一个空格。** 没有引号、没有续行、没有多行。

### 2.1 「文件头部」到哪为止

从**第一行**起，到第一个「不是注释、也不是空行」的行为止：

```thesis-sketch
# 用一个库
#
#!dep https://e.com/a/textkit rev=… hash=…     ← 第 3 行，还在头部
# 这一行也还是注释                                ← 还在头部

fn main(out: Console) -> Unit                     ← 头部到这里结束
  intent "…"
  otherwise → println(out, text_from_int(half(9)))

#!dep https://e.com/b/other rev=… hash=…          ← 报 T0473：不在文件头部
```

依赖写在 `fn` 之后报 `T0473`，**不是**静默忽略。理由很直白：一份脚本的依赖清单
得能一眼看完。允许散落，读者就得扫全文才能回答「这个脚本用了什么」。

### 2.2 `rev` 和 `hash` 从哪来

**脚本头没有生成器** —— `thesis add` 不会改写你的源码（见 §6）。所以这两个值是
**作者抄进去的**：

```bash
# 1. 随便找一个项目目录（或者临时建一个）
mkdir /tmp/probe && cd /tmp/probe
mkdir src && printf '[package]\nname = "probe"\n' > thesis.toml
printf 'fn main(out: Console) -> Unit\n  intent "探针。"\n  otherwise → ()\n' > src/main.ths

# 2. 让它把 rev 和 hash 算出来
thesis add https://github.com/kxpw/thesis-textkit
# 添加  thesis-textkit
#   git  https://github.com/kxpw/thesis-textkit
#   rev  3f2a1c0e5b7d9f2a4c6e8b0d2f4a6c8e0b2d4f6a
#   hash sha256:08bc0fa5e0fe299794f35c5f726f326e34bbb7c1174c982162c8c82f9a312042

# 3. 抄进脚本头
```

两个值都必填，因为**校验只能留在声明里**：包有 `thesis add` 回写，脚本没有。

## 3. `thesis run` 干的三件事

```
$ thesis scripts tool.ths          # 先看依赖在不在（便宜、不联网）
ok    tool.ths
      缓存  thesis-textkit  3f2a1c0e5b7d…
            https://github.com/kxpw/thesis-textkit
            sha256:9c1e2a3f…

1 个脚本：依赖都在缓存里

$ thesis run tool.ths              # 再跑（需要 LLVM）
16
```

`run` 的顺序：

1. 读文件的头部区 → 依赖清单（形状不对报 `T0473`）；
2. 每条依赖在 `.thesis/packages/<hash>/` 里找：
   - **命中** → 重新算一遍内容哈希核对（`T0470`），用；
   - **没命中** → `git clone` + `checkout --detach <rev>`，在临时目录算哈希、
     和声明核对，**通过了才落进缓存**；
3. 把每个依赖当包加载（它的 `src/main.ths`），公开名字直接进脚本的名字表；
4. 编译脚本、跑 `main`。

**第二次运行不联网。** 靠的是第 2 步的「缓存目录存在」+「重算的哈希和声明一致」，
不是「记得上次用过」。判据和 4.2 的 `thesis fetch` 是同一句话，只是「声明从哪来」
从锁文件换成了脚本头。

## 4. `--offline`

```bash
$ thesis run --offline tool.ths    # 只用磁盘上已有的东西
16

$ thesis run --offline new.ths     # 缓存里没有 → T0471
error[T0471]: 离线，且缓存里没有脚本声明的依赖 textkit
```

`--offline` 的语义和 4.2 完全一样：**没命中就报错，不会偷偷联网**。回退会让
「这次运行到底用了哪些字节」变得不可知。

`--offline` 写在**文件之前**——文件之后的参数要原样交给被构建的程序（ROADMAP 2.2）。
`check` 和 `scripts` 也认 `--offline`，位置不限。

## 5. 依赖的名字怎么用

**不用写 `import`。** 依赖的公开名字直接出现在脚本的顶层：

```thesis-sketch
#!dep https://e.com/a/textkit rev=… hash=…

fn main(out: Console) -> Unit
  intent "直接用依赖里的 half。"
  otherwise → println(out, text_from_int(half(9)))
```

这和 `thesis.toml` 项目的本地依赖完全一致（`cpp/fixtures/packages/app` 里的
`alpha_value()` 也是直接可调）。两套形状要是连这件事都不一样，「脚本也是
`main` 加函数」就只对了一半：同一段程序搬进目录还得补导入。

「公开」的定义和包一致：**有 `pub` 就只导出 `pub` 的那几个**，一个 `pub` 都没有
就按旧约定全部导出（[LANGUAGE.md](../../LANGUAGE.md) §3.5）。

### 5.1 `as` 是干什么的

它**不是**导入别名。两件事：

1. **撞键。** 两个依赖的地址最后一段同名时，推出来的键会撞（`T0473`）。
   给其中一个写 `as` 就能共存：
   ```thesis-sketch
   #!dep https://e.com/a/jsonkit rev=… hash=…
   #!dep https://e.com/b/jsonkit rev=… hash=… as jsonkit2
   ```
2. **看得见的身份。** 键名出现在诊断、`thesis scripts` 的输出、缓存未命中的提示里。
   「`jsonkit` 不在缓存里」比「`sha256:9c1e…` 不在缓存里」有用得多。

两个依赖导出了**同名函数**时，报的还是重复定义（`T0301`）—— 那确实是两份源码
在抢一个名字。这一版不提供 `jsonkit.half` 这种限定名。

## 6. `thesis add` 不会改写脚本

```bash
$ thesis add https://github.com/kxpw/thesis-textkit
添加  thesis-textkit
  …
  写进 thesis.toml 和 thesis.lock；源码在 .thesis/packages/9c1e2a3f…
```

它写 `thesis.toml` 和 `thesis.lock`（那是工具的账本），**不碰 `.ths`**（那是你的源码）。
一个会自动重写源码的工具，在 diff 里制造的是「我不记得我改过这里」。

所以脚本头的 `rev` / `hash` 是**作者抄进去的**（§2.2）。这也解释了为什么它们必填。

## 7. 缓存：`.thesis/packages/<hash>/`

- **位置**：从脚本所在目录往上找第一个已有的 `.thesis`（最多 64 层）；找不到就在
  脚本旁边建一个。所以 `tools/gen.ths` 里的脚本会用**项目根**那一份缓存 ——
  同一个依赖只存一份。
- **目录名** = 内容哈希去掉 `sha256:` 前缀。有没有命中，问一次目录在不在就答完。
- **里面是依赖的包根内容**：没有 `.git`、没有 `.thesis`、没有 `thesis.lock`。
- **命中也要重新算哈希。** 缓存目录被人动过、磁盘坏了，只有这一步能发现；
  不符就是 `T0470`（**拒绝**，不是警告）。
- 删掉 `.thesis/` 不会丢任何信息：重新跑一次 `thesis run`，取到的字节和上一次
  逐字节相同（这就是内容哈希的意义）。

## 8. `thesis scripts`

```bash
$ thesis scripts tool.ths
ok    tool.ths
      缓存  textkit  3f2a1c0e5b7d…
            https://github.com/kxpw/thesis-textkit
            sha256:9c1e2a3f…

1 个脚本：依赖都在缓存里

$ thesis scripts examples/        # 目录也行；没有 #!dep 的文件直接跳过
没有脚本头依赖
```

**只读头部**：不编译、不取件、不联网。所以 `--offline` 在这里没有意义 ——
给了会报错，不静默忽略。

它值得单独存在：`run` 会顺带把整份程序编一遍，而「我的依赖取到了吗」是一个便宜
得多的问题。CI 里它是 `run` 之前的一步；出问题时它区分「依赖没取到」和
「代码编不过」。

**缺失不算失败**（退出码 0）：它是查询，不是校验。要失败就用 `run --offline`。

## 9. 诊断码

| 码 | 什么时候 |
|---|---|
| `T0473` `ScriptDependency` | `#!dep` 行的形状不对：缺 `rev` / `hash`、值不合形状、未知键、键重复、地址为空、`as` 的键名不合法、`#!dep` 出现在头部区之后、用了这一版不做的 `registry` |
| `T0474` `ScriptDependencyMissing` | 声明的依赖取到了（或缓存里有），但那个目录不是一个可用的包 —— 没有 `src/main.ths` |
| `T0470` `HashMismatch` | 取到的（或缓存里的）字节和声明的哈希不符 —— **拒绝**。4.2 的码，脚本复用 |
| `T0471` `OfflineCacheMiss` | `--offline` 且缓存里没有。4.2 的码，脚本复用 |
| `T0472` `GitUnavailable` | git 那一侧取不到（地址错、没网络、没凭据）。4.2 的码，脚本复用 |

`T0474` 和它的邻居分工：`T0472` 是「git 取不到」，`T0470` 是「取到了但不是那串字节」，
`T0474` 是「取到了、字节也对，但它不是这个脚本要的那个包」。三者指向的排查方向不同。

`thesis explain T0473` 看某一条的完整说明。

## 10. 已知不做

| 不做 | 为什么 |
|---|---|
| **shebang 执行**（`./tool.ths`） | 操作系统的事，不是语言的事：Windows 没有 shebang。而且它会诱导出「脚本可以没有 `main`」的期待 |
| **多文件脚本** | 同目录的 `import ./helpers` 已经能做。松散的「几个 `.ths` 兄弟文件」不再是单文件 —— 那种情况写一个 `thesis.toml` 目录才是对的形状 |
| **版本求解** | 4.2 就没有。两条依赖要同一个包的两个提交时，工具不裁决（键撞了报 `T0473`） |
| **注册表形态**（`#!dep name version`） | 写 `registry=` 报 `T0473` 明说不在这一版 |
| **路径依赖**（`#!dep ../lib`） | 单文件里没有可复现的内容身份。共享代码用 `thesis.toml` + `path` 依赖 |
| **`thesis add` 回写脚本** | §6 |
| **锁文件** | 脚本头本身就是锁 —— `rev` 和 `hash` 都在里面，再加一层就是把同一个事实写两遍 |
| **依赖自己的 `thesis.toml` 依赖** | 被脚本引用的库如果自己还有 `thesis.toml` 依赖，**那部分不会被取**。见设计稿 §7 |

完整的理由在[设计稿](../../specs/single-file-script-design.md)。
