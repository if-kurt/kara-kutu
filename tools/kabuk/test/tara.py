# Masa sinamasi: fb dosyasinda bir bolgedeki zemin disi piksellerin sinir kutusunu yazar.
#   tara.py FB X Y W H            -> "bos" ya da "x1 y1 x2 y2" (mutlak koordinat)
#   tara.py --fark FB1 FB2 Y1 Y2  -> iki fb'nin Y1..Y2 satirlari ayni mi ("ayni" / "fark N piksel")
import sys

W, H = 1080, 2312
a = sys.argv[1:]
if a[0] == "--fark":
    f1 = open(a[1], "rb").read()
    f2 = open(a[2], "rb").read()
    y1, y2 = int(a[3]), int(a[4])
    n = 0
    for y in range(y1, y2):
        s1 = f1[y * W * 4:(y + 1) * W * 4]
        s2 = f2[y * W * 4:(y + 1) * W * 4]
        if s1 != s2:
            n += sum(1 for x in range(W) if s1[x * 4:x * 4 + 4] != s2[x * 4:x * 4 + 4])
    print("ayni" if n == 0 else "fark %d piksel" % n)
    sys.exit(0)
ham = open(a[0], "rb").read()
x0, y0, w, h = (int(v) for v in a[1:5])
bg = ham[(y0 * W + x0) * 4:(y0 * W + x0) * 4 + 4]
minx = miny = 10 ** 9
maxx = maxy = -1
for y in range(y0, y0 + h):
    s = ham[(y * W + x0) * 4:(y * W + x0 + w) * 4]
    for x in range(w):
        if s[x * 4:x * 4 + 4] != bg:
            minx = min(minx, x0 + x)
            maxx = max(maxx, x0 + x)
            miny = min(miny, y)
            maxy = max(maxy, y)
print("bos" if maxx < 0 else "%d %d %d %d" % (minx, miny, maxx, maxy))
