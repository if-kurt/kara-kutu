#!/bin/sh
# Kara Kutu: OTG device test helper (run over Wi-Fi SSH only).
# Preconditions:
#   - Run only with the host USB cable unplugged (vbus == 0).
#   - Battery >= 50%, battery < 35 C, SoC < 50 C.
#   - External storage mounted read-only (-o ro) only.
#   - KABLO_GUVENLI=1 (5/5 live read-back) is required before re-plugging the host cable.
set -eu

KAPI=$(echo /sys/bus/platform/devices/*i2c4-kapi/kapi)
OTG=/sys/bus/i2c/devices/4-0022
CMD=${1:-durum}

kapi_ac_gerekirse() {
	if [ -e "$OTG/durum" ]; then
		return 0
	fi
	if [ ! -e "$KAPI" ]; then
		echo "HATA: i2c4-kapi sysfs yok ($KAPI)"
		exit 1
	fi
	echo "i2c4-kapi once: $(cat "$KAPI")"
	echo ac > "$KAPI"
	sleep 1
	echo "i2c4-kapi sonra: $(cat "$KAPI")"
	[ -e "$OTG/durum" ] || { echo "HATA: 4-0022 olusmadi"; exit 1; }
}

case "$CMD" in
durum|asama1)
	echo "=== i2c4-kapi ==="
	[ -e "$KAPI" ] && cat "$KAPI" || echo "yok"
	echo "=== 4-0022 durum ==="
	[ -e "$OTG/durum" ] && cat "$OTG/durum" || echo "henuz olusturulmadi (kapi kapali)"
	echo "=== 4-0022 kablo_guvenli ==="
	[ -e "$OTG/kablo_guvenli" ] && cat "$OTG/kablo_guvenli" || echo "henuz olusturulmadi"
	;;
kapi-ac)
	kapi_ac_gerekirse
	cat "$OTG/durum"
	;;
asama2-kuru)
	kapi_ac_gerekirse
	echo "=== Asama 2 (bos OTG, boost YASAK) basliyor ==="
	cat "$OTG/durum"
	echo tara_kuru > "$OTG/komut"
	echo "tara_kuru acik; 15 sn izleniyor..."
	for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do
		sleep 1
		printf "t=%02ds %s\n" "$i" "$(cat "$OTG/durum")"
	done
	echo kapat > "$OTG/komut"
	sleep 1
	echo "=== Asama 2 sonu kablo_guvenli ==="
	cat "$OTG/kablo_guvenli"
	;;
asama3-baslat)
	kapi_ac_gerekirse
	echo "=== Asama 3/4 (500 mA boost + HOST) onkosul kontrol ==="
	cat "$OTG/durum"
	echo baslat > "$OTG/komut"
	sleep 2
	cat "$OTG/durum"
	;;
bellek-ro)
	DEV=${2:-/dev/sda1}
	[ -b "$DEV" ] || { echo "HATA: blok aygit yok: $DEV"; ls -la /dev/sd* 2>&1 || true; exit 1; }
	MNT=/run/kk-otg-ro
	mkdir -p "$MNT"
	mount -o ro,nosuid,nodev,noexec "$DEV" "$MNT"
	echo "=== RO baglandi ($DEV -> $MNT) ==="
	ls -la "$MNT" | head -n 20
	umount "$MNT"
	rmdir "$MNT" 2>/dev/null || true
	echo "RO okuma ve umount TAMAM"
	;;
kapat)
	[ -e "$OTG/komut" ] && echo kapat > "$OTG/komut"
	sleep 1
	echo "=== KAPAT SONRASI 5/5 KABLO KILIDI ==="
	cat "$OTG/durum"
	KG=$(cat "$OTG/kablo_guvenli")
	echo "$KG"
	case "$KG" in
		KABLO_GUVENLI=1*) echo "ONAY: KABLO_GUVENLI=1 — ana makine kablosu geri takilabilir." ;;
		*) echo "DUR: KABLO_GUVENLI=0 — ANA MAKINE KABLOSUNU TAKMA!" ; exit 2 ;;
	esac
	;;
*)
	echo "kullanim: $0 durum|kapi-ac|asama2-kuru|asama3-baslat|bellek-ro [/dev/sda1]|kapat"
	exit 64
	;;
esac
