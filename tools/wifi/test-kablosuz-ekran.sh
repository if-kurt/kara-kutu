#!/usr/bin/env bash
# G144 masa birim sinamasi: kk-kablosuz-ekran (10 dk pencere yenileme + kart kapaninca dinle=0).
set -euo pipefail

ARAC="$(cd "$(dirname "$0")" && pwd)/kk-kablosuz-ekran"
TMP="$(mktemp -d /tmp/kk-g144-test.XXXXXX)"
trap 'KK_WDISP_SINAMA=1 KK_WDISP_RUN="$TMP/run" KK_WDISP_P_DINLE="$TMP/dinle" KK_WDISP_B3="$TMP/b3" sh "$ARAC" durdur >/dev/null 2>&1 || true; rm -rf "$TMP"' EXIT

sh -n "$ARAC"
mkdir -p "$TMP/run" "$TMP/bin"
echo 0 > "$TMP/dinle"

# Sahte kk-nl80211 (kac kez basladigini sayar) ve sahte E3
cat > "$TMP/bin/nl" <<EOF
#!/bin/sh
echo "nl_bas" >> "$TMP/nl.say"
exec sleep 60
EOF
cat > "$TMP/bin/e3" <<EOF
#!/bin/sh
dur=""
while [ \$# -gt 0 ]; do
	[ "\$1" = "--durum-dosya" ] && { shift; dur="\$1"; }
	shift
done
[ -n "\$dur" ] && printf 'durum=bekliyor\nkaynak=-\nw=0\nh=0\nfps_coz=0\nfps_ciz=0\ndusen=0\nrtp_pkt=0\n' > "\$dur"
exec sleep 60
EOF
chmod +x "$TMP/bin/nl" "$TMP/bin/e3"

run_w() {
	KK_WDISP_SINAMA=1 \
	KK_WDISP_RUN="$TMP/run" \
	KK_WDISP_B3="$TMP/b3" \
	KK_WDISP_P_DINLE="$TMP/dinle" \
	KK_WDISP_NL="$TMP/bin/nl" \
	KK_WDISP_E3="$TMP/bin/e3" \
	KK_WDISP_YENILE_SN=3 \
	KK_WDISP_KALP_SN=20 \
	KK_WDISP_AZAMI=3 \
	sh "$ARAC" "$@"
}

# 1) Baslat -> dinle=1, b3-kip olusur, durum etkin=1 yenile=1
run_w baslat | grep -q 'baslatildi'
sleep 0.6
[ "$(cat "$TMP/dinle")" = "1" ]
[ -f "$TMP/b3" ]
d1="$(run_w durum)"
echo "$d1" | grep -q 'etkin=1 durum=bekliyor .* yenile=1 '
echo "[1/4] baslat + dinle=1 + durum: TAMAM ($d1)"

# 2) Pencere yenileme (3 sn sonra yenile_say >= 2, nl >= 2 kez baslatildi)
sleep 3.5
run_w yenile >/dev/null
sleep 0.4
d2="$(run_w durum)"
echo "$d2" | grep -qE 'etkin=1 .* yenile=[23] '
[ "$(wc -l < "$TMP/nl.say")" -ge 2 ]
echo "[2/4] otomatik pencere yenileme: TAMAM ($d2)"

# 3) Sahte akis durumunu yaz -> kaynak + cozunurluk + fps okunur
printf 'durum=akis\nkaynak=Ornek-PC\nw=1280\nh=720\nfps_coz=30\nfps_ciz=29\ndusen=1\nrtp_pkt=500\n' > "$TMP/run/durum"
d3="$(run_w durum)"
echo "$d3" | grep -q 'durum=akis kaynak=Ornek-PC w=1280 h=720 fps_coz=30 fps_ciz=29'
echo "[3/4] akis telemetrisi okuma: TAMAM ($d3)"

# 4) Durdur -> dinle=0, b3-kip silinir, etkin=0
run_w durdur | grep -q 'durduruldu'
[ "$(cat "$TMP/dinle")" = "0" ]
[ ! -f "$TMP/b3" ]
d4="$(run_w durum)"
echo "$d4" | grep -q '^etkin=0 durum=kapali '
echo "[4/4] durdur + dinle=0 temizlik: TAMAM ($d4)"
echo "G144_WDISP_TEST: 4/4 GECTI"
