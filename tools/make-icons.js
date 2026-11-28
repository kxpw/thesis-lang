"use strict";

/**
 * 生成项目图标：web 的 favicon PNG 与 VS Code 扩展的 icon.png。
 *
 * 不装任何依赖：PNG 用 node 自带的 zlib 手写（IHDR + IDAT + IEND），
 * 形状沿用 logo（web/assets/favicon.svg）：
 *
 *     ┌────────────┐
 *     │  ╲      ╱  │   漏斗：上宽下窄
 *     │   ╲____╱   │
 *     │   ▁▁▁▁▁    │   三层梯形：逐级加宽
 *     │  ▁▁▁▁▁▁▁   │
 *     │ ▁▁▁▁▁▁▁▁▁  │
 *     └────────────┘
 *
 *   墨：#121212   纸：#FFFFFF（沿用 web/styles.css 的变量）
 *   标记坐标系：x -126..126，y 0..274；四周 14% 边距，圆角 13/64。
 *
 * 用法：node tools/make-icons.js
 */

const fs = require("node:fs");
const path = require("node:path");
const zlib = require("node:zlib");

const ROOT = path.join(__dirname, "..");
const INK = [0x12, 0x12, 0x12];
const PAPER = [0xff, 0xff, 0xff];

const MARK_W = 252;
const MARK_H = 274;

// 每层是梯形：y0..y1 之间，覆盖半宽从 a（上边）线性过渡到 b（下边）。
const LAYERS = [
  { y0: 0, y1: 112, a: 126, b: 52 },
  { y0: 124, y1: 160, a: 52, b: 68 },
  { y0: 172, y1: 220, a: 74, b: 93 },
  { y0: 232, y1: 274, a: 101, b: 123 },
];

function inMark(mx, my) {
  for (const layer of LAYERS) {
    if (my < layer.y0 || my > layer.y1) continue;
    const t = (my - layer.y0) / (layer.y1 - layer.y0);
    const half = layer.a + (layer.b - layer.a) * t;
    if (mx >= -half && mx <= half) return true;
  }
  return false;
}

/**
 * 把标记缩放到图标里：四周留 14% 的边距，白色圆角底（rx = 13/64）。
 * 返回一个（x, y）→ 颜色的取样函数；圆角外为透明（null）。
 */
function makeSampler(size) {
  const pad = size * 0.14;
  const scale = Math.min((size - pad * 2) / MARK_W, (size - pad * 2) / MARK_H);
  const originX = (size - MARK_W * scale) / 2;
  const originY = (size - MARK_H * scale) / 2;
  const radius = size * (13 / 64);

  return (x, y) => {
    const cx = Math.min(x + 0.5, size - x - 0.5);
    const cy = Math.min(y + 0.5, size - y - 0.5);
    if (cx < radius && cy < radius) {
      const dx = radius - cx;
      const dy = radius - cy;
      if (dx * dx + dy * dy > radius * radius) return null;
    }

    const mx = (x + 0.5 - originX) / scale - MARK_W / 2;
    const my = (y + 0.5 - originY) / scale;
    return inMark(mx, my) ? INK : PAPER;
  };
}

/* ---------- PNG 编码 ---------- */

function crc32(buf) {
  let c;
  const table = crc32.table || (crc32.table = (() => {
    const t = new Int32Array(256);
    for (let n = 0; n < 256; n += 1) {
      c = n;
      for (let k = 0; k < 8; k += 1) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
      t[n] = c;
    }
    return t;
  })());
  let crc = -1;
  for (let i = 0; i < buf.length; i += 1) crc = (crc >>> 8) ^ table[(crc ^ buf[i]) & 0xff];
  return (crc ^ -1) >>> 0;
}

function chunk(type, data) {
  const length = Buffer.alloc(4);
  length.writeUInt32BE(data.length, 0);
  const typeAndData = Buffer.concat([Buffer.from(type, "ascii"), data]);
  const crc = Buffer.alloc(4);
  crc.writeUInt32BE(crc32(typeAndData), 0);
  return Buffer.concat([length, typeAndData, crc]);
}

function encodePng(width, height, rgba) {
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(width, 0);
  ihdr.writeUInt32BE(height, 4);
  ihdr[8] = 8; // bit depth
  ihdr[9] = 6; // color type: RGBA
  ihdr[10] = 0; // compression
  ihdr[11] = 0; // filter
  ihdr[12] = 0; // interlace

  // 每行前面加一个 filter byte（0 = None）。
  const stride = width * 4;
  const raw = Buffer.alloc((stride + 1) * height);
  for (let y = 0; y < height; y += 1) {
    raw[y * (stride + 1)] = 0;
    rgba.copy(raw, y * (stride + 1) + 1, y * stride, (y + 1) * stride);
  }

  return Buffer.concat([
    Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]),
    chunk("IHDR", ihdr),
    chunk("IDAT", zlib.deflateSync(raw, { level: 9 })),
    chunk("IEND", Buffer.alloc(0)),
  ]);
}

/* ---------- 主流程 ---------- */

// 4× 超采样做抗锯齿；小尺寸加密到 8×。
const TARGETS = [
  { file: "web/assets/favicon-16.png", size: 16, ss: 8 },
  { file: "web/assets/favicon-32.png", size: 32, ss: 8 },
  { file: "web/assets/favicon-180.png", size: 180, ss: 4 },
  { file: "web/assets/favicon-512.png", size: 512, ss: 4 },
  { file: "editor/vscode/icon.png", size: 256, ss: 4 },
];

function render(size, ss) {
  const sample = makeSampler(size);
  const rgba = Buffer.alloc(size * size * 4);
  const total = ss * ss;
  for (let y = 0; y < size; y += 1) {
    for (let x = 0; x < size; x += 1) {
      let r = 0;
      let g = 0;
      let b = 0;
      let hits = 0;
      for (let sy = 0; sy < ss; sy += 1) {
        for (let sx = 0; sx < ss; sx += 1) {
          const c = sample(x + (sx + 0.5) / ss - 0.5, y + (sy + 0.5) / ss - 0.5);
          if (c) {
            r += c[0];
            g += c[1];
            b += c[2];
            hits += 1;
          }
        }
      }
      const i = (y * size + x) * 4;
      if (hits > 0) {
        rgba[i] = Math.round(r / hits);
        rgba[i + 1] = Math.round(g / hits);
        rgba[i + 2] = Math.round(b / hits);
        rgba[i + 3] = Math.round((hits / total) * 255);
      }
    }
  }
  return encodePng(size, size, rgba);
}

for (const target of TARGETS) {
  const out = path.join(ROOT, target.file);
  const png = render(target.size, target.ss);
  fs.writeFileSync(out, png);
  console.log(`${target.file} 已写入（${png.length} 字节，${target.size}×${target.size}）`);
}
