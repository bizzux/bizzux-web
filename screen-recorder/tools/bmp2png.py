import sys, struct, zlib
b = open(sys.argv[1], 'rb').read(); off = struct.unpack_from('<I', b, 10)[0]; w, h = struct.unpack_from('<ii', b, 18); bpp = struct.unpack_from('<H', b, 28)[0]
assert bpp == 32
sc = int(sys.argv[3]) if len(sys.argv) > 3 else 1
rows = []
for y in range(h - 1, -1, -sc):
    r = bytearray()
    for x in range(0, w, sc):
        i = off + (y * w + x) * 4; r += bytes((b[i + 2], b[i + 1], b[i]))
    rows.append(b'\x00' + bytes(r))
ww = len(range(0, w, sc)); hh = len(rows)
def ch(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
open(sys.argv[2], 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', ww, hh, 8, 2, 0, 0, 0)) + ch(b'IDAT', zlib.compress(b''.join(rows), 6)) + ch(b'IEND', b''))
