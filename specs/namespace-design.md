# `namespace` 声明

> 状态：设计定稿（2026-12-01）。实现见 `cpp/src/thesis/parser*.cpp` 与 `imports.cpp`。

## 0. 一句话

模块给自己起名；导入方写 `import lib/math` 就能用 `math.gcd()`，不必再加 `as`。

## 1. 现状（为什么要它）

今天模块名**完全由导入方决定**：

```thesis
import lib/math
import lib/math as m
```

第一行平铺，调用处直接写 `half(9)`；第二行加前缀，写 `m.half(9)`。
同一份模块，被三个文件导入可以有三个名字（`m`、`math`、`mm`）。这意味着：

- 读 `import lib/math` 的人，看不出调用处 `half(9)` 是从哪来的；
- 模块作者无法表达「请叫我 math」；
- 两个模块导出同名函数时，只能靠 `as` 各自改名，且没人知道该不该改。

`namespace` 把「我叫什么」从导入方移到模块自己身上。

## 2. 语法

```thesis
namespace acme.math

pub fn gcd(a: Int, b: Int) -> Int
  intent "最大公约数。"
  example gcd(12, 18) => 6
  otherwise → when b == 0 → a otherwise → gcd(b, a % b)
```

三条位置规则：

1. **只能出现在文件顶层。**
2. **在所有 `fn` / `enum` / `const` / `extern fn` / `trait` / `impl` / `library` 之前。**
   `import` 可以写在它前面或后面。
3. **一个文件最多一条。** 第二条报 `T0494`。

写错位置或写两条都报 `T0494`（`NamespaceDecl`），不是语法层乱码。

## 3. 绑定规则

设模块 `lib/math.ths` 声明了 `namespace acme.math`。

| 导入方写法 | 名字怎么进作用域 |
|---|---|
| `import lib/math` | 只绑定前缀 `math`：`math.half(9)`、`math.SCALE` |
| `import lib/math as m` | `as` 优先：`m.half(9)` |
| `import lib/math (half)` | 选择导入一律平铺：`half(9)` |
| `import lib/math (half) as m` | 选择 + 别名：`m.half(9)` |

**为什么是最后一段。** 语言里模块访问只有一层（`m.x`），没有 `a.b.c.x`；整条
`acme.math` 没有落点。`acme.` 那一截的作用是给读者和工具看归属，不参与解析。

**为什么没声明 `namespace` 的模块行为不变。** 平铺是既有的、被大量 example 和
库使用的形态；`namespace` 是模块**主动**改自己的规矩，不是默认。

**为什么选择导入不跟着起前缀。** 选择导入的语义是「我只要这几个名字」，
作者已经逐条列出了想要的东西；再套一层前缀等于把他的话改了一半。

## 4. 冲突

| 情况 | 诊断 |
|---|---|
| 导入方已经有同名声明或别名 | `T0442`（导入的名字和本文件里的名字冲突），提示用 `as` 改名 |
| 两个被导入模块的最后一段相同 | `T0442`，提示给其中一个加 `as` |
| `namespace` 声明重复 / 位置不对 | `T0494` |

冲突**不静默合并**：两个模块都叫 `math` 时，谁也不知道调用处的 `math.half` 是哪个。

## 5. 与其它约定的关系

- **`pub` 不变。** `namespace` 只决定导入方的默认前缀，导出与否仍由 `pub` 决定。
- **路径无关。** `namespace` 不必和文件路径一致（`lib/math.ths` 可以声明
  `namespace acme.math`）。检查器不比对两者：包可以重组目录而不改名。
- **不是依赖声明。** `namespace` 不引入任何东西，只是一行自我命名。
- **自己的文件内不生效。** 模块内部照旧直接写 `half(9)`；前缀是给导入方的。

## 6. 兼容性

纯增量（G 类）：

- 没有 `namespace` 的文件行为完全不变；
- 加了 `namespace` 的文件，**导入方的代码必须改**（平铺 → 前缀）。这是模块作者的
  选择，且发生在同一个仓库/包内；对外发布时按包版本处理。
- `namespace` 从「外来写法」升格为真关键字（`T0205` 那条建议删除）：
  30 个真关键字 + 14 个外来写法 + 3 个为将来保留。

## 7. 不做的

- `a.b.c.x` 多级访问：需要把别名解析改成树，收益是命名空间嵌套，而模块系统
  现在连包的层级都没有。
- `namespace` 里写版本、作者之类的元数据：那是 `thesis.toml` 的事。
- 自动按目录推导命名空间：路径和名字解耦是有意的（见 §5）。
