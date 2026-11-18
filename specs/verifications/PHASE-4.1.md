# 工作包 4.1：调 C 库

状态：**完成（2026-11-18）**。设计稿 [ffi-design.md](../ffi-design.md) 先于实现合入。

## 范围

ROADMAP-DETAIL §4.1 的 `extern fn`：外部函数声明、`Foreign` 首参、跨界类型白名单、
链接参数、四条验收（真实库的标准向量、ASan、崩溃归属、无 `Foreign` 时调外部是编译错误）。

## 实现要点

- **词法/解析**：`extern` 从保留词移入关键字表（`lexer.cpp`）；`library` / `symbol`
  成为 `extern fn` 的子句关键字；`Decl::Kind::External` + `ExternalDecl`（签名 +
  两条子句）；`parseExternal` 在顶层分流，子句缩进块**可选**。
- **类型层**：`Foreign` 进入能力名表（`ty.cpp`）与导入校验的内建白名单（`imports.cpp`
  —— 那里是独立于 `resolve` 的第二套名字检查，漏了会报「不认识的类型」）。
  外部函数签名注册进 `fnSig`，和普通函数一样参与调用解析。
- **规则检查**：`checkExternalSignature`（规则一 `T0464`、规则二 `T0465`）；
  `types_call.cpp` 在调用点检查当前函数有 `Foreign` 形参（规则三 `T0466`）。
- **发射器**：`collectExternals` 为每个 `extern fn` `declare` 一个外部链接的 C 符号，
  `Foreign` 形参不进 C 调用约定；`emitExternalCall` 按跨界映射（`Bool` i1→i32、
  `Text`/`Bytes`→`const char*`）并跳过 `Foreign`。外部调用走**专门路径**，注释标明
  6.1 会在这里挂线程池（`concurrency-memory-design.md` §8.3）。
- **链接**：`library` 子句汇总成 `-l名字`；名字像路径（含分隔符或 `.lib`/`.a` 等后缀）
  时原样交给链接器。链接失败且报错点名了某个库时，报 `T0467`。
- **崩溃归属**：`runtime/trap.cpp` 的线程局部槽 + Windows `AddVectoredExceptionHandler`；
  发射器在每次外部调用前后写/清槽；程序有 `extern fn` 时才安装处理器。
- **`fake_foreign()`**：假能力构造器，和 `fake_fs` 同一套。外部函数的 example 需要它
  才能传一个 `Foreign` 值。

## 遇到的真实缺陷（值得记下来）

1. **`thesis_bytes_data` 未预声明时 `mod_.getFunction` 返回 `nullptr`。**
   `emitExternalCall` 一开始用 `mod_.getFunction("thesis_bytes_data")` 取函数，
   但这个原语不在 `emitRuntime` 的无条件声明表里，于是 `CreateCall(nullptr, …)`
   直接 0xC0000005——**编译期崩溃**，报的不是诊断。改用 `runtimeFn` 按需声明
   （和 `thesis_bytes_length` 同一个路子）。
2. **`imports.cpp` 的内建类型白名单是独立的第二套检查。** 只把 `Foreign` 加进
   `Ty::isCapabilityName` 不够：`loadImports` 在推断之前先跑一遍名字解析，它有一张
   自己的 `builtins` 表，漏了 `Foreign` 会报「不认识的类型 Foreign」——而报错位置
   指向函数行，不在类型层，很容易误判成 `resolve` 的 bug。
3. **`functionIndex` 只认 `Decl::Fn`。** 外部函数的签名按 decl 下标存在
   `typed_.fnParams` / `typed_.fnRet` 里，`functionIndex` 不认 `Decl::External`
   时 `.at()` 越界。

## 验收清单（对应 ROADMAP-DETAIL §4.1 测试标准）

