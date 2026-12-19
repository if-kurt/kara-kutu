# ham XRGB8888 fb -> PNG (1/2 olcek), satir adimi ayri: fb2png-satir.py GIRIS CIKIS [W H SATIR_BAYT]
import struct, sys, zlib
g, c = sys.argv[1], sys.argv[2]
w = int(sys.argv[3]) if len(sys.argv) > 3 else 1080
h = int(sys.argv[4]) if len(sys.argv) > 4 else 2312
st = int(sys.argv[5]) if len(sys.argv) > 5 else 4352
ham = open(g, "rb").read(); h = min(h, len(ham) // st)
sat = []
for y in range(0, h, 2):
    s = ham[y * st:y * st + w * 4]; b = bytearray()
    for x in range(0, w, 2):
        o = x * 4; b += bytes((s[o + 2], s[o + 1], s[o]))
    sat.append(b"\x00" + bytes(b))
def parca(t, v): return struct.pack(">I", len(v)) + t + v + struct.pack(">I", zlib.crc32(t + v) & 0xffffffff)
png = b"\x89PNG\r\n\x1a\n" + parca(b"IHDR", struct.pack(">IIBBBBB", (w + 1) // 2, len(sat), 8, 2, 0, 0, 0)) + parca(b"IDAT", zlib.compress(b"".join(sat), 6)) + parca(b"IEND", b"")
open(c, "wb").write(png)
