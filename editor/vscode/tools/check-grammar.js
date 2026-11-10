"use strict";

/**
 * thesis 语法高亮的自测。不依赖 vscode，也不依赖网络。
 *
 * 检查的是**文法与词法器的假设**，不是像素：
 *
 *   1. 所有 JSON 都能解析；
 *   2. TextMate 文法里每个 `include` 都指向真实存在的规则；
 *   3. 用 `vscode-textmate` + oniguruma 真正跑一遍 samples/，断言关键 token 的 scope
 *      ——这是最接近「编辑器里看到什么」的离线验证；
 *   4. 语义高亮：词法器、声明收集、分类、LSP 编码，逐条断言；
 *   5. 仓库里所有 .ths 都不许让高亮代码抛异常。
 *
 * 用法：
 *   node tools/check-grammar.js
 *
 * 第 3 步需要 vscode-textmate / vscode-oniguruma，是**开发期依赖**：
 *   npm install   # 在 editor/vscode/ 下
 * 没装就跳过第 3 步，并明确报告跳过——扩展本身零依赖。
 */

const fs = require("node:fs");
const path = require("node:path");

const ROOT = path.resolve(__dirname, "..");
const REPO = path.resolve(ROOT, "..", "..");

let failures = 0;
let checks = 0;
const skipped = [];

function ok(condition, message, detail) {
  checks += 1;
  if (condition) {
    console.log(`  ✓ ${message}`);
  } else {
    failures += 1;
    console.log(`  ✗ ${message}`);
    if (detail) console.log(`      ${detail}`);
  }
}

function section(title) {
  console.log(`\n${title}`);
}

function readJson(rel) {
  return JSON.parse(fs.readFileSync(path.join(ROOT, rel), "utf8"));
}

function readText(file) {
  return fs.readFileSync(file, "utf8");
}

/* ------------------------------------------------------------------ *
 * 准备
 * ------------------------------------------------------------------ */

const grammar = readJson("syntaxes/thesis.tmLanguage.json");
const pkg = readJson("package.json");
const syntax = require(path.join(ROOT, "lib", "thesis-syntax.js"));
const samplesDir = path.join(ROOT, "samples");

/** 样本：语法与语义断言都用它。 */
const samples = Object.fromEntries(
  fs.readdirSync(samplesDir)
    .filter((f) => f.endsWith(".ths"))
    .map((f) => [f, readText(path.join(samplesDir, f))]),
);

/* ------------------------------------------------------------------ *
 * 1. 文件结构
 * ------------------------------------------------------------------ */

section("1. 文件结构");
ok(grammar.scopeName === "source.thesis", "语法 scopeName 是 source.thesis");
ok(
  pkg.contributes.languages.some((l) => l.extensions.includes(".ths")),
  "package.json 注册了 .ths",
);
ok(readJson("language-configuration.json") !== null, "language-configuration.json 可解析");
ok(
  pkg.contributes.grammars.some((g) => g.path === "./syntaxes/thesis.tmLanguage.json"),
  "package.json 指向 syntaxes/thesis.tmLanguage.json",
);

/* ------------------------------------------------------------------ *
 * 2. 文法引用完整
 * ------------------------------------------------------------------ */

section("2. 文法引用");

const includes = [];
const regexes = [];

function walk(node) {
  if (!node || typeof node !== "object") return;
  if (Array.isArray(node)) {
    node.forEach(walk);
    return;
  }
  if (typeof node.include === "string" && node.include.startsWith("#")) {
    includes.push(node.include.slice(1));
  }
  for (const key of ["match", "begin", "end"]) {
    if (typeof node[key] === "string") {
      regexes.push({ pattern: node[key], where: `${node.name || node.include || "?"} ${key}` });
    }
  }
  for (const value of Object.values(node)) walk(value);
}

walk(grammar);

const missing = [...new Set(includes)].filter((name) => !(name in grammar.repository));
ok(missing.length === 0, `所有 include 都有对应规则（${new Set(includes).size} 个规则被引用）`, missing.join(", "));

/* ------------------------------------------------------------------ *
 * 3 + 4. 真正的 TextMate 分词 + 语义高亮
 * ------------------------------------------------------------------ */

