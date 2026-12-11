# Generates resources/icon.ico (+icon.png): original artwork, a record dot on a dark rounded square. Standard library only.
import struct, zlib, math, sys
def render(n):
    ss = 3; px = bytearray(n * n * 4)
    r_sq = n * 0.22; c = n / 2.0
    for y in range(n):
        for x in range(n):
            acc = [0.0, 0.0, 0.0, 0.0]
            for sy in range(ss):
                for sx in range(ss):
                    fx = x + (sx + 0.5) / ss; fy = y + (sy + 0.5) / ss
                    # rounded square
                    dx = max(abs(fx - c) - (c - r_sq), 0); dy = max(abs(fy - c) - (c - r_sq), 0)
                    if dx * dx + dy * dy > r_sq * r_sq: continue
                    col = (24, 32, 52); a = 1.0
                    d = math.hypot(fx - c, fy - c)
                    if d < n * 0.33: col = (255, 255, 255)
                    if d < n * 0.27: col = (226, 48, 48)
                    acc[0] += col[0]; acc[1] += col[1]; acc[2] += col[2]; acc[3] += a
            i = (y * n + x) * 4; cnt = ss * ss
            if acc[3] > 0:
                px[i] = int(acc[0] / acc[3]); px[i + 1] = int(acc[1] / acc[3]); px[i + 2] = int(acc[2] / acc[3]); px[i + 3] = int(255 * acc[3] / cnt)
    return bytes(px)
def png(n, rgba):
    raw = b''.join(b'\x00' + rgba[y * n * 4:(y + 1) * n * 4] for y in range(n))
    def ch(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    return b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', n, n, 8, 6, 0, 0, 0)) + ch(b'IDAT', zlib.compress(raw, 9)) + ch(b'IEND', b'')
sizes = [16, 32, 48, 64, 128, 256]; imgs = [(s, png(s, render(s))) for s in sizes]
out = sys.argv[1]
hdr = struct.pack('<HHH', 0, 1, len(imgs)); off = 6 + 16 * len(imgs); ents = b''; data = b''
for s, p in imgs:
    ents += struct.pack('<BBBBHHII', s % 256, s % 256, 0, 0, 1, 32, len(p), off + len(data)); data += p
open(out + '/icon.ico', 'wb').write(hdr + ents + data)
open(out + '/icon.png', 'wb').write(imgs[-1][1])
print('icon written')
