# 最小 Linux 容器镜像（ROADMAP 6.6）。
#
# scratch 里连 libc 和动态加载器都没有；产物能启动就等价于「完全静态」。
# 构建上下文是 deploy/cross-linux.sh 的输出目录：
#
#   LINUX_SYSROOT=<含 usr/ 的目录> deploy/cross-linux.sh examples/hello.ths build-cross-linux
#   docker build -t thesis-linux-static -f deploy/linux/Dockerfile build-cross-linux
#   docker run --rm thesis-linux-static
#
# 本机没有 Docker，未实测；但同一份产物的「无 NEEDED」已用 llvm-readelf 实测
# （见 specs/verifications/PHASE-6.6.md §3）。
FROM scratch

ARG APP=prog
COPY ${APP} /prog

ENTRYPOINT ["/prog"]
