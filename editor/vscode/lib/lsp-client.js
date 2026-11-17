"use strict";

/*
 * 与 `thesis-lsp` 说话的最小 LSP 客户端。
 *
 * 为什么不用 `vscode-languageclient`（见 specs/lsp-design.md §4）：
 * 那个包要求用打包器（esbuild/webpack）把依赖塞进 vsix，而这个扩展
 * 目前是「拷进去就能跑」的纯 JS，`vsce package --no-dependencies` 直接
 * 出包。为了四个功能（诊断 / 悬停 / 跳转 / 格式化）引一整套打包链，
 * 换来的只是替我们写一遍下面的分帧——不划算。
 *
 * 代价要记住：这里手写的东西，`vscode-languageclient` 都替人踩过坑。
 * 所以只做**全量同步**、只做 LSP 3.17 里最小的那一块，不支持的东西
 * 一律安静地不注册，而不是半吊子地实现。
 */

const { spawn } = require("child_process");

/** LSP 的 `Content-Length` 帧。返回一个解析器，喂字节、吐消息对象。 */
function createFramer(onMessage) {
  let buffer = Buffer.alloc(0);
  return (chunk) => {
    buffer = Buffer.concat([buffer, chunk]);
    for (;;) {
      const headerEnd = buffer.indexOf("\r\n\r\n");
      if (headerEnd < 0) return;
      const header = buffer.slice(0, headerEnd).toString("ascii");
      const match = /(?:^|\r\n)Content-Length:\s*(\d+)/i.exec(header);
      if (!match) {
        // 不认识的帧头。丢掉这一段，否则会一直卡在同一个位置。
        buffer = buffer.slice(headerEnd + 4);
        continue;
      }
      const length = Number(match[1]);
      const start = headerEnd + 4;
      if (buffer.length < start + length) return; // 还没到齐
      const body = buffer.slice(start, start + length).toString("utf8");
      buffer = buffer.slice(start + length);
      try {
        onMessage(JSON.parse(body));
      } catch (error) {
        console.error("[thesis] 语言服务器发来一条读不懂的消息：", error, body);
      }
    }
  };
}

/** 把一条消息写成 `Content-Length` 帧。 */
function frame(message) {
  const body = Buffer.from(JSON.stringify(message), "utf8");
  return Buffer.concat([Buffer.from(`Content-Length: ${body.length}\r\n\r\n`, "ascii"), body]);
}

class LspClient {
  /**
   * @param {string} command 可执行文件路径
   * @param {string[]} args
   * @param {(method: string, params: any) => void} onNotification 服务器主动发的通知
   */
  constructor(command, args, onNotification) {
    this.nextId = 1;
    this.pending = new Map();
    this.onNotification = onNotification;
    this.exited = false;

    this.proc = spawn(command, args, { stdio: ["pipe", "pipe", "pipe"] });
    this.proc.on("error", (error) => this.fail(error));
    this.proc.on("exit", (code) => {
      this.exited = true;
      this.fail(new Error(`语言服务器退出了（退出码 ${code}）`));
    });
    this.proc.stderr.on("data", (chunk) => {
      // 服务器的 stderr 是给人看的诊断，不要吞掉。
      console.error("[thesis-lsp]", chunk.toString("utf8").trimEnd());
    });
    this.proc.stdout.on("data", createFramer((message) => this.receive(message)));
  }

  fail(error) {
    for (const { reject } of this.pending.values()) reject(error);
    this.pending.clear();
  }

  receive(message) {
    if (message.id !== undefined && message.method === undefined) {
      const entry = this.pending.get(message.id);
      if (!entry) return;
      this.pending.delete(message.id);
      if (message.error) entry.reject(new Error(message.error.message));
      else entry.resolve(message.result);
      return;
    }
    if (message.method) this.onNotification(message.method, message.params);
  }

  /** 发一条请求，返回 Promise。 */
  request(method, params) {
    if (this.exited) return Promise.reject(new Error("语言服务器已退出"));
    const id = this.nextId++;
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.proc.stdin.write(frame({ jsonrpc: "2.0", id, method, params }));
    });
  }

  /** 发一条通知（不等回应）。 */
  notify(method, params) {
    if (this.exited) return;
    this.proc.stdin.write(frame({ jsonrpc: "2.0", method, params }));
  }

  async stop() {
    if (this.exited) return;
    try {
      await this.request("shutdown", null);
      this.notify("exit", null);
    } catch {
      // 关的时候不在乎它答不答得上来。
    }
    this.proc.kill();
  }
}

module.exports = { LspClient };