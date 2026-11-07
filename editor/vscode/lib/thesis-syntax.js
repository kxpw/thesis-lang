"use strict";

/**
 * thesis 的语义高亮。
 *
 * 为什么需要这一层：TextMate 文法在**标识符**上是无能为力的。
 *
 *   - `Result` 是类型，`Ok` 是构造器，`Odd` 是枚举变体，而 `n` 是参数——
 *     它们在源码里长得一模一样，TextMate 拿不到声明信息；
 *   - 调用 `f(x)` 和枚举变体 `Odd(x)` 在字符上完全同形，TextMate 也拿不到括号
 *     （VS Code 不会把 `(` 当作 begin/end 的作用域）；
 *   - `when n → 1` 里的 `n` 与 `otherwise → n * 2` 里的 `n` 是同一个变量，
 *     但这是**作用域**问题，不是正则问题。
 *
 * 所以这一层做的事很少但很确定：先用与 `cpp/src/thesis/lexer.cpp` 同构的词法扫一遍，
 * 再收集本文件的声明（函数、枚举、变体、参数），最后按作用域把标识符分类。
 *
 * 词法规则直接对着 lexer.cpp 抄：
 *   - 关键字集合 = kKeywords；
 *   - 运算符集合 = kPunct，长运算符优先（"=>" 在 "=" 之前）；
 *   - `#` 到行尾是注释；`"""` 必须排在 `"` 之前；普通字符串不跨行；
 *   - 数字只有 ASCII，Int 是 64 位，越界在 lexer 里就是错误；
 *   - 缩进只用空格，tab 是错误——这里用来算「块」，不做报错。
 *
 * 这个文件不依赖 vscode 模块，`tools/check-grammar.js` 会直接 require 它做自测。
 */

/* ------------------------------------------------------------------ *
 * 词法
 * ------------------------------------------------------------------ */

/** cpp/src/thesis/lexer.cpp 的 kKeywords —— 顺序与实现一致。 */
const KEYWORDS = new Set([
  "fn",
  "intent",
  "example",
  "when",
  "otherwise",
  "enum",
  "let",
  "const",
  "match",
  "not",
  "import",
  "as",
  "while",
  "for",
  "in",
  "break",
  "continue",
  "true",
  "false",
  "and",
  "or",
]);

/** cpp/src/thesis/lexer.cpp 的 kPunct —— 顺序重要：长的在前。 */
const PUNCT = [
  "→",
  "=>",
  "->",
  "==",
  "!=",
  "<=",
  ">=",
  "+",
  "-",
  "*",
  "/",
  "%",
  "<",
  ">",
  "=",
  "(",
  ")",
  "[",
  "]",
  ",",
  ":",
  ".",
];

/** 内建：interp.rs:244 —— println、Ok、Err 三个内建名字。 */
const BUILTIN_CALLS = new Set(["println", "Ok", "Err"]);

const IDENT_START = /[A-Za-z_]/;
const IDENT_CONTINUE = /[A-Za-z0-9_]/;
const DIGIT = /[0-9]/;

/**
 * 把源码切成 token。返回的每个 token 都带 `start` / `end`（UTF-16 偏移，
 * 与 vscode 的 Range 一致）以及 `line` / `interp`（这一行的缩进宽度）。
 *
 * token 种类：`kw` `ident` `number` `string` `op` `newline`。
 * 注释不产生 token——和 lexer.rs 一样，整行注释与空行都不打断块。
 */
