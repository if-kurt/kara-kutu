<!-- SPDX-License-Identifier: GPL-2.0-only -->
# Kara Kutu

License: GPL-2.0-only (see [LICENSE](LICENSE)). Kernel work: <https://github.com/if-kurt/linux-kirin710>

A toolkit for running a bare Huawei P30 Lite (Kirin 710, "Marie") as a headless Linux board, without Android. The goal is a repeatable way to install and remove a chosen Linux distribution on this phone SoC while keeping every step recoverable.

> **Warning.** This is a research project that writes to the storage of a real device. A wrong command can permanently brick the phone, and the identity/calibration partitions cannot be recreated. Everything here is provided as is, without warranty. Use it at your own risk and take a full backup of every partition first.

## Goal

The long-term goal is a phone-sized 24/7 low-power Linux server running **its own mainline kernel**, with the pieces the stock stack never gave to mainline:

- a mainline kernel (6.12 series) that boots and runs on the device without vendor code paths;
- **our own Wi-Fi** support for the on-board Hi1102 chip (firmware loading and bring-up written from scratch for mainline);
- **our own power management**: charging, battery and thermal handling, idle/low-power states, so the board can stay on a charger unattended;
- GPU support, later, if the mainline stack allows it;
- an installer-style toolset that can put Debian, Alpine, Droidian, postmarketOS and others on the device on demand and take them off again, with a tested way back to a known-good state at every step.

## Status

Working research project, not an installer.

