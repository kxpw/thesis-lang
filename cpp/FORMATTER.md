# Source formatter

From `cpp`, use the executable in `build/bin`:

```text
build/bin/thesis format source.ths
build/bin/thesis format --check source.ths
```

`format` writes the formatted source to stdout. It never writes the input file.
`format --check` produces no source output and exits with 0 when the input is
already formatted, or 1 when formatting is needed. Invalid syntax, unreadable
files, invalid arguments and output failures also return a nonzero status.
Syntax errors use the existing `--error-format=human|short|json` diagnostics.
The command accepts exactly one file; it does not scan directories, resolve
imports, type-check, or execute source code.

## Current formatting rules

- Convert each existing block indentation level to two spaces.
- Round comment and parenthesized continuation indentation to the surrounding
  levels. Do not wrap expressions or change spaces between tokens.
- Remove trailing spaces and tabs outside strings and comments.
- Add a final newline if missing; preserve existing blank lines and LF/CRLF.

All comment text, including trailing whitespace after `#`, stays unchanged.
Leading indentation before a comment can change. Ordinary strings, escapes,
interpolation text, triple-quoted strings, and intent text stay byte-for-byte
unchanged. Indentation inside a multiline literal, including whitespace before
its closing quotes, is literal content and stays unchanged. On Windows, stdout
uses binary mode during output so CRLF inside literals is not translated.

The formatter validates syntax before and after formatting. It uses lexer
indentation tokens and protected source ranges, rather than rebuilding text
from the AST. Formatting is idempotent. Invalid indentation, including tabs
rejected by the lexer, produces a diagnostic instead of an attempted repair.

## Regression tests

Build with `build.cmd` and the configured LLVM 23.1.5 package, then run from
`cpp`:

```text
build/bin/formatter_tests build/bin/thesis.exe
```

The same tests are registered as `formatter` with CTest. They cover exact source
bytes, comments, ordinary and triple-quoted strings, interpolation, nested
indentation, continuation lines, CRLF, final newlines, repeated formatting,
syntax rejection, CLI exit codes, diagnostics, and input-file preservation.
Every file in `../examples` is also formatted twice, reparsed, and checked for
unchanged token content and structural token kinds.
