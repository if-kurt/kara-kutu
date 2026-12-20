#!/bin/sh
# Masa sinamasi icin sahte kk-usb-kip: argumanlari $SAHTE_USB_DIR/cagri.log'a yazar, sahte configfs agacini degistirir.
# Ortam: KK_KABUK_KOK (sahte kok), SAHTE_USB_DIR (kayit + denetim dosyalari: mod, udcdurum)
#   mod dosyasi "hata" ise HATA satiri yazar ve 1 ile cikar; "asili" ise 40 sn uyur (zaman asimi sinamasi).
G="$KK_KABUK_KOK/sys/kernel/config/usb_gadget/kk"
U="$SAHTE_USB_DIR"
echo "$*" >> "$U/cagri.log"
M=$(cat "$U/mod" 2>/dev/null)
if [ "$M" = hata ]; then
	echo "kk-usb-kip: istek"
	echo "HATA: UDC ayrilamadi" >&2
	exit 1
fi
if [ "$M" = bos ]; then
	exit 0	# cikis 0 ama kip degismez (kip degismedi sinamasi)
fi
if [ "$M" = asili ]; then
	sleep 40
	exit 0
fi
case $1 in
onyukleme)
	sleep 3
	mkdir -p "$G/functions/mass_storage.usb0/lun.0"
	echo "/var/lib/kk-onyukleme/$2" > "$G/functions/mass_storage.usb0/lun.0/file"
	ln -sfn "$G/functions/mass_storage.usb0" "$G/configs/c.1/mass_storage.usb0"
	cat "$U/udcdurum" 2>/dev/null > "$KK_KABUK_KOK/sys/class/udc/fake.dwc3/state" || echo "not attached" > "$KK_KABUK_KOK/sys/class/udc/fake.dwc3/state"
	if [ "${3:-}" = yalniz-msc ]; then Y=1; else Y=0; fi
	echo "onyukleme $2 yalniz_msc=$Y 2026-12-20T00:00:00Z" > "$KK_KABUK_KOK/run/kk-usb-kip.durum"
	;;
ag)
	sleep 1
	rm -f "$G/configs/c.1/mass_storage.usb0"
	echo "" > "$G/functions/mass_storage.usb0/lun.0/file" 2>/dev/null
	echo "ag 2026-12-20T00:00:00Z" > "$KK_KABUK_KOK/run/kk-usb-kip.durum"
	;;
esac
echo "kk-usb-kip: gecis baslatildi ($*)"
exit 0
