#!/usr/bin/env python3
# kirin710-drm 'kare' (XRGB8888, 1080x2312, satır aralığı argümanla) -> yarı boyutlu PNG (540x1156).
# Girdi: kk-anahat-ssh çıktısı (içinde "KARE64:<base64(gzip(ham))>" satırı) ya da ham dosya.
# Kullanım: kare-png.py <girdi> <cikti.png> [satir_araligi=4352] [olcek=2]
import base64, gzip, struct, sys, zlib

gir, cik = sys.argv[1], sys.argv[2]
pitch = int(sys.argv[3]) if len(sys.argv) > 3 else 4352
olc = int(sys.argv[4]) if len(sys.argv) > 4 else 2
W, H = 1080, 2312
veri = open(gir, 'rb').read()
for satir in veri.split(b'\n'):
    if satir.startswith(b'KARE64:'):
        veri = gzip.decompress(base64.b64decode(satir[7:].strip()))
        break
if len(veri) < pitch * H:
    # satır aralığını boydan çıkar (4320 ya da 4352)
    pitch = len(veri) // H
if len(veri) < pitch * H or pitch < W * 4:
    sys.exit('kare boyu %d beklenen >= %d' % (len(veri), pitch * H))
w, h = W // olc, H // olc
ham = bytearray()
for y in range(h):
    ham.append(0)
    o = y * olc * pitch
    s = veri[o:o + W * 4]
    for x in range(w):
        b, g, r = s[x * olc * 4], s[x * olc * 4 + 1], s[x * olc * 4 + 2]
        ham += bytes((r, g, b))
def parca(t, d):
    return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
png = b'\x89PNG\r\n\x1a\n' + parca(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + \
      parca(b'IDAT', zlib.compress(bytes(ham), 6)) + parca(b'IEND', b'')
open(cik, 'wb').write(png)
# özet: siyah olmayan piksel oranı (4x4 örnekleme)
siyah = sum(1 for y in range(0, h, 4) for x in range(0, w, 4)
            if ham[y * (w * 3 + 1) + 1 + x * 3: y * (w * 3 + 1) + 4 + x * 3] == b'\x00\x00\x00')
toplam = len(range(0, h, 4)) * len(range(0, w, 4))
print('%s: %dx%d (satir %d), siyah olmayan ~%%%.1f' % (cik, w, h, pitch, 100.0 * (toplam - siyah) / toplam))
