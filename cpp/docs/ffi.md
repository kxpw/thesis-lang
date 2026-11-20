# 调 C 库：`extern fn`（4.1）

状态：**已落地**。设计稿 [specs/ffi-design.md](../../specs/ffi-design.md)，
验收记录 [specs/verifications/PHASE-4.1.md](../../specs/verifications/PHASE-4.1.md)。

## 形状

外部函数声明写在**程序顶层**，和 `fn` / `enum` / `const` 同级。它没有函数体：

```thesis
extern fn crc32(ffi: Foreign, seed: Int, data: Bytes, length: Int) -> Int
  library "z"
  symbol "crc32"

fn crc32_of_123456789(ffi: Foreign) -> Int
  intent "zlib 标准向量：crc32(\"123456789\") == 0xCBF43926。"
  example crc32_of_123456789(fake_foreign()) => 3421780262
  otherwise → crc32(ffi, 0, text_bytes("123456789"), 9)
```

两条子句：

| 子句 | 可选 | 含义 |
|---|---|---|
| `library "z"` | 是 | 链接时追加这个库（`-lz`；路径形式原样交给链接器）。不写表示符号在链接时已经能解析（比如标准 C 运行时） |
| `symbol "crc32"` | 是 | C 侧的符号名；缺省就是 thesis 函数名。`symbol "abs"` 这种改名的写法靠它 |

## 三条规则

**规则一：第一个形参必须是 `Foreign` 能力。** 调 C 库是「什么都可能发生」的口子：
C 侧可能崩、可能阻塞、可能吃掉指针。签名上要看得出这件事，否则「没有能力参数的函数
是纯的」这句话对调 C 库就不成立。

**规则二：能跨过去的类型只有 `Int`、`Float`、`Bool`、`Bytes`、`Text`、`ForeignHandle`。**
第二个形参起、以及返回类型，都必须落在这张白名单里（返回类型另接受 `Unit`，见
「不透明句柄」）。其余类型报 `T0465`。

**规则三：没有 `Foreign` 形参的函数里调外部函数是编译错误。** 和高层 I/O 内建要
`Console` / `Fs` 是同一条思路（`T0462`）；外部调用报 `T0466`。

`Foreign` 是一个能力，和 `Fs` / `Console` 同一层：只能从形参来、只能往下传。
捕获进闭包、存进集合、放进枚举字段、作为返回值，都是 `T0461` `CapabilityEscapes`。

## 类型跨界规则

| thesis | C 侧 | 发射 |
|---|---|---|
| `Int`（i64） | `int64_t` / `long long` | 直接传 i64 |
| `Float`（binary64） | `double` | 直接传 double |
| `Bool`（i1） | `int` | 传参时零扩展到 i32；返回时截断到 i1 |
| `Text` | `const char*` | `thesis_text_data` 解出字节指针（带长度前缀、结尾 NUL） |
| `Bytes` | `const char*` | `thesis_bytes_data` 解出字节指针（可含 NUL） |
| `ForeignHandle` | `void*` | 不透明句柄，直接传指针（不复制、不解引用） |

`Foreign` 形参**不传给 C**——它只是授权标记。发射器求值这个实参（确认类型、确认没有
逃逸），但不放进 C 调用的参数表。

### 指针只在调用期间有效

`Text` / `Bytes` 给 C 的是**指针**，不是「指针 + 长度」。长度不塞进指针——C 侧的签名是
固定的，多塞一个长度参数就要求每个 C 函数都改签名。要长度就**在 thesis 侧把长度作为
单独的 `Int` 形参传**（`crc32` 的 `length: Int` 就是这么用的）。

指针的寿命由所有权模型保证，不是运行时检查：`Text` / `Bytes` 是引用计数的托管值，
实参在**调用点**求值，值由调用方的作用域持有；外部调用是一次普通的表达式，
发射出来的 `call` 就发生在这个表达式内部，所以指针在调用期间必然有效，
调用返回之后值才可能被释放。

## 不透明句柄 `ForeignHandle`

