# thesis · VS Code 扩展

`.ths` 文件的语法高亮，两层：

| 层 | 文件 | 负责 |
|---|---|---|
| **TextMate 语法** | `syntaxes/thesis.tmLanguage.json` | 关键字、字符串、注释、运算符、箭头、签名里的类型名、`Enum.Variant` |
| **语义高亮** | `lib/thesis-syntax.js` + `extension.js` | 标识符：函数声明/调用、枚举、枚举变体、参数、内建 `println` / `Ok` / `Err` |

第二层不是锦上添花。TextMate 在标识符上是**结构上**无解的：

- `Result` 是类型，`Ok` 是构造器，`Odd` 是枚举变体，`n` 是参数——它们在源码里长得一样；
- 调用 `f(x)` 与变体 `Odd(x)` 字符同形，而 VS Code **不会**把 `(` 作为作用域边界交给文法；
- `when n → …` 与 `otherwise → n` 里的 `n` 是同一个变量，那是作用域问题，不是正则问题。

所以语义层用一份与 `cpp/src/thesis/lexer.cpp` 同构的词法器扫一遍，再收集**本文件**的声明，最后按作用域分类。它不假装知道不认识的东西：既不是内建、也没在本文件声明过的裸名字保持默认颜色。

## 装上

**已经装好的情况**：开发时用 `code --install-extension thesis-lang-0.1.0.vsix --force` 装入本地。
打包产物 `thesis-lang-0.1.0.vsix` 只有 17 KB，零运行时依赖。

从源码装：

```bash
cd editor/vscode
npm install                    # 只为开发期的自测，扩展本身零依赖
npx @vscode/vsce package --no-dependencies
code --install-extension thesis-lang-0.1.0.vsix --force
```

或者调试：用 VS Code 打开 `editor/vscode/`，按 `F5`（仓库里带好了 `.vscode/launch.json`），
会弹出第二个窗口加载扩展，再打开 `samples/rich.ths`。

## 配色

所有作用域都用 `.<language>` 后缀，不依赖任何主题的私有约定：

| 作用域 | 出现在 |
|---|---|
| `keyword.other.intent.thesis` | `intent` |
| `keyword.other.example.thesis` | `example` |
| `keyword.control.when.thesis` / `.otherwise` | 守卫表的两端 |
| `keyword.control.loop.thesis` | `while` / `for` |
| `keyword.control.loop.jump.thesis` | `break` / `continue` |
| `keyword.operator.in.thesis` | `for` 头里的 `in` |
| `keyword.operator.range.thesis` | `for` 头里的 `..` |
| `keyword.operator.arrow.guard.thesis` | `→` |
| `keyword.operator.arrow.example.thesis` | `=>` |
| `keyword.operator.arrow.return.thesis` | 签名里的 `->` |
| `storage.type.function.thesis` / `.enum` | `fn` / `enum` |
| `entity.name.function.thesis` | 函数**声明** |
| `entity.name.function.call.thesis` | `example` 后面那一次调用 |
| `entity.name.type.enum.thesis` | 枚举名 |
| `storage.type.type.thesis` | `Int` `Text` `Bool` `Unit` `Result` `List` 与本文件的类型名 |
| `variable.other.enummember.thesis` | `Sign.Negative` 的 `Negative` |
| `string.quoted.double.intent.thesis` | 单行 `intent "…"`（语义层；三引号见下） |
| `string.quoted.double.thesis` / `.block` | 普通字符串 / 三引号 |
| `comment.line.number-sign.thesis` | `#` 注释 |

语义层通过 `package.json` 的 `semanticTokenScopes` 把这些类型映射回上面同一批作用域，
所以**换主题时颜色跟着主题走**，而不是写死。想关掉语义层：设置 `thesis.semanticHighlighting` 为 `false`。

## 与 lexer 保持一致的地方

高亮器不是另写一套语言，它对着 `cpp/src/thesis/lexer.cpp` 抄：

- 关键字只有 21 个（`kKeywords`），`when` / `otherwise` / `while` / `for` / `in` / `break` / `continue` 都是关键字，所以不可能是用户标识符；
- 运算符集合就是 `kPunct`，长运算符优先（`=>` 在 `=` 之前）；
- 只有 `#` 一种注释；`"""` 必须排在 `"` 之前；普通字符串不跨行；
- 数字只有 ASCII，没有小数点与下划线；
- 缩进只认空格；块结构靠 `indent` 判断（`enum` 的变体就是缩进更深的裸标识符行）。

## 踩过的坑（已经固化进自测）

1. **oniguruma 的先行断言要求定长。** `(?<=\s)(?=不是引号)` 这种写法会编译失败，
   而脚本化的语法包**不会报错**——那条规则被静默跳过，整套文法看起来还在。
   自测现在逐条编译 49 条正则，失败即红。
2. **零宽 `end` 会吞掉同位置的 `begin`。** 普通字符串的 `end` 写成
   `(?<=")(?!""")` 时，vscode-textmate 会在结尾引号处启一个重新匹配阶段，
   把同位置的普通字符串 `begin` 一起吃掉，结果整行后半段被染成字符串。
   所以 `end` 就是 `"`，与 lexer 的「遇到引号就结束」完全一致。
3. **`intent` 不做成 begin/end 规则。** 一旦给 `intent` 单独包一层字符串规则并按上面第 2 条
   写零宽结束，泄漏会从 `intent` 行蔓延到整个文件。现在只给关键字着色，
   `intent` 后面那段自然语言按**普通字符串**着色——每个函数体本来就以 `intent` 开头，
   下面第一条字符串就是它，结果等价，且不会泄漏。
4. **`>` 是运算符还是泛型括号，TextMate 分不清。** 签名里 `Result<Int, Text>` 的 `>` 与
   `a > b` 用的是同一个字符。文法只在**签名行**（`fn` 到行尾）里着色类型名，
   表达式里不猜。

## 自测

```bash
cd editor/vscode
npm test
```

`tools/check-grammar.js` 做 5 件事，共 85 项：

1. JSON 与 package.json 贡献点完整；
2. 文法里 17 个 `include` 都指向真实规则；
3. 49 条正则全部能被 oniguruma 编译；
4. 用 `vscode-textmate` 真正跑 `samples/`，逐 token 断言 39 条 scope
   （包括「三引号 `intent` 之后必须回到代码」这类泄漏检查）；
5. 语义高亮：词法、声明收集、分类、LSP 5 元组编码，以及仓库里 28 个 `.ths`
   与 6 种「敲到一半」的输入都不许抛异常。

第 3、4 步需要 `npm install`（`vscode-textmate` + `vscode-oniguruma`）。
没装就跳过并明确报告跳过，退出码不变。

## 调试

命令面板 → `thesis: 输出当前文件的 token 流`，会在输出面板里打印词法器的结果
（行号、偏移、种类、缩进）。和 `../cpp/build/thesis.exe tokens ../examples/greet.ths` 对照看，
两边不一致就说明高亮器跑偏了。

## 目录

```
editor/vscode/
├── package.json                 贡献点：语言、文法、语义作用域、命令、配置
├── extension.js                 语义高亮提供者 + 命令（只依赖 vscode API）
├── lib/thesis-syntax.js         词法器 + 声明收集 + 分类 + 编码（不依赖 vscode，可自测）
├── syntaxes/thesis.tmLanguage.json
├── language-configuration.json  注释、括号、缩进、自动闭合
├── samples/                     自测用的 .ths 样本
├── tools/check-grammar.js       85 项自测
├── tools/make-icon.js           生成 icon.png（零依赖写 PNG）
└── icon.png                     与官网标志同源
```