#!/bin/sh
# G160-B kk-bt-yonet birim sinamasi (MAC sizintisi = 0, kalici durum, acilis-geri, tarama suzgeci)
set -eu
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
export KK_BT_CONF="$T/conf" KK_BT_RUN="$T/run" KK_BT_SINAMA=1
B="$(dirname "$(readlink -f "$0")")/kk-bt-yonet"
chmod +x "$B"
sh -n "$B"

# 1) Varsayilan kapali
d=$("$B" durum)
[ "$d" = "etkin=0 hci0=0 acik=0" ]
[ "$("$B" acilis-geri)" = "KAPALI" ]

# 2) Ac + kalici hatirlama + acilis-geri
"$B" ac >/dev/null
[ "$("$B" durum)" = "etkin=1 hci0=1 acik=1" ]
rm -f "$T/run/hci0-ok"
"$B" acilis-geri >/dev/null
[ "$("$B" durum)" = "etkin=1 hci0=1 acik=1" ]

# 3) Tarama MAC suzgeci (hicbir MAC adresi cikmamali!)
cat > "$T/ham.txt" <<'EOF'
Device AA:BB:CC:DD:EE:01 Kulaklik Pro
Device AA:BB:CC:DD:EE:02 AA-BB-CC-DD-EE-02
Device AA:BB:CC:DD:EE:03 11:22:33:44:55:66
Device AA:BB:CC:DD:EE:04 Saat 99:88:77:66:55:44
Device AA:BB:CC:DD:EE:05 Kulaklik Pro
EOF
export KK_BT_SINAMA_HAM="$T/ham.txt"
out=$("$B" tara 3)
if printf '%s\n' "$out" | grep -qE '([0-9A-Fa-f]{2}[-:]){5}[0-9A-Fa-f]{2}'; then
	echo "HATA: MAC sizdi!" >&2
	exit 1
fi
printf '%s\n' "$out" | grep -q '^AD|Kulaklik Pro$'
printf '%s\n' "$out" | grep -q '^AD|Saat$'
printf '%s\n' "$out" | grep -q '^OZET|adli=2 adsiz=2 toplam=4$'

# 4) Kapat
"$B" kapat >/dev/null
[ "$("$B" durum)" = "etkin=0 hci0=0 acik=0" ]
echo "TEST_BT_YONET TAMAM (4/4 gecti, MAC sizintisi=0)"
