#!/bin/sh
# kk-bt-deneme.sh (G153-B): P30'da onayli BT Asama 2 denemesi (yalniz tarama; eslestirme YOK; Kural 22: BT MAC maskeli).
# Kullanim: sudo -n /usr/local/bin/kk-bt-deneme.sh [init|scan] [baud=5000000]
set -eu
KIP=${1:-scan}
BAUD=${2:-5000000}
KAPI=$(ls /sys/bus/platform/devices/*bt-kapi*/kapi 2>/dev/null | head -n 1)
BCPU=/sys/kernel/kk_m3b/bcpu
KOPRU=/usr/local/bin/kk-bt-kopru
PIDF=/run/kk-bt-kopru.pid
LOGF=/run/kk-bt-kopru.log

[ -n "$KAPI" ] && [ -w "$KAPI" ] || { echo "HATA: kk-bt-kapi sysfs yok"; exit 1; }
[ -w "$BCPU" ] || { echo "HATA: $BCPU yok"; exit 1; }
[ -x "$KOPRU" ] || { echo "HATA: $KOPRU yok"; exit 1; }

temizle() {
	systemctl stop bluetooth.service >/dev/null 2>&1 || true
	if [ -f "$PIDF" ]; then
		p=$(cat "$PIDF" 2>/dev/null || true)
		if [ -n "$p" ] && kill -0 "$p" 2>/dev/null; then
			kill -TERM "$p" 2>/dev/null || true
			i=0; while [ $i -lt 30 ] && kill -0 "$p" 2>/dev/null; do sleep 0.1; i=$((i+1)); done
			kill -KILL "$p" 2>/dev/null || true
		fi
		rm -f "$PIDF"
	fi
	echo kapa > "$BCPU" 2>/dev/null || true
	echo kapa > "$KAPI" 2>/dev/null || true
}
trap temizle EXIT

echo "=== 1. KAPI ONCESI ==="
cat "$KAPI"
echo ac > "$KAPI"
sleep 0.2
echo "=== 2. KAPI SONRASI ==="
cat "$KAPI"
ls -l /dev/ttyAMA4

if [ "$KIP" = init ]; then
	echo "=== 3. ONLY-INIT (baud=$BAUD) ==="
	"$KOPRU" --tty /dev/ttyAMA4 --baud "$BAUD" --crtscts 1 --only-init
	echo "=== 4. BCPU DURUM ==="
	cat "$BCPU"
	exit 0
fi

echo "=== 3. KOPRU BASLATILIYOR (baud=$BAUD) ==="
"$KOPRU" --tty /dev/ttyAMA4 --baud "$BAUD" --crtscts 1 >"$LOGF" 2>&1 &
echo $! > "$PIDF"
i=0
while [ $i -lt 50 ]; do
	[ -d /sys/class/bluetooth/hci0 ] && break
	kill -0 "$(cat "$PIDF")" 2>/dev/null || { echo "HATA: kopru erken cikti:"; cat "$LOGF"; exit 1; }
	sleep 0.1
	i=$((i+1))
done
[ -d /sys/class/bluetooth/hci0 ] || { echo "HATA: hci0 olusmadi:"; cat "$LOGF"; exit 1; }
echo "hci0 OLUSTU ($(cat /sys/class/bluetooth/hci0/type 2>/dev/null || echo ?))"

echo "=== 4. BLUETOOTHD + TARAMA (10 sn; BT MAC MASKELI) ==="
systemctl start bluetooth.service
sleep 1
# Kural 22: tum XX:XX:XX:XX:XX:XX MAC adresleri [MAC] olarak maskelenir
bluetoothctl show 2>&1 | sed -E 's/([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}/[MAC]/g'
bluetoothctl power on 2>&1 | sed -E 's/([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}/[MAC]/g'
bluetoothctl --timeout 10 scan on 2>&1 | sed -E 's/([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}/[MAC]/g' | head -n 60
ND=$(bluetoothctl devices 2>/dev/null | wc -l)
echo "BULUNAN_CIHAZ_SAYISI=$ND"
systemctl stop bluetooth.service

echo "=== 5. TEMIZ KAPANIS ==="
temizle
trap - EXIT
cat "$LOGF"
echo "=== 6. BCPU + KAPI SON DURUM ==="
cat "$BCPU"
cat "$KAPI"
