#!/bin/bash
# G180 B.1 & B.3: kk-modem-modu birim testleri (SIM_YOK reddi + acilis-kontrol cokme korumasi)
set -u

SCRIPT="${KK_MODEM_SCRIPT:-$(cd "$(dirname "$0")" && if [ -f ./kk-modem-modu ]; then pwd; else cd .. && pwd; fi)/kk-modem-modu}"
PASS=0
FAIL=0

ok()   { PASS=$((PASS + 1)); echo "PASS: $1"; }
fail() { FAIL=$((FAIL + 1)); echo "FAIL: $1 ($2)"; }

bash -n "$SCRIPT" && ok "bash -n sozdizimi" || fail "bash -n" "sozdizimi hatasi"

TMP=$(mktemp -d /tmp/kk-mm-test-XXXXXX)
trap 'rm -rf "$TMP"' EXIT

setup_env() {
	rm -rf "$TMP/run" "$TMP/state" "$TMP/etc" "$TMP/pstore"
	mkdir -p "$TMP/run" "$TMP/state" "$TMP/etc" "$TMP/pstore"
	echo "boot-yeni-002" > "$TMP/boot_id"
	echo "0" > "$TMP/state/ana-don.say"
	echo "0" > "$TMP/state/kirli"
	echo "[ 3.3] kk-reset-nedeni: kk: reset-nedeni: soft=0 wd0=0 wd1=0 lpmcu=0 modem_wd=0" > "$TMP/dmesg.txt"
}

run_mm() {
	KK_MODEM_RUN_DIR="$TMP/run" \
	KK_MODEM_STATE_DIR="$TMP/state" \
	KK_MODEM_ETC_DIR="$TMP/etc" \
	KK_MODEM_PSTORE_DIR="$TMP/pstore" \
	KK_MODEM_BOOT_ID_FILE="$TMP/boot_id" \
	KK_MODEM_DMESG_FILE="$TMP/dmesg.txt" \
	KK_MODEM_DRY_RUN=1 \
	bash "$SCRIPT" "$@"
}

# Test 1: B.1 SIM_YOK reddi (rc=11, durum=SIM_YOK, modem-acik=0)
setup_env
out=$(KK_MODEM_SIM_YOK=1 run_mm ac 2>&1); rc=$?
if [ "$rc" = "11" ] && echo "$out" | grep -q "MODEM_RED neden=SIM_YOK" && grep -q "durum=SIM_YOK" "$TMP/run/durum" && [ "$(cat "$TMP/state/modem-acik")" = "0" ]; then
	ok "B.1 SIM_YOK reddi (rc=11, durum=SIM_YOK, acik=0)"
else
	fail "B.1 SIM_YOK reddi" "rc=$rc out=$out"
fi

# Test 2: B.3 temiz yeniden baslatma (modem-acik=1, 0 cokme) -> devam
setup_env
echo 1 > "$TMP/state/modem-acik"
echo 1 > "$TMP/state/modem-router-acik"
out=$(run_mm acilis-kontrol 2>&1); rc=$?
if [ "$rc" = "0" ] && echo "$out" | grep -q "ACILIS_DEVAM_OK router=1"; then
	ok "B.3 temiz acilis -> otomatik devam"
else
	fail "B.3 temiz acilis" "rc=$rc out=$out"
fi

# Test 3: B.3 pstore dmesg-ramoops-0 (yeni panic) -> DURDUR
setup_env
echo 1 > "$TMP/state/modem-acik"
echo 1 > "$TMP/state/modem-router-acik"
printf 'boot=boot-eski-001\npstore=\n' > "$TMP/state/modem-oturum-aktif"
echo "PANIC_LOG" > "$TMP/pstore/dmesg-ramoops-0"
out=$(run_mm acilis-kontrol 2>&1); rc=$?
if [ "$rc" = "0" ] && echo "$out" | grep -q "ACILIS_COKME_DURDURDU" && echo "$out" | grep -q "pstore" \
   && grep -q "durum=COKME_DURDURDU" "$TMP/run/durum" \
   && [ "$(cat "$TMP/state/modem-acik")" = "0" ] && [ "$(cat "$TMP/state/modem-router-acik")" = "0" ] \
   && grep -q "pstore" "$TMP/run/cokme-neden"; then
	ok "B.3 yeni pstore dmesg-ramoops -> COKME_DURDURDU"
else
	fail "B.3 yeni pstore" "rc=$rc out=$out"
