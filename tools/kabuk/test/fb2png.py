# Masa sinamasi: ham XRGB8888 fb dosyasini PNG'ye cevirir.
#   fb2png.py GIRIS CIKIS [--yarim] [--kes X Y W H]   (varsayilan tam cozunurluk 1080x2312)
import struct
import sys
import zlib

W, H = 1080, 2312
a = sys.argv[1:]
giris, cikis = a[0], a[1]
yarim = "--yarim" in a
kes = None
if "--kes" in a:
    i = a.index("--kes")
    kes = tuple(int(v) for v in a[i + 1:i + 5])
x0, y0, cw, ch = kes if kes else (0, 0, W, H)
ham = open(giris, "rb").read()
if len(ham) < W * H * 4:
    ham += bytes(W * H * 4 - len(ham))
adim = 2 if yarim else 1
sat = []
for y in range(y0, y0 + ch, adim):
    s = ham[(y * W + x0) * 4:(y * W + x0 + cw) * 4]
    if yarim:
        s = b"".join(s[o:o + 4] for o in range(0, len(s), 8))
    n = len(s) // 4
    b = bytearray(3 * n)
    b[0::3] = s[2::4]
    b[1::3] = s[1::4]
    b[2::3] = s[0::4]
    sat.append(b"\x00" + bytes(b))
ow = cw // adim
oh = len(sat)
veri = zlib.compress(b"".join(sat), 6)


def blok(t, d):
    c = struct.pack(">I", len(d)) + t + d
    return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)


png = (b"\x89PNG\r\n\x1a\n" + blok(b"IHDR", struct.pack(">IIBBBBB", ow, oh, 8, 2, 0, 0, 0)) +
       blok(b"IDAT", veri) + blok(b"IEND", b""))
open(cikis, "wb").write(png)
