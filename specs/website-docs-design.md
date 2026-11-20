# Thesis 站内文档设计

本文约定官网 `/docs` 的首版范围、内容来源和验收方式。目标是让第一次接触 Thesis 的读者走完「从源码构建 → 运行程序 → 执行示例测试」，也让已有用户能按术语查到答案。

## 1. 首版导航

| 路径 | 标题 | 读完能做什么 | 内容依据 |
| --- | --- | --- | --- |
| `/docs` | Thesis 文档 | 选择「从源码开始」或「查语言与命令」 | 本页导航 |
| `/docs/start/install` | 从源码构建 | 安装 Windows 前置工具、构建 `thesis.exe`、检查仓库示例 | [`cpp/README.md`](../cpp/README.md)、[入门 §0–1](../docs/tutorial.md) |
| `/docs/start/first-program` | 运行第一个程序 | 创建 `hello.ths`，看到 `hello, thesis`，并运行文件内的例子 | [入门 §2、§9](../docs/tutorial.md) |
| `/docs/language/functions` | 函数、意图与示例 | 理解 `intent`、`example` 与 `otherwise` 各自负责什么 | [语言规范](../LANGUAGE.md)、[入门 §3](../docs/tutorial.md) |
| `/docs/language/control-flow` | 分支与模式匹配 | 区分 `when` 和 `match` 的使用场景 | [语言规范](../LANGUAGE.md)、[入门 §4](../docs/tutorial.md) |
| `/docs/language/results` | 用 Result 处理错误 | 通过返回值表示和处理失败 | [语言规范](../LANGUAGE.md)、[入门 §5](../docs/tutorial.md) |
| `/docs/tooling/cli` | 常用 CLI 命令 | 知道何时用 `check`、`run`、`test` 或 `build`，以及何时需要 `clang` | [`cpp/README.md`](../cpp/README.md)、[入门指南](../docs/tutorial.md) |

侧栏按「快速开始 → 语言指南 → 工具链」排序。快速开始的末页提供「理解意图与示例」及「查阅 CLI」两条后续路线。标准库、诊断详解与 Python/Go 迁移留到下一版；不展示空目录或占位链接。博客、多语言、版本切换不属于首版。

## 2. 页面布局与交互

- **文档首页：** 标题下用一句话描述 Thesis；主入口是「从源码开始」，次入口是「查语言与命令」。显示「当前无预编译发行版；以下步骤以 Windows + MSVC 为准」，避免读者把未验证的平台当成受支持平台。
- **桌面文章页：** 左侧章节导航、中间正文、右侧本页目录。侧栏标识当前页；正文保留清晰的标题层级，页尾提供下一步与来源链接。没有可导航小节时省略右侧目录。
- **移动文章页：** 正文优先，章节导航收进顶栏，本页目录折叠。长代码行在代码块内横向滚动，不撑宽页面。菜单和搜索可用键盘打开、浏览、关闭，关闭后焦点回到触发按钮。
- **视觉：** 保留首页的 UI 字体、JetBrains Mono 和红色强调色。文档使用既有主题状态；从首页进入文档不能重置用户选择。
- **代码块：** Shiki 高亮 `thesis` 与 PowerShell，显示文件名或语言和复制按钮。命令与预期输出分开，复制只包含可执行内容。能运行的示例明确写出文件名、工作目录和前置条件；不可独立运行的片段注明用途。

## 3. 实现边界

- `thesis-website/content/docs/` 保存首版 MDX；`meta.json` 控制章节和页面顺序。每页包含 `title`、`description` 和内容来源。站内页面之间链接到 `/docs/...`；站外来源链接到仓库相应文件。
- `thesis-website/src/app/docs/` 挂载 Fumadocs 布局和可选 catch-all 页面。同一份内容源为导航、页面元数据和搜索供数；未知 slug 返回 404。首页「文档」改指 `/docs`；GitHub 链接继续承担查看仓库的用途。
- 首版用 [Fumadocs 搜索](https://github.com/fuma-nama/fumadocs/blob/dev/apps/docs/content/docs/headless/search/orama.mdx) 的服务端路由，只索引 `/docs`。以锁文件中的版本为准，用真实中文与代码查询验收默认多语言分词，不先引入外部搜索服务。搜索无结果时显示明确的空状态并允许继续键入。
- 站内指南负责教学，不另立语言规范。修改语法或命令说明时核对来源；可复用的示例取自已有 `examples/` 或 [`docs/tutorial.md`](../docs/tutorial.md)。现有 `docs_blocks` 检查不意味着新 MDX 自动覆盖；首版必须验证站内复制出的完整程序。
- 不修改旧站 `web/`，不改动编译器或安装流程，不为本站调整根目录文档结构。

## 4. 实施顺序与验收

1. **先通一条路径：** 接通首页 → `/docs` → 源码构建 → 第一个程序；验证页面直达、刷新、上一页/下一步与未知路径 404。
2. **补语言与 CLI：** 加入首版表中其余页面；在受支持的 Windows 环境从网页复制 `hello.ths`，用站内命令依次执行 `check`、`run` 和 `test`；确认输出 `hello, thesis` 且示例通过。
3. **接入搜索并验收：** 「错误处理」和 `Result` 应命中 `/docs/language/results`，`thesis test` 应命中 `/docs/tooling/cli` 或 `/docs/start/first-program`。在桌面及窄屏检查侧栏、标题锚点、代码复制、主题沿用和搜索键盘操作。

实现完成后的构建检查（在 `thesis-website/` 下执行）：

```sh
npm run lint && npm run build
```

服务启动后，用 `curl -fsS http://127.0.0.1:3000/docs/start/first-program` 验证教程可直达；浏览器验收不能由 HTTP 成功代替。
