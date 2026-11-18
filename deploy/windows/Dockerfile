# 最小 Windows 容器镜像（ROADMAP 6.6）。
#
# 镜像里只有产物本身：没有 thesis、没有 LLVM、没有 VC++ 运行库。
# Nano Server 不带 VC++ 运行库，所以「容器里能跑」就是静态 CRT 生效的证明。
#
# 构建上下文是产物所在目录（thesis build --static 的输出）：
#
#   cpp\build\bin\thesis.exe build --static examples\hello
#   docker build -t thesis-hello -f deploy\windows\Dockerfile ^
#       --build-arg APP=hello.exe examples\hello\build
#   docker run --rm thesis-hello
#
# 前置条件：Windows 容器宿主（Windows 10/11 Pro 以上或 Windows Server，amd64），
# 且宿主版本与镜像 tag 匹配。本机没有 Docker，未实测。
FROM mcr.microsoft.com/windows/nanoserver:ltsc2022

ARG APP=hello.exe
WORKDIR C:\\app
COPY ${APP} C:\\app\\app.exe

ENTRYPOINT ["C:\\app\\app.exe"]