/** 断言集：`[样本文件, 行号, 子串, 期望 scope]`。行号从 1 开始。 */
const SCOPE_EXPECTATIONS = [
  ["greet.ths", 1, "fn", "storage.type.function"],
  ["greet.ths", 1, "greet", "entity.name.function"],
  ["greet.ths", 1, "name", "variable.parameter"],
  ["greet.ths", 1, "Text", "storage.type.type"],
  ["greet.ths", 1, "->", "keyword.operator.arrow.return"],
  ["greet.ths", 3, "intent", "keyword.other.intent"],
  // intent 的正文就是普通字符串——故意见 tools/probe-intent.js 里记录的那个坑。
  ["greet.ths", 3, '"返回一行问候。"', "string.quoted.double"],
  ["greet.ths", 4, "example", "keyword.other.example"],
  ["greet.ths", 4, "greet", "entity.name.function.call"],
  ["greet.ths", 4, '"world"', "string.quoted.double"],
  ["greet.ths", 4, "=>", "keyword.operator.arrow.example"],
  ["greet.ths", 7, "otherwise", "keyword.control.otherwise"],
  ["greet.ths", 7, "→", "keyword.operator.arrow.guard"],

  ["half.ths", 1, "enum", "storage.type.enum"],
  ["half.ths", 1, "DivideError", "entity.name.type.enum"],
  ["half.ths", 4, "Result", "storage.type.type"],
  ["half.ths", 4, "Int", "storage.type.type"],
  ["half.ths", 4, "DivideError", "storage.type.type"],
  ["half.ths", 8, "DivideError", "storage.type.type"],
  ["half.ths", 8, "Odd", "variable.other.enummember"],
  ["half.ths", 11, "when", "keyword.control.when"],
  ["half.ths", 11, "%", "keyword.operator"],
  ["half.ths", 11, "==", "keyword.operator.comparison"],
  ["half.ths", 12, "/", "keyword.operator"],
  ["half.ths", 14, "#", "comment.line"],
  ["half.ths", 2, "Odd", "source.thesis"],

  // rich.ths：12 行起是签名、单行 intent、守卫表与三引号 intent。
  ["rich.ths", 13, "intent", "keyword.other.intent"],
  ["rich.ths", 13, '"把整数的符号分类', "string.quoted.double"],
  ["rich.ths", 14, "Ok", "source.thesis"],
  ["rich.ths", 14, "Negative", "variable.other.enummember"],
  ["rich.ths", 17, "when", "keyword.control.when"],
  ["rich.ths", 17, "<", "keyword.operator"],
  ["rich.ths", 28, '"""', "punctuation.definition.string.begin"],
  ["rich.ths", 29, "这个 intent", "string.quoted.double.block"],
  ["rich.ths", 30, "→", "string.quoted.double.block"],
  // 第 33 行在三引号 intent 之后：必须回到代码，不能还留在字符串里。
  ["rich.ths", 33, "otherwise", "keyword.control.otherwise"],
  ["rich.ths", 33, "name", "source.thesis"],
  // 两个三引号之间的正文行（第 29、30 行）同属 block 字符串。
  ["rich.ths", 29, "这个 intent", "string.quoted.double.block"],

  // match.ths：关键字、分支头部的全名、以及分支里的体。
  ["match.ths", 9, "match", "keyword.control.match"],
  ["match.ths", 10, "Shape", "entity.name.type.enum"],
  ["match.ths", 10, "Circle", "entity.name.function.variant"],
  ["match.ths", 10, "→", "keyword.operator.arrow.guard"],
  // 三引号字符串里出现 `match` 也只是文本 —— intent 不长在语法上。
  ["match.ths", 6, "match", "string.quoted.double"],

  // interp.ths：插值是一段，转义的花括号是另一段。
  ["interp.ths", 4, "name", "variable.other.interpolation"],
  ["interp.ths", 8, "literal", "string.quoted.double"],

  // import.ths：`import` 是关键字，路径是字面量而不是标识符。
  ["import.ths", 1, "import", "keyword.control.import"],
  ["import.ths", 1, "lib/math", "string.unquoted.import-path"],

  // when.ths：表达式形态的 when 和函数体里那张表同一个颜色。
  ["when.ths", 6, "when", "keyword.control.when"],

  // list.ths：`[` 和 `]` 是括号，里面的数字是数字。
  ["list.ths", 3, "3", "constant.numeric"],
];

