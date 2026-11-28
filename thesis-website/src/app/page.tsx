import Link from "next/link";
import { bundledThemes, createJavaScriptRegexEngine } from "shiki";
import { createHighlighterCore } from "shiki/core";
import { thesisLanguage } from "@/lib/thesis-language";
import { CopyButton } from "./copy-button";
import { ThemeToggle } from "./site-theme";

const repo = "https://github.com/kxpw/thesis-lang";

/* 逐字取自 examples/half.ths */
const example = `enum DivideError
  Odd

fn half(n: Int) -> Result<Int, DivideError>

  intent "把整数除以二；奇数返回错误，不做四舍五入。"
  example half(4) => Ok(2)
  example half(3) => Err(DivideError.Odd)
  example half(10) => Ok(5)

  when n % 2 == 1 → Err(DivideError.Odd)
  otherwise       → Ok(n / 2)`;

/* 在仓库根目录执行；THESIS_LLVM_BIN 供 test 查找 clang */
const install = String.raw`$env:LLVM_ROOT = '<LLVM 解压目录>'
$env:THESIS_LLVM_BIN = Join-Path $env:LLVM_ROOT 'bin'
cd cpp
.\build.cmd
.\build\bin\thesis.exe test ..\examples`;

/* 一个函数的三段：intent / example / when → */
const conventions = [
  {
    part: 1,
    name: "intent",
    title: "先说做什么",
    text: "必填、非空，紧跟在签名下面。注释会过期，它不会。",
    snippet: 'intent "把整数除以二；奇数返回错误，不做四舍五入。"',
  },
  {
    part: 2,
    name: "example",
    title: "例子就是规格",
    text: "调用和期望并排写，参与编译与测试；签名改了而例子没跟上，会报错。",
    snippet: "example half(4) => Ok(2)",
  },
  {
    part: 3,
    name: "when →",
    title: "一张表",
    text: "分支按顺序匹配，末尾必须有 otherwise。没有 if/else 链，也没有三元嵌套。",
    snippet: "otherwise       → Ok(n / 2)",
  },
] as const;

/* LANGUAGE.md §1 六条原则 */
const principles = [
  ["意图优先", "先说做什么"],
  ["示例即规格", "例子就是测试"],
  ["类型明确不啰嗦", "签名全写，体内不写"],
  ["错误是值", "没有异常；签名必须带 Result，E 具名"],
  ["when → / 循环", "选结果用表，推进状态用循环"],
  ["阅读优先", "为读懂设计，格式化器只做对齐"],
] as const;

const theme = "github-dark-default";
let highlighter: ReturnType<typeof createHighlighterCore> | undefined;

async function highlightExample() {
  "use cache";
  highlighter ??= createHighlighterCore({
    langs: [thesisLanguage], themes: [bundledThemes[theme]], engine: createJavaScriptRegexEngine(),
  });
  return (await highlighter).codeToTokens(example, { lang: thesisLanguage.name, theme }).tokens;
}

/* 项目图标（与 web/assets/favicon.svg、tools/make-icons.js 同一套几何） */
function Mark({ className }: { className?: string }) {
  return (
    <svg className={className} viewBox="-126 0 252 274" aria-hidden="true" focusable="false">
      <polygon points="-126,0 126,0 52,112 -52,112" fill="currentColor" />
      <polygon points="-52,124 52,124 68,160 -68,160" fill="currentColor" />
      <polygon points="-74,172 74,172 93,220 -93,220" fill="currentColor" />
      <polygon points="-101,232 101,232 123,274 -123,274" fill="currentColor" />
    </svg>
  );
}

