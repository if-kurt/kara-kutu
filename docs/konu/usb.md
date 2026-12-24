# USB Önyükleme, UEFI Teşhis ve OTG Aşama 1 (G140–G151)

## `.iso` desteği ve UEFI canlı donanım teşhisi
- `kk-usb-kip` `.img` (`cdrom=0`, 512 B) yanında `.iso` (`cdrom=1`, 2048 B) ve `liste` alt komutunu destekler.
- Hibrit UEFI teşhis ISO'su: Linux 6.12.117 x86_64 `EFI_STUB` + statik `/init` + FAT16 ESP + `xorriso`; salt okunur CPU/RAM/ACPI pil/NVMe-SATA/PCI/DRM yoklaması yapar (disk yazması, seri ve MAC toplama yok), sonucu cihaz içi dinleyiciye (`172.16.42.1:17421/rapor`) iletir.

## OTG Aşama 1 (Günlük 29, `daily-29`)
- **Çekirdek:** `kk-i2c4-kapi` (açılışta salt okuma `yazma=0`), `kk-otg` (`fusb302` + `hi6523` 17 yazmalık güvenli durum makinesi: üçlü VBUS kapısı, 600 ms Rd onayı, ≤ 200 ms kayıp kapanışı, 500 mA `lim=3`, WDT ≤ 10 sn, 20 dk zaman aşımı, hata/OCP'de tek yönlü `KILITLI`, eski `opt-param` geri alma), DWC3 `usb-role-switch` (varsayılan `peripheral`, yalnız çekirdek içi kontrol), XHCI ve `USB_STORAGE`.
- **Gerçek cihaz Aşama 1 salt okuma:** `PERSTAT2=0xa3f724cc` (`b27=0` saat kapalı), `PERRSTSTAT2=0x0` (reset kalkık), `iomg=0x1/0x1`, `iocg=0x10/0x10` → canlı açılışta `kapi <- ac` yalnız tek `PEREN2 <- BIT(27)` yazması yapar (`plan=0x1`).
- **Sınama yardımcısı:** `tools/usb/kk-otg-deneme.sh`.
