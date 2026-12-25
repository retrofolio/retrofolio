/**
 * 无浏览器的验收器：把 256x64_16gray_studio.html 里的场景库跑起来，
 * 逐场景截一帧拼成对照表 PNG。
 *
 *   node fx_preview.js  ->  C:\Users\...\Temp\fx_studio_sheet.png
 *
 * 只桩了 DOM 里用到的那些方法；文字场景（062/065）在无字体环境下字是空的，
 * 其余 19 个场景的几何与灰阶与固件同公式。
 */
const fs = require('fs');
const path = require('path');
const zlib = require('zlib');

const HTML = 'F:/墨水屏项目/256x64_16gray_studio.html';
const OUT = process.argv[2] || path.join(process.env.TEMP || '.', 'fx_studio_sheet.png');

const html = fs.readFileSync(HTML, 'utf8');
const m = html.match(/<script>([\s\S]*?)<\/script>/);
if (!m) { console.error('no <script>'); process.exit(1); }
let code = m[1];

// ── 桩 ────────────────────────────────────────────────────────────────────
const W = 256 * 4, H = 64 * 4;         // canvas 内部尺寸（ZOOM=4）
let lastImage = null;

function makeCtx() {
  return {
    createImageData: (w, h) => ({ width: w, height: h, data: new Uint8ClampedArray(w * h * 4) }),
    putImageData: (img) => { lastImage = img; },
    getImageData: (x, y, w, h) => ({ width: w, height: h, data: new Uint8ClampedArray(w * h * 4), __empty: true }),
    drawImage: () => {}, save: () => {}, restore: () => {},
    beginPath: () => {}, moveTo: () => {}, lineTo: () => {}, stroke: () => {},
    strokeRect: () => {}, clearRect: () => {}, fillRect: () => {}, fillText: () => {},
    set strokeStyle(v) {}, set fillStyle(v) {}, set lineWidth(v) {},
    set font(v) {}, set textBaseline(v) {}, set imageSmoothingEnabled(v) {},
  };
}

function makeCanvas() {
  const c = { width: W, height: H, style: {}, _ctx: makeCtx() };
  c.getContext = () => c._ctx;
  c.toDataURL = () => '';
  return c;
}

const elems = new Map();
function makeEl(id) {
  if (elems.has(id)) return elems.get(id);
  const el = {
    id, textContent: '', innerHTML: '', value: '0', checked: false,
    className: '', style: {}, children: [],
    appendChild(c) { this.children.push(c); return c; },
    onclick: null, oninput: null, onchange: null,
  };
  elems.set(id, el);
  return el;
}

const canvasEl = makeCanvas();
const document = {
  getElementById(id) { return id === 'screen' ? canvasEl : makeEl(id); },
  createElement(tag) {
    if (tag === 'canvas') return makeCanvas();
    /* 每个元素必须是独立对象：drawList 里 21 个按钮的 onclick 各自闭包自己的下标，
       共用一个桩会让 21 次赋值只剩最后一个。 */
    return {
      id: '', textContent: '', innerHTML: '', value: '0', checked: false,
      className: '', style: {}, children: [],
      appendChild(c) { this.children.push(c); return c; },
      onclick: null, oninput: null, onchange: null,
    };
  },
};

let rafCb = null;
const requestAnimationFrame = (cb) => { rafCb = cb; return 1; };
let now = 1000;
const performance = { now: () => now };

// ── 跑起来 ────────────────────────────────────────────────────────────────
const runner = new Function('document', 'performance', 'requestAnimationFrame', 'navigator', code);
try {
  runner(document, performance, requestAnimationFrame, { clipboard: { writeText: () => Promise.resolve() } });
} catch (e) {
  console.error('script error:', e.message);
  process.exit(1);
}

const list = elems.get('list');
if (!list || !list.children.length) { console.error('scene list empty'); process.exit(1); }
const items = list.children.slice();
console.log('scenes:', items.length);

