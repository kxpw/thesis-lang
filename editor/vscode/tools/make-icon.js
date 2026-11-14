"use strict";

/**
 * 生成扩展图标 icon.png。
 *
 * 不装任何依赖：PNG 用 node 自带的 zlib 手写（IHDR + IDAT + IEND），
 * 形状直接沿用官网的标记（web/assets/mark.svg）：
 *
 *     ┌──────────┐
 *     │ ████████ │   T = thesis 的首字母
 *     │    ██    │
 *     │    ██    │
 *     │    ▓▓    │   红脚 = 函数最后要交出的结果
 *     └──────────┘
 *
 *   黑：#121212   红：#E5402A   纸：#FFFFFF（沿用 web/styles.css 的变量）
 *   模数：横杠高 24、竖干宽 24、红脚高 24（标记坐标系 100×100）
 *
 * 用法：node tools/make-icon.js
 */

const fs = require("node:fs");
const path = require("node:path");
const zlib = require("node:zlib");

const SIZE = 256;
const INK = [0x12, 0x12, 0x12];
const RED = [0xe5, 0x40, 0x2a];
const PAPER = [0xff, 0xff, 0xff];

/* ---------- 几何 ---------- */

// mark.svg 的坐标系：100 × 100。
// T：横杠 x 2..98 / y 0..24，竖干 x 38..62 / y 0..100。
// 红脚：x 38..62 / y 76..100。
const MARK = 100;

function inT(x, y) {
  return (x >= 2 && x <= 98 && y >= 0 && y <= 24) || (x >= 38 && x <= 62 && y >= 0 && y <= 100);
}

function inFoot(x, y) {
  return x >= 38 && x <= 62 && y >= 76 && y <= 100;
}

/**
 * 把标记缩放到图标里：四周留 14% 的边距（与 web 的 favicon 一致）。
 * 返回一个（x, y）→ 颜色的取样函数。
 */
function makeSampler() {
  const pad = SIZE * 0.14;
  const scale = (SIZE - pad * 2) / MARK;
  const origin = (SIZE - MARK * scale) / 2;

  // 圆角矩形的半径（与 favicon.svg 的 13/64 比例一致）。
  const radius = SIZE * (13 / 64);

  return (x, y) => {
    // 先判断是否在圆角的画布内，画布外透明。
    const cx = Math.min(x + 0.5, SIZE - x - 0.5);
    const cy = Math.min(y + 0.5, SIZE - y - 0.5);
    if (cx < radius && cy < radius) {
      const dx = radius - cx;
      const dy = radius - cy;
      if (dx * dx + dy * dy > radius * radius) return null;
    }

    // 换算回标记坐标（像素中心取样）。
    const mx = (x + 0.5 - origin) / scale;
    const my = (y + 0.5 - origin) / scale;
    if (mx < 0 || mx > MARK || my < 0 || my > MARK) return PAPER;

    if (inFoot(mx, my)) return RED;
    if (inT(mx, my)) return INK;
    return PAPER;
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

function main() {
  const sample = makeSampler();
  // 4× 超采样做抗锯齿：每个像素取 4×4 个点，按是否透明加权平均颜色。
  const SS = 4;
  const rgba = Buffer.alloc(SIZE * SIZE * 4);
  for (let y = 0; y < SIZE; y += 1) {
    for (let x = 0; x < SIZE; x += 1) {
      let r = 0;
      let g = 0;
      let b = 0;
      let hits = 0;
      for (let sy = 0; sy < SS; sy += 1) {
        for (let sx = 0; sx < SS; sx += 1) {
          const px = x + (sx + 0.5) / SS - 0.5;
          const py = y + (sy + 0.5) / SS - 0.5;
          const c = sample(px, py);
          if (c) {
            r += c[0];
            g += c[1];
            b += c[2];
            hits += 1;
          }
        }
      }
      const i = (y * SIZE + x) * 4;
      const total = SS * SS;
      if (hits > 0) {
        rgba[i] = Math.round(r / hits);
        rgba[i + 1] = Math.round(g / hits);
        rgba[i + 2] = Math.round(b / hits);
        rgba[i + 3] = Math.round((hits / total) * 255);
      }
    }
  }

  const png = encodePng(SIZE, SIZE, rgba);
  const out = path.join(__dirname, "..", "icon.png");
  fs.writeFileSync(out, png);
  console.log(`icon.png 已写入：${path.relative(process.cwd(), out)}（${png.length} 字节，${SIZE}×${SIZE}）`);
}

main();
