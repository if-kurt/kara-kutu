#!/usr/bin/env python3
# G124: disk imajindan (GPT + tek FAT32 bolum) seyrek kopya uretir: FAT'ta bos (0) gorunen veri kumeleri sifir yazilir
# (dosyada delik), geri kalan her bayt (GPT'ler, ayrilmis alan, FAT'lar, dolu kumeler, bolum disi alan) aynen kopyalanir.
# Kaynak yalniz okunur. Cikti: <cikti> (seyrek) + mantiksal icerigin sha256'si + ozet.
# Kullanim: python3 -I fat32-seyrek.py <kaynak.img> <cikti.img>
import hashlib, os, struct, sys

def oku(f, ofs, n):
    f.seek(ofs)
    b = f.read(n)
    if len(b) != n:
        raise SystemExit(f"HATA: kisa okuma ofs={ofs} n={n}")
    return b

def main():
    if len(sys.argv) != 3:
        raise SystemExit("kullanim: fat32-seyrek.py <kaynak.img> <cikti.img>")
    kay, cik = sys.argv[1], sys.argv[2]
    if os.path.exists(cik):
        raise SystemExit("HATA: cikti zaten var")
    boy = os.path.getsize(kay)
    with open(kay, 'rb') as f:
        mbr = oku(f, 0, 512)
        if mbr[510:512] != b'\x55\xaa' or mbr[450] != 0xEE:
            raise SystemExit("HATA: koruyucu MBR (0xEE) yok")
        gpt = oku(f, 512, 92)
        if gpt[:8] != b'EFI PART':
            raise SystemExit("HATA: GPT basligi yok")
        ent_lba, n_ent, ent_boy = struct.unpack_from('<QII', gpt, 72)
        alt_lba = struct.unpack_from('<Q', gpt, 32)[0]
        ents = oku(f, ent_lba * 512, n_ent * ent_boy)
        bolumler = []
        for i in range(n_ent):
            e = ents[i * ent_boy:(i + 1) * ent_boy]
            if e[:16] != b'\0' * 16:
                bas, son = struct.unpack_from('<QQ', e, 32)
                bolumler.append((bas, son))
        if len(bolumler) != 1:
            raise SystemExit(f"HATA: {len(bolumler)} bolum (tek bolum bekleniyor)")
        bas, son = bolumler[0]
        P = bas * 512
        bs = oku(f, P, 512)
        if bs[82:90] != b'FAT32   ' or bs[510:512] != b'\x55\xaa':
            raise SystemExit("HATA: FAT32 onyukleme sektoru degil")
        bps, spc, rsv, nfat = struct.unpack_from('<HBHB', bs, 11)
        tot32 = struct.unpack_from('<I', bs, 32)[0]
        fatsz = struct.unpack_from('<I', bs, 36)[0]
        if bps != 512 or spc == 0 or nfat not in (1, 2):
            raise SystemExit(f"HATA: beklenmedik BPB bps={bps} spc={spc} nfat={nfat}")
        if tot32 > son - bas + 1:
            raise SystemExit("HATA: FAT boyu bolumden buyuk")
        veri = P + (rsv + nfat * fatsz) * 512
        kume = spc * 512
        nkume = (tot32 - rsv - nfat * fatsz) // spc
        fat = oku(f, P + rsv * 512, fatsz * 512)
        girdi = memoryview(fat).cast('I')
        # kume k (k>=2) -> girdi[k]; bos = (deger & 0x0FFFFFFF) == 0
        dolu = bytearray(nkume)
        ndolu = 0
        for k in range(nkume):
            if girdi[k + 2] & 0x0FFFFFFF:
                dolu[k] = 1
                ndolu += 1
        h = hashlib.sha256()
        sifir = bytes(1 << 20)
        with open(cik, 'wb') as g:
            # 1) veri alanina kadar aynen
            f.seek(0)
            kalan = veri
            while kalan:
                b = f.read(min(kalan, 1 << 22)); g.write(b); h.update(b); kalan -= len(b)
            # 2) kumeler: ardisik dolu/bos kosulari
            k = 0
            while k < nkume:
                d = dolu[k]; j = k
                while j < nkume and dolu[j] == d:
                    j += 1
                n = (j - k) * kume
                if d:
                    f.seek(veri + k * kume)
                    while n:
                        b = f.read(min(n, 1 << 22)); g.write(b); h.update(b); n -= len(b)
                else:
                    g.seek(n, 1)
                    while n:
                        m = min(n, len(sifir)); h.update(sifir[:m]); n -= m
                k = j
            # 3) son kumeden dosya sonuna aynen (bolum kuyrugu + yedek GPT)
            ofs = veri + nkume * kume
            f.seek(ofs)
            kalan = boy - ofs
            while kalan:
                b = f.read(min(kalan, 1 << 22)); g.write(b); h.update(b); kalan -= len(b)
            g.truncate(boy)
    print(f"kaynak {boy} B; bolum LBA {bas}-{son}; yedek GPT LBA {alt_lba}; kume {kume} B x {nkume}; dolu {ndolu} "
          f"({ndolu * kume / 2**30:.2f} GiB); bos {nkume - ndolu}")
    print(f"seyrek mantiksal sha256 {h.hexdigest()}")

if __name__ == '__main__':
    main()
