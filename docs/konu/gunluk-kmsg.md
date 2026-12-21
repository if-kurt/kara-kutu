# Konu: günlük (dmesg / kmsg / journald / pstore) okuma tuzakları


- Ana hat dmesg halkası ≈ 15 dk'da taşar: çekirdek açılış satırları için `journalctl -k`. Kullanıcı alanından `/dev/kmsg`'ye yazılan satırlar (bekçi `kk-idle:` vb.) ana hat journald'ında görünmüyor; dmesg'den, halka taşmadan okunur (G48).
- initramfs çekirdeğin mmc satırlarını `kk: dmesg:` önekiyle yansıtır; dmesg'de `write blocked` 10–11 satır görünür (5 asıl). Sayan komutlar `kk: dmesg:` satırlarını süzer.
- sudo ve systemd, cihazda çalışan denetleyicinin komut satırını kmsg'ye loglar; hata sayaçları `grep -v -e sudo -e systemd` ile süzülür.
- journald'ın döndürme iletisi (`… corrupted or uncleanly shut down, renaming and replacing`) yalnız kmsg'de görünür, journal'da yok; sayım dmesg'den yapılır (G56).
- Kısa (oneshot) birimlerde `systemctl show -p ConditionResult` birim boşaltıldıktan sonra varsayılan değer döner; koşunun kanıtı için journal'a bakılır (G56).
- `grep -i oops` `ramoops` satırlarını da eşler.
- **journald döndürmesi ve yazma ölçütü oynaklığı (G127–G132):** `SystemMaxUse=128M` (kullanım ~122,7 MB; `SystemMaxFileSize=16M`, `SyncIntervalSec=10min`, `MaxLevelStore=info`) sınırında arşiv temizliği/döndürme yazma hızını oynatır. Aynı imajda (`fe87f3ec`) 61 682 ve 39 677 sektör/sa ölçüldü; açılışın ilk 5 dk'sı ~173k, 5–25. dk ~51–61k, döndürme sonrası ~25–45k sektör/sa.
  - **`vm.dirty_expire_centisecs` 30 → 300 sn (`3000` → `30000`, `/etc/sysctl.d/99-kk-dirty.conf`):** 13,6 sa uzun koşuda (`fe87f3ec`, tek döndürme `up=1542` ve SSH kurulum aralığı ayrı tutularak) 30 sn dönemi kararlı ortalama **47 543** (medyan **47 263**, 9,09 sa, n=109; dosya doldukça 35,2k → 54,6k); 300 sn dönemi ortalama **41 415** (medyan **50 922**, 1,75 sa; ilk 75 dk 51 820, son 30 dk 15 724). Sıfırdan 300 sn ile açılan günlük 23'te (`fa909c4f`, 2,58 sa, döndürme yok) 2–2,5. sa penceresi **47 098**, tamamı **49 544** sektör/sa. Ayar güvenli, ancak beklenen %40–70 düşüşü kalıcı olarak getirmedi; ortalama ~47–50k sektör/sa mertebesinde.
  - **Ölçüt eki:** tek pencere yazma sınırını (60 000 sektör/sa) %10'dan az aşarsa aynı açılışta sonraki 30 dk ölçülür; ikisi de aşarsa tutmadı.
