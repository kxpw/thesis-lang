# 调试信息：`-g`、行号、变量，以及它不做什么

> 4.6 的落地说明。开出来的东西可以拿 `lldb` / Visual Studio 验证，验证命令在 §3。
> 总开关只有一个：`-g` / `--debug`，或环境变量 `THESIS_DEBUG_INFO=1`（两者等价，任一打开就发）。

## 1. 打开它

```bash
thesis build . -g            # 或：THESIS_DEBUG_INFO=1 thesis build .
thesis run --aot -g main.ths
thesis emit -g examples/greet.ths    # 只想看 IR 里的 !dbg
```

不开的时候发射器**一条 `!dbg` 都不生成**，产物与以前逐字节相同。所以「调试构建」和
「可复现构建」是两件事：开了调试信息就不再承诺逐字节可复现（`DIFile` 里是绝对路径）。

## 2. 发出来的是什么

| 内容 | DWARF (POSIX) | CodeView (Windows) |
|---|---|---|
| 编译单元 | `DICompileUnit`（`DW_LANG_C`） | `S_COMPILE3` |
| 每个用户函数 | `DISubprogram` + 函数名 | `S_LPROC32` |
| 每条指令 | `DILocation`（`.ths` 行号） | `DEBUG_S_LINES` |
| 每个 `let` 绑定 | `DILocalVariable` + `dbg.declare` | `S_LOCAL` + `S_DEFRANGE_FRAMEPOINTER_REL` |

**不发的**（有意）：形参（多数是 SSA 值而不是槽位）、每个块的 `DILexicalBlock`
作用域、源码级类型布局。后果是变量在块外也能看到、复杂类型的值只能打印成句柄，
但断点、单步、看 `Int` / `Bool` / `Float` 都是对的。

## 3. 怎么验（这两条就是验收记录）

POSIX / lldb：

```bash
thesis build . -g
lldb ./build/<包名>
(lldb) breakpoint set --file main.ths --line 9
(lldb) run
(lldb) frame variable total     # 读得出值
```

2026-11-29 实测：断点停在 `.ths` 的第 9 行，`frame variable total` → `(long) total = 42`，
`bt` 里能看到 `add at main.ths:4` → `main at main.ths:8`。

Windows：`build -g` 之后链接器写出 `build/<包名>.pdb`。不依赖调试器也能核对内容：

```powershell
llvm-pdbutil dump -l build\<包名>.pdb        # 有 main.ths 的行表
llvm-pdbutil dump -symbols build\<包名>.pdb  # 有 S_LOCAL `total` + 帧指针偏移
```

2026-11-29 实测：`-g` 时行表里有 `main.ths` 的 1/4/6/8/9 行、`total` 的 `S_LOCAL`；
不带 `-g` 时两者都是 0 条。

> `lldb` 在 Windows 上要能读 PDB 才有断点可用；本机 Scoop 版 lldb 没加载 PDB，
> 所以 Windows 侧的验收用 `llvm-pdbutil` 的**内容**而不是断点停住。Visual Studio
> 侧没有验，这是 4.6 剩下的一项。

## 4. 已知边界

- **JIT 不产调试信息**。`thesis run`（默认进程内 JIT）没有 `DILocation`；要看断点得
  `--aot` / `build`，因为调试器需要磁盘上的产物。
- **不承诺可复现**。绝对路径进了 `DIFile`；普通构建仍然逐字节可复现。
- **类型布局是黑盒**。`List<T>`、`Map`、带字段的枚举在运行期是不透明句柄，
  调试器只能显示「这是个 8 字节值」，不会展开元素。
