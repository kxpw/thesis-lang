# 3.3 语言服务器设计稿

工作包 3.3 要求：**诊断、悬停显示 `intent` 和 example、跳转、格式化；接进现有的 VS Code 扩展。**

这份稿子先定形状，再落代码。写法照 [const-design.md](../const-design.md)：先说清"为什么是这样"，再说"怎么做"，最后列出**明确不做**的部分。

---

## 0. 开工前的实测（先量，再设计）

三个数字决定了这份设计能有多简单：

| 事实 | 实测 | 对设计的影响 |
|---|---|---|
| `Expr` 有 `line`，**没有 `col`** | `ast.h`：`struct Expr { ExprKind kind; size_t line; … }` | 悬停/跳转不能靠 AST 定光标位置。见 §2.1 |
| `Token` 有 `line` **和** `col` | `lexer.h`：`struct Token { … size_t line; size_t col; }` | 光标定位走词法层——它本来就够 |
| 坏输入时 `parse` 抛 `ThesisError`，**不给 AST** | `parser.h`：`Program parse(…)` 是 `throw` 风格 | 边打字边要诊断，就不能只有"全对才给结果"。见 §2.3 |

**结论**：LSP 的大部分功能可以在**现有接口之上**实现，只有一处需要新东西——"解析失败也要能定位光标"。这是 §2.3 的全部内容。

---

## 1. 形状：独立可执行文件，不进 `thesis` 主命令

```
thesis-lsp  --stdio
```

**理由**：

1. `thesis` 的每个子命令都是"跑一次就退出"的批处理形状；LSP 是常驻、双向、无限循环。塞进去会让 `stripFlags`／`kUsage`／退出码约定全部变味。
2. 编辑器启动 LSP 时只认一条命令串。独立二进制让 `"command": "thesis-lsp"` 就是全部配置，不需要 `thesis lsp` 这种"命令里套协议"的写法。
3. 3.3 的验收是"接进现有的 VS Code 扩展"。扩展要能声明自己的依赖，独立二进制最好说清。

**传输**：只做 `--stdio`。LSP 的 `Content-Length` 帧头在 stdio 上最稳（没有端口、没有鉴权、进程生命周期跟着编辑器）。TCP／socket 传输明确不做。

> **落地后回填（Windows 上两个必须做对的细节，都不是"代码风格"问题）**：
>
> 1. **stdin／stdout 必须切二进制模式**（`_setmode(_fileno(stdin), _O_BINARY)`）。不切就有两个方向各错一次：写方向文本模式把每个 `\n` 变成 `\r\n`，帧头成了 `\r\r\n\r\r\n`，而 `Content-Length` 数的是字节数，报文体也偷偷变长；读方向 `\r\n` 被融合成 `\n`，`fread` 拿到的比声明的少，读帧永久卡住。**实测**：不切时 `od -c` 直接看到 `C o n t e n t - L e n g t h :   2 3 3 \r \r \n \r \r \n`。
> 2. **必须跑在大栈线程上**（`src/lsp/bigstack.h`，默认 16 MiB）。前端流水线是递归的，Windows 主线程只有 1 MB 栈，深一点的文档会让语言服务器**无声退出**——编辑器那侧只看到"服务器不见了"，没有任何线索。`thesis` 主命令早就这么做了（`cli.cpp` 的 `runWithBigStack`），LSP 不能例外。

**构建**：新增 CMake target `thesis-lsp`，源文件独立在 `src/lsp/`。它链接 `thesis_lib`——**复用**词法／语法／检查／格式化，不复制一遍编译器。

---

## 2. 四个功能怎么做

### 2.1 光标定位：从 token 流找，不从 AST 找

`Expr` 只有行号。要给悬停和跳转做精确点名，需要"光标落在哪个标识符上"。

**做法**：拿到文档全文 → `tokenize` → 在 token 流里找**包含光标的那个 `Token`**。token 有 `line`/`col`，长度取 `strValue.size()`（关键字／标识符）或按字面量原样扫。

