"""检查 48 源图 2.5x 最近邻放大到 120 后，几枚复杂图标的可辨性。只出 PNG。"""
import struct, zlib, os

SRC = r'F:\墨水屏项目\logo\weather'
OUT = os.path.expandvars(r"%LOCALAPPDATA%\Temp\wx_main_120_check.png")
NAMES = ['sun.png', 'cloud-sun.png', 'cloud-rain.png', 'cloud-lightning.png',
         'snowflake.png', 'cloud-fog.png', 'wind.png', 'tornado.png']


def load_alpha(path):
    d = open(path, 'rb').read()
    pos, idat, w, h, ct = 8, b'', 0, 0, 0
    while pos < len(d):
        ln = struct.unpack('>I', d[pos:pos + 4])[0]
        typ = d[pos + 4:pos + 8]
        data = d[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        if typ == b'IHDR':
            w, h, bd, ct = struct.unpack('>IIBB', data[:10])
        elif typ == b'IDAT':
            idat += data
    raw = zlib.decompress(idat)
    ch = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ct]
    stride = w * ch
    rows, i, prev = [], 0, bytearray(stride)
    for _ in range(h):
        ft = raw[i]; i += 1
        line = bytearray(raw[i:i + stride]); i += stride
        if ft == 1:
            for x in range(ch, stride): line[x] = (line[x] + line[x - ch]) & 255
        elif ft == 2:
            for x in range(stride): line[x] = (line[x] + prev[x]) & 255
        elif ft == 3:
            for x in range(stride):
                a = line[x - ch] if x >= ch else 0
                line[x] = (line[x] + ((a + prev[x]) >> 1)) & 255
        elif ft == 4:
            for x in range(stride):
                a = line[x - ch] if x >= ch else 0
                b = prev[x]; c = prev[x - ch] if x >= ch else 0
                p = a + b - c; pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[x] = (line[x] + pr) & 255
        rows.append(bytes(line)); prev = line
    return w, h, [[rows[y][x * ch + ch - 1] for x in range(w)] for y in range(h)]


def write_png(path, w, h, pix):
    raw = b''
    for y in range(h):
        raw += b'\x00' + bytes(v for x in range(w) for v in (pix[y][x],) * 3)
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b'')
    open(path, 'wb').write(png)


D = 120
GAP = 12
COLS = 4
rows = (len(NAMES) + COLS - 1) // COLS
W = COLS * D + (COLS + 1) * GAP
H = rows * D + (rows + 1) * GAP
canvas = [[255] * W for _ in range(H)]
for k, n in enumerate(NAMES):
    sw, sh, a = load_alpha(os.path.join(SRC, n))
    cx = GAP + (k % COLS) * (D + GAP)
    cy = GAP + (k // COLS) * (D + GAP)
    for dy in range(D):
        for dx in range(D):
            v = a[dy * sh // D][dx * sw // D]
            canvas[cy + dy][cx + dx] = 0 if v > 128 else 255
write_png(OUT, W, H, canvas)
print('wrote', OUT, W, 'x', H)