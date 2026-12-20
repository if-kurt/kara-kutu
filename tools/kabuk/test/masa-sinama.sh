#!/bin/bash
# Masa sinamasi (cihaza dokunmaz): sahte fb dosyasi, FIFO girdi, sahte sysfs dizini ($T/sarj).
# Kullanim: test/masa-sinama.sh [kk-kabuk yolu]
#   Kosu 1 = gunluk 20 kurgusu (sarj/{durum,kip,yuzde,kalan_mah,kapasite_mah} var): ana ekran, panel, tema, FIFO,
#            pil sayfasi (pilde/harici/sarjda), kip onayi, Ayarlar, geri, kalici parlaklik, karanlik, askida.
#   Kosu 2 = gunluk 19 kurgusu (yalniz sarj/durum): kip bolumu gizli, yuzde OCV kestirimi.
#   Kosu 3 = USB onyukleme (G124): sahte kk-usb-kip + sahte configfs; A ve B temalari (usb_kosusu).
#   Kosu 4 = kilit ekrani, PIN, Sistem sayfasi, konsol/uyanis (G125; kilit_kosusu, A ve B).
#   Kosu 5 = SDIO guvenli kip uyarisi (durum cubugu "!", Sistem uyari karti) + /run/kk-gunluk etiketi (G126; sdio_kosusu).
#   SADECE=usb -> yalniz kosu 3; SADECE=kilit -> yalniz kosu 4; SADECE=sdio -> yalniz kosu 5 (kisa yol). cikti: $T/*.png, $T/sonuc.txt ; PNG'ler GORUNTU dizinine de kopyalanir (masa-{A,B}-*.png)
set -u
K=$(cd "$(dirname "$0")/.." && pwd)
BIN=${1:-$K/build-host/kk-kabuk}
T=${T:-/tmp/kk-kabuk-sinama}
GORUNTU=${GORUNTU:-$K/../goruntu}
PY="python3 -I"
rm -rf "$T"; mkdir -p "$T/run" "$T/sarj" "$GORUNTU"
gcc -O2 -o "$T/olay" "$K/test/olay.c" || exit 1
gcc -O2 -o "$T/olay-oku" "$K/test/olay-oku.c" || exit 1
mkfifo "$T/girdi" "$T/run/olay"
D_PILDE="durum=BEKLE dolduruyor=0 vbat=3874 ibat=310 pil=26400 ocv=3880 CHG_EN=0 wdt=1"
D_HARICI="durum=BEKLE dolduruyor=0 vbat=3941 ibat=0 pil=25100 ocv=3941 CHG_EN=0 wdt=1"
D_SARJ="durum=SARJ dolduruyor=1 vbat=4010 ibat=-480 pil=29800 ocv=3950 CHG_EN=1 wdt=1"
sarj_yaz() { echo "$1" > "$T/sarj/durum"; echo "$2" > "$T/run/guc"; }
sarj_yaz "$D_HARICI" harici
echo sunucu > "$T/sarj/kip"; echo 57 > "$T/sarj/yuzde"; echo 1480 > "$T/sarj/kalan_mah"; echo 3291 > "$T/sarj/kapasite_mah"
echo "pil: adc=10 31.500 C rx=00000000/00000000 istek=1 | soc: max=31.000 min=29.000" > "$T/sensor"
printf 'Inter-| sta-|   Quality        |   Discarded packets               | Missed | WE\n face | tus | link level noise |  nwid  crypt   frag  retry   misc | beacon | 22\n wlan0: 0000   70.  -52.  -256        0      0      0      0      0        0\n' > "$T/wireless"
echo up > "$T/operstate"
echo 881 > "$T/bl"
echo "devralindi=1 askida=0 dpms=1" > "$T/drm"
export KK_FB="$T/fb.raw" KK_FB_SINAMA=1 KK_GIRDI="$T/girdi" KK_BL="$T/bl" KK_DRM_DURUM="$T/drm" \
       KK_SARJ="$T/sarj" KK_SENSOR="$T/sensor" KK_WIRELESS="$T/wireless" KK_OPERSTATE="$T/operstate" \
       KK_RUN="$T/run" KK_TEMA="$T/tema" KK_SINAMA_LOG="$T/par.log" \
       KK_SARJ_KIP="$T/sarj-kip" KK_PARLAK_DOSYA="$T/ekran-parlaklik"
unset KK_PIL
: > "$T/fb.raw"
S="$T/sonuc.txt"; : > "$S"
png() { $PY "$K/test/fb2png.py" "$T/fb.raw" "$1"; }
O() { "$T/olay" "$T/girdi" "$@"; }
T_() { $PY "$K/test/tara.py" "$T/fb.raw" "$@"; }
kip_dosya() { cat "$T/sarj/kip" 2>/dev/null || echo yok; }
kalici_say() { grep -c "kalici seviye" "$T/par.log" 2>/dev/null || echo 0; }

# ekran sabitleri: sayfa y0=120; pil alani (900,50); Ayarlar karti (540,1000); geri (80,180)
PIL_X=900; PIL_Y=50
AY_KART_X=540; AY_KART_Y=1000
GERI_X=80; GERI_Y=180

