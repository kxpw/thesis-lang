# Stage 2 minimal standard library

`import std/path` is not required yet: these builtins are globally available, following the existing collection builtin convention.

- `Path`: UTF-8 path value represented at runtime as text.
- `path_join(base: Text | Path, child: Text | Path) -> Path`: joins using `std::filesystem::path`; output separators are normalized to `/`.
- `path_name(path: Text | Path) -> Text`: returns the final path component.
- `env_get(name: Text | Path, fallback: Text | Path) -> Text`: returns the process environment value or the explicit fallback. This avoids depending on unfinished `Option`.

Not implemented: file read/write, directory iteration, path canonicalization/existence checks, `Result`-based I/O errors, command-line argument access, environment mutation, and `Option`-returning environment lookup. Path argument validation is limited to non-null runtime pointers; paths are not checked for existence or sandboxed.

Run the executable example with `thesis test ../examples/stdlib.ths` and the full suite with `ctest --test-dir build`.
