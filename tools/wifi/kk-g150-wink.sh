#!/bin/sh
# Kara Kutu G154 (G150+duzeltme): Win+K ozelliklerini ayri bayrakla canli sinama yardimcisi (P30'da kosar).
# Kullanim: kk-g150-wink.sh <varsayilan|b1-akici|b1-keskin|b1b|b2-bicim|b3-imlec|b4-idr|b5-olcek|e-uibc|hepsi> [sure_sn]
set -eu

MOD=${1:-varsayilan}
SURE=${2:-120}
LOG="/run/kk-mice/g154-${MOD}.log"
P_DINLE="/sys/module/hi1102_plat/parameters/kk_m3c_p2p_dinle"
mkdir -p /run/kk-mice

case "$MOD" in
	varsayilan) ARGS="--mod hepsi --bicim-degis --edid-olcek --idr --imlec --olcek uzat" ;;
	b1-akici)   ARGS="--mod 720p60 --pref-mod --edid-oran akici" ;;
	b1-keskin)  ARGS="--mod 1080p30 --pref-mod --edid-oran keskin" ;;
	b1b)        ARGS="--mod hepsi --bicim-degis --edid-oran b1b" ;;
	b2-bicim)   ARGS="--mod hepsi --bicim-degis" ;;
	b3-imlec)   ARGS="--mod 720p60 --imlec" ;;
	b4-idr)     ARGS="--mod 1080p30 --idr" ;;
	b5-olcek)   ARGS="--mod 1080p30 --edid-olcek --olcek uzat" ;;
	e-uibc)     ARGS="--mod 720p60 --uibc" ;;
	hepsi)      ARGS="--mod hepsi --bicim-degis --edid-olcek --idr --imlec --olcek uzat" ;;
	*) echo "bilinmeyen mod: $MOD"; exit 64 ;;
esac

NL_PID=
temizle() {
	if [ -n "$NL_PID" ]; then
		kill -TERM "$NL_PID" 2>/dev/null || true
		wait "$NL_PID" 2>/dev/null || true
	fi
	echo 0 > "$P_DINLE" 2>/dev/null || true
}
trap temizle EXIT INT TERM

# G153/G154 duzeltmesi: 0->1 gecisi 600 sn cekirdek penceresini yeniler; phy0 + sure (1000) acik verilir.
echo 0 > "$P_DINLE" 2>/dev/null || true
sleep 0.2
echo 1 > "$P_DINLE" 2>/dev/null || true
/usr/local/bin/kk-nl80211 e1b-dinle phy0 1000 250 350 > "/run/kk-mice/g154-${MOD}-nl.log" 2>&1 &
NL_PID=$!
sleep 0.3

echo "G154_WINK_BASLA mod=$MOD sure=$SURE args='$ARGS' log=$LOG"
# shellcheck disable=SC2086
/usr/local/bin/kk-mice-e3-cihaz.sh --iface wlan0 --sure "$SURE" $ARGS > "$LOG" 2>&1