fi

# Test 4: B.3 BFR ana-don.say=1 -> DURDUR
setup_env
echo 1 > "$TMP/state/modem-acik"
echo 1 > "$TMP/state/ana-don.say"
out=$(run_mm acilis-kontrol 2>&1); rc=$?
if [ "$rc" = "0" ] && echo "$out" | grep -q "ACILIS_COKME_DURDURDU" && echo "$out" | grep -q "BFR(ana-don=1)" \
   && grep -q "durum=COKME_DURDURDU" "$TMP/run/durum"; then
	ok "B.3 BFR ana-don.say=1 -> COKME_DURDURDU"
else
	fail "B.3 BFR" "rc=$rc out=$out"
fi

# Test 5: B.3 reset-nedeni wd0=1 (watchdog) -> DURDUR
setup_env
echo 1 > "$TMP/state/modem-acik"
echo "[ 3.3] kk-reset-nedeni: kk: reset-nedeni: soft=0 wd0=1 wd1=0 lpmcu=0 modem_wd=0" > "$TMP/dmesg.txt"
out=$(run_mm acilis-kontrol 2>&1); rc=$?
if [ "$rc" = "0" ] && echo "$out" | grep -q "ACILIS_COKME_DURDURDU" && echo "$out" | grep -q "watchdog"; then
	ok "B.3 watchdog reset -> COKME_DURDURDU"
else
	fail "B.3 watchdog" "rc=$rc out=$out"
fi

# Test 6: B.3 kirli=1 + onceki boot modem-oturum-aktif -> DURDUR
setup_env
echo 1 > "$TMP/state/modem-acik"
echo 1 > "$TMP/state/kirli"
printf 'boot=boot-eski-001\npstore=\n' > "$TMP/state/modem-oturum-aktif"
out=$(run_mm acilis-kontrol 2>&1); rc=$?
if [ "$rc" = "0" ] && echo "$out" | grep -q "ACILIS_COKME_DURDURDU" && echo "$out" | grep -q "kirli-kapanis"; then
	ok "B.3 kirli=1 + eski oturum -> COKME_DURDURDU"
else
	fail "B.3 kirli-kapanis" "rc=$rc out=$out"
fi

# Test 7: B.3 eski pstore degismemisse (ayni imza) yanlis alarm vermez
setup_env
echo 1 > "$TMP/state/modem-acik"
echo "ESKI_PANIC" > "$TMP/pstore/dmesg-ramoops-0"
imza="dmesg-ramoops-0:$(stat -c '%s:%Y' "$TMP/pstore/dmesg-ramoops-0");"
printf 'boot=boot-eski-001\npstore=%s\n' "$imza" > "$TMP/state/modem-oturum-aktif"
out=$(run_mm acilis-kontrol 2>&1); rc=$?
if [ "$rc" = "0" ] && echo "$out" | grep -q "ACILIS_DEVAM_OK"; then
	ok "B.3 degismemis eski pstore -> yanlis alarm yok"
else
	fail "B.3 degismemis eski pstore" "rc=$rc out=$out"
fi

# Test 8: B.3 modem-acik=0 iken hicbir sey yapmaz (DRY_RUN=1 ve DRY_RUN=0 ikisi de rc=0!)
setup_env
echo 0 > "$TMP/state/modem-acik"
echo 2 > "$TMP/state/ana-don.say"
out=$(run_mm acilis-kontrol 2>&1); rc=$?
KK_MODEM_RUN_DIR="$TMP/run" KK_MODEM_STATE_DIR="$TMP/state" KK_MODEM_ETC_DIR="$TMP/etc" \
	KK_MODEM_PSTORE_DIR="$TMP/pstore" KK_MODEM_BOOT_ID_FILE="$TMP/boot_id" \
	KK_MODEM_DMESG_FILE="$TMP/dmesg.txt" bash "$SCRIPT" acilis-kontrol >/dev/null 2>&1; rc2=$?
if [ "$rc" = "0" ] && [ "$rc2" = "0" ] && echo "$out" | grep -q "ACILIS_KAPALI"; then
	ok "B.3 modem-acik=0 -> mudahale yok (DRY_RUN=0/1 rc=0)"
else
	fail "B.3 modem-acik=0" "rc=$rc rc2=$rc2 out=$out"
fi

echo "TEST_MODEM_MODU: PASS=$PASS FAIL=$FAIL"
[ "$FAIL" -eq 0 ]
