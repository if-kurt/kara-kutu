# kk-kabuk: indirme kaydı

- LVGL v9.2.2 (git etiketi arşivi): https://github.com/lvgl/lvgl/archive/refs/tags/v9.2.2.tar.gz
  - Dosya: `indir/lvgl-v9.2.2.tar.gz`, 71162193 B
  - sha256: `129b4e00e06639fa79d7e8a6cab3c1ecce2445b1a246652ccd34f22e7b17ad6f`
  - Açılmış hâli `lvgl/`. İçindeki cmake/python betikleri çalıştırılmadı; yalnız `src/**/*.c` Makefile ile derlenir.
- Yazı tipi: DejaVu Sans (serbest lisans, `yazi/DEJAVU-LISANS.txt`)
  - `yazi/yazi.ttf`, 759720 B, sha256 `ae7b7855e115a5966d8b1b3f80f254ccc117ec86f9965e202ee2940453837280`
- Kalın yazı tipi (G122): DejaVu Sans Bold, aynı lisans; Ubuntu `fonts-dejavu-core` 2.37-8 paketinin yerel kopyası (indirme yok)
  - `yazi/kalin.ttf`, 708920 B, sha256 `5c1247acef7f2b8522a31742c76d6adcb5569bacc0be7ceaa4dc39dd252ce895`
- Derleme: `make -j3` (aarch64, `build-a64/kk-kabuk`); `make -j3 HOST=1` (masa sınaması).
- Çıktı (G123, aarch64, strip'li): 1878200 B, sha256 `cf673be9021b1f8300210ec4e3bbe7027094a9846915c5852a74d8f5b08e8be5`
  - En yüksek sembol sürümü GLIBC_2.34; NEEDED yalnız libc.so.6 + ld-linux-aarch64.so.1.
  - Yeni indirme yok (yazı tipleri ve LVGL aynı).
- Önceki tur (G122): 1861800 B, `769adc7ade9322a1b078f5b50cdc6453de3a13cc0d8acf4437c6b8f3b63b2afa`.
  - Önceki tur (G121): 1120416 B, `428a1c0e20047abc67cdb43b0da4bf998263a41874f533c489a5ba92acc93a5b`.