C 库的句柄（`FILE*`、`sqlite3*`、`ArrowArray*`）用一个不透明指针类型跨界：
`ForeignHandle` 在 LLVM 里是 `ptr`，thesis 侧不能解引用、比较或打印。

```thesis
extern fn fh_dup(ffi: Foreign, s: Text) -> ForeignHandle
  library "msvcrt"
  symbol "_strdup"

extern fn fh_strlen(ffi: Foreign, h: ForeignHandle) -> Int
  library "msvcrt"
  symbol "strlen"

extern fn fh_free(ffi: Foreign, h: ForeignHandle) -> Unit
  library "msvcrt"
  symbol "free"

fn handle_round_trip(ffi: Foreign, s: Text) -> Int
  intent "把 C 侧分配的字符串句柄传回去量长度，再释放；返回字节长度。"
  example handle_round_trip(fake_foreign(), "hello") => 5
  let h = fh_dup(ffi, s)
  let n = fh_strlen(ffi, h)
  fh_free(ffi, h)
  otherwise → n
```

- **允许**：`let`、普通函数最外层形参/返回、`extern fn` 实参/返回。普通函数的签名里
  只要出现句柄，就必须有 `Foreign` 形参（`T0479`）。
- **禁止**：集合元素、`Option` / `Result`、枚举/记录字段、闭包捕获、顶层 `const`、
  泛型实参（`T0480`）；比较（`T0411`）；打印（`T0481`）。
- **返回 `Unit`**：C 的 `void free(void*)` 直接映射；语句位置可以裸调
  `fh_free(ffi, h)`。
- **寿命**：句柄不是引用计数值，`let` 不拥有它。释放就是那一行对 `free` / `destroy`
  的 extern 调用；忘了写就是泄漏，语言不检测。空指针是合法值，语言不做空检查。
- 设计稿与验收：[specs/foreign-handle-design.md](../../specs/foreign-handle-design.md)、
  [specs/verifications/FFI-HANDLE.md](../../specs/verifications/FFI-HANDLE.md)。

## 链接

`library` 子句汇总成链接参数：

- POSIX：`-l名字`。
- Windows：`-l名字`，由 lld-link 解释为查找 `名字.lib`。
- 名字里含 `/` 或 `\`，或者以 `.lib` / `.a` / `.so` / `.dylib` / `.obj` / `.o` 结尾时，
  当成**路径**原样交给链接器（测试要链接一个刚编出来的自建库时走这一条）。

链接失败且报错点名了某个库时，报 `T0467` `ForeignLibraryNotFound` 并点名缺的是哪个库，
而不是把链接器的英文原样甩出去。

## 已知不做

- **回调**（C 调 thesis）：需要把 thesis 闭包交给 C，涉及生命周期和 ABI 的完整定义。
- **结构体按值**：跨界白名单不含任何聚合类型。
- **句柄池 / 自动释放**：`ForeignHandle` 只能裸传；没有池对象、RAII 包装或 finalizer，
  释放是一次显式的 extern 调用，泄漏不检测。
- **可变缓冲区**：`Bytes` / `Text` 跨过去是只读指针，C 侧不能改 thesis 的值。
- **可选的 NULL 参数**：没有「这个参数可以不传」的写法。
- **变参函数**：C 的 `...` 没有对应的类型规则。
- **线程池**：外部调用可能阻塞，按
  [concurrency-memory-design.md](../../concurrency-memory-design.md) §8.3，本应放到专门的
  阻塞线程池里跑。4.1 不做线程池，发射器的外部调用路径留了注释说明 6.1 会在这里挂。

## 崩溃归属

外部函数里崩溃时（访问违例之类），报告写明是哪个外部函数：

```text
thesis: 外部函数 thesis_ffi_crash 崩溃（异常 0xC0000005）
  位置 crash.ths:7，函数 main
```

做法：发射器在每次外部调用前把「当前外部函数名 + 源码位置 + 调用者」写进线程局部槽，
Windows 上用 `AddVectoredExceptionHandler` 捕获访问违例并读这个槽。没有 `extern fn`
的程序不安装处理器，运行期行为一个字节不变。