**为什么不给 AST 加 `col`**：AST 有 ±2500 行的 `ast.h` 和 5000 行的 `parser*/types*`，每个节点加列号要动所有构造点，而且 `col` 只在 LSP 里有第二个消费者（第一个是诊断，走的是 `ThesisError`）。为一个消费者改全部节点的形状，不划算。**token 流已经带着位置，且它是编译器的第一个阶段**——LSP 用它，零成本。

**代价（诚实记）**：token 流没有语义。`x` 是参数、局部 `let` 还是函数名，token 不知道。所以：

- **悬停**要知道"这个标识符对应哪个声明"——需要按名字去 AST 里查（§2.2）。
- **跳转**要知道"这个引用指向哪个定义"——同上。

这两件事靠"名字 + 作用域"做，不做真正的名字解析。理由见 §2.2。

### 2.2 悬停与跳转：按名字查声明，不做完整名字解析

**悬停**：光标所在标识符 → 在 `Program.decls` 里找同名声明：

- 是 `fn` → 显示签名 + `intent` 原文 + 每个 `example` 的源码形式（`formatExpr`）。
- 是 `enum` → 显示变体表。
- 是 `trait` / `impl` → 显示方法签名。
- 是局部 `let` / 参数 → 显示推断出的类型（如果 `check` 过了）。

**跳转**：同一套查找，返回声明的 `line`。列取该行内第一次出现这个名字的位置（token 流里找）。

**为什么不建符号表**：完整名字解析要处理遮蔽、导入别名、泛型实例化——那是 `types*.cpp` 已经做过一遍的事，在 LSP 里重做必然和编译器不一致。**两套解析器互相矛盾的编辑器，比没有跳转更坏**。

**范围写死**：只认**同一个文件内**的顶层声明 + 当前函数的参数与局部 `let`。跨文件跳转（`import`）明确不做——真要做必须复用编译器的导入展开，那是 6.8 增量编译的一部分。

### 2.3 诊断：解析失败也要有东西，这是唯一需要新代码的地方

LSP 的 `textDocument/publishDiagnostics` 要在**每次按键之后**给出结果。而现在的 `parse()` 一遇错就 `throw`，拿不到 AST。

**做法（分层，能拿到多少给多少）**：

| 阶段 | 失败时给什么 |
|---|---|
| `tokenize` 成功 | 至少能报词法错误（缩进、tab、非法字符） |
| `parse` 成功 | 语法错误（带 `line`/`col`，正好是 LSP 要的） |
| `check` 成功 | 规则错误 + 警告（含"没有 example"） |

**所以 LSP 对每个文档跑这条链，每层各自 `try/catch`**：

```
tokenize → （catch）只报词法
  ↓
parse    → （catch）报语法
  ↓
check    → （catch）报规则
```

只报**第一层失败**的错误（后面的阶段本来就跑不了）。这是所有 LSP 的常规做法，不需要新接口——`ThesisError` 自带 `line`/`col`/`code`/`hint`，`Warning` 还自带 `fixLine`/`fixCol`/`fixEndCol`/`fixReplacement`（**3.1 的结构化修复字段正好是 LSP 的 `CodeAction`**，这是白拿的）。

**range 怎么算**：`ThesisError` 只有起点 `(line, col)`，没有长度。LSP 的 `range` 需要终点。**取该行从 `col` 到行尾**——这是 LSP 允许的近似（很多实现这么做）。想要精确到 token，可以在 token 流里查该位置那个 token 的宽度；**做，但作为改进项**，因为 `col` 为 0（"不知道位置"）时只能给整行。

**位置编号**：`ThesisError.line`/`col` 从 **1** 起（`error.h` 写明），LSP 从 **0** 起。所有转换集中在一个函数里，不散落。

**列的单位**：`lexer.h` 写明"列号按码点计"。LSP 要的是 **UTF-16 码元**。两者在 BMP 之外（emoji、部分 CJK 扩展）不一致。转换函数按码点扫行文本、累计 UTF-16 长度。这是 `positionAt`／`offsetAt` 那一对，必须写对，否则光标会偏。

### 2.4 格式化：直接复用 `formatSource`

`source_format.h` 的 `formatSource(source, file)` 是纯函数，且 `cmdFormat` 已经断言它幂等。LSP 的 `textDocument/formatting` 就是：