# bir tema icin sayfa PNG'leri ($1 = A|B; $2 = tam islev sinamasi 1/0)
sayfalar() {
	local TM=$1 TAM=$2
	# --- pilde (guc=pil, ibat +310 mA ~ 1,2 W): 5 dk ortalama icin >= 20 sn orneklem beklenir
	sarj_yaz "$D_PILDE" pil; echo 45 > "$T/sarj/yuzde"
	O dokun $PIL_X $PIL_Y 100; sleep 1.5
	sleep 26
	png "$T/$TM-pil-pilde.png"
	echo "[$TM] pil sayfasi pilde: kip bolumu gorunur kutu (y1190-1890): $(T_ 0 1190 1080 700)" >> "$S"
	echo "[$TM] pil sayfasi pilde: guc karti kutu (y690-1040): $(T_ 0 690 1080 350)" >> "$S"
	echo "[$TM] pil sayfasi centik x440-640 y0-120: $(T_ 440 0 200 120)" >> "$S"
	if [ "$TAM" = 1 ]; then
		# kip: Mobil'e dokun -> onay karti; yazma henuz yok
		O dokun 790 1345 100; sleep 1.0
		echo "[$TM] kip: Mobil'e dokunuldu, onay oncesi sarj/kip=$(kip_dosya) sarj-kip dosyasi=$([ -e "$T/sarj-kip" ] && echo VAR || echo yok)" >> "$S"
		png "$T/$TM-pil-kip-onay.png"
		O dokun 774 1640 100; sleep 1.0
		echo "[$TM] kip: Vazgec sonrasi sarj/kip=$(kip_dosya) sarj-kip dosyasi=$([ -e "$T/sarj-kip" ] && echo VAR || echo yok)" >> "$S"
		O dokun 790 1345 100; sleep 0.8
		O dokun 306 1640 100; sleep 1.2
		echo "[$TM] kip: Onayla sonrasi sarj/kip=$(kip_dosya) ; sarj-kip=$(cat "$T/sarj-kip" 2>/dev/null | tr '\n' ' ')" >> "$S"
		I1=$(stat -c %i "$T/sarj-kip" 2>/dev/null)
		O dokun 790 1345 100; sleep 0.8   # ayni kip: onay karti acilmamali
		echo "[$TM] kip: ayni kipe tekrar dokunus -> onay yok: sarj-kip degismedi=$([ "$I1" = "$(stat -c %i "$T/sarj-kip" 2>/dev/null)" ] && echo evet || echo HAYIR)" >> "$S"
		# zaman asimi: Sunucu'ya dokun, 10 sn bekle, yazilmamali
		O dokun 290 1345 100; sleep 11.5
		echo "[$TM] kip: onay zaman asimi (10 sn) sonrasi sarj/kip=$(kip_dosya) (mobil beklenir)" >> "$S"
	fi
	# --- harici (guc=harici, ibat 0)
	sarj_yaz "$D_HARICI" harici; echo 57 > "$T/sarj/yuzde"
	sleep 5.5
	png "$T/$TM-pil-harici.png"
	# --- sarjda
	sarj_yaz "$D_SARJ" harici
	sleep 5.5
	png "$T/$TM-pil-sarj.png"
	if [ "$TAM" = 1 ]; then
		# jest: sagdan kaydirma -> ana ekran
		O kaydir 100 1000 800 1000 400; sleep 1.5
		cp "$T/fb.raw" "$T/fb.jest"
		echo "[$TM] jest geri (sag kaydirma) sonrasi ust cubuk/kart bolgesi: $(T_ 0 380 1080 260)" >> "$S"
	else
		O dokun $GERI_X $GERI_Y 100; sleep 1.2
	fi
	# --- Ayarlar sayfasi
	O dokun $AY_KART_X $AY_KART_Y 100; sleep 1.5
	png "$T/$TM-ayarlar.png"
	echo "[$TM] ayarlar centik x440-640 y0-120: $(T_ 440 0 200 120)" >> "$S"
	if [ "$TAM" = 1 ]; then
		# Ayarlar > Pil: ayni bilesen; geri -> Ayarlar
		O dokun 540 335 100; sleep 1.5
		png "$T/$TM-ayarlar-pil.png"
		O dokun $GERI_X $GERI_Y 100; sleep 1.2
		echo "[$TM] ayarlar>pil: pil sayfasi acildi (png ayarlar sayfasindan farkli): $(cmp -s "$T/$TM-ayarlar.png" "$T/$TM-ayarlar-pil.png" && echo AYNI || echo farkli)" >> "$S"
		# kalici parlaklik: ayarlar slider'i (y~618), surukle, 5 sn'den once yazma yok, sonra tek yazma
		N0=$(kalici_say)
		O kaydir 300 618 760 618 500; sleep 2.0
		echo "[$TM] parlaklik: surukleme sonrasi 2 sn: kalici yazma sayisi +$(( $(kalici_say) - N0 )) (0 beklenir); dosya=$([ -e "$T/ekran-parlaklik" ] && echo VAR || echo yok)" >> "$S"
		sleep 6.0
		echo "[$TM] parlaklik: 8 sn sonra: +$(( $(kalici_say) - N0 )) yazma (1 beklenir); $(cat "$T/ekran-parlaklik" 2>/dev/null | tr '\n' ' ')" >> "$S"
		I1=$(stat -c %i "$T/ekran-parlaklik" 2>/dev/null)
		sleep 6.0
		echo "[$TM] parlaklik: 14 sn sonra yeni yazma yok: +$(( $(kalici_say) - N0 )) ; inode ayni=$([ "$I1" = "$(stat -c %i "$T/ekran-parlaklik" 2>/dev/null)" ] && echo evet || echo HAYIR)" >> "$S"
		png "$T/$TM-ayarlar-par.png"
	fi
	# geri: ana ekran
	O dokun $GERI_X $GERI_Y 100; sleep 1.5
}

if [ -z "${SADECE:-}" ]; then
# ================= KOSU 1: gunluk 20 kurgusu =================
"$BIN" --sure 400 > "$T/kabuk.log" 2>&1 &
P=$!
sleep 3
png "$T/A-ana.png"; cp "$T/fb.raw" "$T/fb.baz"

echo "centik x440-640 y0-120 (bos beklenir): $(T_ 440 0 200 120)" >> "$S"
echo "ust cubuk sol/sag kutu (y0-119): $(T_ 0 0 440 120) | $(T_ 640 0 440 120)" >> "$S"
echo "baslik kutusu (y150-380): $(T_ 0 150 1080 230)" >> "$S"
echo "kart 1 kutusu (y380-640): $(T_ 0 380 1080 260)" >> "$S"
echo "serit kutusu (y2100-2312): $(T_ 0 2100 1080 212)" >> "$S"

# --- a. karanlikta dokunus
echo 0 > "$T/bl"; sleep 2.2; rm -f "$T/run/uyanik-tut"
O dokun 540 510 150; sleep 0.3
O dokun 540 760 150; sleep 0.6
echo 881 > "$T/bl"; sleep 2.5
cp "$T/fb.raw" "$T/fb.yutma"
echo "yutma-1 (bl=0 iken 2 dokunus, sonra bl=881): kart bolgesi taban ile $($PY "$K/test/tara.py" --fark "$T/fb.baz" "$T/fb.yutma" 380 2130)" >> "$S"
echo "yutma-1: uyanik-tut = $(cat "$T/run/uyanik-tut" 2>/dev/null || echo yok)" >> "$S"
echo 0 > "$T/bl"; sleep 2.2
( sleep 0.5; echo 881 > "$T/bl" ) &
O dokun 540 510 1500; sleep 2.5
cp "$T/fb.raw" "$T/fb.yutma2"
echo "yutma-2 (dokunus ortasinda bl=881): kart bolgesi taban ile $($PY "$K/test/tara.py" --fark "$T/fb.baz" "$T/fb.yutma2" 380 2130)" >> "$S"
echo "yutma-2: uyanik-tut = $(cat "$T/run/uyanik-tut" 2>/dev/null || echo yok)" >> "$S"
O dokun 540 510 150; sleep 0.8
cp "$T/fb.raw" "$T/fb.dokun"
echo "bl=881 dokunus (toast beklenir): $($PY "$K/test/tara.py" --fark "$T/fb.baz" "$T/fb.dokun" 1990 2130)" >> "$S"
echo "uyanik-tut: $(cat "$T/run/uyanik-tut" 2>/dev/null || echo yok) (uptime: $(cut -d. -f1 /proc/uptime))" >> "$S"
sleep 2.5

