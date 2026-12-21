#!/bin/sh
# kk-usb-kip masa birim sinamasi (sahte configfs + udc ile)
set -u
D=$(mktemp -d /tmp/kk-usb-test.XXXXXX)
trap 'rm -rf "$D"' EXIT
ARAC="$(cd "$(dirname "$0")/../.." && pwd)/debian/anahat/kk-usb-kip"
TANIM="$(cd "$(dirname "$0")/../.." && pwd)/debian/anahat/kk-hid-tanim.sh"

G=$D/sys/kernel/config/usb_gadget/kk
UDC=$D/sys/class/udc
IMG=$D/var/lib/kk-onyukleme
DUR=$D/run/kk-usb-kip.durum
ANA=$D/run/kk-hid/gonderim-acik

mkdir -p "$G/functions/ncm.usb0" "$G/configs/c.1" "$UDC/fake.dwc3" "$IMG" "$D/run/kk-hid"
ln -s "$G/functions/ncm.usb0" "$G/configs/c.1/ncm.usb0"
echo "fake.dwc3" > "$G/UDC"
echo "configured" > "$UDC/fake.dwc3/state"
dd if=/dev/zero of="$IMG/test.img" bs=512 count=8 2>/dev/null

# Sahte configfs'te mkdir mass_storage.usb0 otomatik lun.0 olusturmaz -> test oncesi lun.0 hazirlayan sarmalayici yerine
# onyukleme sinamasinda lun.0'i once kurmak yerine ayni mkdir davranisini denemek icin kucuk sarmalayici yok;
# gercek configfs'te mkdir mass_storage.usb0 lun.0'i olusturur. Biz hid/ag/durum + onyukleme (onceden lun.0 ile) test edelim.
DN=0; DH=0
ok() { DN=$((DN + 1)); if ! "$@"; then DH=$((DH + 1)); echo "HATA: $*"; fi; }

export KK_USB_TEST=1 KK_USB_GADGET="$G" KK_USB_UDC_DIR="$UDC" KK_USB_DIZIN="$IMG"
export KK_USB_DURUM="$DUR" KK_HID_TANIM="$TANIM" KK_HID_ANAHTAR="$ANA"

# 1. Baslangic durum
out=$(sh "$ARAC" durum)
ok grep -q 'kip=ag ncm=1 hid=0 acm=0' <<EOF
$out
EOF

# 2. ana makine bagliyken (ping=true) hid RED (rc=78), gadget degismez
KK_USB_HOST_PING="true" sh "$ARAC" hid >/dev/null 2>&1; rc=$?
ok test "$rc" = 78
ok test ! -L "$G/configs/c.1/hid.usb0"
ok test ! -L "$G/configs/c.1/acm.usb0"

# 3. ana makine yokken (ping=false) hid BASARILI
echo 1 > "$ANA"
KK_USB_HOST_PING="false" sh "$ARAC" hid >/dev/null 2>&1; rc=$?
ok test "$rc" = 0
ok test ! -e "$ANA"   # geciste gonderim anahtari kapatilir
ok test -L "$G/configs/c.1/ncm.usb0"
ok test -L "$G/configs/c.1/hid.usb0"
ok test -L "$G/configs/c.1/hid.usb1"
ok test -L "$G/configs/c.1/hid.usb2"
ok test -L "$G/configs/c.1/acm.usb0"
ok test "$(cat "$G/functions/hid.usb0/protocol")" = 1
ok test "$(cat "$G/functions/hid.usb0/subclass")" = 1
ok test "$(cat "$G/functions/hid.usb0/report_length")" = 8
ok test "$(wc -c < "$G/functions/hid.usb0/report_desc" | tr -d ' ')" = 63
ok test "$(cat "$G/functions/hid.usb1/protocol")" = 2
ok test "$(cat "$G/functions/hid.usb1/report_length")" = 4
ok test "$(wc -c < "$G/functions/hid.usb1/report_desc" | tr -d ' ')" = 52
ok test "$(cat "$G/functions/hid.usb2/protocol")" = 0
ok test "$(cat "$G/functions/hid.usb2/report_length")" = 2
ok test "$(wc -c < "$G/functions/hid.usb2/report_desc" | tr -d ' ')" = 23
out=$(sh "$ARAC" durum)
ok grep -q 'kip=hid ncm=1 hid=1 acm=1' <<EOF
$out
EOF
ok grep -q 'hid vm_sinama=0' "$DUR"

# 4. ag'a donuste hid+acm temizlenir, gonderim anahtari silinir
echo 1 > "$ANA"
sh "$ARAC" ag >/dev/null 2>&1; rc=$?
ok test "$rc" = 0
ok test ! -e "$ANA"
ok test ! -L "$G/configs/c.1/hid.usb0"
ok test ! -L "$G/configs/c.1/acm.usb0"
ok test -L "$G/configs/c.1/ncm.usb0"
ok test ! -d "$G/functions/hid.usb0"
ok test ! -d "$G/functions/acm.usb0"
out=$(sh "$ARAC" durum)
ok grep -q 'kip=ag ncm=1 hid=0 acm=0' <<EOF
$out
EOF

# 5. ana makine bagliyken --vm-sinama acik bayragiyla IZINLI
KK_USB_HOST_PING="true" sh "$ARAC" hid --vm-sinama >/dev/null 2>&1; rc=$?
ok test "$rc" = 0
ok grep -q 'hid vm_sinama=1' "$DUR"
ok test -L "$G/configs/c.1/hid.usb0"

# 6. Bilinmeyen bayrak RED (rc=64)
KK_USB_HOST_PING="false" sh "$ARAC" hid --baska >/dev/null 2>&1; rc=$?
ok test "$rc" = 64

# 7. HID -> onyukleme gecisi (hid+acm temizlenir; sahte configfs icin lun.0 hazirla)
mkdir -p "$G/functions/mass_storage.usb0/lun.0"
sh "$ARAC" onyukleme test.img >/dev/null 2>&1; rc=$?
ok test "$rc" = 0
ok test ! -L "$G/configs/c.1/hid.usb0"
ok test ! -L "$G/configs/c.1/acm.usb0"
ok test -L "$G/configs/c.1/mass_storage.usb0"
ok test -L "$G/configs/c.1/ncm.usb0"
ok test "$(cat "$G/functions/mass_storage.usb0/lun.0/ro")" = 1

# 8. Eksik tanim dosyasi -> RED (rc=66)
KK_HID_TANIM="$D/yok.sh" KK_USB_HOST_PING="false" sh "$ARAC" hid >/dev/null 2>&1; rc=$?
ok test "$rc" = 66

echo "test-usb-kip: $DN denetim, $DH hata"
exit $DH
