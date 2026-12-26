# Donanım Alt Sistemleri — IOMCU İvmeölçer, NFC PN553 ve HHEE Bulgusu

Son güncelleme: 2026-12-26 (G165–G168, Günlük 37 `daily-37`).

## 1. IOMCU (Sensorhub) İvmeölçer — Bosch BMI160 (`kk-iomcu-accel`, Günlük 36)
- **Mimari:** Kirin 710 IOMCU (Cortex-M4/M7) ile AO-IPC (`0xFFF22000`, `ao-mailbox-0` TX / `ao-mailbox-1` RX, SPI 23) ve paylaşılan DDR (`CONFIG_ON_DDR 0x137BF000`, `DDR_LOG_BUFF 0x13740000`, `DDR_SHMEM_CH_SEND 0x13704C00`) üzerinden haberleşen gömülü (`CONFIG_KK_IOMCU_ACCEL=y`) sürücü (`drivers/misc/kk-iomcu-accel.c`).
- **Güvenlik ve güç:** `probe()` sırasında sıfır donanım okuması/yazması yapar. Açılışta `kk-accel-hazirla.service` tek seferlik `hazirla` (`sh0..sh5`) çalıştırır; sensör kapalı (`acik=0`) bekler. PMIC ve `iomcu_crgctrl` yazması yapılmaz (`LDO24` `0x26=0x03`, `0x5f=0x02/2,80 V` açılışta zaten açık). Yalnız `TAG_ACCEL` açılır; diğer sensörler (`TAG_GYRO` dahil) hiç açılmaz.
- **El sıkışma dizisi (`SH0–SH6`):**
  1. `SH0–SH2`: AO-IPC/DDR eşleme, `CONFIG_ON_DDR` (`dump_config`, `log_level=3` @ `0xE0`, `timestamp_base` @ `0x100`), AO-IPC kilit açma (`0x1ACCE551`).
  2. `SH3`: `STARTUP_IOM3_CMD` (`0x00070001`) → `TAG_SYS = 0x89` (`CMD_SYS_STATUSCHANGE_REQ`, `ST_MINSYSREADY`, `134–135 ms`).
  3. `SH4`: `TAG_I2C (0x83)` salt okuma (`pkt_combo_bus_trans_req_t` 3 B hizalama + `pkt_subcmd_resp_t` 16 B yanıt ofseti) → I2C0 `0x68/0x00 = 0xD1` (**Bosch BMI160** doğrulandı; `0x6A` NACK).
  4. `SH5`: `CMD_SYS_DYNLOAD_REQ` (`0x2D`) — `sensorhub.img` ELF analiziyle `bmi160_acc (33)` modülünün `bmi160_gyro (35)` modülüne 5 `loc2loc` sembolle bağımlı olduğu bulundu (`33 <-> 35` ve `34 <-> 36` kapalı çiftleri; tek `33` gönderilince `resolve_loc2loc_symbol` `ASSERT(0)` yapıyordu). Çift `{33, 35}` yüklenmesiyle `CMD_SYS_DYNLOAD_RESP` + `ST_MCUREADY` geçti (`TAG_GYRO` kapalı kalır).
  5. `SH6`: `SUB_CMD_SET_PARAMET_REQ` (4.9 DT `g_sensor_platform_data` 92 B eksen haritası) + `OPEN_REQ` + `INTERVAL_REQ (250 ms)` → IOMCU ivme örneklerini `TAG_SHAREMEM (0x8E)` / `CMD_SHMEM_AP_RECV_REQ (0x3B)` (`msg_type=1 SHORT`, checksum doğrulamalı, 36 B = `24 B pkt_common_data_t + 12 B s32[3]`) üzerinden `0x13704C00 + offset`'e yazar; sürücü `xyz` sysfs'inde `x y z say ts` (µg, 1 g ≈ `1 000 000`) sunar.
- **Kabul ve kararlılık:** Cihazda **10/10 aç/kapa döngüsü** hatasız (`hata=0`, açıkken her döngüde +2 örnek, kapatınca +0); masa üstünde `z ≈ +1 005 000 µg` (`+1,005 g`). **Günlük 36** (`4838b38a…`) 8,44 saat kesintisiz çalıştı (`HUKUM: SAGLIKLI`, `2–2,5. sa` yazma `33 176 sektör/sa`, 8,4 sa ort. `30 845 sektör/sa`, `TAINT/PSTORE/Oops=0`, `11+p8` birebir aynı).