function grabFrame() {
  now += 500;
  if (rafCb) { const cb = rafCb; rafCb = null; cb(now); }
  if (!lastImage) throw new Error('no frame painted');
  return lastImage;
}

// ── PNG 编码（RGB24） ──────────────────────────────────────────────────────
function crc32(buf) {
  let c, crc = 0xFFFFFFFF;
  for (let n = 0; n < buf.length; n++) {
    c = (crc ^ buf[n]) & 0xFF;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1;
    crc = c ^ (crc >>> 8);
  }
  return (crc ^ 0xFFFFFFFF) >>> 0;
}
function chunk(type, data) {
  const len = Buffer.alloc(4); len.writeUInt32BE(data.length);
  const t = Buffer.from(type, 'ascii');
  const crc = Buffer.alloc(4); crc.writeUInt32BE(crc32(Buffer.concat([t, data])));
  return Buffer.concat([len, t, data, crc]);
}
function writePng(file, w, h, rgb) {
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(w, 0); ihdr.writeUInt32BE(h, 4);
  ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
  const raw = Buffer.alloc((w * 3 + 1) * h);
  for (let y = 0; y < h; y++) {
    raw[y * (w * 3 + 1)] = 0;
    rgb.copy(raw, y * (w * 3 + 1) + 1, y * w * 3, (y + 1) * w * 3);
  }
  const png = Buffer.concat([
    Buffer.from([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A]),
    chunk('IHDR', ihdr),
    chunk('IDAT', zlib.deflateSync(raw, { level: 9 })),
    chunk('IEND', Buffer.alloc(0)),
  ]);
  fs.writeFileSync(file, png);
}

// ── 拼表：每场景 1 帧，1x，4 列 ───────────────────────────────────────────
/* 传第二个参数 = 场景序号（0 基）时，只出这一张 4x 大图，方便逐像素看。 */
const only = process.argv[3] !== undefined ? parseInt(process.argv[3], 10) : -1;
if (only >= 0) {
  items[only].onclick && items[only].onclick();
  const img = grabFrame();
  const rgb = Buffer.alloc(1024 * 256 * 3);
  for (let i = 0, j = 0; i < img.data.length; i += 4, j += 3) {
    rgb[j] = img.data[i]; rgb[j + 1] = img.data[i + 1]; rgb[j + 2] = img.data[i + 2];
  }
  writePng(OUT, 1024, 256, rgb);
  console.log('single:', OUT, 'scene', only);
  process.exit(0);
}

const COLS = 4, SC = 1, GAP = 4, LBL = 10;
const rows = Math.ceil(items.length / COLS);
const cellW = 256 * SC + GAP, cellH = 64 * SC + GAP + LBL;
const SW = COLS * cellW + GAP, SH = rows * cellH + GAP;

const sheet = Buffer.alloc(SW * SH * 3, 20);
const setPx = (x, y, r, g, b) => {
  if (x < 0 || y < 0 || x >= SW || y >= SH) return;
  const o = (y * SW + x) * 3;
  sheet[o] = r; sheet[o + 1] = g; sheet[o + 2] = b;
};

items.forEach((it, i) => {
  it.onclick && it.onclick();
  const img = grabFrame();
  const cx = GAP + (i % COLS) * cellW;
  const cy = GAP + Math.floor(i / COLS) * cellH + LBL;
  for (let y = 0; y < 64; y++) {
    for (let x = 0; x < 256; x++) {
      // canvas 是 ZOOM=4 的块，取块中心
      const sx = x * 4 + 2, sy = y * 4 + 2;
      const o = (sy * W + sx) * 4;
      const v = img.data[o];
      setPx(cx + x, cy + y, v, v, v);
    }
  }
  // 画一条分隔线
  for (let y = 0; y < 64; y++) setPx(cx + 256, cy + y, 60, 60, 60);
});

writePng(OUT, SW, SH, sheet);
console.log('sheet:', OUT, SW + 'x' + SH, 'scenes=' + items.length);