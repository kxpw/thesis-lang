# WSL / Linux 构建与测量噪声对照（2026-11-24）

> 起因：全部基准都在原生 Windows 上跑，想确认 WSL2 是否是更安静的测量环境。
> 本页记录 Linux 构建修复、可用性验证，以及同口径空对照的噪声对比。

## 1. 结论

- WSL2（Debian-13）可用，仓库**原样不能**在 Linux 构建（三处问题，见 §3）；
  修复后用 LLVM 23.1.5 自带的 `clang++` 可以构建出完整的 `thesis`，JIT / example /
  AOT 都正常。
- **WSL 不是更安静的测量环境**：同一编译器的空对照里，WSL 的中位数偏差最大到
  −32%（`closure_dyn` 0.683），比原生 Windows（−12% 到 +12%）更差。原因是 WSL2
  与 Windows 宿主共享 CPU，宿主上的 Chrome/Harness 负载照样影响 VM 内的进程。
- 因此：官方对照表继续以 Windows 为准；WSL 用于功能验证与 Linux 构建回归，
  配对 A/B 仍按[可复现构建 §6](reproducible-builds-2026-11-23.md) 的判据在 Windows 上做。

## 2. 在 WSL 里构建

```sh
# 1. LLVM 23.1.5（官方资产名是新的 LLVM-23.1.5-Linux-X64.tar.xz，CI 里的旧名已 404）
curl -fL --retry 5 -C - -o /tmp/llvm.tar.xz \
  "https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.5/LLVM-23.1.5-Linux-X64.tar.xz"
mkdir -p ~/llvm-23.1.5 && tar -xJf /tmp/llvm.tar.xz --strip-components=1 -C ~/llvm-23.1.5

# 2. 用 LLVM 自带的 clang++（GCC 会被 §3 的限定定义问题挡住）
export CC=$HOME/llvm-23.1.5/bin/clang CXX=$HOME/llvm-23.1.5/bin/clang++
cmake -S cpp -B ~/thesis-build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_DIR=$HOME/llvm-23.1.5/lib/cmake/llvm
cmake --build ~/thesis-build -j "$(nproc)" --target thesis

# 3. AOT 链接需要 PATH 上有 clang / llvm-ar
export PATH=$HOME/llvm-23.1.5/bin:$PATH
~/thesis-build/bin/thesis run examples/main.ths
```

## 3. 为 Linux 构建修的三处

| 位置 | 问题 | 修法 |
|:--|:--|:--|
| `cpp/CMakeLists.txt` | `find_package(LLVM)` 之前先给 `ZLIB::ZLIB` 等建了**空占位 imported target**（为 Windows 静态包准备）；POSIX 下真正的 zlib 因此永远进不来，链接报 `uncompress`/`compress2` 未定义 | 非 Windows 先 `find_package(ZLIB REQUIRED)`，占位循环只补仍缺的 target；zlib 追加在 LLVM 静态库**之后** |
| `cpp/CMakeLists.txt` | `codegen.cpp` 调 `InitializeAllTarget*`，按名字引用**每个**目标后端；组件表只列了本机用到的几个，非 Windows 链接缺 AMDGPU/AVR/Hexagon/…/XCore 的注册符号 | 非 Windows 用 `llvm_map_components_to_libnames` 补齐其余后端的 `ascparser/codegen/desc/info/utils` |
| `cpp/tests/numeric_runtime.cpp` | 4 处 `assert(expr, "说明")` 写法：MSVC 只警告 C4002 并丢掉多余参数，clang/GCC 直接报错 | 改成单参数 `assert`，说明移进注释 |
| `cpp/src/thesis/lexer.cpp`、`types.cpp` | 命名空间**内部**的 `bool thesis::isKeyword(...)` 这类限定定义：MSVC/clang 接受，GCC 报 “explicit qualification in declaration” | 去掉命名空间内的 `thesis::` 限定（8 处定义），语义不变 |

## 4. 验证到什么程度

- `thesis --help`、`thesis run examples/main.ths`（JIT）、`thesis test examples/half.ths`
  （3 个 example 通过）都正常。
- `ab.py` 在 WSL 里能完整跑完两个 AOT 产物的 15 轮配对采样（见 §5 数据）。
- **Linux 完整 ctest 未打通**：72 个测试里 27 个通过，其余多数是 “Not Run”——
  全量构建在 `typed_example_tests` 链接时缺 `thesis_type_info`（Windows 侧由
  测试自带的类型解析器提供，Linux 上的链接顺序/符号可见性还没查）。这不影响
  A/B 采样，但意味着 **Linux 上还不能算 CI 就绪**。

## 5. 噪声对照：同一编译器的空对照（closure，15 轮）

判据同 [ab.py](../../tools/bench/stdlib/ab.py)：`--a` 与 `--b` 传同一个编译器，
可复现构建保证两个产物逐字节相同，所以所有偏差都是测量噪声。

| 用例 | Windows p25 B/A | Windows 中位数 B/A | WSL p25 B/A | WSL 中位数 B/A |
|:--|--:|--:|--:|--:|
| closure_call | 0.977 | 1.120 | 1.005 | 1.047 |
| closure_capture | 0.995 | 1.098 | 0.918 | 1.036 |
| closure_higher_order | 1.009 | 0.996 | 0.917 | 1.000 |
| closure_dyn | 0.980 | 0.946 | 0.878 | **0.683** |

- WSL 的 p25 波动（0.878–1.005）比 Windows（0.977–1.009）更大，中位数最差到 0.683。
- 两次对照都说明：**1–10 ns 量级的单轮中位数不可用**；要判读 10% 级差异，必须看
  配对符号占比与多轮 min/p25，或者先把宿主机的后台负载清掉。
- 渲染这条结论的另一个证据：WSL 内部同样跑在宿主 CPU 上，宿主侧 Harness/Chrome
  的占用在整个会话里一直是数万秒 CPU 的量级。

## 6. 复现

```sh
wsl -d Debian-13 -- env PATH=$HOME/llvm-23.1.5/bin:$PATH bash -c '
  cd /mnt/f/thesis-lang &&
  python3 tools/bench/stdlib/ab.py closure \
    --a ~/thesis-build/bin/thesis --b ~/thesis-build/bin/thesis \
    --a-label same --b-label same --samples 15 \
    --output .scratch/rec-opt/ab-null-wsl.json'
```
