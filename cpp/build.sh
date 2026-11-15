#!/usr/bin/env bash
# thesis 构建脚本（POSIX：Linux / macOS 的 shell 侧）。
#
#   ./build.sh                 配置 + 编译（库、thesis + 测试目标）
#   ./build.sh thesis          只编 CLI
#   LLVM_DIR=/path/to/llvm ./build.sh
#   BUILD_DIR=build-alt ./build.sh
#
# 产物默认在 `cpp/build-posix/`，**不是** `cpp/build/`：Windows 的 build.cmd 用
# 后者，同一份工作区（比如 WSL 里跑 Linux 构建）两个缓存混在一起会让 CMake 报
# 「cache 是为另一个源目录生成的」。
#
# 这里**不写死任何本机路径**（ROADMAP 2.7 的标准③）。找 LLVM 的顺序：
#   1. $LLVM_DIR（如果它指向 llvm-config 所在前缀，自动补 /lib/cmake/llvm）
#   2. $LLVM_ROOT/lib/cmake/llvm
#   3. llvm-config --prefix（多个版本时取最高版本）
#   4. /usr/lib/llvm-*/lib/cmake/llvm 里版本最高的那个
set -euo pipefail

cd "$(dirname "$0")"

find_llvm_dir() {
  if [[ -n "${LLVM_DIR:-}" ]]; then
    if [[ -f "$LLVM_DIR/LLVMConfig.cmake" ]]; then echo "$LLVM_DIR"; return 0; fi
    if [[ -f "$LLVM_DIR/lib/cmake/llvm/LLVMConfig.cmake" ]]; then echo "$LLVM_DIR/lib/cmake/llvm"; return 0; fi
  fi
  if [[ -n "${LLVM_ROOT:-}" && -f "$LLVM_ROOT/lib/cmake/llvm/LLVMConfig.cmake" ]]; then
    echo "$LLVM_ROOT/lib/cmake/llvm"; return 0
  fi
  if command -v llvm-config >/dev/null 2>&1; then
    local prefix
    prefix="$(llvm-config --prefix)"
    if [[ -f "$prefix/lib/cmake/llvm/LLVMConfig.cmake" ]]; then echo "$prefix/lib/cmake/llvm"; return 0; fi
  fi
  local best=""
  # shellcheck disable=SC2086
  for candidate in $(ls -d /usr/lib/llvm-*/lib/cmake/llvm 2>/dev/null | sort -V); do best="$candidate"; done
  if [[ -n "$best" ]]; then echo "$best"; return 0; fi
  return 1
}

if ! llvm_dir="$(find_llvm_dir)"; then
  cat >&2 <<'MSG'
找不到 LLVM 的 CMake 配置。装一个开发包，或者指定路径：

  Debian/Ubuntu:  sudo apt install llvm-dev
  macOS:          brew install llvm
  手动指定:        LLVM_DIR=/path/to/llvm/lib/cmake/llvm ./build.sh

（thesis 需要 LLVM 的 CMake 包，不只是一个 llvm-config 可执行文件。）
MSG
  exit 1
fi

BUILD_DIR="${BUILD_DIR:-build-posix}"

generator=()
if command -v ninja >/dev/null 2>&1; then
  generator=(-G Ninja)
elif command -v make >/dev/null 2>&1; then
  BUILD_DIR="${BUILD_DIR:-build-posix}"

generator=()
else
  echo "需要 ninja 或 make 之一" >&2
  exit 1
fi

echo "LLVM:  $llvm_dir"
cmake "${generator[@]}" -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release -DLLVM_DIR="$llvm_dir"
cmake --build "$BUILD_DIR" --parallel "${BUILD_JOBS:-$( (command -v nproc >/dev/null && nproc) || echo 4)}" "$@"
