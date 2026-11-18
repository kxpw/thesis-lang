#!/bin/sh
# 在 WSL 的 Debian/Ubuntu 里导出交叉编译 sysroot（ROADMAP 6.6）。
#
# 本机没有 Docker 时的替代路径：WSL 里的发行版自带 glibc 静态库和 libstdc++，
# 把 /usr 的相关部分解引用符号链接后打包即可（Windows 的 tar 默认不能建链接）。
#
# 用法（在 WSL 里、仓库根目录下）：
#   bash deploy/linux/export-sysroot-wsl.sh /mnt/c/tmp/sysroot.tar.gz
# 然后在 Windows 上：
#   mkdir C:\tmp\sysroot && tar -xzf C:\tmp\sysroot.tar.gz -C C:\tmp\sysroot
#   set LINUX_SYSROOT=C:\tmp\sysroot
#   deploy\cross-linux.sh examples\main.ths
#
# 只导出构建需要的东西：头文件、*.a / crt*.o、GCC 的 crtbeginT.o/crtend.o 与
# libstdc++.a/libgcc*.a。不含动态库，产物是 -static 链接的。
set -eu

OUT=${1:-}
if [ -z "$OUT" ]; then
  echo "用法: bash deploy/linux/export-sysroot-wsl.sh <输出.tar.gz>" >&2
  exit 2
fi

D=$(mktemp -d)
trap 'rm -rf "$D"' EXIT
mkdir -p "$D/usr/lib/x86_64-linux-gnu" "$D/usr/lib/gcc/x86_64-linux-gnu" "$D/usr/include"

gcc_ver=$(ls -d /usr/lib/gcc/x86_64-linux-gnu/* 2>/dev/null | sed 's!.*/!!' | sort -V | tail -n 1)
if [ -z "$gcc_ver" ]; then
  echo "这个发行版没有 /usr/lib/gcc/x86_64-linux-gnu/<ver>：先装 gcc g++ libc6-dev" >&2
  exit 3
fi

# 解引用：Windows tar 建不了符号链接，asm/、c++ 等目录里全是链接。
cp -aL /usr/include/. "$D/usr/include/" 2>/dev/null || true
find /usr/lib/x86_64-linux-gnu -maxdepth 1 \( -name '*.a' -o -name 'crt*.o' \) \
  -exec cp -aL {} "$D/usr/lib/x86_64-linux-gnu/" \;
cp -aL "/usr/lib/gcc/x86_64-linux-gnu/$gcc_ver" "$D/usr/lib/gcc/x86_64-linux-gnu/" 2>/dev/null || true

tar -C "$D" -czf "$OUT" usr
echo "已导出 $OUT（GCC $gcc_ver）"
