"use strict";

/*
 * 把 `thesis-lsp` 接进 VS Code：诊断、悬停、跳转、格式化。
 *
 * 位置的换算是这里最容易出错的地方，也是唯一「什么都不用做」的地方：
 * VS Code 的 `Position` 是 **0 起、按 UTF-16 码元**，LSP 的 `Position`
 * 定义一模一样。所以两端直接透传，不要做第二次换算——多做一次就偏。
 * （编译器内部用的是 1 起、按码点，那个换算是 `thesis-lsp` 自己的事。）
 */

const fs = require("fs");
const path = require("path");
const vscode = require("vscode");
const { LspClient } = require("./lsp-client");

const LANGUAGE = "thesis";

/** 从设置 / 工作区 / PATH 三处找 `thesis-lsp`。找不到返回 null。 */
function resolveBinary() {
  const configured = vscode.workspace.getConfiguration("thesis").get("lspPath", "");
  if (configured) {
    return fs.existsSync(configured) ? configured : null;
  }
  // 没配就在工作区里猜一个：源码树里构建出来的位置。
  for (const folder of vscode.workspace.workspaceFolders ?? []) {
    for (const rel of ["cpp/build/bin/thesis-lsp.exe", "cpp/build/bin/thesis-lsp"]) {
      const candidate = path.join(folder.uri.fsPath, rel);
      if (fs.existsSync(candidate)) return candidate;
    }
  }
  return null;
}

/** 我们的 `Diagnostic` 是 1=Error / 2=Warning，和 VS Code 的枚举值恰好一样。 */
function severityOf(lspSeverity) {
  switch (lspSeverity) {
    case 1:
      return vscode.DiagnosticSeverity.Error;
    case 2:
      return vscode.DiagnosticSeverity.Warning;
    case 3:
      return vscode.DiagnosticSeverity.Information;
    default:
      return vscode.DiagnosticSeverity.Hint;
  }
}

function toRange(range) {
  return new vscode.Range(
    range.start.line,
    range.start.character,
    range.end.line,
    range.end.character,
  );
}

/**
 * 启动语言服务器并注册四个功能。
 * @param {vscode.ExtensionContext} context
 * @returns {Promise<boolean>} 是否成功接上
 */
async function startLanguageServer(context) {
  const binary = resolveBinary();
  if (!binary) {
    // 说清楚怎么办，而不是只报「找不到」。
    vscode.window.showWarningMessage(
      "thesis：没找到 thesis-lsp，诊断 / 悬停 / 跳转 / 格式化不可用（语法高亮不受影响）。" +
        "在设置 thesis.lspPath 里填它的路径，或先构建 cpp/。",
    );
    return false;
  }

  const diagnostics = vscode.languages.createDiagnosticCollection(LANGUAGE);
  context.subscriptions.push(diagnostics);

  const client = new LspClient(binary, ["--stdio"], (method, params) => {
    if (method !== "textDocument/publishDiagnostics") return;
    const uri = vscode.Uri.parse(params.uri);
    const items = params.diagnostics.map((d) => {
      const item = new vscode.Diagnostic(
        toRange(d.range),
        d.message,
        severityOf(d.severity),
      );
      item.source = d.source ?? "thesis";
      if (d.code !== undefined) item.code = d.code;
      return item;
    });
    diagnostics.set(uri, items);
  });
  context.subscriptions.push({ dispose: () => client.stop() });

  const rootUri = vscode.workspace.workspaceFolders?.[0]?.uri.toString() ?? null;
  try {
    await client.request("initialize", {
      processId: process.pid,
      rootUri,
      capabilities: {
        textDocument: {
          hover: { contentFormat: ["markdown", "plaintext"] },
          synchronization: { dynamicRegistration: false },
        },
        workspace: { workspaceFolders: false },
      },
    });
    client.notify("initialized", {});
  } catch (error) {
    vscode.window.showWarningMessage(`thesis：语言服务器启动失败（${error.message}）。`);
    return false;
  }

  // ---- 文档同步（全量）----
  const open = (document) => {
    if (document.languageId !== LANGUAGE) return;
    client.notify("textDocument/didOpen", {
      textDocument: {
        uri: document.uri.toString(),
        languageId: LANGUAGE,
        version: document.version,
        text: document.getText(),
      },
    });
  };
  const change = (event) => {
    if (event.document.languageId !== LANGUAGE) return;
    client.notify("textDocument/didChange", {
      textDocument: { uri: event.document.uri.toString(), version: event.document.version },
      contentChanges: [{ text: event.document.getText() }],
    });
  };

  context.subscriptions.push(
    vscode.workspace.onDidOpenTextDocument(open),
    vscode.workspace.onDidChangeTextDocument(change),
    vscode.workspace.onDidCloseTextDocument((document) => {
      if (document.languageId !== LANGUAGE) return;
      client.notify("textDocument/didClose", { textDocument: { uri: document.uri.toString() } });
    }),
    // 打开扩展之前就已经开着的文件。
    vscode.workspace.textDocuments.forEach(open),
  );

  const docId = (document) => ({ uri: document.uri.toString() });
  const pos = (position) => ({ line: position.line, character: position.character });

  // ---- 悬停：显示 intent 和 example ----
  context.subscriptions.push(
    vscode.languages.registerHoverProvider(LANGUAGE, {
      async provideHover(document, position) {
        const result = await client
          .request("textDocument/hover", { textDocument: docId(document), position: pos(position) })
          .catch(() => null);
        if (!result || !result.contents) return null;
        const value = typeof result.contents === "string" ? result.contents : result.contents.value;
        return new vscode.Hover(new vscode.MarkdownString(value));
      },
    }),

    // ---- 跳转 ----
    vscode.languages.registerDefinitionProvider(LANGUAGE, {
      async provideDefinition(document, position) {
        const result = await client
          .request("textDocument/definition", {
            textDocument: docId(document),
            position: pos(position),
          })
          .catch(() => null);
        if (!result) return null;
        const list = Array.isArray(result) ? result : [result];
        return list.map(
          (loc) => new vscode.Location(vscode.Uri.parse(loc.uri), toRange(loc.range)),
        );
      },
    }),

    // ---- 格式化 ----
    vscode.languages.registerDocumentFormattingEditProvider(LANGUAGE, {
      async provideDocumentFormattingEdits(document) {
        const result = await client
          .request("textDocument/formatting", {
            textDocument: docId(document),
            options: { tabSize: 2, insertSpaces: true },
          })
          .catch(() => null);
        if (!Array.isArray(result)) return [];
        return result.map((edit) => new vscode.TextEdit(toRange(edit.range), edit.newText));
      },
    }),
  );

  return true;
}

module.exports = { startLanguageServer };