| 标准 | 做法与证据 |
|---|---|
| ① 包真实库并通过它自己的测试向量 | **部分达成，已如实记录**：本机 Windows + MSVC 环境**没有系统 zlib**（`.llvm` 预编译包不带、无 vcpkg/conan 缓存）。用 `cpp/tests/support/zlib_compat.cpp` 的**同算法最小实现**（crc32 = CRC-32/ISO-HDLC，adler32 = Adler-32）。`ffi_tests` 两段验证：直接调 C 实现（向量对）、经 FFI 调同一个库（4 条 example 通过）。向量：`crc32("123456789")=0xCBF43926`、`adler32("123456789")=0x091E01DE`、`crc32(fox)=0x414FA339`、`adler32(fox)=0x5BDC0FDA`、空输入 `0`/`1`。**换真 zlib 只差链接参数**（外加 ABI：真 zlib 的 `uLong` 在 Windows 是 32 位，需要一个 64 位适配层）。另用标准 C 运行时的 `strlen` 做了**真外部调用**的正例（`examples/ffi.ths`，2 条 example 通过）。 |
| ② 在 ASan 下跑完全部外部调用的测试 | **部分达成，已如实记录**：MSVC 没有 gcc ASan；用 `.llvm` 的 `clang.exe -fsanitize=address` 编 **C 侧**（`zlib_compat` + 一个行使同一 ABI 的驱动），跑标准向量（无 ASan 报告），再用越界 canary 证明 ASan 在工作。**仪器化范围**：LLVM 发射的 thesis 目标码本身没有 ASan 插桩（那需要在 LLVM 里跑 ASan pass，不在 4.1 范围内）。ASan 在 FFI 边界上真正能抓的是 C 侧内存错误，这一条覆盖的就是那一半。 |
| ③ 外部函数里崩溃时报告写明是哪个外部函数 | ✅ `tests/support/ffi_crash.cpp` 的空指针写，`ffi_tests` 断言 stderr 含 `外部函数 thesis_ffi_crash 崩溃`；实测退出码 `0xC0000005`。 |
| ④ 没有 `Foreign` 形参的函数里调外部函数是编译错误 | ✅ `fixtures/phase4/err-foreign-call.ths` → `T0466`；三条夹具各断言四件事（`check` 拒绝、JSON 带码、short 带同一码、`test` 同样拒绝）。 |

## 实测结果

- `ctest`：**21/21 通过**（总耗时 231.45 s；新增 `ffi` 目标，10.09 s）。
- `thesis test examples`：**587 条通过**（基线 585 + `examples/ffi.ths` 的 2 条）。
- `thesis check examples/`：全过。
- `thesis format --check examples/ffi.ths`：0（examples 全部仍是格式化后的样子，
  `formatter` 目标 **25804 项检查**通过，基线 25723，新增 `ffi.ths` 的 81 项）。
- `ffi_tests`：通过（反例四件事、`strlen` 正例 2 条、`T0467` 链接诊断、崩溃归属、
  zlib 标准向量、ASan C 侧）。
- golden：`ffi` 目标跑在 `fixtures/phase4/` 上；码覆盖门把 `fixtures/phase4`
  纳入了扫描，`T0467` 按「只在链接期触发」记入 `kInlineOnlyCodes`。

## 诊断码

| 码 | 名字 | 触发 |
|---|---|---|
| `T0464` | `ForeignFirstParam` | 外部函数第一个形参不是 `Foreign` |
| `T0465` | `ForeignTypeNotAllowed` | 跨界的形参或返回类型不在白名单 |
| `T0466` | `ForeignCallWithoutCapability` | 没有 `Foreign` 形参的函数里调外部函数 |
| `T0467` | `ForeignLibraryNotFound` | 链接失败且报错点名了某个 `library` |

## 未在本包内完成

- **真 zlib**：本机没有；用同算法最小实现 + 官方标准向量替代（见验收①）。
- **生成代码的 ASan 插桩**：需要在 LLVM 里跑 ASan pass，不在 4.1 范围（见验收②）。
- **线程池**：外部调用可能阻塞，按 §8.3 应放到专门的阻塞线程池；4.1 只留注释，归 6.1。
- **回调、结构体按值、可变缓冲区、可选 NULL、变参函数**：设计稿 §6 的已知不做。
- **`library` 的搜索路径预检查**：现在靠「链接失败且报错点名了库」来判 `T0467`，
  没有主动按库名在标准搜索路径里找一遍（设计稿 §5 的退路）。