async function Home() {
  const lines = await highlightExample();

  return (
    <>
      <a className="skip" href="#main">跳到正文</a>

      <header className="site-header">
        <div className="wrap header-inner">
          <Link href="/" className="brand" aria-label="thesis 首页">
            <Mark className="mark" />
            <span>thesis</span>
          </Link>
          <nav className="nav" aria-label="主导航">
            <a href="#language">语言</a>
            <a href="#install">安装</a>
            <a href={repo + "/tree/main/examples"} rel="noopener" target="_blank">示例</a>
            <Link href="/docs">文档</Link>
            <a href={repo} rel="noopener" target="_blank">GitHub</a>
          </nav>
          <div className="header-tools">
            <ThemeToggle />
          </div>
        </div>
      </header>

      <main id="main" tabIndex={-1}>
        <section className="hero">
          <div className="wrap hero-top">
            <div className="hero-copy">
              <p className="eyebrow">v0.1 · Windows · MIT</p>
              <h1 className="display">先说意图，<br />再给例子，<br />最后才是实现。</h1>
              <p className="lede">
                thesis 把意图、例子和结果写进语法：函数的第一行是它要做什么，
                例子既是文档也是测试，错误是值而不是异常。
              </p>
              <div className="hero-actions">
                <Link className="btn" href="/docs/language/functions">
                  读语言指南 <span className="arrow" aria-hidden="true">→</span>
                </Link>
                <Link className="btn btn-ghost" href="/docs/start/install">从源码安装</Link>
              </div>
              <p className="meta-line">C++17 + LLVM · MIT</p>
            </div>

            <figure className="code-card hero-code">
              <figcaption className="code-head">
                <span className="code-file">examples/half.ths</span>
                <CopyButton text={example} label="复制 half.ths 的代码" />
              </figcaption>
              <ol className="lines" aria-label="half.ths 代码示例">
                {lines.map((line, index) => {
                  const text = line.map((token) => token.content).join("");
                  const part = /^\s*intent\b/.test(text) ? 1
                    : /^\s*example\b/.test(text) ? 2
                    : /^\s*(when|otherwise)\b/.test(text) ? 3
                    : 0;
                  return (
                    <li key={index} data-part={part || undefined}>
                      <code>
                        {line.map((token) => (
                          <span key={token.offset} style={{ color: token.color }}>{token.content}</span>
                        ))}
                      </code>
                    </li>
                  );
                })}
              </ol>
              <div className="run-strip">
                <span className="dot" aria-hidden="true" />
                <span>thesis test examples/half.ths</span>
                <span className="run-result">3 个例子通过</span>
              </div>
            </figure>
          </div>
        </section>

        <section className="section" id="language">
          <div className="wrap">
            <header className="section-head">
              <h2 className="h2">一个函数，三段式。</h2>
              <p className="section-note">
                签名说清契约，<strong>intent</strong> 说清意图，<strong>example</strong> 说清对错。
                三者都写在编译器读得到的位置，所以不会像注释那样过期。
              </p>
            </header>

            <ol className="conventions">
              {conventions.map((item) => (
                <li key={item.name}>
                  <span className="note-num" aria-hidden="true">{item.part}</span>
                  <h3><code>{item.name}</code>：{item.title}</h3>
                  <p>{item.text}</p>
                  <code className="snippet">{item.snippet}</code>
                </li>
              ))}
            </ol>

            <p className="section-more">
              <Link className="link" href="/docs/language/functions">
                完整语法与规则 <span className="arrow" aria-hidden="true">→</span>
              </Link>
            </p>
          </div>
        </section>

        <section className="section" id="principles">
          <div className="wrap">
            <header className="section-head">
              <h2 className="h2">六条原则。</h2>
              <p className="section-note">每一条都落在语法和编译器里，而不只是写在文档里。</p>
            </header>
            <ol className="principles">
              {principles.map(([name, line], index) => (
                <li className="principle" key={name}>
                  <span className="principle-num">{String(index + 1).padStart(2, "0")}</span>
                  <h3>{name}</h3>
                  <p>{line}</p>
                </li>
              ))}
            </ol>
          </div>
        </section>

        <section className="section" id="install">
          <div className="wrap">
            <header className="section-head">
              <h2 className="h2">从源码装。</h2>
              <p className="section-note">
                先 clone 仓库，再准备 Windows + MSVC Build Tools 与 LLVM ≥ 21 的预编译包。
                下面几行在仓库根目录执行，最后一行会跑完全部示例。
              </p>
            </header>

            <div className="install-grid">
              <figure className="code-card">
                <figcaption className="code-head">
                  <span className="code-file">PowerShell</span>
                  <CopyButton text={install} label="复制安装命令" />
                </figcaption>
                <pre className="code"><code>{install}</code></pre>
              </figure>

              <div className="install-side">
                <p>全部通过时，最后一行会报告通过的例子数；失败返回非零退出码。</p>
                <ul>
                  <li>只在 Windows + MSVC 上验证过</li>
                  <li>需要 MSVC Build Tools、CMake、Ninja 与 LLVM ≥ 21</li>
                  <li>编辑器高亮见 <code>editor/vscode</code></li>
                </ul>
                <p className="links">
                  <Link className="link" href="/docs/start/install">
                    完整安装说明 <span className="arrow" aria-hidden="true">→</span>
                  </Link>
                  <Link className="link" href="/docs/start/first-program">
                    运行第一个程序 <span className="arrow" aria-hidden="true">→</span>
                  </Link>
                </p>
              </div>
            </div>
          </div>
        </section>
      </main>

      <footer className="site-footer">
        <div className="wrap footer-inner">
          <Link className="brand footer-brand" href="/">
            <Mark className="mark" />
            <span>thesis</span>
          </Link>
          <p className="footer-line">一门把「意图、例子、结果」写进语法的语言。</p>
          <nav className="footer-links" aria-label="页脚">
            <Link href="/docs">文档</Link>
            <a href={repo + "/tree/main/examples"} rel="noopener" target="_blank">示例</a>
            <a href={repo} rel="noopener" target="_blank">GitHub</a>
            <a href={repo + "/blob/main/LICENSE"} rel="noopener" target="_blank">MIT</a>
          </nav>
          <p className="footer-copy">© 2026 thesis-lang</p>
        </div>
      </footer>
    </>
  );
}

export default Home;
