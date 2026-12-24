# Güç ve Düşük Güç Analizi (G147–G151)

## G147 boşta taban ölçümü (Günlük 26, `up = 19,5 sa`, ekran karanlık, `vbus=1`)
- **1. tüketici — donanım broadcast zamanlayıcısı eksikliği:** `/proc/timer_list` `set_next_event: 0x0` yüzünden yazılım `tick-broadcast-hrtimer` CPU0'ı kilitliyordu (`arch_timer 245,5 IRQ/sn`, `IPI5 86,4/sn`), `cpu0` `%95,3` WFI / `%0,00` `cluster-sleep-0` kalıyordu.
- **2. tüketici — Hi1102 Wi-Fi SDIO:** `dw-mci 21,5 IRQ/sn`, wake kesmesi etkinken 100 ms yedek yoklama (`+243 / 30 sn`) ve `frw_timer` 10 ms sabit CPU0 zamanlayıcısı.
- **3. tüketici — karanlık ekranda `i2c3` LM36274:** `kirin710-drm/durum` okumaları `24,8 IRQ/sn` (`+745 / 30 sn`, 19,5 sa'de `538 389`).
- **GPU (Panfrost):** `%99,9994` `suspended` (boşta tüketici değil).

## Günlük 27 (G149, `826d2e45…`, `daily-27`) — yazılım kazançları
- `kirin710_drm.c` LM36274 `0x04/0x05` önbellekleme → `i2c3` **`+745 → +0 / 30 sn`** (2,55 sa toplam `0`).
- `kk_m3b_kesme_yedek_ms = 1000` (`100 → 1000 ms`) → yedek zaman aşımı **`+243 → +11 / 30 sn`** (22,1× düşüş), `dw-mci` `-%34,9`.
- `soc-max-thermal` boşta `polling-delay = <1000>` (`passive = <200>` ve 70/45 °C sigortası aynen).
- 5 GHz performans testi gerilemesiz (`10 915 / 10 527 KB/s`, ping `6,84 ms`).

## Günlük 28 (G150, `4631839d…`, `daily-28`) — AO `sp804` donanım broadcast
- `timer@fff14000` (`32,764 kHz` `osc32khz`), SCTRL/PMIC/LPM3 yazması `0`; `timer-sp804.c` salt okuma Aşama 0 ön-kapısı (`perstat0=0x7dfcffff`, `t1/t2 ctrl=0x20`, `cid=0xb105f00d`).
- **Ölçülen kazanç (30 sn boşta fark ve 2,55 sa):**
  - CPU0 `arch_timer`: `+7 318 → +497` (**14,7× düşüş**);
  - `cpu0 s1` (`core-sleep`): `%3,3 → %93,3` (2,55 sa ort. `%91,8`);
  - SoC sıcaklığı: `−2,5 °C`;
  - 5 GHz hız: `11 498 / 9 853 KB/s` (ping `6,85 ms`, gerileme yok).

## Günlük 30 (G151, `4b208af4…`, `daily-30`) — Hi1102 `frw_timer` ve `cpu0 s2` küme uykusu
- `sp804` sonrası `cpu0 s2` (`cluster-sleep-0`, `min-residency-us = 20 ms`) hâlâ `0` idi (`s1` ort. `3,85 ms < 20 ms`).
- **4.9 kanıtı:** 4.9 çekirdeğinde `frw_timer` boşta durmaz (`wlan_pm_open` başlatır, yalnız `wlan_pm_close` durdurur, `12 ms` periyotla CPU0'a çakılı koşar).
- **Ana hat çözümü:** `frw_timer.c` dinamik en yakın bitiş zamanlaması (`[10..5000] ms`), etkin zamanlayıcı yokken `del_timer` ile durdurma, CPU0 sabitlemesinin kaldırılması (`mod_timer` timer migration ile uyanık CPU'da çalışır; `frw_timer_timeout_proc_event()` per-CPU donanım bağımlılığı taşımaz), `g_ul_frw_inited` erken okuma koruması, seçilebilir `hi1102_plat.kk_frw_timer_kip` (`0`=klasik, `1`=dinamik [varsayılan], `2`=`TIMER_DEFERRABLE`) ve `/sys/kernel/kk_m3b/frw_timer` tanı arayüzü.
- **Ölçülen sonuçlar:**
  - `kip=1` (varsayılan, 2,56 sa): `cpu0 s2` **`%0,0 → %70,1`** (`6 478,8 sn`, `243 536` giriş), `IRQ 14` CPU0 **`3,28×` düşüş** (`226,8 → 69,1/sn`), `frw_timer` **`2,0×` düşüş** (`31,2/sn`), `5 GHz` **`11 104 / 10 434 KB/s`** (ping `6,86 ms`, `100/100`), 2,56 sa `DISCONN=0`, `Oops/WARN=0`, `2,0–2,56. sa` yazma `58 333` sektör/sa ≤ `60 000`.
  - Not (`kip=2` `TIMER_DEFERRABLE`): boşta `cpu0 s2 = %94,6` ve `IRQ 14` `30,2×↓` (`7,3/sn`) verse de `st_ba_timer` (40 ms RX BlockAck) gecikmesi nedeniyle 5 GHz alım `7 492 KB/s`'ye (`-%35`) düştüğü için varsayılan `kip=1` seçildi.
