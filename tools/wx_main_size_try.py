"""天气页主图标放大方案对比：48 源图 → 96(2x 最近邻) / 120(2.5x 最近邻) / 120(双线性+阈值)。
只在本机出对照 PNG，不进固件。"""
import struct, zlib, os, sys

SRC = r'F:\墨水屏项目\logo\weather\cloud-sun.png'
OUT = os.path.expandvars(r"%LOCALAPPDATA%\Temp\wx_main_size_try.png")


def load_rgba(path):
    d = open(path, 'rb').read()
    pos, IDAT, w, h, bd, ct = 8, b'', 0, 0, 0, 0
    while pos < len(d):
        ln = struct.unpack('>I', d[pos:pos + 4])[0]
        typ = d[pos + 4:pos + 8]
        data = d[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        if typ == b'IHDR':
            w, h, bd, ct = struct.unpack('>IIBB', data[:10])
        elif typ == b'IDAT':
            IDAT += data
    raw = zlib.decompress(IDAT)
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
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[x] = (line[x] + pr) & 255
        rows.append(bytes(line)); prev = line
    # 取 alpha
    a = [[rows[y][x * ch + ch - 1] for x in range(w)] for y in range(h)]
    return w, h, a


def nn(a, sw, sh, dw, dh):
    return [[a[min(sh - 1, y * sh // dh)][min(sw - 1, x * sw // dw)] for x in range(dw)] for y in range(dh)]


def bilinear_th(a, sw, sh, dw, dh, th=110):
    out = []
    for y in range(dh):
        fy = (y + 0.5) * sh / dh - 0.5
        y0 = max(0, int(fy)); y1 = min(sh - 1, y0 + 1); ty = fy - y0
        if fy < 0: y0 = y1 = 0; ty = 0
        row = []
        for x in range(dw):
            fx = (x + 0.5) * sw / dw - 0.5
            x0 = max(0, int(fx)); x1 = min(sw - 1, x0 + 1); tx = fx - x0
            if fx < 0: x0 = x1 = 0; tx = 0
            v = (a[y0][x0] * (1 - tx) + a[y0][x1] * tx) * (1 - ty) + \
                (a[y1][x0] * (1 - tx) + a[y1][x1] * tx) * ty
            row.append(255 if v >= th else 0)
        out.append(row)
    return out


def write_png(path, w, h, pix):
    raw = b''
    for y in range(h):
        raw += b'\x00'
        for x in range(w):
            v = pix[y][x]
            raw += bytes((v, v, v))
    def chunk(t, d):
        c = struct.pack('>I', len(d)) + t + d
        return c + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    png = b'\x89PNG\r\n\x1a\n'
    png += chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(raw, 9))
    png += chunk(b'IEND', b'')
    open(path, 'wb').write(png)


def main():
    sw, sh, a = load_rgba(SRC)
    variants = [
        ('96 2x', nn(a, sw, sh, 96, 96)),
        ('120 2.5x nn', nn(a, sw, sh, 120, 120)),
        ('120 bilinear', bilinear_th(a, sw, sh, 120, 120, 110)),
    ]
    gap = 16
    W = sum(v[1] and len(v[1][0]) for v in variants) + gap * (len(variants) + 1)
    H = 120 + gap * 2
    canvas = [[255] * W for _ in range(H)]
    x0 = gap
    for name, m in variants:
        mh = len(m); mw = len(m[0])
        for y in range(mh):
            for x in range(mw):
                canvas[gap + y][x0 + x] = m[y][x]
        x0 += mw + gap
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    write_png(OUT, W, H, canvas)
    print('wrote', OUT, W, 'x', H)


main()