# --- hizli panel + parlaklik FIFO
"$T/olay-oku" "$T/run/olay" 14 > "$T/fifo.txt" &
sleep 0.3
O kaydir 540 60 540 760 500; sleep 1.0
echo "panel acik: $(grep -c . "$T/par.log" 2>/dev/null || echo 0) istek (acarken 0 beklenir)" >> "$S"
O kaydir 300 280 900 280 700; sleep 1.0
png "$T/A-panel.png"
sleep 6
echo "FIFO istekleri:" >> "$S"; cat "$T/fifo.txt" >> "$S"
echo "FIFO satir: $(grep -c tip=4 "$T/fifo.txt") ; son: $(tail -n 1 "$T/fifo.txt") ; gonder logu son: $(tail -n 1 "$T/par.log")" >> "$S"
echo "panel surukleme sonrasi kalici: $(cat "$T/ekran-parlaklik" 2>/dev/null | tr '\n' ' ') (1 yazma: $(kalici_say))" >> "$S"
echo "bl dosyasi (kabuk yazmamali): $(cat "$T/bl")" >> "$S"

# --- tema B
O dokun 814 495 100; sleep 1.0
echo "tema dosyasi: $(cat "$T/tema" 2>/dev/null || echo yok)" >> "$S"
I1=$(stat -c %i "$T/tema" 2>/dev/null)
O dokun 814 495 100; sleep 0.8
I2=$(stat -c %i "$T/tema" 2>/dev/null)
echo "tema ayni secim tekrar: yeniden yazilmadi=$([ "$I1" = "$I2" ] && echo evet || echo HAYIR)" >> "$S"
png "$T/B-panel.png"
O kaydir 540 780 540 100 400; sleep 1.2
png "$T/B-ana.png"
echo "B ana centik (bos beklenir): $(T_ 440 0 200 120)" >> "$S"

# --- B temasinda sayfalar (yalniz goruntu)
sayfalar B 0

# --- A'ya don (panel), A tema dosyasi
O kaydir 540 60 540 760 500; sleep 1.0
O dokun 270 495 100; sleep 0.8
echo "tema geri A: $(cat "$T/tema")" >> "$S"
O kaydir 540 780 540 100 400; sleep 1.0

# --- A temasinda sayfalar (tam islev)
sayfalar A 1

# --- karanlikta pil sayfasi: okuma/cizim yok
O dokun $PIL_X $PIL_Y 100; sleep 1.5
sarj_yaz "$D_PILDE" pil; sleep 5.5
echo 0 > "$T/bl"; sleep 2.5
cp "$T/fb.raw" "$T/fb.kar0"
echo "karanlik: fb tamamen siyah (tek renk beklenir): $(T_ 0 0 1080 2312)" >> "$S"
sarj_yaz "$D_SARJ" harici; echo 99 > "$T/sarj/yuzde"; sleep 9
cp "$T/fb.raw" "$T/fb.kar1"
cmp -s "$T/fb.kar0" "$T/fb.kar1" && echo "karanlik: pil sayfasi acikken fb degismedi (iyi)" >> "$S" || echo "karanlik: fb DEGISTI" >> "$S"
# konsol yazisi benzetimi: karanlikta fb'ye baska biri yazar -> kabuk <= 1 sn'de siyaha geri alir
head -c 500000 /dev/zero | tr '\000' '\377' | dd of="$T/fb.raw" bs=4096 seek=600 conv=notrunc status=none
sleep 1.5
echo "karanlik: fb'ye yazilan konsol benzeri veri siyaha alindi (tek renk beklenir): $(T_ 0 0 1080 2312)" >> "$S"
echo "karanlik: tani gunlugu: $(grep -c 'karanlikta fb/konsol degisti' "$T/kabuk.log") satir (1 beklenir)" >> "$S"
echo 881 > "$T/bl"; sleep 0.9
echo "uyanis: 0,9 sn sonra ekran cizildi (tek renk DEGIL beklenir): $(T_ 0 0 1080 2312)" >> "$S"
sleep 5.1
png "$T/A-pil-uyanma.png"
O dokun $GERI_X $GERI_Y 100; sleep 1.2

# --- askida: cizim durmali
echo "devralindi=1 askida=1 dpms=0" > "$T/drm"; sleep 1.8
cp "$T/fb.raw" "$T/fb.askida"
O dokun 540 1100 80; sleep 0.5
cmp -s "$T/fb.raw" "$T/fb.askida" && echo "askida: fb degismedi (iyi)" >> "$S" || echo "askida: fb DEGISTI" >> "$S"
echo "devralindi=1 askida=0 dpms=1" > "$T/drm"; sleep 1.5
kill $P 2>/dev/null; wait $P 2>/dev/null
echo "cikis: run dizini: $(ls "$T/run" | tr '\n' ' ')" >> "$S"
echo "kosu-1 kabuk.log: $(wc -l < "$T/kabuk.log") satir" >> "$S"

# ================= KOSU 2: gunluk 19 kurgusu (yalniz sarj/durum) =================
rm -rf "$T/sarj19"; mkdir -p "$T/sarj19"
echo "$D_PILDE" > "$T/sarj19/durum"
echo pil > "$T/run/guc"
export KK_SARJ="$T/sarj19"
rm -f "$T/sarj-kip" "$T/ekran-parlaklik" "$T/tema"; echo 881 > "$T/bl"
: > "$T/fb.raw"
"$BIN" --sure 40 > "$T/kabuk19.log" 2>&1 &
P=$!
sleep 3
O dokun $PIL_X $PIL_Y 100; sleep 6
png "$T/A-pil-g19.png"
echo "[g19] pil sayfasi: kip bolumu bos beklenir (y1190-1890): $(T_ 0 1190 1080 700)" >> "$S"
echo "[g19] pil sayfasi yuzde bolgesi (OCV kestirimi '≈'): $(T_ 0 240 1080 190)" >> "$S"
O kaydir 100 1000 800 1000 400; sleep 1.5
echo "[g19] jest geri sonrasi: ana ekran kart 1: $(T_ 0 380 1080 260)" >> "$S"
kill $P 2>/dev/null; wait $P 2>/dev/null
echo "[g19] sarj-kip dosyasi: $([ -e "$T/sarj-kip" ] && echo VAR || echo yok) (yok beklenir)" >> "$S"

cp "$T/A-ana.png" "$GORUNTU/masa-A-ana.png"; cp "$T/A-panel.png" "$GORUNTU/masa-A-panel.png"
cp "$T/B-ana.png" "$GORUNTU/masa-B-ana.png"; cp "$T/B-panel.png" "$GORUNTU/masa-B-panel.png"
for tm in A B; do
	for s in pil-pilde pil-harici pil-sarj ayarlar; do cp "$T/$tm-$s.png" "$GORUNTU/masa-$tm-$s.png"; done
done
for s in pil-kip-onay ayarlar-pil ayarlar-par; do cp "$T/A-$s.png" "$GORUNTU/masa-A-$s.png"; done
cp "$T/A-pil-g19.png" "$GORUNTU/masa-A-pil-g19.png"
fi

