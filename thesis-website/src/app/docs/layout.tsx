import { DocsLayout } from "fumadocs-ui/layouts/docs";
import { RootProvider } from "fumadocs-ui/provider/next";
import { docsSource } from "@/lib/docs-source";
import { DocsSearchDialog } from "./search-dialog";
import { ThemeToggle } from "../site-theme";

export default function Layout({ children }: LayoutProps<"/docs">) {
  return (
    <RootProvider theme={{ enabled: false }} search={{ SearchDialog: DocsSearchDialog }} i18n={{ locale: "zh-CN", translations: {
      "Search(search dialog)": "搜索文档",
      "Search(search trigger)": "搜索文档",
      "Open Search(search trigger)(aria-label)": "打开文档搜索",
      "Close Search(search dialog)(aria-label)": "关闭搜索",
      "No results found(search dialog)": "没有找到匹配的文档",
      "On this page(table of contents)": "本页目录",
      "Open Sidebar(sidebar)(aria-label)": "展开章节导航",
      "Close Sidebar(sidebar)(aria-label)": "关闭章节导航",
      "Close Sidebar(aria-label)": "关闭章节导航",
      "Collapse Sidebar(sidebar)(aria-label)": "折叠章节导航",
      "Previous Page(pagination)": "上一篇",
      "Next Page(pagination)": "下一篇",
      "Copy Text(code block)(aria-label)": "复制代码",
      "Copied Text(code block)(aria-label)": "已复制代码",
    } }}>
      <DocsLayout
        tree={docsSource.getPageTree()}
        nav={{ title: <span className="docs-brand">thesis<span aria-hidden="true">.</span> 文档</span>, url: "/" }}
        githubUrl="https://github.com/kxpw/thesis-lang"
        slots={{ themeSwitch: ThemeToggle }}
      >
        {children}
      </DocsLayout>
    </RootProvider>
  );
}