function tokenize(source) {
  const tokens = [];
  const len = source.length;
  let i = 0;
  let line = 0;
  let lineIndent = 0;
  let atLineStart = true;

  const push = (kind, start, end, extra) => {
    tokens.push({
      kind,
      text: source.slice(start, end),
      start,
      end,
      line,
      indent: lineIndent,
      ...extra,
    });
  };

  while (i < len) {
    const ch = source[i];

    /* ---------- 行首：量缩进（lexer.rs:205） ---------- */
    if (atLineStart) {
      let width = 0;
      while (i < len && source[i] === " ") {
        width += 1;
        i += 1;
      }
      // lexer.rs 遇到 tab 直接报错；这里只要不把它算成缩进即可。
      if (i < len && source[i] === "\t") {
        // 跳过 tab，缩进宽度不再增加，避免把后面的行判成更深一层。
        while (i < len && (source[i] === "\t" || source[i] === " ")) {
          i += 1;
        }
      }
      lineIndent = width;

      const blank = i >= len || source[i] === "\n" || source[i] === "\r" || source[i] === "#";
      if (blank) {
        while (i < len && source[i] !== "\n") {
          i += 1;
        }
        if (i < len) {
          i += 1;
          line += 1;
          lineIndent = 0;
        }
        continue;
      }
      atLineStart = false;
      continue;
    }

    /* ---------- 换行与空白 ---------- */
    if (ch === "\n") {
      push("newline", i, i + 1);
      i += 1;
      line += 1;
      lineIndent = 0;
      atLineStart = true;
      continue;
    }
    if (ch === "\r" || ch === " " || ch === "\t") {
      i += 1;
      continue;
    }

    /* ---------- 注释：lexer.rs:267 ---------- */
    if (ch === "#") {
      while (i < len && source[i] !== "\n") {
        i += 1;
      }
      continue;
    }

    /* ---------- 三引号字符串：lexer.rs:275（必须排在普通字符串前） ---------- */
    if (source.startsWith('"""', i)) {
      const start = i;
      i += 3;
      let terminated = false;
      while (i < len) {
        if (source.startsWith('"""', i)) {
          i += 3;
          terminated = true;
          break;
        }
        if (source[i] === "\n") {
          line += 1;
          lineIndent = 0;
        }
        i += 1;
      }
      // 未闭合时 lexer.rs 会报「三引号字符串没有结束」；这里吃到文件尾，
      // 后面的内容就不该再被当成代码着色。
      push("string", start, i, { terminated });
      continue;
    }

    /* ---------- 普通字符串：lexer.rs:305 ---------- */
    if (ch === '"') {
      const start = i;
      i += 1;
      let terminated = false;
      while (i < len) {
        if (source[i] === "\\") {
          // lexer.rs 里反斜杠总是吃掉两个字符，末尾孤立的反斜杠被吞掉。
          i += 2;
          continue;
        }
        if (source[i] === '"') {
          i += 1;
          terminated = true;
          break;
        }
        if (source[i] === "\n") {
          // 「字符串不能跨行」：这里不报错，只让字符串在行尾结束，
          // 免得一个漏掉的引号把后面整个文件染成字符串。
          break;
        }
        i += 1;
      }
      push("string", start, i, { terminated });
      continue;
    }

    /* ---------- 数字：lexer.rs:339 ---------- */
    if (DIGIT.test(ch)) {
      const start = i;
      while (i < len && DIGIT.test(source[i])) {
        i += 1;
      }
      push("number", start, i);
      continue;
    }

    /* ---------- 标识符与关键字：lexer.rs:361 ---------- */
    if (IDENT_START.test(ch)) {
      const start = i;
      while (i < len && IDENT_CONTINUE.test(source[i])) {
        i += 1;
      }
      const text = source.slice(start, i);
      push(KEYWORDS.has(text) ? "kw" : "ident", start, i);
      continue;
    }

    /* ---------- 运算符与标点：lexer.rs:377 ---------- */
    let matched = null;
    for (const p of PUNCT) {
      if (source.startsWith(p, i)) {
        matched = p;
        break;
      }
    }
    if (matched) {
      push("op", i, i + matched.length);
      i += matched.length;
      continue;
    }

    // lexer.rs 会在这里报「看不懂的字符」。高亮不需要报错，跳过即可。
    i += 1;
  }

  return tokens;
}

/* ------------------------------------------------------------------ *
 * 声明收集
 * ------------------------------------------------------------------ */

/**
 * 从 token 流里收集本文件的声明。
 *
 * 用到的语法事实（parser.rs）：
 *   - 顶层只有 `fn` 和 `enum`；
 *   - `fn` 头是 `fn 名字 ( 参数 )  -> 类型`；
 *   - `enum 名字` 之后是变体行，每个变体是 `名字` 或 `名字( 参数 )`；
 *   - 函数体里 `intent` / `example` / `when` / `otherwise` 的位置是固定的。
 *
 * 这不是完整的解析——它是**够用的解析**：只认到能把名字分对类为止。
 * 遇到不认识的形状就停下这一行，绝不因为猜错而把颜色涂到错误的地方。
 */
