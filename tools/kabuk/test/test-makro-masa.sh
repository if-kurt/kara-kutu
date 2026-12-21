#!/bin/bash
# G131 Makro karti + 12'li izgara + Dokunmatik yuzey + A/B temalari + karanlikta yutma masa GUI sinamasi.
# Cihaza dokunmaz; sahte fb, sahte FIFO girdi, sahte kk-hid ve sahte kk-usb-kip ile calisir.
set -u
K=$(cd "$(dirname "$0")/.." && pwd)
BIN=$K/build-host/kk-kabuk
GORUNTU=${GORUNTU:-/tmp/kk-g131-goruntu}
T=/tmp/kk-g131-makro-sinama
PY="python3 -I"

rm -rf "$T"
mkdir -p "$T/run" "$T/sarj" "$T/kok/sys/kernel/config/usb_gadget/kk/configs/c.1" \
         "$T/kok/sys/class/udc/fake.dwc3" "$T/kok/run" "$T/kok/var/lib/kk-onyukleme" "$GORUNTU"
gcc -O2 -o "$T/olay" "$K/test/olay.c" || exit 1
mkfifo "$T/girdi" "$T/run/olay"

echo "durum=BEKLE dolduruyor=0 vbat=3941 ibat=0 pil=25100 ocv=3941 CHG_EN=0 wdt=1" > "$T/sarj/durum"
echo harici > "$T/run/guc"
echo sunucu > "$T/sarj/kip"; echo 57 > "$T/sarj/yuzde"; echo 1480 > "$T/sarj/kalan_mah"; echo 3291 > "$T/sarj/kapasite_mah"
echo "pil: adc=10 31.500 C rx=00000000/00000000 istek=1 | soc: max=31.000 min=29.000" > "$T/sensor"
echo up > "$T/operstate"
echo -52 > "$T/sinyal"
echo 881 > "$T/bl"
echo "devralindi=1 askida=0 dpms=1" > "$T/drm"
echo configured > "$T/kok/sys/class/udc/fake.dwc3/state"
: > "$T/fb.raw"

# 12 dugmeli test conf: 1. gecerli (Kilitle), 2. gecersiz (SysRq yasak), 3..12 gecerli
cat > "$T/makro.conf" <<'EOF'
# test makro conf
Kilitle       | tus win+l
YasakSysRq    | tus alt+sysrq+b
Görev Yön.    | tus ctrl+shift+esc
Terminal      | tus ctrl+alt+t
Kopyala       | tus ctrl+c
Yapıştır      | tus ctrl+v
Ses −         | medya ses-
Sessiz        | medya sessiz
Ses +         | medya ses+
Önceki        | medya onceki
Oynat / Dur   | medya oynat
Sonraki       | medya sonraki
EOF

# Sahte kk-hid: argumanlari $T/hid-cagri.log'a yazar; anahtar 1 degilse 77 doner
cat > "$T/sahte-kk-hid.sh" <<'EOF'
#!/bin/sh
echo "$*" >> "$SAHTE_HID_LOG"
A=$(cat "$KK_HID_ANAHTAR" 2>/dev/null)
[ "$A" = 1 ] || { echo "HATA: gonderim kapali" >&2; exit 77; }
exit 0
EOF
chmod +x "$T/sahte-kk-hid.sh"

# Sahte kk-usb-kip: hid/ag isteklerini loglar
cat > "$T/sahte-usb-kip.sh" <<'EOF'
#!/bin/sh
echo "$*" >> "$SAHTE_USB_LOG"
G="$KK_KABUK_KOK/sys/kernel/config/usb_gadget/kk"
case $1 in
hid)
	ln -sfn "$G/functions/hid.usb0" "$G/configs/c.1/hid.usb0" 2>/dev/null || touch "$G/configs/c.1/hid.usb0"
	;;
ag)
	rm -f "$G/configs/c.1/hid.usb0"
	;;
esac
exit 0
EOF
chmod +x "$T/sahte-usb-kip.sh"

png() { $PY "$K/test/fb2png.py" "$T/fb.raw" "$1"; }
O() { "$T/olay" "$T/girdi" "$@"; }
T_() { $PY "$K/test/tara.py" "$T/fb.raw" "$@"; }

DN=0; DH=0
denet() {
	DN=$((DN + 1))
	if eval "$1"; then
		echo "  TAMAM: $2"
	else
		DH=$((DH + 1))
		echo "  HATA:  $2"
	fi
}

export KK_FB="$T/fb.raw" KK_FB_SINAMA=1 KK_GIRDI="$T/girdi" KK_BL="$T/bl" KK_DRM_DURUM="$T/drm" \
       KK_SARJ="$T/sarj" KK_SENSOR="$T/sensor" KK_WIRELESS="$T/yok-wireless" KK_OPERSTATE="$T/operstate" \
       KK_SINYAL="$T/sinyal" KK_RUN="$T/run" KK_TEMA="$T/tema" KK_SINAMA_LOG="$T/kabuk.log" \
       KK_KABUK_KOK="$T/kok" KK_KABUK_USB_KIP="$T/sahte-usb-kip.sh" \
       KK_MAKRO_CONF="$T/makro.conf" KK_HID_ARAC="$T/sahte-kk-hid.sh" KK_HID_ANAHTAR="$T/gonderim-acik" \
       SAHTE_HID_LOG="$T/hid-cagri.log" SAHTE_USB_LOG="$T/usb-cagri.log"

