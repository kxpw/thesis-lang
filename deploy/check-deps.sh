#!/usr/bin/env sh
# 产物依赖审计（ROADMAP 6.6）。
#
#   deploy/check-deps.sh <产物>…
#
# Windows PE：列出导入的 DLL，只放行系统 DLL（KERNEL32.dll 一类）。出现
# VCRUNTIME140.dll / MSVCP140.dll / api-ms-win-crt-* 就说明静态 CRT 没生效。
# Linux ELF：要求没有任何 NEEDED（完全静态），否则列出缺不掉的动态库。
#
# 工具查找顺序：THESIS_LLVM_BIN（bin 目录）→ PATH。找不到工具返回 2，
# 依赖不合格返回 1，全部合格返回 0 —— 可以直接嵌进容器构建脚本。
set -u

if [ "$#" -eq 0 ]; then
  echo "用法: deploy/check-deps.sh <产物>…" >&2
  exit 2
fi

find_tool() {
  name=$1
  if [ -n "${THESIS_LLVM_BIN:-}" ] && [ -x "$THESIS_LLVM_BIN/$name" ]; then
    printf '%s\n' "$THESIS_LLVM_BIN/$name"
    return 0
  fi
  if [ -n "${THESIS_LLVM_BIN:-}" ] && [ -x "$THESIS_LLVM_BIN/$name.exe" ]; then
    printf '%s\n' "$THESIS_LLVM_BIN/$name.exe"
    return 0
  fi
  command -v "$name" 2>/dev/null && return 0
  command -v "$name.exe" 2>/dev/null && return 0
  return 1
}

OBJDUMP=$(find_tool llvm-objdump) || {
  echo "找不到 llvm-objdump：把 THESIS_LLVM_BIN 指向 LLVM 的 bin 目录，或加进 PATH" >&2
  exit 2
}
READELF=$(find_tool llvm-readelf) || READELF=""

# Windows 系统 DLL 白名单。判断标准是「干净的系统/容器里有」：VC++ 运行库
# 与 UCRT 的 api-ms-win-crt-* 都不在列，它们正是 --static 要消灭的东西。
is_system_dll() {
  case "$(printf '%s' "$1" | tr 'A-Z' 'a-z')" in
    kernel32.dll|ntdll.dll|user32.dll|advapi32.dll|shell32.dll|ole32.dll|oleaut32.dll)
      return 0 ;;
    ws2_32.dll|bcrypt.dll|crypt32.dll|rpcrt4.dll|gdi32.dll|winmm.dll|combase.dll)
      return 0 ;;
    *) return 1 ;;
  esac
}

status=0
for file in "$@"; do
  if [ ! -f "$file" ]; then
    echo "找不到产物: $file" >&2
    status=1
    continue
  fi
  magic=$(od -An -tx1 -N4 "$file" | tr -d ' \n')
  echo "== $file"
  case "$magic" in
    4d5a*)  # MZ：PE
      deps=$("$OBJDUMP" -p "$file" | sed -n 's/^[[:space:]]*DLL Name: //p')
      if [ -z "$deps" ]; then
        echo "   （没有导入任何 DLL）"
      fi
      bad=0
      for dll in $deps; do
        if is_system_dll "$dll"; then
          echo "   $dll  [系统]"
        else
          echo "   $dll  [非系统！]"
          bad=1
        fi
      done
      if [ "$bad" -ne 0 ]; then
        echo "   -> 仍有非系统 DLL 依赖，静态 CRT 没有生效" >&2
        status=1
      else
        echo "   -> 只有系统 DLL"
      fi
      ;;
    7f454c46*)  # ELF
      if [ -z "$READELF" ]; then
        echo "   （ELF 需要 llvm-readelf 来读 NEEDED）" >&2
        status=2
        continue
      fi
      needed=$("$READELF" -d "$file" 2>/dev/null | sed -n 's/.*NEEDED.*\[\(.*\)\]/\1/p')
      if [ -z "$needed" ]; then
        echo "   （无 NEEDED：完全静态）"
      else
        for lib in $needed; do
          echo "   $lib  [动态依赖！]"
        done
        echo "   -> 静态链接没有生效" >&2
        status=1
      fi
      ;;
    *)
      echo "   不认识的格式（magic=$magic）" >&2
      status=1
      ;;
  esac
done
exit "$status"