function collectDeclarations(tokens) {
  const functions = new Set();
  const enums = new Map(); // 枚举名 -> Set<变体名>
  const variants = new Map(); // 变体名 -> 枚举名（变体名在语言里全局唯一）
  const params = new Set();

  /** 跳过一层括号，返回 `)` 之后的下标（没闭合就返回 token 末尾）。 */
  function skipParens(i) {
    if (!tokens[i] || tokens[i].kind !== "op" || tokens[i].text !== "(") {
      return i;
    }
    let depth = 0;
    while (i < tokens.length) {
      const t = tokens[i];
      if (t.kind === "op" && t.text === "(") depth += 1;
      else if (t.kind === "op" && t.text === ")") {
        depth -= 1;
        if (depth === 0) return i + 1;
      } else if (t.kind === "newline") {
        // 不跨行：v0 不允许续行，未闭合的括号在这里结束。
        return i;
      }
      i += 1;
    }
    return i;
  }

  /** 在 `(` 与 `)` 之间收集 `名字 :` 形式的参数。 */
  function collectParams(open, close) {
    for (let k = open + 1; k < close; k += 1) {
      const t = tokens[k];
      const prev = tokens[k - 1];
      const next = tokens[k + 1];
      if (
        t &&
        t.kind === "ident" &&
        prev &&
        (prev.text === "(" || prev.text === ",") &&
        next &&
        next.kind === "op" &&
        next.text === ":"
      ) {
        params.add(t.text);
      }
    }
  }

  for (let i = 0; i < tokens.length; i += 1) {
    const t = tokens[i];
    if (t.kind !== "kw") continue;

    if (t.text === "fn") {
      const name = tokens[i + 1];
      if (!name || name.kind !== "ident") continue;
      functions.add(name.text);

      const open = tokens[i + 2];
      if (open && open.kind === "op" && open.text === "(") {
        let depth = 0;
        let j = i + 2;
        while (j < tokens.length) {
          const u = tokens[j];
          if (u.kind === "op" && u.text === "(") depth += 1;
          else if (u.kind === "op" && u.text === ")") {
            depth -= 1;
            if (depth === 0) break;
          } else if (u.kind === "newline") {
            break;
          }
          j += 1;
        }
        collectParams(i + 2, j);
        i = j; // 签名行看完了，从 `)` 之后继续
      }
      continue;
    }

    if (t.text === "enum") {
      const name = tokens[i + 1];
      if (!name || name.kind !== "ident") continue;
      enums.set(name.text, new Set());

      // 变体行：顶层声明以缩进 0 出现（`enum X` 自己那行也是 0）。
      const baseIndent = t.indent;
      let j = i + 2;
      while (j < tokens.length) {
        const u = tokens[j];
        if (u.kind === "newline") {
          j += 1;
          continue;
        }
        if (u.indent <= baseIndent) break; // 回到顶层：enum 结束
        if (u.kind === "kw") break; // 下一段语法，交给外层循环
        if (u.kind === "ident") {
          enums.get(name.text).add(u.text);
          variants.set(u.text, name.text);
          const open = tokens[j + 1];
          if (open && open.kind === "op" && open.text === "(") {
            const close = skipParens(j + 1);
            collectParams(j + 1, close);
          }
          // 跳过这一行剩下的部分
          while (j < tokens.length && tokens[j].kind !== "newline") j += 1;
          continue;
        }
        while (j < tokens.length && tokens[j].kind !== "newline") j += 1;
      }
      i = j - 1;
      continue;
    }
  }

  return { functions, enums, variants, params };
}

/* ------------------------------------------------------------------ *
 * 分类
 * ------------------------------------------------------------------ */

/** vscode.SemanticTokenTypes 的编码。顺序就是 legend 的顺序。 */
const TOKEN_TYPES = [
  "function",
  "macro",
  "builtinFunction",
  "type",
  "enum",
  "enumMember",
  "constructor",
  "parameter",
  "property",
  "variable",
];

