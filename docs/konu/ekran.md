# Kablosuz Ekran (MS-MICE E2/E3) ve Ekran Önbelleği (G136–G150)

## LM36274 durum önbelleği (Günlük 27)
- Karanlık ekranda `kirin710-drm/durum` okumaları her seferinde `i2c3` üzerinden LM36274 `0x04/0x05` okuyordu (`+745 IRQ / 30 sn`).
- `kirin710_drm.c` içinde parlaklık yazmaları önbelleklendi; `durum` okuması artık `i2c3` kesmesi üretmez (`+745 → +0 / 30 sn`, 2,55 sa toplam `0`).

## Win+K / MS-MICE kablosuz ekran (`tools/wifi/kk-mice-e3`)
- **Keşif ve oturum (Günlük 26):** `CONFIG_KK_HI1102_M3C_MICE_MDNS` (iki katmanlı L3/HCC mDNS kapısı, `AF_PACKET`) + `CapabilityInfo=0x05` + P2P Probe Req/Rsp ile Windows 11 `Win+K` 5 GHz STA üstünden doğrudan TCP 7250 MS-MICE → RTSP M1–M7 → RTP/MPEG-TS akışına geçer.
- **Çözücü ve çizici (`GLIBC ≤ 2.34`):**
  - Chroot'suz `dlopen` `libavcodec` (NEON 4-parçacık; yedek `libopenh264`), oturum başı `avcodec_flush_buffers()`.
  - `/dev/fb0` (WC bellek) geri okumasını kaldıran 4-sütun L1D gölge tampon + 4-bantlı paralel transpoze (`58,43 → 7,51 ms`, `84,03 fps`).
  - **Üçlü tamponlu DRM sayfa çevirme:** panel LDI donanım vblank hızı `60,134 Hz` (`16,630 ms`); `DRM_IOCTL_MODE_PAGE_FLIP` (`nbuf=3`, yedek `FBIO_WAITFORVSYNC`), tam siyah kenarlar (`0xff000000`), `--olcek sigdir|doldur|uzat`.
  - **Canlı ölçüm:** `720p60` (`52,47/36,45 fps`, düz `39–43 fps`, `2 553 kbps`, varsayılan) ve `1080p30` (`27,05/23,44 fps`, `3 344 kbps`, 1:1 doğal yükseklik).
- **B1–B5 ve UIBC:** `1080p60` (`CEA[8]` L4.2) + `microsoft_format_change_capability` (oturum içi biçim değişimi), MS-WDHCE donanım imleci, M13 IDR isteği, 190 ppi EDID ölçekleme ve `EVIOCGRAB`'sız 5-parmak UIBC dokunmatik geri bildirimi.
