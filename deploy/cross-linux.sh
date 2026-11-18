#!/usr/bin/env sh
# Windows → Linux x86-64 交叉编译（ROADMAP 6.6）。
#
#   LINUX_SYSROOT=/path/to/sysroot deploy/cross-linux.sh <入口.ths> [输出目录]
#
# 前置条件（缺了就停在对应阶段，退出码见文末）：
#   THESIS           thesis 可执行文件（默认 cpp/build/bin/thesis.exe）
#   CROSS            交叉编译用的 clang++（默认 PATH 里的 clang++；注意是 LLVM
#                    发行版里的那个，不是 MSVC 的 cl.exe）
#   LINUX_SYSROOT    含 usr/ 的 Linux 根：Debian/Ubuntu 的 /usr 导出即可。
#                    至少要有 usr/include（glibc + libstdc++）、
#                    usr/lib/x86_64-linux-gnu（crt*.o、libc.a、libm.a）、
#                    usr/lib/gcc/x86_64-linux-gnu/<ver>（crtbeginT.o、crtend.o、
#                    libstdc++.a、libgcc.a、libgcc_eh.a）。
#                    导出方法见 specs/deploy-design.md §4。
#
# 三段流水线：
#   1. Windows 上的 thesis 前端出目标无关 IR，交叉 clang 编成 Linux .o
#   2. 交叉编译 cpp/runtime/*.cpp（AOT 运行时）
#   3. -static 链接成完全不依赖动态库的 ELF
#
# 退出码：
#   1  emit / 编 IR 失败
#   2  工具或入口缺失
#   3  sysroot 缺输入（打印缺的清单，不伪造通过）
#   4  运行时交叉编译失败
#   5  静态链接失败
#   6  产物仍有动态依赖
#   7  指定了 LINUX_RUNNER 但运行失败
set -u

ENTRY=${1:-}
OUT=${2:-build-cross-linux}
if [ -z "$ENTRY" ]; then
  echo "用法: LINUX_SYSROOT=<含 usr/ 的目录> deploy/cross-linux.sh <入口.ths> [输出目录]" >&2
  exit 2
fi

REPO=$(cd "$(dirname "$0")/.." && pwd)
THESIS=${THESIS:-$REPO/cpp/build/bin/thesis.exe}
CROSS=${CROSS:-clang++}
SYSROOT=${LINUX_SYSROOT:-}

[ -x "$THESIS" ] || {
  echo "找不到 thesis: $THESIS（先跑 cpp/build.cmd thesis，或用 THESIS= 指过去）" >&2
  exit 2
}
command -v "$CROSS" >/dev/null 2>&1 || [ -x "$CROSS" ] || {
  echo "找不到交叉编译器: $CROSS" >&2
  exit 2
}
[ -f "$ENTRY" ] || {
  echo "找不到入口文件: $ENTRY" >&2
  exit 2
}

TARGET=x86_64-linux-gnu
mkdir -p "$OUT"

# ---------- sysroot 探测 ----------
# 允许两种写法：SYSROOT 是「含 usr/ 的根」，或者直接指向 usr/ 本身。
if [ -n "$SYSROOT" ] && [ -d "$SYSROOT/usr" ]; then
  :
elif [ -n "$SYSROOT" ] && [ -d "$SYSROOT/include" ] && [ -d "$SYSROOT/lib" ]; then
  SYSROOT=$(cd "$SYSROOT/.." && pwd)
fi

missing=""
if [ -z "$SYSROOT" ] || [ ! -d "$SYSROOT/usr" ]; then
  missing="LINUX_SYSROOT（整个目录）"
else
  for rel in \
    usr/include/c++ \
    usr/lib/x86_64-linux-gnu/crt1.o \
    usr/lib/x86_64-linux-gnu/crti.o \
    usr/lib/x86_64-linux-gnu/crtn.o \
    usr/lib/x86_64-linux-gnu/libc.a \
    usr/lib/x86_64-linux-gnu/libm.a
  do
    [ -e "$SYSROOT/$rel" ] || missing="$missing $rel"
  done
  gcc_dir=$(ls -d "$SYSROOT"/usr/lib/gcc/x86_64-linux-gnu/* 2>/dev/null | head -n 1)
  if [ -z "$gcc_dir" ]; then
    missing="$missing usr/lib/gcc/x86_64-linux-gnu/<ver>"
  else
    for rel in crtbeginT.o crtend.o libstdc++.a libgcc.a libgcc_eh.a; do
      [ -e "$gcc_dir/$rel" ] || missing="$missing ${gcc_dir#"$SYSROOT/"}/$rel"
    done
  fi
fi
if [ -n "$missing" ]; then
  echo "sysroot 不完整，缺少：" >&2
  for m in $missing; do echo "  $m" >&2; done
  echo "" >&2
  echo "取得 sysroot 的方法见 specs/deploy-design.md §4；没有它就到此为止。" >&2
  echo "（已经确认的前半段：thesis emit 出的 IR 是目标无关的，见本脚本第 1 段。）" >&2
  exit 3
fi

CROSS_FLAGS="--target=$TARGET --sysroot=$SYSROOT -isystem $SYSROOT/usr/include/x86_64-linux-gnu"

# ---------- 1. IR → Linux 目标文件 ----------
echo "[1/4] thesis emit + $CROSS -c"
"$THESIS" emit "$ENTRY" > "$OUT/prog.ll" || {
  echo "thesis emit 失败" >&2
  exit 1
}
# IR 是目标无关的，这一段的 clang 只是目标文件生成器，不需要 sysroot。
"$CROSS" --target="$TARGET" -Wno-override-module -c "$OUT/prog.ll" -o "$OUT/prog.o" || {
  echo "交叉编译 IR 失败" >&2
  exit 1
}

# ---------- 2. AOT 运行时 ----------
echo "[2/4] 交叉编译 cpp/runtime/*.cpp"
objs=""
for src in "$REPO"/cpp/runtime/*.cpp; do
  obj="$OUT/rt_$(basename "$src" .cpp).o"
  # shellcheck disable=SC2086
  if ! "$CROSS" $CROSS_FLAGS -O2 -std=c++17 -I"$REPO/cpp/runtime" -c "$src" -o "$obj"; then
    echo "运行时编译失败: $src" >&2
    exit 4
  fi
  objs="$objs $obj"
done

# ---------- 3. 静态链接 ----------
echo "[3/4] -static 链接"
# shellcheck disable=SC2086
"$CROSS" $CROSS_FLAGS -static "$OUT/prog.o" $objs -o "$OUT/prog" || {
  echo "静态链接失败" >&2
  exit 5
}

# ---------- 4. 依赖审计 ----------
echo "[4/4] 依赖审计（要求没有 NEEDED）"
THESIS_LLVM_BIN=${THESIS_LLVM_BIN:-$(dirname "$CROSS")} \
  sh "$REPO/deploy/check-deps.sh" "$OUT/prog" || exit 6

if [ -n "${LINUX_RUNNER:-}" ]; then
  echo "[运行] $LINUX_RUNNER $OUT/prog"
  "$LINUX_RUNNER" "$OUT/prog" || exit 7
fi

echo "完成: $OUT/prog（完全静态的 Linux x86-64 可执行文件）"
