#!/bin/bash
# Kara Kutu: Ana bilgisayar icin birincil Wi-Fi/Ethernet giderse USB NCM (usb0)
# uzerinden Kara Kutu'ya (172.16.42.1) gecen yuksek metrikli (900) yedek varsayilan rota.
# Birincil rota korunur; otomatik zamanlayicili geri alma destekli.
#
# Kullanim (sudo ile):
#   KK_USB_DEV=usb0 sudo -E bash host-usb-yedek-rota.sh kur [geri_alma_sn]
#   KK_USB_DEV=usb0 sudo -E bash host-usb-yedek-rota.sh dene [sn]
#   KK_USB_DEV=usb0 sudo -E bash host-usb-yedek-rota.sh kaldir
#   KK_USB_DEV=usb0 bash host-usb-yedek-rota.sh durum
set -euo pipefail

USB_DEV="${KK_USB_DEV:-usb0}"
GW="172.16.42.1"
METRIC=900
TABLE_TEST=200

case "${1:-durum}" in
	durum)
		echo "=== Varsayilan rotalar ==="
		ip route show default
		echo "=== USB arayuzu ($USB_DEV) ==="
		ip -4 -br addr show dev "$USB_DEV" 2>/dev/null || echo "USB arayuzu yok"
		;;
	kur)
		TTL="${2:-0}"
		ip link show "$USB_DEV" >/dev/null
		ip route replace default via "$GW" dev "$USB_DEV" metric "$METRIC"
		echo "YEDEK_ROTA_KURULDU dev=$USB_DEV via=$GW metric=$METRIC"
		if [ "$TTL" -gt 0 ] 2>/dev/null; then
			(sleep "$TTL" && ip route del default via "$GW" dev "$USB_DEV" metric "$METRIC" 2>/dev/null || true) &
			echo "OTOMATIK_GERI_ALMA=${TTL}s"
		fi
		;;
	dene)
		TTL="${2:-120}"
		ip link show "$USB_DEV" >/dev/null
		ip route replace default via "$GW" dev "$USB_DEV" table "$TABLE_TEST"
		ip rule del from 172.16.42.2/32 lookup "$TABLE_TEST" priority 120 2>/dev/null || true
		ip rule add from 172.16.42.2/32 lookup "$TABLE_TEST" priority 120
		(sleep "$TTL" && ip rule del from 172.16.42.2/32 lookup "$TABLE_TEST" priority 120 2>/dev/null || true; ip route flush table "$TABLE_TEST" 2>/dev/null || true) &
		echo "SINAMA_TABLOSU_KURULDU (${TTL}s sonra silinir)."
		;;
	kaldir)
		ip route del default via "$GW" dev "$USB_DEV" metric "$METRIC" 2>/dev/null || true
		ip rule del from 172.16.42.2/32 lookup "$TABLE_TEST" priority 120 2>/dev/null || true
		ip route flush table "$TABLE_TEST" 2>/dev/null || true
		echo "YEDEK_ROTA_KALDIRILDI"
		;;
	*)
		echo "kullanim: $0 {durum|kur [geri_alma_sn]|dene [sn]|kaldir}"
		exit 2
		;;
esac
