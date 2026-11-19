# 工作包：C 侧不透明句柄（`ForeignHandle`）切片

状态：**完成（2026-11-20）**。设计稿
[foreign-handle-design.md](../foreign-handle-design.md) 先于实现合入。

## 范围

4.1 `extern fn` 的第二种跨界形态：C 侧分配的不透明指针。本切片只做**裸传**：
类型、位置规则、能力门、发射与运行时表示、三条诊断、一个最小 C 库和一条 CTest。
回调、句柄池、自动释放、泄漏/悬垂检测不在范围内（设计稿 §7）。

## 实现要点

- **类型**：`Ty::ForeignHandle`（`ty.h` / `ty.cpp`），LLVM 表示为 `ptr`，显示名
  `ForeignHandle`。导入层 `builtinTypeNames()` 加名字（`imports.cpp`；漏了会报
  `T0403 不认识的类型`），保留字表 §5 从 19 个内建类型名改为 20 个
  （`specs/reserved-words.md`，该表与 `builtinTypeNames()` 双向比对）。
- **解析**：裸类型识别；`Option` / `Result` / 容器 / 闭包类型里出现句柄在
  `types_resolve.cpp` 拒绝。
- **检查**：任何签名（形参或返回，递归检查）提到句柄但形参表没有 `Foreign` →
  `T0479`（`types_check.cpp`）。普通函数最外层形参/返回允许裸句柄；其余位置
  `T0480`（顶层 `const`、泛型实参、闭包捕获、枚举字段、`List` 首元素等）。
  `extern fn` 白名单增加 `ForeignHandle`，返回类型另接受 `Unit`（映射 C `void`）。
- **比较/打印**：`==` / `!=` 走既有 `T0411 BinaryNotApplicable`；`println` /
  `eprintln` 走新 `T0481`。发射层不参与引用计数、相等和格式化。
- **诊断**：`T0479 ForeignHandleNeedsForeign`、`T0480 ForeignHandleMisplaced`、
  `T0481 ForeignHandleNotPrintable`（`codes.h` 末尾，X-macro 格式）。`T0482` /
  `T0483` 保留未用。
- **运行时**：没有任何新运行时支持。句柄就是 C 给的地址；`null` 是合法值，
  语言不检查；释放由调用方显式调 extern `free` / `destroy`。

## 测试与夹具

- **最小 C 库**：`cpp/tests/support/ffi_handle_support.cpp`，导出
  `thesis_fh_new`（malloc + 复制）、`thesis_fh_len`、`thesis_fh_char`、
  `thesis_fh_identity`（把地址当 `Int`，用来证明「同一个句柄」）、
  `thesis_fh_free`。CMake 目标 `ffi_handle_support`（静态库）。
- **CTest `ffi_handle`**：`cpp/tests/ffi_handle.cpp`。链接最小库后跑
  `thesis test`：创建 → 传回 C 量长度/取字符 → 同一个句柄身份一致 → 释放；
  覆盖普通函数返回句柄（`round_trip_via_return`）和空字符串。
  另外对三个反例夹具做四件事（`check` 拒绝、JSON 带码、short 带同一码、
  `test` 同样拒绝），并单独断言 `h == h` 报 `T0411`。没有 clang 时跳过链接
  部分（保留检查部分）。
- **反例夹具**：`fixtures/err-foreign-handle-cap.ths`（`T0479`）、
  `err-foreign-handle-field.ths`（`T0480`，枚举字段）、
  `err-foreign-handle-print.ths`（`T0481`）。golden 快照已重刷，新增三条。
- **例子**：`examples/foreign_handle.ths` 走标准 C 运行时的 `_strdup` /
  `strlen` / `free`，两条 example 通过。

## 实测结果

所有命令在 `cpp/` 下、`LLVM_ROOT=F:/thesis-lang/.llvm/clang+llvm-23.1.5-x86_64-pc-windows-msvc`、
`CMAKE_BUILD_PARALLEL_LEVEL=2`：

| 命令 | 结果 |
|---|---|
| `cmd //c build.cmd` | 122/122 构建通过 |
| `ctest --test-dir build -R "ffi\|golden\|reserved_word\|diagnostics\|docs_\|explain\|unit"` | **8/8 通过**，129.21 s |
| 其中 `ffi_handle` | 通过，1.27 s |
| `ffi_handle_tests.exe ./build/bin/thesis.exe` | `foreign handle 测试通过` |
| `thesis test ../examples` | **1091 个例子通过**（含新例 2 条） |
| `thesis test ../examples/foreign_handle.ths` | **2 个例子通过** |

golden 快照：`tests/diagnostics.golden.json` 新增 `T0479` / `T0480` / `T0481`
三条，无其他差异。

## 未完成 / 后续

- **泄漏不检测**：不写 `fh_free` 就是泄漏，本切片按设计不报告；悬垂使用同样不检测。
- **没有自动释放**：没有 `drop` / finalizer / RAII 包装；释放是显式 extern 调用。
- **没有回调**：C 调 thesis 的函数指针仍未定义。
- **没有句柄池 / 包装对象**：`ForeignHandle` 只能裸传，不能进容器/字段/闭包。
- **`T0482` / `T0483` 未使用**：留给后续句柄池或所有权跟踪。
- 测试的最小库目前按 Windows/MSVC 运行时构造（`_strdup` 路径）；POSIX 下
  `ffi_handle` 的链接段会按现有规则跳过，只保留检查断言。