const TYPE_INDEX = Object.fromEntries(TOKEN_TYPES.map((name, index) => [name, index]));

const LANG_BUILTINS = new Set(["Unit", "Int", "Bool", "Text"]);

const ARROW_TOKENS = new Set(["→", "=>", "->"]);

/**
 * 给每个标识符 token 算出它的语义类型。
 *
 * 返回 `[{ token, type }]`，只含**确实能判定**的 token；
 * 判不出来的（例如一个既不是参数、也不在当前文件声明的裸名字）保持原样，
 * 交给 TextMate 的最低优先级规则。
 */
function classify(tokens) {
  const { functions, enums, variants, params } = collectDeclarations(tokens);
  const out = [];

  const isOp = (t, text) => t && t.kind === "op" && t.text === text;
  const isKw = (t, text) => t && t.kind === "kw" && t.text === text;

  for (let i = 0; i < tokens.length; i += 1) {
    const t = tokens[i];
    if (t.kind !== "ident") continue;

    const prev = tokens[i - 1];
    const next = tokens[i + 1];
    const nextNext = tokens[i + 2];

    /* ---------- 名字在关键字之后：结构位置，判定是确定的 ---------- */

    // `fn 名字` / `enum 名字`
    if (isKw(prev, "fn")) {
      out.push({ token: t, type: "function" });
      continue;
    }
    if (isKw(prev, "enum")) {
      out.push({ token: t, type: "enum" });
      continue;
    }

    // `example 调用(...)`：checker.rs 强制 example 必须调用自己，
    // 所以这里就是本文件里的函数名。
    if (isKw(prev, "example")) {
      out.push({ token: t, type: functions.has(t.text) ? "function" : "macro" });
      continue;
    }

    /* ---------- 字段访问 `Enum.Variant` ---------- */

    if (isOp(prev, ".")) {
      const target = tokens[i - 2];
      if (target && target.kind === "ident" && enums.has(target.text)) {
        out.push({ token: t, type: "enumMember" });
      } else {
        out.push({ token: t, type: "property" });
      }
      continue;
    }

    /* ---------- 函数签名里的参数名和枚举变体参数名 ---------- */

    if (isOp(next, ":") && (isOp(prev, "(") || isOp(prev, ","))) {
      out.push({ token: t, type: "parameter" });
      continue;
    }

    /* ---------- 枚举变体声明：`enum X` 下面缩进更深的裸标识符行 ---------- */
    // 正则思路拿不到缩进关系，这里借 token 的 indent 判断：
    // 整行只有一个标识符，且比 `enum` 行更深，就是变体。

    if (
      t.indent > 0 &&
      variants.has(t.text) &&
      (!prev || prev.kind === "newline") &&
      (!next || next.kind === "newline" || isOp(next, "("))
    ) {
      out.push({ token: t, type: "enumMember" });
      continue;
    }

    /* ---------- 调用：`名字 (` ---------- */

    if (isOp(next, "(")) {
      // 语言内建
      if (LANG_BUILTINS.has(t.text)) {
        out.push({ token: t, type: "type" });
        continue;
      }
      if (t.text === "Ok" || t.text === "Err") {
        out.push({ token: t, type: "constructor" });
        continue;
      }
      if (BUILTIN_CALLS.has(t.text)) {
        out.push({ token: t, type: "builtinFunction" });
        continue;
      }
      if (enums.has(t.text)) {
        out.push({ token: t, type: "enum" });
        continue;
      }
      if (variants.has(t.text)) {
        // `Zero()` 这种「变体带参数」的形式，名字本身仍是变体。
        out.push({ token: t, type: "enumMember" });
        continue;
      }
      if (functions.has(t.text)) {
        // 本文件里的函数：被调用时也是一种定义，用 macro 与声明区分开，
        // 语义上它仍是「可以跳过去的函数」。
        out.push({ token: t, type: "function" });
        continue;
      }
      out.push({ token: t, type: "macro" });
      continue;
    }

    /* ---------- 类型位置 ---------- */

    if (prev && prev.kind === "op" && ARROW_TOKENS.has(prev.text)) {
      // `->` 之后、`→` / `=>` 之后的第一个名字：返回类型或期望值。
      // 期望值可能是 Ident（枚举变体的裸名字），所以只在大写开头时算类型……
      // 但 `-> Odd` 也是合法的（错误类型），两者都大写开头、都是标识符。
      // 只能靠 `->` 与 `→` / `=>` 区分：返回类型在 `->` 之后。
      if (prev.text === "->") {
        out.push({ token: t, type: "type" });
        continue;
      }
    }

    if (isOp(prev, "<") || (isOp(prev, ",") && t.text.length > 0 && LANG_BUILTINS.has(t.text))) {
      // 类型参数里出现的内建类型：Result<Int, ...> 的 Int。
      out.push({ token: t, type: "type" });
      continue;
    }

    if (LANG_BUILTINS.has(t.text)) {
      out.push({ token: t, type: "type" });
      continue;
    }

    /* ---------- 变体名（不带参数、不在声明位置的引用） ---------- */

    if (variants.has(t.text)) {
      // 例如 `when ... → Err(DivideError.Odd)` 之外的裸变体名。
      out.push({ token: t, type: "enumMember" });
      continue;
    }

    /* ---------- 参数与局部名字 ---------- */

    if (params.has(t.text)) {
      out.push({ token: t, type: "parameter" });
      continue;
    }

    if (enums.has(t.text)) {
      out.push({ token: t, type: "enum" });
      continue;
    }

    // 剩余：既不是内建、也不是本文件声明过的名字。保留给 TextMate 的最低优先级规则，
    // 不强行分类——语言 v0 允许未定义名字在运行时才报错，高亮不该假装知道它是什么。
  }

  return out;
}

