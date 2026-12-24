#!/bin/sh
# Kara Kutu G150 Part B+E: Win+K her ozelligi ayri bayrakla canli sinama yardimcisi (P30'da kosar).
# Kullanim: kk-g150-wink.sh <b1-akici|b1-keskin|b2-bicim|b3-imlec|b4-idr|b5-olcek|e-uibc|hepsi> [sure_sn]
set -eu

MOD=${1:-b1-akici}
SURE=${2:-120}
LOG="/run/kk-mice/g150-${MOD}.log"
mkdir -p /run/kk-mice

case "$MOD" in
	b1-akici)  ARGS="--mod 720p60 --pref-mod --edid-oran akici" ;;
	b1-keskin) ARGS="--mod 1080p30 --pref-mod --edid-oran keskin" ;;
	b2-bicim)  ARGS="--mod hepsi --bicim-degis" ;;
	b3-imlec)  ARGS="--mod 720p60 --imlec" ;;
	b4-idr)    ARGS="--mod 1080p30 --idr" ;;
	b5-olcek)  ARGS="--mod 720p60 --edid-olcek" ;;
	e-uibc)    ARGS="--mod 720p60 --uibc" ;;
	hepsi)     ARGS="--mod hepsi --pref-mod --edid-oran akici --edid-olcek --bicim-degis --imlec --idr" ;;
	*) echo "bilinmeyen mod: $MOD"; exit 64 ;;
esac

temizle() {
	echo 0 > /sys/module/hi1102_plat/parameters/kk_m3c_p2p_dinle 2>/dev/null || true
}
trap temizle EXIT INT TERM

/usr/local/bin/kk-nl80211 e1b-dinle 250 350 >/dev/null 2>&1 || true
echo "G150_WINK_BASLA mod=$MOD sure=$SURE args='$ARGS' log=$LOG"
# shellcheck disable=SC2086
exec /usr/local/bin/kk-mice-e3-cihaz.sh --iface wlan0 --sure "$SURE" $ARGS > "$LOG" 2>&1