```
formatSource(全文) → 如果和原文不同，返回一个覆盖整个文档的 TextEdit
```

不新增格式化逻辑。`formatSource` 抛错（源码不合法）就返回空编辑——LSP 允许"这次不格式化"。

---

## 3. JSON-RPC 层

**项目里没有 JSON 解析器**（实测：`grep parseJson|JsonValue` 无命中，只有 `ast_json.h` 的**发射**方向）。所以 LSP 需要一个最小的 JSON 读写：

- **读**：够 LSP 用即可——对象、数组、字符串、数字、`true`/`false`/`null`。不需要浮点精度以外的花活。
- **写**：复用 `format.h` 的 `jsonQuote`（已存在，转义规则和 `JSON.stringify` 一致）。

放在 `src/lsp/json.h`／`json.cpp`，**约 300 行**（实际 513 行）。**不**引入第三方库：项目的整个构建只依赖 LLVM，加一个 JSON 库会破坏"单依赖"这个性质，而 LSP 要的 JSON 子集很小。

> **落地后回填（实测踩到的坑）**：最初 `Reader::peek(char)` 顺手把字符也吞了，而调用处又各自 `++pos_`，于是每遇到一个 `}` 就多跳一格。症状极隐蔽——合法报文被报"尾随内容（偏移 13）"，而输入只有 12 字节。这个异常又被 `hover`／`definition` 里的 `catch` 吃掉，表现成**编辑器里永远没有下划线和悬停**，而不是任何报错。
>
> 因此 `cpp/tests/lsp.cpp` 的第一组断言不是四个功能，而是 **JSON 往返回环**：九种值形态各自"解析 → 写出 → 再解析"必须稳定。看和吞是两件事，`peek` 只看、`consume` 才吞。

**协议骨架**（LSP 3.17 的最小实现）：

| 方法 | 回应 |
|---|---|
| `initialize` | capabilities：`textDocumentSync=1`（全量）、`hoverProvider`、`definitionProvider`、`documentFormattingProvider` |
| `initialized` | 无 |
| `textDocument/didOpen`／`didChange`／`didClose` | 存文档 → 重算诊断 → `publishDiagnostics` |
| `textDocument/hover` | §2.2 |
| `textDocument/definition` | §2.2 |
| `textDocument/formatting` | §2.4 |
| `shutdown` / `exit` | 退出循环 |

**不做**（LSP 的其余全部）：补全、重命名、引用查找、代码操作（虽然数据已经有了）、语义高亮、增量同步、多工作区、`workspace/configuration`。这些都不在 3.3 的验收句子里。

---

## 4. 接进 VS Code 扩展

现状（实测）：`editor/vscode/package.json` 有 `"main": "./extension.js"`，但 `"activationEvents": []`，**没有 LSP 客户端**——只有语法高亮。

**要加**：一个最小的 LSP 客户端，`serverOptions` 指向 `thesis-lsp`，只注册 `thesis` 语言的四个 provider。

> **落地后回填（与原稿偏离）**：原稿写的是用 `vscode-languageclient` 包。实际**没用**它，改为手写 `editor/vscode/lib/lsp-client.js`（123 行：`Content-Length` 分帧 + 请求/响应关联 + `spawn`）。
>
> 理由：`vscode-languageclient` 要求用打包器（esbuild/webpack）把依赖塞进 vsix，而这个扩展目前是"拷进去就能跑"的纯 JS，`vsce package --no-dependencies` 直接出包。为了四个功能引一整套打包链，换来的只是替我们写一遍分帧——不划算。
>
> 代价要记住：`vscode-languageclient` 替人踩过的坑，这里得自己踩。所以刻意只做**全量同步**、只做 LSP 3.17 里最小的那一块；不支持的东西安静地不注册，而不是半吊子地实现。

**找不到 `thesis-lsp` 时的行为**：报一次清晰的中文提示（"找不到 thesis-lsp，设置 `thesis.lspPath`"），不静默失败，也**不让扩展激活失败**——语法高亮不受影响。

---

## 5. 验收

3.3 的验收句是"诊断、悬停显示 `intent` 和 example、跳转、格式化；接进现有的 VS Code 扩展"。逐条对应：