async function runTextMate() {
  let vscodeTextmate;
  let oniguruma;
  try {
    vscodeTextmate = require("vscode-textmate");
    oniguruma = require("vscode-oniguruma");
  } catch {
    skipped.push("第 3 步（TextMate 分词）：未安装 vscode-textmate / vscode-oniguruma");
    console.log("  - 跳过：在 editor/vscode/ 下执行 `npm install` 后重跑");
    return null;
  }

  // vscode-oniguruma 2.x 的 loadWASM 是异步的，而 OnigString 的构造器会同步检查
  // 它有没有被调用过。官方给出的写法就是在 createOnigString 里懒初始化一次。
  const wasmPath = path.join(ROOT, "node_modules", "vscode-oniguruma", "release", "onig.wasm");
  const wasmBin = fs.readFileSync(wasmPath).buffer;
  let initPromise = null;
  const ensureLoaded = () => {
    if (!initPromise) initPromise = oniguruma.loadWASM(wasmBin);
    return initPromise;
  };

  const onigLib = Promise.resolve({
    createOnigScanner: (patterns) => new oniguruma.OnigScanner(patterns),
    createOnigString: (s) => {
      void ensureLoaded();
      return new oniguruma.OnigString(s);
    },
  });

  // 先等一次，确保首个 tokenize 之前 WASM 已就绪。
  await ensureLoaded();

  // 逐条编译检查。这一步很重要：oniguruma 里一条规则编译失败，vscode-textmate
  // 不会报错，而是**静默跳过**——整套文法看起来还在，但那条规则永远不生效。
  // （踩过的坑：`(?<=\s)(?=不是引号)` 这种在先行断言里带变长分支的写法。）
  {
    const broken = [];
    for (const { pattern, where } of regexes) {
      try {
        new oniguruma.OnigScanner([pattern]);
      } catch (error) {
        broken.push(`${where}: ${pattern}\n        ${error.message}`);
      }
    }
    ok(broken.length === 0, `${regexes.length} 条正则都能被 oniguruma 编译`, broken.join("\n      "));
  }

  const registry = new vscodeTextmate.Registry({
    onigLib,
    loadGrammar: async (scopeName) => (scopeName === grammar.scopeName ? grammar : null),
  });

  const g = await registry.loadGrammar(grammar.scopeName);
  if (!g) throw new Error("文法加载失败");

  // 每个样本：逐行分词，记下每一行的 token。
  const tokenized = {};
  for (const [file, text] of Object.entries(samples)) {
    const lines = text.split("\n");
    let ruleStack = vscodeTextmate.INITIAL;
    tokenized[file] = [];
    for (const line of lines) {
      const r = g.tokenizeLine(line, ruleStack);
      tokenized[file].push(r.tokens);
      ruleStack = r.ruleStack;
    }
  }

  function lookup(file, lineNumber, needle) {
    const lines = samples[file].split("\n");
    const line = lines[lineNumber - 1];
    if (line === undefined) return { error: `第 ${lineNumber} 行不存在` };
    const col = line.indexOf(needle);
    if (col < 0) return { error: `第 ${lineNumber} 行找不到 ${JSON.stringify(needle)}` };
    // 落在引号开头时，要继续看引号后的第一个字符——开头引号只被标成
    // punctuation.definition.string.begin，它本身不代表「这整段是字符串」。
    let probe = col;
    if (needle[0] === '"') probe = col + 1;
    const tokens = tokenized[file][lineNumber - 1];
    const hit = tokens.find((t) => t.startIndex <= probe && probe < t.endIndex);
    return { scope: hit ? hit.scopes[hit.scopes.length - 1] : "(none)", col, tokens };
  }

  let checked = 0;
  let bad = 0;
  for (const [file, lineNumber, needle, expected] of SCOPE_EXPECTATIONS) {
    const found = lookup(file, lineNumber, needle);
    checked += 1;
    if (found.error) {
      bad += 1;
      console.log(`      ${file}:${lineNumber} ${JSON.stringify(needle)} → ${found.error}`);
    }
  }
  ok(bad === 0, `断言样本都能定位到（${checked} 条）`);

  for (const [file, lineNumber, needle, expected] of SCOPE_EXPECTATIONS) {
    const found = lookup(file, lineNumber, needle);
    if (found.error) continue;
    ok(
      found.scope.includes(expected),
      `${file}:${lineNumber} ${JSON.stringify(needle)} → ${expected}`,
      found.scope.includes(expected) ? "" : `实际是 ${found.scope}`,
    );
  }

  return { lookup };
}

