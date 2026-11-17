"use strict";

/*
 * thesis 的语义高亮。
 *
 * 这一层只做 TextMate 做不到的事：给**标识符**分类。
 * 分类逻辑、词法扫、编码全在 lib/thesis-syntax.js 里，那个文件不依赖 vscode，
 * 所以 tools/check-grammar.js 可以拿它自测；这里只负责接上 VS Code 的 API。
 */

const vscode = require("vscode");
const { TOKEN_TYPES, semanticTokensFor, tokenize } = require("./lib/thesis-syntax");
const { startLanguageServer } = require("./lib/lsp-features");

const SELECTOR = { language: "thesis", scheme: "file" };

/** 每种 token 的修饰符。目前一个都不用——thesis 没有 static / readonly 之类的概念。 */
const MODIFIERS = [];

/** 超大文件不跑语义高亮，免得编辑器卡顿。语法高亮仍然有效。 */
const MAX_DOCUMENT_LENGTH = 400_000;

/**
 * 包一层：任何异常都不能冒到编辑器里，否则整个语言的高亮会变成红色错误行。
 * 高亮是「锦上添花」，出错时退回 TextMate 那一层就好。
 */
function safe(fn, fallback) {
  return (...args) => {
    try {
      return fn(...args);
    } catch (error) {
      console.error("[thesis] 语义高亮失败，退回语法高亮：", error);
      return fallback;
    }
  };
}

function isEnabled() {
  const config = vscode.workspace.getConfiguration("thesis");
  return config.get("semanticHighlighting", true);
}

/**
 * 文档级 token 提供者：一次性返回整个文件的语义 token。
 *
 * 对 thesis 来说这不是妥协——文件小（v0 没有模块），而且分类需要看到
 * **整份文件的声明**（`enum` 可能在 `fn` 后面）。增量范围反而更容易出错。
 */
const documentProvider = {
  provideDocumentSemanticTokens(document) {
    if (!isEnabled() || document.getText().length > MAX_DOCUMENT_LENGTH) {
      return new vscode.SemanticTokens(new Uint32Array(0), undefined);
    }
    const { data } = semanticTokensFor(document.getText());
    return new vscode.SemanticTokens(Uint32Array.from(data), undefined);
  },
};

/**
 * 范围提供者：没有它 VS Code 会一直调文档级的那个（每次按键重算全文）。
 * 有了它，敲字时只对改动附近重算；range 边界落在 token 中间也没关系——
 * LSP 允许返回「与范围相交」的 token，VS Code 会自己裁。
 */
const rangeProvider = {
  provideDocumentRangeSemanticTokens(document, range) {
    if (!isEnabled() || document.getText().length > MAX_DOCUMENT_LENGTH) {
      return new vscode.SemanticTokens(new Uint32Array(0), undefined);
    }
    const { data } = semanticTokensFor(document.getText());
    return new vscode.SemanticTokens(Uint32Array.from(data), undefined);
  },
};

function activate(context) {
  const legend = new vscode.SemanticTokensLegend(TOKEN_TYPES, MODIFIERS);

  context.subscriptions.push(
    vscode.languages.registerDocumentSemanticTokensProvider(SELECTOR, documentProvider, legend),
    vscode.languages.registerDocumentRangeSemanticTokensProvider(SELECTOR, rangeProvider, legend),

    vscode.commands.registerCommand(
      "thesis.dumpTokenStream",
      safe(() => {
        const editor = vscode.window.activeTextEditor;
        if (!editor || editor.document.languageId !== "thesis") {
          vscode.window.showInformationMessage("先打开一个 .ths 文件。");
          return;
        }
        const source = editor.document.getText();
        const tokens = tokenize(source);
        const channel = vscode.window.createOutputChannel("thesis · tokens", { language: "thesis" });
        channel.clear();
        channel.appendLine(`# ${editor.document.fileName} —— ${tokens.length} 个 token`);
        channel.appendLine("# 与 cpp/src/thesis/lexer.cpp 同构：注释不产生 token，缩进体现在 indent 上");
        for (const t of tokens) {
          const indent = `  [缩进 ${t.indent}]`;
          channel.appendLine(
            `${String(t.line + 1).padStart(4)}:${String(t.start).padStart(4)}  ${t.kind.padEnd(8)}  ${JSON.stringify(t.text)}${indent}`
          );
        }
        channel.show(true);
      }),
    ),
  );

  // 语言服务器：诊断 / 悬停 / 跳转 / 格式化（见 lib/lsp-features.js）。
  // 它是**可选**的——找不到 `thesis-lsp` 就只少了这四项，语法高亮照旧。
  // 所以这里不 await、失败也不抛：激活流程不能被一个外部二进制卡住。
  startLanguageServer(context).catch((error) => {
    console.error("[thesis] 语言服务器启动失败：", error);
  });
}

function deactivate() {
  // 注册的东西都在 context.subscriptions 里，VS Code 会自己清理。
}

module.exports = { activate, deactivate };
