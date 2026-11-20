# HTTP、传输、压缩与密码学集成验收

状态：实现与整合中。工作分支 `feat/service-foundation`。

本记录区分编译、行为测试、负载工具验证和跨平台执行，不把新增接口
或单次吞吐数字当作完整服务能力的验收。

## 修改前的基线

基线提交 `4658a89`；验证时只额外包含文档测试隔离修复 `7b8b8fc`。
Windows x64、MSVC、LLVM 23.1.5，所有测试从 `cpp/` 运行。

| 检查 | 结果 |
|---|---|
| `build.cmd` | 202 个构建步骤完成，退出码 0 |
| `ctest --test-dir build --output-on-failure` | 69/69 通过，620.02 秒 |
| `thesis test ../examples` | 1,806 个例子通过 |
| 新增 HTTP 负载工具 | 原生服务端上 4 条持久连接、200 个请求，零错误 |

本机验证日志保存在忽略目录 `.scratch/`，不作为 CI 或其他平台的证据。
负载工具冒烟时机器同时执行测试，计时只证明工具能运行，不发布为性能基线。

## 并行工作边界

| 工作包 | 分支 | 验证要求 |
|---|---|---|
| 网络资源、截止时间、POSIX poller | `feat/service-transport` | 连接 churn、关闭期间保活、作用域清理、取消和单 worker 停车 |
| thesis HTTP handler、严格解析、连接池 | `feat/service-http` | 假/真网络一致、JIT 执行域、重复头、Bytes 正文、完整消息边界与复用 |
| 成熟压缩与密码学 provider | `feat/service-codecs` | 固定归档与 hash、已知向量、流式结束/截断/上限、认证失败、资源回基线 |

功能分支的验证不能替代最终整合树的验证。整合后还须重新构建、运行完整
CTest 与 example，并核对生成文档和用户原有工作区改动。

## HTTP 负载工具

```text
python tools/bench/http_service.py --url http://127.0.0.1:8080/health \
  --connections 16 --requests 1000 --output result.json
```

工具使用 HTTP/1.1 keep-alive，每条连接同一时间只有一个未完成请求。
连接建立时间单独记录；请求延迟从发送开始到完整响应正文消费完毕。
结果包含状态码、失败请求数、响应字节数、吞吐和 p50/p95/p99。
它支持 Content-Length 和 chunked 响应，拒绝存在歧义的边界；HTTPS 使用
系统默认的证书与主机名验证，也可用 `--ca-file` 指定本地测试信任根，始终
保留证书验证。负载端也可能成为瓶颈，不能把该工具的单次
结果直接视为服务端峰值吞吐。

对照测试须使用相同的请求、响应、并发度、TLS/压缩配置和连接复用策略。
先比较原生 handler 与 thesis handler，再分别加入 TLS 和压缩。