/* ------------------------------------------------------------------ *
 * 编码
 * ------------------------------------------------------------------ */

/**
 * 按 LSP 语义 token 的规范编码：5 个整数一组
 * `[deltaLine, deltaStartChar, length, tokenType, modifiers]`。
 *
 * 这里不用 `vscode.SemanticTokensBuilder`，是为了让 `tools/` 下的自测脚本
 * 不加载 vscode 模块也能验证编码结果。
 */
function encodeSemanticTokens(source, classified) {
  const lineStarts = [0];
  for (let i = 0; i < source.length; i += 1) {
    if (source[i] === "\n") lineStarts.push(i + 1);
  }

  const positionOf = (offset) => {
    // 二分找行号；行内列号就是 UTF-16 偏移差本身。
    let lo = 0;
    let hi = lineStarts.length - 1;
    while (lo < hi) {
      const mid = (lo + hi + 1) >> 1;
      if (lineStarts[mid] <= offset) lo = mid;
      else hi = mid - 1;
    }
    return { line: lo, character: offset - lineStarts[lo] };
  };

  const items = classified
    .map(({ token, type }) => {
      const pos = positionOf(token.start);
      return {
        line: pos.line,
        character: pos.character,
        length: token.end - token.start,
        tokenType: TYPE_INDEX[type],
      };
    })
    .filter((item) => item.tokenType !== undefined && item.length > 0);

  const sorted = [...items].sort((a, b) => {
    if (a.line !== b.line) return a.line - b.line;
    return a.character - b.character;
  });

  const data = [];
  let prevLine = -1;
  let prevChar = 0;
  for (const item of sorted) {
    const deltaLine = item.line - (prevLine === -1 ? 0 : prevLine);
    // 注意：LSP 里首行的 deltaStart 是绝对列号，之后的行是相对列号。
    const deltaStart = deltaLine === 0 ? item.character - prevChar : item.character;
    data.push(deltaLine, deltaStart, item.length, item.tokenType, 0);
    prevLine = item.line;
    prevChar = item.character;
  }

  return {
    resultId: null,
    data,
  };
}

/** 一次算完：源码 → 语义 token 数据。供扩展与自测脚本共用。 */
function semanticTokensFor(source) {
  const tokens = tokenize(source);
  return encodeSemanticTokens(source, classify(tokens));
}

module.exports = {
  KEYWORDS,
  PUNCT,
  TOKEN_TYPES,
  tokenize,
  collectDeclarations,
  classify,
  encodeSemanticTokens,
  semanticTokensFor,
};
