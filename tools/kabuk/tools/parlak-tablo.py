#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
# Parlaklik tablosu ureteci (masa araci; cihazda calismaz).
#   python3 -I tools/parlak-tablo.py [--kod-alt N] > src/parlak_tablo.h
# Girdi: tools/level_map.txt  (2048 satir; satir i+1 = kod i icin en kucuk seviye; 4.9 level_map).
# Kaydirici v in [0,1] -> HLG ters donusumu (Android BrightnessUtils.convertGammaToLinear):
#   r = v<=R ? (v/R)^2 : exp((v-C)/A)+B ; f = min(r,12)/12 ; kod = KOD_ALT + f*(TAVAN-KOD_ALT)
#   seviye = kod'u veren en kucuk seviye = map[kod].
import math
import os
import sys

R, A, B, C = 0.5, 0.17883277, 0.28466892, 0.55991073
TAVAN = 1433          # cihaz dogrusal kipte kod tavani (seviye >= 1537 hep ayni)
KOD_ALT = 20          # derleme sabiti; olcumle degisecek
ADIM = 100            # kaydirici 0..ADIM


def main():
    kod_alt = KOD_ALT
    a = sys.argv[1:]
    if len(a) == 2 and a[0] == "--kod-alt":
        kod_alt = int(a[1])
    yol = os.path.join(os.path.dirname(os.path.abspath(__file__)), "level_map.txt")
    harita = [int(s) for s in open(yol).read().split()]
    assert len(harita) == 2048 and all(harita[i] <= harita[i + 1] for i in range(2047))
    kodlar, sev = [], []
    for s in range(ADIM + 1):
        v = s / ADIM
        r = (v / R) ** 2 if v <= R else math.exp((v - C) / A) + B
        f = min(r, 12.0) / 12.0
        kod = int(round(kod_alt + f * (TAVAN - kod_alt)))
        kodlar.append(kod)
        sev.append(harita[kod])
    print("/* Uretildi: tools/parlak-tablo.py --kod-alt %d (elle duzenlenmez). */" % kod_alt)
    print("#define KK_KOD_ALT %d" % kod_alt)
    print("#define KK_KOD_TAVAN %d" % TAVAN)
    print("#define KK_PAR_ADIM %d" % ADIM)

    def dizi(ad, d):
        print("static const uint16_t %s[%d] = {" % (ad, len(d)))
        for i in range(0, len(d), 12):
            print("\t" + ", ".join(str(x) for x in d[i:i + 12]) + ",")
        print("};")

    dizi("kk_par_kod", kodlar)
    dizi("kk_par_seviye", sev)
    dizi("kk_kod_seviye", harita[:TAVAN + 1])


main()
