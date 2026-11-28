export const thesisLanguage = {
  name: "thesis",
  scopeName: "source.thesis",
  repository: {},
  patterns: [
    { match: '"(?:[^"\\\\\n]|\\\\.)*"', name: "string.quoted.double.thesis" },
    { match: "\\b(fn|intent|example|when|otherwise|enum|true|false|and|or|let|const|match|not|import|as|while|for|in|break|continue|pub|trait|impl|extern|library|symbol|spawn|derive)\\b", name: "keyword.thesis" },
    { match: "\\b[A-Z][A-Za-z0-9_]*\\b", name: "entity.name.type.thesis" },
    { match: "\\b[0-9]+\\b", name: "constant.numeric.thesis" },
  ],
};