/* ------------------------------------------------------------------ *
 * 语义高亮
 * ------------------------------------------------------------------ */

function runSemantic() {
  section("5. 语义高亮（词法 + 声明收集 + 分类 + 编码）");

  // 5a. 词法：字符串与注释里的关键字不算关键字。
  {
    const src = [
      "fn f(n: Int) -> Int",
      '  intent "when otherwise → fn"',
      "  # when n → 1",
      "  example f(1) => 2",
      "  otherwise → n",
    ].join("\n");
    const toks = syntax.tokenize(src);
    const kws = toks.filter((t) => t.kind === "kw").map((t) => t.text);
    ok(
      JSON.stringify(kws) === JSON.stringify(["fn", "intent", "example", "otherwise"]),
      "字符串与注释里的关键字不算关键字",
      JSON.stringify(kws),
    );
    // 只有最后一行那个 `→` 是运算符；字符串里与注释里的那两个不是。
    const arrows = toks.filter((t) => t.kind === "op" && t.text === "→");
    ok(arrows.length === 1 && arrows[0].line === 4, "字符串与注释里的 → 不被当成运算符", `${arrows.length} 个`);
    ok(toks.filter((t) => t.kind === "string").length === 1, "两个引号包成一个字符串 token");
  }

  // 5b. 三引号必须优先于普通字符串（lexer.rs 的顺序）。
  {
    const toks = syntax.tokenize('fn f()\n  intent """a\nb"""\n');
    const strings = toks.filter((t) => t.kind === "string");
    ok(strings.length === 1 && strings[0].text === '"""a\nb"""', "三引号字符串整体是一个 token");
    ok(strings.length === 1 && strings[0].terminated !== false, "三引号字符串已闭合");
  }

  // 5c. 声明收集。
  {
    const src = readText(path.join(REPO, "examples", "half.ths"));
    const { functions, enums, variants } = syntax.collectDeclarations(syntax.tokenize(src));
    ok(functions.has("half"), "收集到函数 half", [...functions].join(","));
    ok(enums.has("DivideError"), "收集到枚举 DivideError", [...enums.keys()].join(","));
    ok(variants.get("Odd") === "DivideError", "收集到变体 Odd → DivideError");
    ok(!functions.has("Ok"), "内建 Ok 不会被当成声明的函数");
    ok(!functions.has("example"), "关键字不会被收集成函数名");
  }

  // 5d. 分类。
  const classifyCases = [
    {
      file: "half.ths",
      expect: [
        ["half", "function"],
        ["DivideError", "enum"], // fn 声明 + 签名 + 变体声明，全部是 enum
        ["Odd", "enumMember"], // 变体声明与 DivideError.Odd 的成员
        ["n", "parameter"],
        ["Int", "type"],
        ["Result", "type"],
        ["Ok", "constructor"],
        ["Err", "constructor"],
      ],
    },
    {
      file: "greet.ths",
      expect: [
        ["greet", "function"],
        ["name", "parameter"],
        ["Text", "type"],
        ["world", undefined], // 字符串内容不是 token
      ],
    },
    {
      file: "rich.ths",
      expect: [
        // 声明处是 enum；`Result<Sign, Fail>` 里作为类型参数出现，是 type。
        ["Sign", "mixed"],
        ["Negative", "enumMember"],
        ["Zero", "enumMember"],
        ["Positive", "enumMember"],
        ["classify", "function"],
        ["label", "parameter"],
        ["n", "parameter"],
        ["Ok", "constructor"],
      ],
      // mixed：允许同一名字在不同位置有不同分类，逐个位置断言。
      positions: [
        ["Sign", 7, "enum"], // enum Sign
        ["Sign", 12, "type"], // -> Result<Sign, Fail>
        ["Sign", 17, "enum"], // Ok(Sign.Negative)
      ],
    },
    {
      file: "main.ths",
      expect: [["println", "builtinFunction"]],
    },
  ];

  for (const { file, expect, positions } of classifyCases) {
    const src = samples[file];
    const classified = syntax.classify(syntax.tokenize(src));
    for (const [name, type] of expect) {
      const hits = classified.filter((c) => c.token.text === name);
      if (type === undefined) {
        ok(hits.length === 0, `${file}: ${name} 不该出现在分类结果里`, `${hits.length} 处`);
        continue;
      }
      if (type === "mixed") {
        // 同一名字在不同位置有不同分类——交给 positions 逐条断言。
        ok(hits.length > 0, `${file}: ${name} 有分类结果（${hits.length} 处，按位置断言）`);
        continue;
      }
      ok(
        hits.length > 0 && hits.every((h) => h.type === type),
        `${file}: ${name} 全部是 ${type}（${hits.length} 处）`,
        hits.map((h) => `第${h.token.line + 1}行=${h.type}`).join(", ") || "一处都没分类",
      );
    }
    for (const [name, lineNumber, type] of positions || []) {
      const hits = classified.filter((c) => c.token.text === name && c.token.line === lineNumber - 1);
      ok(
        hits.length > 0 && hits.every((h) => h.type === type),
        `${file}:${lineNumber} ${name} → ${type}`,
        hits.map((h) => h.type).join(", ") || "这一行没有分类结果",
      );
    }
  }

  // 5e. 编码符合 LSP 的 5 元组约定。
  {
    const src = samples["greet.ths"];
    const { data } = syntax.semanticTokensFor(src);
    ok(data.length % 5 === 0 && data.length > 0, `语义 token 编码长度是 5 的倍数（${data.length}）`);

    // 解开编码，逐条核对「line / character / length / type」落在源码的正确位置。
    const decoded = [];
    let line = 0;
    let char = 0;
    for (let i = 0; i < data.length; i += 5) {
      line += data[i];
      char = data[i] === 0 ? char + data[i + 1] : data[i + 1];
      decoded.push({ line, char, length: data[i + 2], type: data[i + 3] });
    }
    const monotonic = decoded.every(
      (d, k) =>
        d.line >= 0 &&
        d.length > 0 &&
        (k === 0 || d.line > decoded[k - 1].line || (d.line === decoded[k - 1].line && d.char > decoded[k - 1].char)),
    );
    ok(monotonic, "解码后位置严格递增");

    const lines = src.split("\n");
    const textOf = (d) => lines[d.line].slice(d.char, d.char + d.length);
    const greetToken = decoded.find((d) => textOf(d) === "greet");
    ok(
      greetToken && syntax.TOKEN_TYPES[greetToken.type] === "function",
      "编码里第一个 greet 是 function",
      greetToken ? syntax.TOKEN_TYPES[greetToken.type] : "没找到",
    );
    ok(
      decoded.every((d) => syntax.TOKEN_TYPES[d.type] !== undefined),
      "所有 token 类型都在 legend 里",
    );
  }

  // 5f. 健壮性：仓库里所有 .ths 都不许抛异常。
  {
    const files = [];
    for (const dir of [path.join(REPO, "examples"), path.join(REPO, "cpp", "fixtures"), samplesDir]) {
      for (const f of fs.readdirSync(dir)) {
        if (f.endsWith(".ths")) files.push(path.join(dir, f));
      }
    }
    const broken = [];
    for (const f of files) {
      try {
        const src = readText(f);
        syntax.tokenize(src);
        syntax.semanticTokensFor(src);
      } catch (error) {
        broken.push(`${path.relative(REPO, f)}: ${error.message}`);
      }
    }
    ok(broken.length === 0, `仓库里 ${files.length} 个 .ths 都能跑完高亮`, broken.join("; "));
  }

  // 5g. 半截输入（编辑器里敲到一半的状态）不许抛异常。
  {
    const partials = ['fn f(n: Int', 'fn f\n  intent "', 'enum X\n  A(', 'fn f() -> Result<Int,', '" unclosed', "when("];
    let bad = 0;
    for (const p of partials) {
      try {
        syntax.semanticTokensFor(p);
      } catch (error) {
        bad += 1;
        console.log(`      ${JSON.stringify(p)}: ${error.message}`);
      }
    }
    ok(bad === 0, `敲到一半的 ${partials.length} 种输入都不抛异常`);
  }
}

/* ------------------------------------------------------------------ *
 * 入口
 * ------------------------------------------------------------------ */

(async () => {
  await runTextMate();
  runSemantic();

  console.log("");
  if (skipped.length) console.log(`跳过：${skipped.join("；")}。`);
  console.log(`${checks - failures}/${checks} 项通过。`);
  process.exit(failures === 0 ? 0 : 1);
})().catch((error) => {
  console.error("自测脚本本身出错：", error);
  process.exit(1);
});
