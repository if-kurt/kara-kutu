#!/bin/bash
# Linux istemci icin KaraKutu-Yedek Wi-Fi profili (birincil ag oncelikli kalir).
# Kullanim: ./linux-nmcli-kur.sh '<CIHAZDAN_ALINAN_PAROLA>'
set -euo pipefail
PASS="${1:?Kullanim: $0 <parola>}"
nmcli con delete KaraKutu-Yedek 2>/dev/null || true
nmcli con add type wifi ifname '*' con-name KaraKutu-Yedek ssid KaraKutu-Yedek \
	wifi-sec.key-mgmt wpa-psk wifi-sec.psk "$PASS" \
	connection.autoconnect yes connection.autoconnect-priority -10
echo "Tamam: KaraKutu-Yedek (oncelik -10; birincil ag gelince eski aga doner)."