for TM in A B; do
	echo "=== Tema $TM ==="
	echo "$TM" > "$T/tema"
	echo 881 > "$T/bl"
	: > "$T/kabuk.log"; : > "$T/hid-cagri.log"; : > "$T/usb-cagri.log"
	rm -f "$T/gonderim-acik" "$T/kok/sys/kernel/config/usb_gadget/kk/configs/c.1/hid.usb0"

	"$BIN" --konsol-yok --sure 45 > "$T/kabuk-$TM.out" 2>&1 &
	PID=$!
	sleep 2.0

	png "$GORUNTU/masa-makro-$TM-ana.png"
	denet '[ ! -e "$T/gonderim-acik" ]' "[$TM] acilista gonderim anahtari kapali (dosya yok)"
	denet 'T_ 440 0 200 120 | grep -q "bos"' "[$TM] ana ekran centik x440-640 bos"

	# 5. kart (Makro): y = 1466..1686 -> (540, 1576)
	O dokun 540 1576 100; sleep 1.2
	png "$GORUNTU/masa-makro-$TM-sayfa.png"
	denet 'grep -q "^sayfa=5$" "$T/kabuk.log"' "[$TM] Makro karti -> sayfa 5 acildi"

	# Gonderim kapaliyken 1. dugmeye (Kilitle: x~210, y=120+482+150=752) bas -> cagri OLMAMALI
	O dokun 210 752 100; sleep 0.8
	denet '[ ! -s "$T/hid-cagri.log" ]' "[$TM] gonderim kapaliyken dugme kk-hid cagirmaz"

	# Gonderim anahtarini ac: y=120+136+66=322 -> (540, 322)
	O dokun 540 322 100; sleep 0.8
	png "$GORUNTU/masa-makro-$TM-acik.png"
	denet '[ "$(cat "$T/gonderim-acik" 2>/dev/null)" = "1" ]' "[$TM] gonderim anahtari acildi (1)"

	# 1. dugme (Kilitle) -> kk-hid makro "tus win+l"
	O dokun 210 752 100; sleep 1.0
	denet 'grep -qx "makro tus win+l" "$T/hid-cagri.log"' "[$TM] Kilitle dugmesi kk-hid makro tus win+l cagirdi"

	# 2. dugme (YasakSysRq: x=56+308+22+154=540, y=752) -> devre disi, cagri artmamali
	N0=$(wc -l < "$T/hid-cagri.log")
	O dokun 540 752 100; sleep 0.8
	N1=$(wc -l < "$T/hid-cagri.log")
	denet '[ "$N0" = "$N1" ]' "[$TM] gecersiz SysRq dugmesi devre disi (cagri yok)"

	# USB HID dugmesi (sol: x=290, y=120+290+57=467) -> kk-usb-kip hid (vm bayragi YOK)
	O dokun 290 467 100; sleep 1.0
	denet 'grep -qx "hid" "$T/usb-cagri.log"' "[$TM] USB HID dugmesi kk-usb-kip hid cagirdi (--vm-sinama yok)"

	# Dokunmatik yuzey dugmesi (sag: x=790, y=467) -> sayfa 6
	O dokun 790 467 100; sleep 1.2
	png "$GORUNTU/masa-makro-$TM-pad.png"
	denet 'grep -q "^sayfa=6$" "$T/kabuk.log"' "[$TM] Dokunmatik yuzey -> sayfa 6 acildi"

	# Dokunmatik alanda saga surukleme -> sayfa 6 KAPANMAMALI ve fare hareketi gonderilmeli
	O kaydir 250 1000 650 1000 300; sleep 1.0
	SONS=$(grep '^sayfa=' "$T/kabuk.log" | tail -1)
	denet '[ "$SONS" = "sayfa=6" ]' "[$TM] pad saga surukleme sayfayi kapatmadi"
	denet 'grep -q "^fare " "$T/hid-cagri.log"' "[$TM] pad surukleme kk-hid fare gonderdi"

	# Kisa dokunus (540, 1000, 80 ms) -> sol-tik
	O dokun 540 1000 80; sleep 0.8
	denet 'grep -q "^fare 0 0 sol-tik$" "$T/hid-cagri.log"' "[$TM] pad kisa dokunus -> sol-tik"

	# Sag tik dugmesi (x=870, y=120+1662+68=1850)
	O dokun 870 1850 100; sleep 0.8
	denet 'grep -q "^fare 0 0 sag-tik$" "$T/hid-cagri.log"' "[$TM] Sag tik dugmesi -> sag-tik"

	# Karanlikta yutma: bl=0 -> dokunuslar yutulmali, kk-hid cagrisi artmamali
	echo 0 > "$T/bl"; sleep 0.8
	N0=$(wc -l < "$T/hid-cagri.log")
	O dokun 870 1850 100; sleep 0.6
	O dokun 540 1000 80; sleep 0.6
	N1=$(wc -l < "$T/hid-cagri.log")
	denet '[ "$N0" = "$N1" ]' "[$TM] karanlikta dokunus yutuldu (kk-hid cagri yok)"

	kill "$PID" 2>/dev/null || true
	wait "$PID" 2>/dev/null || true
	denet '[ ! -e "$T/gonderim-acik" ]' "[$TM] cikista gonderim anahtari temizlendi"
done

rm -rf "$T"
echo "test-makro-masa: $DN denetim, $DH hata"
exit $DH