| 验收项 | 怎么验 |
|---|---|
| 诊断 | `cpp/tests/lsp.cpp`：喂一段有语法错的文本 → 断言 `publishDiagnostics` 里有正确 `line`/`col`/`message` |
| 悬停显示 `intent` 与 example | 同一测试：喂 `examples/traits.ths` → 悬停 `measured` → 断言响应里含 `intent` 原文和 `example` 行 |
| 跳转 | 同上：光标放在调用处 → 断言 `definition` 指到声明行 |
| 格式化 | 喂一个 `->` 未规范化的文件 → 断言返回的 edit 把 `->` 改成 `→` 且按列对齐 |
| 接进 VS Code | **需要人在装好的 VS Code 里点一遍**。这是外部动作，见 §7 |

`cpp/tests/lsp.cpp` 直接在进程内驱动协议（不经 stdin/stdout），所以能进 CTest。

---

## 6. 分步落地（每步可独立验收）

| 步 | 内容 | 验收 |
|---|---|---|
| 1 | `src/lsp/json.{h,cpp}`：JSON 读 + 复用 `jsonQuote` 写 | 单测往返 |
| 2 | `src/lsp/server.{h,cpp}`：帧解析、`initialize`、文档存储、诊断 | `lsp` 测试的诊断断言 |
| 3 | 悬停 + 跳转（token 定位 + 按名字查声明） | `lsp` 测试对应断言 |
| 4 | 格式化 | 同上 |
| 5 | `editor/vscode/` 加客户端 | 人工 |

**实际落地**（五步全做完）：

| 步 | 文件 | 行数 |
|---|---|---|
| 1 | `src/lsp/json.{h,cpp}` | 80 + 433 |
| 2 | `src/lsp/server.{h,cpp}` + `src/lsp/main.cpp`（帧循环） | 83 + 565 + 155 |
| 2′ | `src/lsp/bigstack.{h,cpp}`（**原稿没有**） | 22 + 66 |
| 3·4 | 同上（悬停/跳转/格式化都在 `server.cpp`） | — |
| 5 | `editor/vscode/lib/lsp-client.js` + `lib/lsp-features.js`（**原稿说用 `vscode-languageclient`，实际没用**） | 123 + 194 |

`cpp/tests/lsp.cpp`（292 行）在进程内驱动 `Server`，不起子进程、不写帧客户端，所以能进 CTest。**帧层因此不在自动测试覆盖内**——`main.cpp` 的分帧与二进制模式是靠上面那条 `od -c` 实测手验的；真出问题时编辑器那侧只会静默失效，这是已知的薄弱点。

`CMakeLists.txt` 是公共文件，5 步里只有第 2 步和最后需要动它（加 target 与 `add_test`），**一次改完**。

---

## 7. 明确不做，以及必须由人完成的部分

**不做**：跨文件跳转与诊断（依赖编译器的导入展开，见 6.8）、补全、重命名、引用查找、语义高亮、增量同步、TCP 传输、trait 对象的动态派发诊断。

**必须由人完成**（AI 无法代替，写在这里以免被当成"已完成"）：

1. **在装好的 VS Code 里实际点一遍**——"接进现有的 VS Code 扩展"这句的字面验收，需要显示器和人。
2. 上面那些"不做"的项如果要改结论，需要重开设计稿。

**已知的近似**（写在这里，免得被当成 bug 反复查）：

- 诊断的 `range` 终点取行尾，不是精确 token 宽度（§2.3）。
- 悬停／跳转按名字查，不做作用域解析。**同名遮蔽时会指向错的那个**——这是选择的代价，不是缺陷。真修它要复用编译器的名字解析。
- 列按 UTF-16 码元转换，但 `ThesisError.col` 是码点。转换函数必须成对使用。
- **帧层没有自动测试**（见 §6 末尾）。`cpp/tests/lsp.cpp` 走进程内 `handle()`，绕过了 `main.cpp` 的 `Content-Length` 读写与二进制模式。这两处的回归只能靠人把 `thesis-lsp` 接到编辑器里才看得到。要补它得另写一个起子进程的集成测试——不在 3.3 范围内，但记在这里，免得下次有人以为"CTest 全绿 = 帧层没问题"。
