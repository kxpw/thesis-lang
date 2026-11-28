# Thesis Website

Thesis 语言官网的 Next.js App Router 项目，使用 TypeScript、Tailwind CSS 和 ESLint。仓库中的旧版静态站点 `../web/` 不受影响。

## 本地开发

```bash
npm install
npm run dev
```

打开 <http://localhost:3000>。首页入口为 `src/app/page.tsx`。运行 `npm run lint` 检查代码，运行 `npm run build` 构建生产版本。

## 技术栈

| 用途 | 依赖 |
| --- | --- |
| 官网 | Next.js App Router |
| 文档 | `fumadocs-core`、`fumadocs-ui`、`fumadocs-mdx` |
| 文档搜索 | `fumadocs-core` 内置搜索，无需额外搜索包 |
| 博客 | `@content-collections/core`、`@content-collections/next`、`@content-collections/mdx` |
| 代码高亮 | `shiki` |
| UI / 代码字体 | `@fontsource-variable/inter`、`@fontsource-variable/jetbrains-mono` |
| 图标和动画 | `lucide-react`、`motion` |
| 主题切换 | `next-themes` |
| 表单和验证 | `react-hook-form`、`@hookform/resolvers`、`zod` |

首页包含语言介绍、带 Shiki 高亮的可复制示例、源码安装指引及主题切换。

## 维护站内文档

打开 `/docs` 查看文档。正文在 `content/docs/` 下以 MDX 编写，`meta.json` 决定侧栏顺序。同一份内容源供文档页和 `/api/search` 使用。新增页面时填写标题、描述和来源，核对站内链接并在浏览器中测试搜索。博客尚未接入。

## 发布一键安装所用的 CLI

手动运行 GitHub Actions 的 **Thesis CLI release** 可构建并验证四个平台产物，不会发布。确认矩阵通过后，在目标提交上推送 `v` 开头的版本标签；[发布流程](../.github/workflows/cli-release.yml)会把通过验证的 CLI、SHA-256 文件和 `public/` 中的两个安装脚本发到同一个 GitHub Release。文档中的命令使用该仓库的 `releases/latest/download` 地址，无需配置网站域名。

发布后，在对应平台按[一键安装页](content/docs/start/quick-install.mdx)操作并运行 `thesis --help`。首批产物只保证 `check` 和普通 `run` 的发布冒烟覆盖，不包含本地链接工具链。