# ================= KOSU 3: USB onyukleme (G124) =================
UK=0; UH=0
kontrol() { if [ "$2" = 1 ]; then UK=$((UK + 1)); echo "[$TMU] usb TAMAM: $1" >> "$S"; else UH=$((UH + 1)); echo "[$TMU] usb HATA: $1" >> "$S"; fi; }
cagri_say() { [ -s "$T/usb/cagri.log" ] && wc -l < "$T/usb/cagri.log" || echo 0; }
cagri_son() { tail -n 1 "$T/usb/cagri.log" 2>/dev/null; }
usb_log_say() { grep -c "$1" "$T/par.log" 2>/dev/null || echo 0; }
# ekran sabitleri (sayfa y0=120): USB karti (540,1266); satir i merkezi y=328+124i; anahtar (540,860); Ac/Kapat (540,1295);
#   onay: Onayla (306,1500) Vazgec (774,1500); geri (80,180)
USB_X=540; USB_Y=1266
usb_kosusu() {
	local TMU=$1 U="$T/usb" KOK="$T/usbkok" P N0
	rm -rf "$U" "$KOK"; mkdir -p "$U"
	mkdir -p "$KOK/var/lib/kk-onyukleme" "$KOK/sys/kernel/config/usb_gadget/kk/configs/c.1" \
		"$KOK/sys/kernel/config/usb_gadget/kk/functions" "$KOK/sys/class/udc/fake.dwc3" "$KOK/run"
	echo "not attached" > "$KOK/sys/class/udc/fake.dwc3/state"
	echo "not attached" > "$U/udcdurum"; echo ok > "$U/mod"; : > "$U/cagri.log"
	export KK_KABUK_KOK="$KOK" KK_KABUK_USB_KIP="$K/test/sahte-kk-usb-kip.sh" SAHTE_USB_DIR="$U" KK_SARJ="$T/sarj"
	rm -f "$T/sarj-kip" "$T/ekran-parlaklik"; echo "$TMU" > "$T/tema"; echo 881 > "$T/bl"; : > "$T/par.log"
	sarj_yaz "$D_HARICI" harici; echo 57 > "$T/sarj/yuzde"
	: > "$T/fb.raw"
	"$BIN" --sure 400 > "$T/kabuk-usb-$TMU.log" 2>&1 &
	P=$!
	sleep 3
	# --- 1. imaj yok: ana kart sonuk, "imaj yok"; sayfa "Once imaj aktarilmali"; Ac etkisiz
	png "$T/usb-$TMU-ana-yok.png"
	echo "[$TMU] usb ana (kart yok): centik x440-640 y0-120: $(T_ 440 0 200 120)" >> "$S"
	O dokun $USB_X $USB_Y 100; sleep 1.5
	png "$T/usb-$TMU-sayfa-yok.png"
	echo "[$TMU] usb sayfa (imaj yok): centik: $(T_ 440 0 200 120)" >> "$S"
	O dokun 540 1295 100; sleep 1.0
	kontrol "imaj yokken Ac etkisiz (calistirma 0, onay yok)" $([ "$(cagri_say)" = 0 ] && echo 1 || echo 0)
	png "$T/usb-$TMU-sayfa-yok2.png"
	kontrol "imaj yok: Ac sonrasi sayfa ayni (onay acilmadi)" $(cmp -s "$T/usb-$TMU-sayfa-yok.png" "$T/usb-$TMU-sayfa-yok2.png" && echo 1 || echo 0)
	O dokun 80 180 100; sleep 1.2
	# --- 2. bir imaj (28,9 GB seyrek dosya + .ad)
	truncate -s 28900000256 "$KOK/var/lib/kk-onyukleme/winpe.img"
	printf '  Windows PE  \n' > "$KOK/var/lib/kk-onyukleme/winpe.ad"
	O dokun $USB_X $USB_Y 100; sleep 2.5
	png "$T/usb-$TMU-sayfa-kapali.png"
	O dokun 80 180 100; sleep 1.5
	png "$T/usb-$TMU-ana-kapali.png"
	echo "[$TMU] usb ana (imaj var): centik: $(T_ 440 0 200 120)" >> "$S"
	# Ac -> onay -> Vazgec: calistirma yok
	O dokun $USB_X $USB_Y 100; sleep 2.2
	O dokun 540 1295 100; sleep 1.0
	png "$T/usb-$TMU-onay.png"
	O dokun 774 1500 100; sleep 1.0
	kontrol "Ac > Vazgec: calistirma 0" $([ "$(cagri_say)" = 0 ] && echo 1 || echo 0)
	# Ac -> zaman asimi (10 sn): calistirma yok
	O dokun 540 1295 100; sleep 11.5
	kontrol "Ac > onay zaman asimi: calistirma 0" $([ "$(cagri_say)" = 0 ] && echo 1 || echo 0)
	# Ac -> Onayla: tek calistirma, dogru arguman
	O dokun 540 1295 100; sleep 0.8
	O dokun 306 1500 100; sleep 1.2
	png "$T/usb-$TMU-sayfa-aciliyor.png"
	sleep 5
	kontrol "Ac > Onayla: tek calistirma" $([ "$(cagri_say)" = 1 ] && echo 1 || echo 0)
	kontrol "arguman: onyukleme winpe.img" $([ "$(cagri_son)" = "onyukleme winpe.img" ] && echo 1 || echo 0)
	kontrol "durum: acik (log)" $([ "$(usb_log_say 'durum: acik')" -ge 1 ] && echo 1 || echo 0)
	png "$T/usb-$TMU-sayfa-acik-bekleniyor.png"
	echo configured > "$KOK/sys/class/udc/fake.dwc3/state"; sleep 3.5
	png "$T/usb-$TMU-sayfa-acik.png"
	O dokun 80 180 100; sleep 1.5
	png "$T/usb-$TMU-ana-acik.png"
	echo "[$TMU] usb ana (acik): centik: $(T_ 440 0 200 120)" >> "$S"
	# Acikken Kapat: onaysiz, ag
	O dokun $USB_X $USB_Y 100; sleep 2.5
	O dokun 540 1295 100; sleep 5
	kontrol "Acikken Kapat: calistirma 2, arguman ag" $([ "$(cagri_say)" = 2 ] && [ "$(cagri_son)" = ag ] && echo 1 || echo 0)
	kontrol "Kapat onay istemedi (ag sonrasi kapali: baglanti yok)" $([ ! -L "$KOK/sys/kernel/config/usb_gadget/kk/configs/c.1/mass_storage.usb0" ] && echo 1 || echo 0)
	png "$T/usb-$TMU-sayfa-kapali2.png"
	# Yalniz disk: anahtar + onay metni + arguman
	O dokun 540 860 100; sleep 1.0
	png "$T/usb-$TMU-sayfa-yalniz.png"
	O dokun 540 1295 100; sleep 0.8
	png "$T/usb-$TMU-onay-yalniz.png"
	O dokun 306 1500 100; sleep 6
	kontrol "yalniz disk: arguman onyukleme winpe.img yalniz-msc" $([ "$(cagri_say)" = 3 ] && [ "$(cagri_son)" = "onyukleme winpe.img yalniz-msc" ] && echo 1 || echo 0)
	png "$T/usb-$TMU-sayfa-yalniz-acik.png"
	# --- karanlikta: sayfa acik, durum degisir, fb degismez; zombi kalmaz
	echo 0 > "$T/bl"; sleep 2.5
	cp "$T/fb.raw" "$T/fb.u0"
	echo configured > "$KOK/sys/class/udc/fake.dwc3/state"; sleep 5
	cp "$T/fb.raw" "$T/fb.u1"
	cmp -s "$T/fb.u0" "$T/fb.u1" && kontrol "karanlik: USB sayfasi acikken fb degismedi" 1 || kontrol "karanlik: USB sayfasi acikken fb degismedi" 0
	echo 881 > "$T/bl"; sleep 3
	O dokun 540 1295 100; sleep 6	# Kapat
	kontrol "yalniz diskten Kapat: calistirma 4, arguman ag" $([ "$(cagri_say)" = 4 ] && [ "$(cagri_son)" = ag ] && echo 1 || echo 0)
	O dokun 540 1295 100; sleep 0.8; O dokun 306 1500 100; sleep 0.5
	echo 0 > "$T/bl"; sleep 8
	kontrol "karanlikta biten cocuk toplandi (zombi 0)" $([ "$(ps -o stat= --ppid $P 2>/dev/null | grep -c Z)" = 0 ] && echo 1 || echo 0)
	kontrol "karanlikta calistirma 5 (tek)" $([ "$(cagri_say)" = 5 ] && echo 1 || echo 0)
	echo 881 > "$T/bl"; sleep 4
	png "$T/usb-$TMU-sayfa-uyanma.png"
	O dokun 540 1295 100; sleep 6	# Kapat (isi bitir)
	# --- arac hatasi: cikis 1 -> Hata satiri
	echo hata > "$U/mod"
	O dokun 540 1295 100; sleep 0.8; O dokun 306 1500 100; sleep 2.5
	png "$T/usb-$TMU-sayfa-hata.png"
	kontrol "arac cikis 1: log bitti kod=1 hata=UDC ayrilamadi" $([ "$(usb_log_say 'bitti kod=1 hata=UDC ayrilamadi')" = 1 ] && echo 1 || echo 0)
	if [ "$TMU" = A ]; then
		# kip degismedi (cikis 0, agac ayni): 20 sn sonra Hata
		echo bos > "$U/mod"
		O dokun 80 180 100; sleep 1.2; O dokun $USB_X $USB_Y 100; sleep 2.5
		O dokun 540 1295 100; sleep 0.8; O dokun 306 1500 100; sleep 24
		png "$T/usb-$TMU-sayfa-degismedi.png"
		kontrol "cikis 0 ama kip degismedi: 20 sn sonra hata (log)" $([ "$(usb_log_say 'hata: kip degismedi')" = 1 ] && echo 1 || echo 0)
		# asili arac: 20 sn'de oldurulur
		echo asili > "$U/mod"
		O dokun 540 1295 100; sleep 0.8; O dokun 306 1500 100; sleep 24
		png "$T/usb-$TMU-sayfa-asili.png"
		kontrol "asili arac: zaman asimi (log bitti ... zaman asimi)" $([ "$(usb_log_say 'zaman aşımı')" = 1 ] && echo 1 || echo 0)
		kontrol "asili arac sonrasi zombi yok" $([ "$(ps -o stat= --ppid $P 2>/dev/null | grep -c Z)" = 0 ] && echo 1 || echo 0)
	fi
	kill $P 2>/dev/null; wait $P 2>/dev/null
	pkill -f "[s]ahte-kk-usb-kip.sh" 2>/dev/null
	kontrol "cikista kabuk bitti (run/uyanik-tut yok)" $([ ! -e "$T/run/uyanik-tut" ] && echo 1 || echo 0)
	rm -rf "$KOK"
}
if [ -z "${SADECE:-}" ] || [ "${SADECE:-}" = usb ]; then
TMU=A; usb_kosusu A
TMU=B; usb_kosusu B
unset KK_KABUK_KOK KK_KABUK_USB_KIP SAHTE_USB_DIR
echo "usb sinama: $UK tamam, $UH hata" >> "$S"
mkdir -p "$GORUNTU"
for f in "$T"/usb-*.png; do cp "$f" "$GORUNTU/masa-$(basename "$f")"; done
fi