## 2. NFC — NXP PN553 (`kk-pn553`, Günlük 37)
- **Kaynak:** 4.9 canlı DT (`canli.dts:5610-5629`) ve 4.9 sürücüsü (`pn547.c`), G165–G168 doğrulaması.
- **Donanım:** **NXP PN553** (NCI 1.0, `mfr=0x04`, `fw=1.25`), I2C4 (`0xFDF0D000`, `kk-i2c4-kapi` arkasında) adres **`0x28`**.
- **Pinler ve saat:**
  - `VEN` (`nfc_on_type = "gpio"`): `gpio6.3` (`0xE8A11000`, `gpio051`, `pclk_gpio6` CRG `+0x10/+0x18` bit 6). Açılışta `VEN=0` (yonga beslemesi kesik); açılışta 0 donanım yazması.
  - `IRQ`: `gpio18.3` (`0xFFF28000`, `gpio147`, SPI 102 — `kk-tus-k3` VolUp pin 0 ile `IRQF_SHARED | IRQF_ONESHOT` + ortak `kk_g18_pl_lock` spinlock'u üzerinden çakışmasız paylaşılır).
  - `DLOAD`: `gpio28.4` (`0xFFF1D000`, `gpio228`) — **salt okunur**, açılış öncesi `0` olduğu doğrulanır; indirme kipi (`ioctl arg=2`) ve `gpio28` yazması çekirdekte `-EPERM` ile engellenir.
  - Saat: `clk_status = "pmu_hi6555v200"` — PMU donanımdan otomatik saat verir (`clk_out0=0`, SCTRL yazması gerekmez; isteğe bağlı `clk_out0` yedek yolu mevcuttur).
  - **HISEE / eSE:** çekirdek NCI TX güvenlik duvarı (`kk-pn553-karar.h`, 567/567 birim testi) `GID=0x02` (NFCEE), `ConnID!=0`, `DH (0x00)` dışı listen yönlendirmesi ve NXP eSE/SWP/DLOAD komutlarını `-EPERM` ile engeller.
- **Kullanıcı alanı ve kabuk:** `/usr/local/sbin/kk-nfc` (`GLIBC ≤ 2.34`, 23/23 birim testi) üç kipi destekler: etiket oku (NFC-A/B/F/V, T2T/T4T NDEF), etiket yaz (T2T/T4T NDEF + geri okuma doğrulaması, kilitli/EMV red) ve kart taklidi (T4T ISO-DEP HCE, **yalnız** `/var/lib/kk-nfc/etiketler/` içindeki kayıtlı kendi etiketlerle, salt okunur CC). Kabuk `G168-23` Sayfa 12 > NFC sekmesinde aç/kapat (açılışta kapalı) ve üç kip düğmesi sunulur.
- **Kabul:** Canlı cihazda `NXP PN553 NCI 1.0 (mfr=0x04 fw=1.25 clk_out0=0)`, 3 kip NCI akışı (Oku/Yaz/Kart Taklidi Listen Mode), çekirdek HISEE/DLOAD ret testleri (`red=9`), `10/10` aç/kapa (`tx=64 rx=64 irq_say=64 hata=0`), `kk-tus` (`g18 ie=01`) ve `kk-iomcu-accel` gerilemesiz doğrulandı.

## 3. HHEE / HKIP Çekirdek Modülü Bulgusu (G163–G168)
- Kirin 710'da EL2 hipervizör (Huawei HHEE / HKIP) çekirdek modülü (`CONFIG_MODULES=y` + `insmod`) tarafından yeni kurulan sayfa-tablosu girdilerini `TABLE_PXN` ile işaretlemektedir; G168'de modül VA bölgesinde önceden kurulu PMD/PUD denemesi (Yol 1) de cihazda çürütüldü — EL2, modül VA aralığının tüm tablo tanımlayıcılarına `TABLE_PXN` politikasını uygular (stok 4.9 `CONFIG_MODULE_SIG_FORCE=y` + `CONFIG_HISI_HHEE_TOKEN=y` kullanır; açık kaynak 4.9 ağacında `hhee_lkm_update`/`hkip_register_ro_mod` boş stub'dır, bkz. `work/g165/hhee/HHEE-ARASTIRMA.md`).
- EL2 güvenlik denetimi baypas edilmez; yeni sürücüler çekirdeğe **gömülü (`=y`)** olarak derlenir (`ccache` ile artımlı derleme ~10–45 sn).

## 4. Flipper Araç Seti Donanım Etkileşimi (G165–G168)
- `/usr/local/sbin/kk-arac` (`526443d6…`, arındırılmış kaynak `if-kurt/kara-kutu` `79fdafc`) ve kabuk Sayfa 12 (`"Araçlar"`): tüm 7 sekme canlı cihazda **7/7 doğrulandı** (0 MAC/SSID sızıntısı) ve mevcut onaylı çekirdek/kullanıcı alanı yollarını kullanır (USB HID/UIBC betik çalıştırıcı `g_hid_gonderim` kilidi arkasında + SysRq yasak; pasif Wi-Fi keşif; BLE ad+RSSI; beyaz listeli ağ kontrolleri; salt okunur USB Host + TTL seri; `kk-usb-kip` gadget seçici; NFC tam sekmesi). Yeni donanım yazması eklemez.
