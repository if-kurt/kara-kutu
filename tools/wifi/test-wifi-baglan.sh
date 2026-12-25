#!/bin/sh
# G156-F masa birim testi: kk-wifi-baglan (sahte wpa_cli/ip/networkctl ile 4 senaryo)
set -eu

ARAC="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)/kk-wifi-baglan"
chmod +x "$ARAC"
TD=$(mktemp -d)
trap 'rm -rf "$TD"' EXIT

mkdir -p "$TD/bin" "$TD/run" "$TD/kok" "$TD/wpa" "$TD/net"
{
	printf '%s\n' 'ctrl_interface=DIR=/run/wpa_supplicant GROUP=netdev'
	printf '%s\n' 'p2p_disabled=1'
	printf '%s\n' 'network={'
	printf '\t%s="%s"\n' 'ssid' 'EvAgiTest'
	printf '\t%s=%s\n' 'psk' '0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef'
	printf '%s\n' '}'
} > "$TD/wpa/wpa.conf"
cat > "$TD/net/18-kk-wifi-statik.network" << 'EOF'
[Match]
Name=wlan0
[Network]
Address=198.51.100.51/24
EOF

cat > "$TD/bin/wpa_passphrase" << 'EOF'
#!/bin/sh
read -r P
printf 'network={\n\tssid="%s"\n\t#psk="%s"\n\tpsk=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n}\n' "$1" "$P"
EOF
cat > "$TD/bin/networkctl" << 'EOF'
#!/bin/sh
echo "NETCTL $*" >> "$TEST_LOG"
EOF
cat > "$TD/bin/wpa_cli" << 'EOF'
#!/bin/sh
echo "WPA_CLI $*" >> "$TEST_LOG"
for a in "$@"; do
	[ "$a" = "status" ] && { cat "$TEST_WPA_ST"; exit 0; }
done
echo OK
EOF
cat > "$TD/bin/ip" << 'EOF'
#!/bin/sh
if [ "$2" = "addr" ]; then
	cat "$TEST_IP_ADDR"
elif [ "$2" = "route" ]; then
	cat "$TEST_IP_ROUTE"
fi
EOF
chmod +x "$TD/bin/"*

export KK_WB_RUN="$TD/run"
export KK_WB_KOK="$TD/kok"
export KK_WB_WPA_CONF="$TD/wpa/wpa.conf"
export KK_WB_NET_STATIK="$TD/net/18-kk-wifi-statik.network"
export KK_WB_EV_HASH="$TD/kok/ev.sha256"
export KK_WB_WPA_CLI="$TD/bin/wpa_cli"
export KK_WB_WPA_PASS="$TD/bin/wpa_passphrase"
export KK_WB_NETCTL="$TD/bin/networkctl"
export KK_WB_IP="$TD/bin/ip"
export KK_WB_BEKLE_SN=2
export TEST_LOG="$TD/cmd.log"
export TEST_WPA_ST="$TD/wpa_st"
export TEST_IP_ADDR="$TD/ip_addr"
export TEST_IP_ROUTE="$TD/ip_route"

# Senaryo 1: Yeni ag (MisafirAgi) -> DHCP'ye gec (statik .ev olur), IP+gw OK -> TAMAM; sifre conf/log'da YOK!
echo "wpa_state=COMPLETED" > "$TEST_WPA_ST"
echo "    inet 203.0.113.42/24 brd 203.0.113.255 scope global wlan0" > "$TEST_IP_ADDR"
echo "default via 203.0.113.1 dev wlan0" > "$TEST_IP_ROUTE"
OUT=$(printf '%s\n' 'GizliParola9876' | "$ARAC" baglan MisafirAgi)
echo "$OUT" | grep -qx 'TAMAM ev=0'
[ ! -f "$KK_WB_NET_STATIK" ] && [ -f "${KK_WB_NET_STATIK}.ev" ]
[ ! -f "$TD/run/bekci.kapali" ]
! grep -q 'GizliParola9876' "$KK_WB_WPA_CONF" "$TEST_LOG" "$TD/run/baglan-durum"
grep -q 'p2p_disabled=1' "$KK_WB_WPA_CONF"
grep -q 'durum=tamam mesaj=baglandi_dhcp' "$TD/run/baglan-durum"

# Senaryo 2: Ev agi -> statik adres geri acilir!
OUT=$(printf '%s\n' 'EvSifresi1234' | "$ARAC" baglan EvAgiTest)
echo "$OUT" | grep -qx 'TAMAM ev=1'
[ -f "$KK_WB_NET_STATIK" ] && [ ! -f "${KK_WB_NET_STATIK}.ev" ]
grep -q 'durum=tamam mesaj=baglandi_statik' "$TD/run/baglan-durum"

# Senaryo 3: Baglanamayan ag (IP/gw yok) -> 60sn (testte 2sn) zaman asimi -> ONCEKI AGA VE STATIK IP'YE DON!
echo "wpa_state=SCANNING" > "$TEST_WPA_ST"
: > "$TEST_IP_ADDR"
: > "$TEST_IP_ROUTE"
if printf '%s\n' 'YanlisSifre9999' | "$ARAC" baglan BozukAg > "$TD/s3.out"; then
	echo "HATA: BozukAg basarili olmamaliydi" >&2; exit 1
fi
grep -qx 'GERI_DONDU' "$TD/s3.out"
grep -q 'EvAgiTest' "$KK_WB_WPA_CONF"
[ -f "$KK_WB_NET_STATIK" ]
[ ! -f "$TD/run/bekci.kapali" ]
grep -q 'durum=geri_dondu' "$TD/run/baglan-durum"

# Senaryo 4: Kisa sifre reddi (<8 karakter)
if printf '%s\n' '1234' | "$ARAC" baglan KisaAg >/dev/null 2>&1; then
	echo "HATA: kisa sifre reddedilmeliydi" >&2; exit 1
fi

echo "test-wifi-baglan: TUM 4 SENARYO GECTI (0 hata)"
