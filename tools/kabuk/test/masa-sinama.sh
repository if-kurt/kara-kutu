#!/bin/bash
# Masa sinamasi (cihaza dokunmaz): sahte fb dosyasi, FIFO girdi, sahte sysfs dizini ($T/sarj).
# Kullanim: test/masa-sinama.sh [kk-kabuk yolu]
#   Kosu 1 = gunluk 20 kurgusu (sarj/{durum,kip,yuzde,kalan_mah,kapasite_mah} var): ana ekran, panel, tema, FIFO,
#            pil sayfasi (pilde/harici/sarjda), kip onayi, Ayarlar, geri, kalici parlaklik, karanlik, askida.
#   Kosu 2 = gunluk 19 kurgusu (yalniz sarj/durum): kip bolumu gizli, yuzde OCV kestirimi.
#   cikti: $T/*.png, $T/sonuc.txt ; PNG'ler GORUNTU dizinine de kopyalanir (masa-{A,B}-*.png)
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
cp "$T/fb.raw" "$T/fb.kar0"
echo 0 > "$T/bl"; sleep 2.5
sarj_yaz "$D_SARJ" harici; echo 99 > "$T/sarj/yuzde"; sleep 9
cp "$T/fb.raw" "$T/fb.kar1"
cmp -s "$T/fb.kar0" "$T/fb.kar1" && echo "karanlik: pil sayfasi acikken fb degismedi (iyi)" >> "$S" || echo "karanlik: fb DEGISTI" >> "$S"
echo 881 > "$T/bl"; sleep 6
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
cat "$S"; echo "--- kabuk.log:"; head -20 "$T/kabuk.log"; echo "--- kabuk19.log:"; head -10 "$T/kabuk19.log"