# ================= KOSU 4: kilit ekrani, PIN, Sistem sayfasi (G125) =================
KK_=0; KH_=0
kk_kontrol() { if [ "$2" = 1 ]; then KK_=$((KK_ + 1)); echo "[$TMK] kilit TAMAM: $1" >> "$S"; else KH_=$((KH_ + 1)); echo "[$TMK] kilit HATA: $1" >> "$S"; fi; }
lsay() { local n; n=$(grep -c "$1" "$T/par.log" 2>/dev/null); echo "${n:-0}"; }
karart() { echo 0 > "$T/bl"; sleep 2.5; }
uyan() { echo 881 > "$T/bl"; sleep 1.5; }
# sayi tuslari (kilit tus takimi): 1-9, 0, S=Sil, T=Tamam, G=Geri/Vazgec
tus() {
	local d
	for d in "$@"; do
		case $d in
		1) O dokun 204 725 80;; 2) O dokun 540 725 80;; 3) O dokun 876 725 80;;
		4) O dokun 204 925 80;; 5) O dokun 540 925 80;; 6) O dokun 876 925 80;;
		7) O dokun 204 1125 80;; 8) O dokun 540 1125 80;; 9) O dokun 876 1125 80;;
		0) O dokun 540 1325 80;; S) O dokun 204 1325 80;; T) O dokun 876 1325 80;; G) O dokun 540 1555 80;;
		esac
		sleep 0.5
	done
}
kilit_kosusu() {
	local TMK=$1 P tuz oz bek n0 n1
	export KK_KILIT="$T/kilit" KK_GUNLUK="$T/gunluk" KK_MEMINFO="$T/meminfo" KK_LOADAVG="$T/loadavg" KK_DISK="$T"
	rm -f "$T/kilit" "$T/kilit.tmp"
	printf '21\n' > "$T/gunluk"
	printf 'MemTotal:        3898920 kB\nMemFree:          100000 kB\nMemAvailable:    2500000 kB\n' > "$T/meminfo"
	printf '0.52 0.40 0.31 1/234 5678\n' > "$T/loadavg"
	rm -f "$T/sarj-kip" "$T/ekran-parlaklik"; echo "$TMK" > "$T/tema"; echo 881 > "$T/bl"; : > "$T/par.log"
	export KK_SARJ="$T/sarj"; echo "devralindi=1 askida=0 dpms=1" > "$T/drm"
	sarj_yaz "$D_HARICI" harici; echo 57 > "$T/sarj/yuzde"
	: > "$T/fb.raw"
	"$BIN" --sure 600 > "$T/kabuk-kilit-$TMK.log" 2>&1 &
	P=$!
	sleep 3
	png "$T/kilit-$TMK-ana.png"; cp "$T/fb.raw" "$T/fb.k0"
	echo "[$TMK] kilit ana: centik x440-640 y0-120: $(T_ 440 0 200 120) ; buyuk saat kutusu (y130-330): $(T_ 0 130 1080 200)" >> "$S"
	# --- kapaliyken karanlik/uyanis: kilit ekrani gelmez, ana ekran ayni
	karart; echo "[$TMK] karanlik: fb tek renk: $(T_ 0 0 1080 2312)" >> "$S"
	uyan; cp "$T/fb.raw" "$T/fb.k1"
	kk_kontrol "kilit kapali: uyanista ana ekran (kilit yok)" $([ "$($PY "$K/test/tara.py" --fark "$T/fb.k0" "$T/fb.k1" 130 700)" = ayni ] && [ "$(lsay 'kilitlendi')" = 0 ] && echo 1 || echo 0)
	# --- Sistem sayfasi (Ayarlar > Sistem)
	O dokun 540 1000 100; sleep 1.5
	png "$T/kilit-$TMK-ayarlar.png"
	O dokun 540 1455 100; sleep 1.5
	png "$T/kilit-$TMK-sistem.png"
	echo "[$TMK] sistem sayfasi: centik: $(T_ 440 0 200 120)" >> "$S"
	n0=$(lsay 'sistem: okundu')
	sleep 9.5; n1=$(lsay 'sistem: okundu')
	kk_kontrol "sistem sayfasi acikken ~4 sn'de bir okur (9,5 sn'de 2-3 okuma: $((n1 - n0)))" $([ $((n1 - n0)) -ge 2 ] && [ $((n1 - n0)) -le 3 ] && echo 1 || echo 0)
	cp "$T/fb.raw" "$T/fb.s0"
	printf '1.90 1.20 0.80 3/300 9999\n' > "$T/loadavg"; sleep 5.5
	kk_kontrol "sistem sayfasi: yuk ortalamasi degisince <= 5 sn'de ekran guncellendi" $([ "$($PY "$K/test/tara.py" --fark "$T/fb.s0" "$T/fb.raw" 120 2312)" != ayni ] && echo 1 || echo 0)
	png "$T/kilit-$TMK-sistem2.png"
	karart; n0=$(lsay 'sistem: okundu'); sleep 9; n1=$(lsay 'sistem: okundu')
	kk_kontrol "karanlikta sistem sayfasi okuma yok" $([ "$n0" = "$n1" ] && echo 1 || echo 0)
	uyan
	O dokun $GERI_X $GERI_Y 100; sleep 1.5	# Sistem > Ayarlar
	n0=$(lsay 'sistem: okundu'); sleep 9; n1=$(lsay 'sistem: okundu')
	kk_kontrol "sistem sayfasi kapaliyken okuma yok" $([ "$n0" = "$n1" ] && echo 1 || echo 0)
	# --- Kilit ekrani anahtari (PIN yok)
	O dokun 909 910 100; sleep 1.0
	png "$T/kilit-$TMK-ayarlar-kilit.png"
	kk_kontrol "anahtar acildi: dosya ETKIN=1, PIN yok, kip 600" $([ "$(cat "$T/kilit" 2>/dev/null)" = "ETKIN=1" ] && [ "$(stat -c %a "$T/kilit")" = 600 ] && [ ! -e "$T/kilit.tmp" ] && echo 1 || echo 0)
	O dokun $GERI_X $GERI_Y 100; sleep 1.2
	karart; uyan
	png "$T/kilit-$TMK-yuz.png"; cp "$T/fb.raw" "$T/fb.yuz"
	kk_kontrol "kilit etkin: karanlik sonrasi kilit ekrani (log kilitlendi)" $([ "$(lsay 'kilitlendi')" = 1 ] && echo 1 || echo 0)
	echo "[$TMK] kilit yuzu: buyuk saat kutusu (y600-900): $(T_ 0 600 1080 300) ; ipucu (y1850-2000): $(T_ 0 1850 1080 150) ; centik: $(T_ 440 0 200 120)" >> "$S"
	# altindaki ekran dokunusu almaz; kisa kaydirma acmaz; panel inmez
	O dokun 540 1000 100; sleep 1.0
	O kaydir 540 1900 540 1800 300; sleep 1.0
	O kaydir 540 60 540 760 500; sleep 1.2
	O kaydir 100 1000 800 1000 400; sleep 1.0
	kk_kontrol "kilitliyken dokunus/kisa kaydirma/panel/geri jesti kilidi acmaz" $([ "$($PY "$K/test/tara.py" --fark "$T/fb.yuz" "$T/fb.raw" 1000 2312)" = ayni ] && [ "$(lsay 'kaydirma, acildi')" = 0 ] && echo 1 || echo 0)
	O kaydir 540 1900 540 1000 400; sleep 1.5
	png "$T/kilit-$TMK-acik.png"
	kk_kontrol "yukari kaydirma (PIN yok): kilit acildi" $([ "$(lsay 'kaydirma, acildi')" = 1 ] && echo 1 || echo 0)
	O dokun 540 1000 100; sleep 1.5
	kk_kontrol "kilit acildiktan sonra ana ekran calisir (Ayarlar acildi)" $([ "$($PY "$K/test/tara.py" --fark "$T/fb.yuz" "$T/fb.raw" 0 2312)" != ayni ] && echo 1 || echo 0)
	# --- PIN ayarla
	O dokun 306 1085 100; sleep 1.2
	png "$T/kilit-$TMK-pin-yeni.png"
	tus 1 2 T
	png "$T/kilit-$TMK-pin-kisa.png"
	tus S S 4 8 2 1
	png "$T/kilit-$TMK-pin-yildiz.png"
	tus T
	png "$T/kilit-$TMK-pin-tekrar.png"
	tus 4 8 2 2 T
	png "$T/kilit-$TMK-pin-eslesmedi.png"
	kk_kontrol "PIN eslesmedi: dosyada PIN yok" $([ "$(cat "$T/kilit")" = "ETKIN=1" ] && echo 1 || echo 0)
	tus 4 8 2 1 T 4 8 2 1 T
	sleep 0.8
	tuz=$(sed -n 's/^TUZ=//p' "$T/kilit"); oz=$(sed -n 's/^OZET=//p' "$T/kilit")
	bek=$(printf '%s%s' "$tuz" 4821 | sha256sum | cut -d' ' -f1)
	kk_kontrol "PIN ayarlandi: ETKIN=1, TUZ 16 hex, OZET = sha256(TUZ+PIN)" $([ "${#tuz}" = 16 ] && [ "$oz" = "$bek" ] && grep -q '^ETKIN=1$' "$T/kilit" && echo 1 || echo 0)
	kk_kontrol "PIN dosyasi 600, gecici dosya kalmadi, PIN dosyada yok" $([ "$(stat -c %a "$T/kilit")" = 600 ] && [ ! -e "$T/kilit.tmp" ] && ! grep -q 4821 "$T/kilit" && echo 1 || echo 0)
	kk_kontrol "PIN gunluge/kabuk ciktisina yazilmadi" $(! grep -q 4821 "$T/par.log" "$T/kabuk-kilit-$TMK.log" && echo 1 || echo 0)
	png "$T/kilit-$TMK-ayarlar-pinli.png"
	O dokun $GERI_X $GERI_Y 100; sleep 1.2
	# --- PIN ile kilit: yanlis, dogru, geri
	karart; uyan
	O kaydir 540 1900 540 1000 400; sleep 1.5
	png "$T/kilit-$TMK-pin-gir.png"
	tus 1 T
	tus 5 5
	png "$T/kilit-$TMK-pin-gir2.png"
	tus S S 1 1 1 1 T
	png "$T/kilit-$TMK-pin-yanlis.png"
	kk_kontrol "yanlis PIN: reddedildi, kilit acilmadi" $([ "$(lsay 'pin yanlis')" = 1 ] && [ "$(lsay 'pin dogru')" = 0 ] && echo 1 || echo 0)
	tus G
	kk_kontrol "Geri: PIN ekranindan kilit yuzune donuldu" $([ "$($PY "$K/test/tara.py" --fark "$T/fb.yuz" "$T/fb.raw" 1850 2000)" = ayni ] && echo 1 || echo 0)
	O kaydir 540 1900 540 1000 400; sleep 1.2
	tus 4 8 2 1 T
	sleep 0.8
	png "$T/kilit-$TMK-pin-acildi.png"
	kk_kontrol "dogru PIN: kilit acildi" $([ "$(lsay 'pin dogru')" = 1 ] && echo 1 || echo 0)
	# --- karanlikta dokunma kilitliyken dugmeye basmaz
	karart; uyan; cp "$T/fb.raw" "$T/fb.yuz2"
	karart
	O dokun 876 1325 100; sleep 0.3; O dokun 876 1325 100; sleep 0.3
	uyan
	kk_kontrol "kilitliyken karanlikta dokunus dugmeye basmaz (kilit yuzu degismedi, pin dogru sayisi 1)" $([ "$($PY "$K/test/tara.py" --fark "$T/fb.yuz2" "$T/fb.raw" 1850 2000)" = ayni ] && [ "$(lsay 'pin dogru')" = 1 ] && echo 1 || echo 0)
	# --- 5 yanlis: 30 sn bekleme
	O kaydir 540 1900 540 1000 400; sleep 1.2
	tus 1 1 1 1 T 1 1 1 1 T 1 1 1 1 T 1 1 1 1 T 1 1 1 1 T
	png "$T/kilit-$TMK-bekleme.png"
	kk_kontrol "5 yanlis: bekleme basladi (log)" $([ "$(lsay '5 yanlis, bekleme basladi')" = 1 ] && echo 1 || echo 0)
	tus 4 8 2 1 T
	kk_kontrol "bekleme sirasinda dogru PIN de reddedilir" $([ "$(lsay 'pin dogru')" = 1 ] && echo 1 || echo 0)
	sleep 31
	png "$T/kilit-$TMK-bekleme-bitti.png"
	tus 4 8 2 1 T
	sleep 0.8
	kk_kontrol "bekleme bitince dogru PIN acar" $([ "$(lsay 'pin dogru')" = 2 ] && echo 1 || echo 0)
	# --- PIN ayarlama akisi karardiginda iptal; anahtar kapatma; PIN kaldir
	O dokun 540 1000 100; sleep 1.5
	O dokun 306 1085 100; sleep 1.0
	karart; uyan
	png "$T/kilit-$TMK-pin-iptal.png"
	kk_kontrol "PIN ayarlama akisi karanlikta iptal (kilit yuzu geldi, etkin)" $([ "$(lsay 'kilitlendi')" -ge 4 ] && echo 1 || echo 0)
	O kaydir 540 1900 540 1000 400; sleep 1.2
	tus 4 8 2 1 T
	sleep 0.8
	O dokun 540 1000 100; sleep 1.5
	O dokun 909 910 100; sleep 1.0
	kk_kontrol "anahtar kapandi: ETKIN=0, TUZ/OZET korunur" $([ "$(sed -n 1p "$T/kilit")" = "ETKIN=0" ] && grep -q '^TUZ=' "$T/kilit" && grep -q '^OZET=' "$T/kilit" && echo 1 || echo 0)
	karart; uyan
	n0=$(lsay 'kilitlendi')
	png "$T/kilit-$TMK-kapali-uyanis.png"
	kk_kontrol "kilit kapaliyken karanlik sonrasi kilit yok" $([ "$(lsay 'kilitlendi')" = "$n0" ] && [ "$($PY "$K/test/tara.py" "$T/fb.raw" 0 1850 1080 150)" != bos ] && echo 1 || echo 0)
	O dokun 774 1085 100; sleep 1.0
	kk_kontrol "PIN kaldir: dosyada yalniz ETKIN=0" $([ "$(cat "$T/kilit")" = "ETKIN=0" ] && echo 1 || echo 0)
	O dokun 909 910 100; sleep 1.0
	kk_kontrol "yeniden aciksa ETKIN=1, PIN yok" $([ "$(cat "$T/kilit")" = "ETKIN=1" ] && echo 1 || echo 0)
	kill $P 2>/dev/null; wait $P 2>/dev/null
	kk_kontrol "cikista run/uyanik-tut yok" $([ ! -e "$T/run/uyanik-tut" ] && echo 1 || echo 0)
	unset KK_KILIT KK_GUNLUK KK_MEMINFO KK_LOADAVG KK_DISK
}
if [ -z "${SADECE:-}" ] || [ "${SADECE:-}" = kilit ]; then
TMK=A; kilit_kosusu A
TMK=B; kilit_kosusu B
echo "kilit sinama: $KK_ tamam, $KH_ hata" >> "$S"
mkdir -p "$GORUNTU"
for f in "$T"/kilit-*.png; do cp "$f" "$GORUNTU/masa-$(basename "$f")"; done
fi

