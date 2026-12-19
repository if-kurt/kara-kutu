#!/bin/bash
# Masa sinamasi (cihaza dokunmaz): sahte fb dosyasi, FIFO girdi, sahte sysfs dosyalari.
# Kullanim: test/masa-sinama.sh [kk-kabuk yolu]
#   cikti: $T/*.png, $T/sonuc.txt ; PNG'ler GORUNTU dizinine de kopyalanir (masa-{A,B}-{ana,panel}.png)
set -u
K=$(cd "$(dirname "$0")/.." && pwd)
BIN=${1:-$K/build-host/kk-kabuk}
T=${T:-/tmp/kk-kabuk-sinama}
GORUNTU=${GORUNTU:-$K/../goruntu}
PY="python3 -I"
rm -rf "$T"; mkdir -p "$T/run" "$GORUNTU"
gcc -O2 -o "$T/olay" "$K/test/olay.c" || exit 1
gcc -O2 -o "$T/olay-oku" "$K/test/olay-oku.c" || exit 1
mkfifo "$T/girdi" "$T/run/olay"
echo "durum=BEKLE dolduruyor=0 vbat=3941 ibat=0 pil=25100 ocv=3941 CHG_EN=0 wdt=1" > "$T/pil"
echo "pil: adc=10 31.500 C rx=00000000/00000000 istek=1 | soc: max=31.000 min=29.000" > "$T/sensor"
printf 'Inter-| sta-|   Quality        |   Discarded packets               | Missed | WE\n face | tus | link level noise |  nwid  crypt   frag  retry   misc | beacon | 22\n wlan0: 0000   70.  -52.  -256        0      0      0      0      0        0\n' > "$T/wireless"
echo up > "$T/operstate"
echo 881 > "$T/bl"
echo "devralindi=1 askida=0 dpms=1" > "$T/drm"
export KK_FB="$T/fb.raw" KK_FB_SINAMA=1 KK_GIRDI="$T/girdi" KK_BL="$T/bl" KK_DRM_DURUM="$T/drm" \
       KK_PIL="$T/pil" KK_SENSOR="$T/sensor" KK_WIRELESS="$T/wireless" KK_OPERSTATE="$T/operstate" \
       KK_RUN="$T/run" KK_TEMA="$T/tema" KK_SINAMA_LOG="$T/par.log"
: > "$T/fb.raw"
S="$T/sonuc.txt"; : > "$S"
png() { $PY "$K/test/fb2png.py" "$T/fb.raw" "$1"; }
O() { "$T/olay" "$T/girdi" "$@"; }

"$BIN" --sure 50 > "$T/kabuk.log" 2>&1 &
P=$!
sleep 3
png "$T/A-ana.png"; cp "$T/fb.raw" "$T/fb.baz"

# --- kenar / centik taramasi (A ana)
echo "centik x440-640 y0-120 (bos beklenir): $($PY "$K/test/tara.py" "$T/fb.raw" 440 0 200 120)" >> "$S"
echo "ust cubuk sol/sag kutu (y0-119): $($PY "$K/test/tara.py" "$T/fb.raw" 0 0 440 120) | $($PY "$K/test/tara.py" "$T/fb.raw" 640 0 440 120)" >> "$S"
echo "baslik kutusu (y150-380): $($PY "$K/test/tara.py" "$T/fb.raw" 0 150 1080 230)" >> "$S"
echo "kart 1 kutusu (y380-640): $($PY "$K/test/tara.py" "$T/fb.raw" 0 380 1080 260)" >> "$S"
echo "serit kutusu (y2100-2312): $($PY "$K/test/tara.py" "$T/fb.raw" 0 2100 1080 212)" >> "$S"

# --- a. karanlikta dokunus: bl=0 iken baslayan dokunus hicbir seyi tetiklemez, uyanik-tut yazilmaz
echo 0 > "$T/bl"; sleep 2.2; rm -f "$T/run/uyanik-tut"
O dokun 540 510 150; sleep 0.3
O dokun 540 760 150; sleep 0.6
echo 881 > "$T/bl"; sleep 2.5
cp "$T/fb.raw" "$T/fb.yutma"
echo "yutma-1 (bl=0 iken 2 dokunus, sonra bl=881): kart bolgesi taban ile $($PY "$K/test/tara.py" --fark "$T/fb.baz" "$T/fb.yutma" 380 2130)" >> "$S"
echo "yutma-1: uyanik-tut = $(cat "$T/run/uyanik-tut" 2>/dev/null || echo yok)" >> "$S"
# dokunus ortasinda isik gelir (uyandiran dokunus): yine yutulur
echo 0 > "$T/bl"; sleep 2.2
( sleep 0.5; echo 881 > "$T/bl" ) &
O dokun 540 510 1500; sleep 2.5
cp "$T/fb.raw" "$T/fb.yutma2"
echo "yutma-2 (dokunus ortasinda bl=881): kart bolgesi taban ile $($PY "$K/test/tara.py" --fark "$T/fb.baz" "$T/fb.yutma2" 380 2130)" >> "$S"
echo "yutma-2: uyanik-tut = $(cat "$T/run/uyanik-tut" 2>/dev/null || echo yok)" >> "$S"
# bl>0: ayni dokunus tetikler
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
echo "B ana centik (bos beklenir): $($PY "$K/test/tara.py" "$T/fb.raw" 440 0 200 120)" >> "$S"

# --- A'ya don (panel), A tema dosyasi
O kaydir 540 60 540 760 500; sleep 1.0
O dokun 270 495 100; sleep 0.8
echo "tema geri A: $(cat "$T/tema")" >> "$S"
O kaydir 540 780 540 100 400; sleep 1.0

# --- askida: cizim durmali
echo "devralindi=1 askida=1 dpms=0" > "$T/drm"; sleep 1.8
cp "$T/fb.raw" "$T/fb.askida"
O dokun 540 1100 80; sleep 0.5
cmp -s "$T/fb.raw" "$T/fb.askida" && echo "askida: fb degismedi (iyi)" >> "$S" || echo "askida: fb DEGISTI" >> "$S"
echo "devralindi=1 askida=0 dpms=1" > "$T/drm"; sleep 1.5
wait $P
echo "cikis kodu: $? ; run dizini: $(ls "$T/run" | tr '\n' ' ')" >> "$S"

cp "$T/A-ana.png" "$GORUNTU/masa-A-ana.png"; cp "$T/A-panel.png" "$GORUNTU/masa-A-panel.png"
cp "$T/B-ana.png" "$GORUNTU/masa-B-ana.png"; cp "$T/B-panel.png" "$GORUNTU/masa-B-panel.png"
cat "$S"; echo "--- kabuk.log:"; head -20 "$T/kabuk.log"