- Daily system: mainline 6.12.117 from the separate repository [`linux-kirin710`](https://github.com/if-kurt/linux-kirin710) (`daily-40`), running Debian 12 on a read-write root on the userdata partition behind a kernel write gate and a runaway-write watchdog. Includes Hi1102 Wi-Fi (2.4/5 GHz STA + gated WPA2-PSK CCMP AP mode for backup router, SDIO SDR50 90–100 MHz, wake IRQ, TX BlockAck, `get_station`, MS-MICE wireless display discovery + Panfrost GPU 60 fps presenter with DRM vblank pacing, threaded UDP/decode, 3-mode UIBC, side panels and `/run` session metrics, dynamic `frw_timer` for CPU0 cluster sleep), Hi1102 Bluetooth (`kk-bt-kapi` read-only at boot, UART4 at 109.2 MHz + `/dev/vhci` BlueZ bridge + `kk-bt-yonet` scan/toggle helper), Balong 4G LTE modem stack (`kk-tzdriver` TEE secure boot, ICC, RAM-RFILE with zero real modem partition writes, IPF64/PSAM64 `rmnet0` raw-IP data path, `abb_oy` hwspinlock9 with CCPU-load AP bit0 lock and zero-write rejection, HKADC ch4 PA NTC, `kk-modem-modu` backup router with `hostapd`/`dnsmasq`/`nftables` NAT and boot crash guard — all default off at boot), PMIC LDO31 `0x2E` vibration motor (`kk-titresim`, 10–500 ms pulses with duty quota, default off), DSI KMS display (`kirin710-drm`, 60.134 Hz vblank, 96 MB CMA), NT36672A SPI touch, LVGL shell (auto-rotate / portrait / landscape, interactive-only touch haptics, Modem Mode + QR network info + power-cut alert, LAN Computers dashboard via `kk-pc-izle`, Settings > Battery opt-in 9 V FCP toggle + live VBUS/IIN/ibat/battery & charger-IC telemetry, Flipper tools v3 via `kk-arac`, NFC tab via `kk-nfc`, Wi-Fi scanner, Bluetooth page/quick-toggle), Panfrost GPU, charging modes (`sunucu`/`mobil`) + 5 V BC1.2 adapter detection (`kk-faz4`, stepped DCP IIN limit up to 2000 mA) + opt-in Huawei FCP 9 V 2 A fast charging (`kk-fcp`, default OFF at boot with zero writes, OVP/current-first sequence, HKADC ch5 charger-IC temp `>= 55 C` cutoff, 20 s heartbeat fallback, 12 V / `VTERM` `-EPERM`), AO `sp804` hardware broadcast timer, OTG host infrastructure (read-only `i2c4` gate at boot), IOMCU BMI160 accelerometer (`kk-iomcu-accel`, paired dynload + shmem 250 ms samples for auto-rotation, off when display is blanked), and NXP PN553 NFC (`kk-pn553` on I2C4 `0x28`, off at boot with `VEN=0`, `DLOAD=0` fixed, NCI TX firewall blocking eSE/HISEE, read/write/T4T-HCE card emulation). A kernel panic reboots after 10 s.
- A custom 4.9 kernel stays as the safety net, now with its own eMMC write gate ([`kernel-4.9/`](kernel-4.9/README.md)): v5.2 is the known-good fallback for the normal slot; v5.2e is the rescue system in the recovery slot: with no USB host and no telnet session it returns to mainline by itself after 3 minutes (with counters and limits), and with a host attached but no operator it switches to the 4.9 Debian (reachable over Wi-Fi) after 45 minutes.

## Repository layout

| Path | Contents |
|---|---|
| `docs/cihaz-ozeti.md` | Device and system overview (Turkish) |
| `docs/teknik-rapor.md` | Kernel and boot technical report with a corrections log (Turkish) |
| `docs/guvenlik-tasarimi.md` | Safety design: protected partitions, write gates, allow-lists, thermal fuse, dead-man timers (Turkish, English summary at the top) |
| `docs/kurulum-kurtarma.md` | Boot modes, install and recovery procedures (Turkish) |
| `docs/konu/` | Topic notes: tooling pitfalls, kernel log handling, QEMU (Turkish) |
| `tools/kk-bin/` | Host-side wrapper scripts. Each validates its input, takes a lock and logs. Includes the dead-man timers, the scripted recovery (`kk-kurtarma`, `kk-kurtarma-oto`), the 4.9 fallback writers (`kk-v52-yaz`, `kk-v51-don`, `cihaz/dd-erec-v52e.sh`) a read-only backup refresh (`kk-yedek-tazele`), and a Wi-Fi variant of the mainline SSH helper that identifies the board by its host key (`kk-anahat-ssh-wifi`) |
| `kernel-4.9/` | Patches, configurations and the rescue init for the 4.9 fallback (v5.2) and recovery slot (v5.2e) kernels, with base commit and build notes |
| `tools/py/` | Image tools: AVB info, test boot image builder, Huawei UPDATE.APP unpacker, EROFS reader, block diff |
| `tools/qemu/` | QEMU VM slot helper used for regression runs |
| `tools/bt/` | Hi1102 Bluetooth user-space `/dev/vhci` HCI bridge (`kk-bt-kopru.c`, vendor OGF `0x3F` allow-list, MAC-masked logging), toggle/scan helper (`kk-bt-yonet`, `kk-bt-acilis.service`), gate test helper (`kk-bt-deneme.sh`) and host unit tests (`test_bt_kapi.c`, `test_bt_kopru.py`, `test-bt-yonet.sh`) |
| `tools/modem/` | 4G LTE modem & backup router stack: `kk-modem-modu` (LTE + `hostapd` WPA2-CCMP AP + `dnsmasq` + `nftables` NAT + thermal cutoff + boot crash guard), `kk-modem-acilis.service`, `kk-rfile-ram.c` (RAM-only RFILE daemon), `m5b-coz.c`, `m5b-dns.c`, client Wi-Fi/USB backup route profiles (`profiller/`), and host unit tests (`testler/`) |
| `tools/pc-izle/` | Read-only LAN host monitor daemon (`kk-pc-izle.c`, ARP + DNS/mDNS/NetBIOS name match, pauses when display is off, `kk-pc-izle.service`, `kk-pc.conf.example`) for the shell's Computers dashboard |
| `tools/fcp/` | Host unit tests (`test-fcp.c`, 65 checks) for the Huawei FCP 9 V 2 A fast-charge driver and on-device trial telemetry logger (`kk-kabul-kayit`) |
| `tools/sensorhub/` | Host unit test (`test_iomcu_accel.c`) for Kirin 710 IOMCU `TAG_ACCEL` packet framing/reassembly and chip detection logic |
| `tools/dokun/` | Device-side test helpers: `kk-dokun-taklit.c` (uinput multi-touch and volume-key events; build with `aarch64-linux-gnu-gcc -O2`; no power key on purpose) and `kk-ekran-goruntu` (copies the scanned-out frame buffer via kirin710-drm `kare_al`/`kare`, plus the console text; convert with `tools/py/kare-png.py`) |
| `initramfs/` | Early-boot scripts embedded in the kernel image: `init`, read-write root on userdata (`kk-kok`) with a runaway-write watchdog (`kk-yazma-bekci`), health watchdog (`kk-saglik`), idle watchdog, zram setup, Wi-Fi firmware loader and watchdog, runtime-PM helper for the Wi-Fi SDIO devices (`kk-pm-sdio`), rescue shell helper |
| `wifi/` | Wi-Fi watchdog and event helpers for the 4.9 Debian side |
| `debian/4.9/`, `debian/anahat/` | Debian units: after 30 minutes of healthy uptime, reset the recovery-slot session-timer counter (4.9) and the unattended-return counter (mainline) |
| `tools/fetch-hi1102-files.sh` | Copies the Hi1102 Wi-Fi firmware and config INI from your own device's vendor partition (read-only mount), with sizes and SHA256SUMS; the kernel embeds them at build time (`CONFIG_KK_HI1102_FW_DIR`, `CONFIG_KK_HI1102_INI`) |
| `postmarketos/` | Local postmarketOS recipe (`device-huawei-marie`, `linux-huawei-marie`) for use with your own pmaports checkout; not bootable yet, see `postmarketos/KNOWN-GAPS.md` |

Documentation is in Turkish; the safety summary below and the header of `docs/guvenlik-tasarimi.md` are in English.

## Safety design in one page

The device has no recovery that can be trusted after writing the wrong partition, so the toolkit is built around not being able to do that:

- **Protected partitions.** Bootloader, firmware, identity/calibration, modem and vendor-specific partitions are never written. Only a short allow-list (`kernel`, recovery slots, `system`, `product`, `preload`, `cust`, `cache`, `userdata`) can be flashed, and only with explicit approval.
- **Fixed device selection.** Every fastboot/adb call names the device serial explicitly (`KK_SERI`); other USB devices are never touched.
- **Wrapper scripts.** Routine device actions (kernel flash, reboot, measurement, pstore collection, return to the known-good kernel, rescue) go through `tools/kk-bin/` scripts that check image type, size and sha256 before acting. The manifest `tools/kk-bin/SHA256SUMS` pins them.
- **No blind erase/unlock.** `fastboot erase`, `oem`, `flashing lock/unlock`, `format` and `getvar` are not used.
- **Mainline write gates.** The mainline kernel can write only to the charger IC (CHG_EN, watchdog bits), one PMIC clock bit and the backlight driver, each through an explicit allow-list with read-back. eMMC writes happen only inside a time-boxed window with direct I/O enforced.
- **Thermal fuse.** Battery above 45 C or SoC above 70 C (two consecutive samples) clears CHG_EN and reboots to the bootloader.
- **Dead-man timers.** Risky remote steps run under a timer that is cancelled inside the same script and verified. A fastboot dead-man returns the device to the known-good kernel after 20 minutes in fastboot; a Wi-Fi watchdog reboots the 4.9 system after 20 minutes without connectivity. Mainline sessions have a session limit plus two hardware watchdogs (charger IC and SP805).
- **Recovery automation.** The recovery slot carries a rescue environment (telnet) with scripted steps: transfer image, write kernel, clear the boot-failure flag, reboot into either kernel (`kk-kurtarma`, and the unattended variant `kk-kurtarma-oto`).

Details: [docs/guvenlik-tasarimi.md](docs/guvenlik-tasarimi.md). Install and recovery guide: [docs/kurulum-kurtarma.md](docs/kurulum-kurtarma.md).

## Quick start (host side)

Requirements: Linux host with `adb`/`fastboot`, `ssh`, `nc`, `python3`; optional QEMU 8.2 for regression runs.

```
export KK_SERI=<fastboot serial of your device>
export KK_KULLANICI=<login user on the device>     # default: kk
cd tools/kk-bin
./kk-usb-kontrol            # USB stability check before touching fastboot
```

The scripts expect to live in `/opt/kara-kutu/tools/kk-bin` (see the install guide) and read the known-good kernel image from a path you provide. They refuse to run when the manifest hash or image checks fail. Read the recovery guide before flashing anything. Host key pinning uses a per-installation `known_hosts` that is not shipped; generate it as described in the install guide.

## Not included

Stock images and backups, vendor firmware (bootloader, Wi-Fi/Bluetooth firmware), raw logs and dumps, per-device identity data. Make your own backup of every partition before using this on a device.

The Hi1102 Wi-Fi firmware and its config INI are in neither repository. Take them from your own phone with `tools/fetch-hi1102-files.sh` (read-only) and point the kernel build at them (`CONFIG_KK_HI1102_FW_DIR` = that directory, `CONFIG_KK_HI1102_INI` = the INI file in it).

## License

GPL-2.0-only for the scripts, tools and documentation in this repository (full text in `LICENSE`, taken from the Linux kernel's `LICENSES/preferred/GPL-2.0`). The kernel work lives in the separate `linux-kirin710` repository and is also GPL-2.0-only.

## Türkçe özet

Kara Kutu, Huawei P30 Lite'ı (Kirin 710) Android olmadan, başsız (headless) bir Linux kartı olarak çalıştırmak için bir araç setidir. Asıl hedef: kendi ana hat (mainline) Linux çekirdeği, kendi Wi-Fi ve güç yönetimi desteği, 7/24 çalışan düşük güçlü bir sunucu ve ileride GPU; ayrıca Debian, Alpine, Droidian, postmarketOS gibi dağıtımları istenen anda kurup kaldırabilen, her adımı geri alınabilir bir araç seti.

Cihazda günlük sistem ana hat 6.12.117 çekirdeği (`daily-32`) ve Debian 12'dir (ana hat çekirdeği ayrı depoda: [`linux-kirin710`](https://github.com/if-kurt/linux-kirin710)). Hi1102 Wi-Fi (2,4/5 GHz, SDIO SDR50 90–100 MHz, wake GPIO kesmesi, TX BlockAck, `get_station`, MS-MICE kablosuz ekran + Panfrost GPU 60 fps sunucu + UIBC HIDC + panel kipi, CPU0 küme uykusu için dinamik `frw_timer`), Hi1102 Bluetooth (`kk-bt-kapi` açılışta salt okuma, 109,2 MHz UART4 + `/dev/vhci` BlueZ köprüsü), DSI KMS ekran (`kirin710-drm`, 60,134 Hz vblank, 96 MB CMA), NT36672A SPI dokunmatik, LVGL kabuk, Panfrost GPU, `sunucu`/`mobil` şarj kipleri + 5 V BC1.2 adaptör tanıma (`kk-faz4`, yalnız kesin DCP'de kademeli 2000 mA'ya kadar IIN, SDP/CDP/belirsiz 470 mA yazmasız, FCP yok), AO `sp804` donanım broadcast zamanlayıcısı ve OTG ana bilgisayar altyapısı (açılışta salt okuma `i2c4` kapısı) içerir; panikte 10 sn sonra yeniden başlatır. Kendi 4.9 çekirdeğimiz eMMC yazma kapısıyla yedekte durur (`kernel-4.9/`): v5.2 bilinen iyi yedek, v5.2e kurtarma yuvasında (USB host ve telnet yoksa 3 dk sonra sayaç sınırlarıyla kendiliğinden ana hatta döner; host var ama 45 dk bağlanan olmazsa Wi-Fi'den erişilen 4.9 Debian'a geçer).

Tasarımın özü güvenliktir: asla yazılmayan bölüm listesi (önyükleyici, firmware, kimlik/kalibrasyon, modem), cihaz seri numarasının her komutta açıkça verilmesi, özetle sabitlenmiş `kk-bin` sarmalayıcı betikleri, ana hat çekirdeğinde yalnızca izin listeli yazmalar, sıcaklık sigortası, ölü adam sayaçları ve betikli kurtarma. Ayrıntı: `docs/guvenlik-tasarimi.md`; kurulum ve kurtarma: `docs/kurulum-kurtarma.md`.

Uyarı: cihaz kalıcı olarak bozulabilir; sorumluluk size aittir. Kendi yedeğinizi almadan hiçbir şey çalıştırmayın; kimlik ve kalibrasyon bölümleri yeniden üretilemez. postmarketOS tarifi ayrı bir commit ile eklenecektir (`postmarketos/`, planlanıyor).