# ================= KOSU 5: SDIO guvenli kip uyarisi + gunluk etiketi (G126) =================
SK_=0; SH_=0
sd_kontrol() { if [ "$2" = 1 ]; then SK_=$((SK_ + 1)); echo "[$TMS] sdio TAMAM: $1" >> "$S"; else SH_=$((SH_ + 1)); echo "[$TMS] sdio HATA: $1" >> "$S"; fi; }
# ekran sabitleri: durum cubugu "!" x300-380 y30-95; Sistem uyari karti y1336-1526 (sayfa y0=120); gunluk satiri degeri y420-500
sdio_kosusu() {
	local TMS=$1 P
	export KK_GUNLUK="$T/run-gunluk" KK_SDIO_DURUM="$T/sdio-durum" KK_MEMINFO="$T/meminfo" KK_LOADAVG="$T/loadavg" KK_DISK="$T" KK_KILIT="$T/kilit-yok"
	rm -f "$T/run-gunluk" "$T/sdio-durum" "$T/kilit-yok"
	printf 'MemTotal:        3898920 kB\nMemFree:          100000 kB\nMemAvailable:    2500000 kB\n' > "$T/meminfo"
	printf '0.52 0.40 0.31 1/234 5678\n' > "$T/loadavg"
	rm -f "$T/sarj-kip" "$T/ekran-parlaklik"; echo "$TMS" > "$T/tema"; echo 881 > "$T/bl"; : > "$T/par.log"
	export KK_SARJ="$T/sarj"; echo "devralindi=1 askida=0 dpms=1" > "$T/drm"
	sarj_yaz "$D_HARICI" harici; echo 57 > "$T/sarj/yuzde"
	: > "$T/fb.raw"
	"$BIN" --sure 300 > "$T/kabuk-sdio-$TMS.log" 2>&1 &
	P=$!
	sleep 3
	# --- 1. dosya yok: uyari yok
	png "$T/sdio-$TMS-ana-yok.png"; cp "$T/fb.raw" "$T/fb.d0"
	sd_kontrol "sdio-durum yok: durum cubugunda '!' yok" $([ "$(T_ 300 30 80 65)" = bos ] && echo 1 || echo 0)
	echo "[$TMS] sdio ana (yok): centik x440-640 y0-120: $(T_ 440 0 200 120)" >> "$S"
	O dokun 540 1000 100; sleep 1.5
	O dokun 540 1455 100; sleep 1.5
	png "$T/sdio-$TMS-sistem-yok.png"; cp "$T/fb.raw" "$T/fb.s0"
	sd_kontrol "sdio-durum yok: Sistem uyari karti yok (y1336-1526 bos)" $([ "$(T_ 60 1336 960 190)" = bos ] && echo 1 || echo 0)
	sd_kontrol "/run/kk-gunluk yok: etiket '—' ve karti tasmaz (satir y420-500 dolu, kutu icinde)" $([ "$(T_ 60 420 960 80)" != bos ] && echo 1 || echo 0)
	# --- 2. gunluk etiketi
	printf '22 (G126)\n' > "$T/run-gunluk"; sleep 5.5
	png "$T/sdio-$TMS-sistem-gunluk.png"
	sd_kontrol "/run/kk-gunluk yazilinca <= 5 sn'de Sistem sayfasi guncellendi (gunluk satiri degisti)" $([ "$($PY "$K/test/tara.py" --fark "$T/fb.s0" "$T/fb.raw" 420 500)" != ayni ] && echo 1 || echo 0)
	cp "$T/fb.raw" "$T/fb.s1"
	# --- 3. dustu=0: uyari yok
	printf 'kip=2 dustu=0 sayi=0\n' > "$T/sdio-durum"; sleep 5.5
	sd_kontrol "dustu=0: Sistem uyari karti yok, sayfa ayni" $([ "$(T_ 60 1336 960 190)" = bos ] && echo 1 || echo 0)
	# --- 4. dustu=1 sayi=1
	printf 'kip=0 dustu=1 sayi=1\n' > "$T/sdio-durum"; sleep 5.5
	png "$T/sdio-$TMS-sistem-sayi1.png"; cp "$T/fb.raw" "$T/fb.s2"
	sd_kontrol "dustu=1 sayi=1: uyari karti gorundu (<= 5 sn)" $([ "$(T_ 60 1336 960 190)" != bos ] && echo 1 || echo 0)
	sd_kontrol "uyari karti kutu icinde (x<=1024, y<=1530)" $(T_ 0 1330 1080 220 | awk '{ print ($3 <= 1024 && $4 <= 1530) ? 1 : 0 }')
	echo "[$TMS] sdio sistem sayi=1: uyari karti kutusu (y1336-1526): $(T_ 0 1330 1080 220) ; centik: $(T_ 440 0 200 120)" >> "$S"
	# --- 5. sayi=2
	printf 'kip=0 dustu=1 sayi=2\n' > "$T/sdio-durum"; sleep 5.5
	png "$T/sdio-$TMS-sistem-sayi2.png"
	sd_kontrol "sayi=2: uyari metni degisti (kalici)" $([ "$($PY "$K/test/tara.py" --fark "$T/fb.s2" "$T/fb.raw" 1336 1526)" != ayni ] && echo 1 || echo 0)
	# --- 6. ana ekran durum cubugu (geri; dustu=1 sayi=2)
	O dokun $GERI_X $GERI_Y 100; sleep 1.2
	O dokun $GERI_X $GERI_Y 100; sleep 1.5
	png "$T/sdio-$TMS-ana-uyari.png"
	sd_kontrol "dustu=1: durum cubugunda '!' var" $([ "$(T_ 300 30 80 65)" != bos ] && echo 1 || echo 0)
	sd_kontrol "dustu=1: centik x440-640 y0-120 bos" $([ "$(T_ 440 0 200 120)" = bos ] && echo 1 || echo 0)
	sd_kontrol "dustu=1: '!' Wi-Fi cubuklariyla (x228-293) cakismaz (x>=300)" $(T_ 300 30 80 65 | awk '{ print ($1 >= 300) ? 1 : 0 }')
	# --- 7. ana ekranda dosya kalkinca <= 30 sn'de '!' gider (ana ekran ritmi)
	rm -f "$T/sdio-durum"; sleep 32
	png "$T/sdio-$TMS-ana-yok2.png"
	sd_kontrol "dosya kalkinca ana ekranda '!' <= 32 sn'de kayboldu" $([ "$(T_ 300 30 80 65)" = bos ] && echo 1 || echo 0)
	# --- 8. bozuk dosya: uyari yok
	printf 'kip=0 dustu=7 sayi=x\n' > "$T/sdio-durum"; sleep 32
	sd_kontrol "bozuk sdio-durum: '!' yok" $([ "$(T_ 300 30 80 65)" = bos ] && echo 1 || echo 0)
	# --- 9. karanlikta okuma/cizim yok: dustu=1 yazilir, karanlik, '!' uyaninca gelir
	printf 'kip=0 dustu=1 sayi=1\n' > "$T/sdio-durum"
	karart; sleep 3
	sd_kontrol "karanlikta fb tek renk (cizim yok)" $([ "$(T_ 0 0 1080 2312)" = bos ] && echo 1 || echo 0)
	uyan; sleep 3
	sd_kontrol "uyanista ('!' <= 5 sn) durum cubugu uyarisi gorundu" $([ "$(T_ 300 30 80 65)" != bos ] && echo 1 || echo 0)
	kill $P 2>/dev/null; wait $P 2>/dev/null
	sd_kontrol "kabuk logunda KDSETMODE/tty hatasi yok (masa: ioctl atlanir)" $(! grep -q "konsol:" "$T/kabuk-sdio-$TMS.log" && echo 1 || echo 0)
	unset KK_GUNLUK KK_SDIO_DURUM KK_MEMINFO KK_LOADAVG KK_DISK KK_KILIT
}
if [ -z "${SADECE:-}" ] || [ "${SADECE:-}" = sdio ]; then
TMS=A; sdio_kosusu A
TMS=B; sdio_kosusu B
echo "sdio sinama: $SK_ tamam, $SH_ hata" >> "$S"
mkdir -p "$GORUNTU"
for f in "$T"/sdio-*.png; do cp "$f" "$GORUNTU/masa-$(basename "$f")"; done
fi

cat "$S"; echo "--- kabuk.log:"; head -20 "$T/kabuk.log"; echo "--- kabuk19.log:"; head -10 "$T/kabuk19.log"
