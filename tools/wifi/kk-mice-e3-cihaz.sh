#!/bin/sh
# Kara Kutu G138 (MS-MICE E3): deneme kokundeki (/var/lib/kk-deneme/sid) imzali Debian
# libavcodec (veya libopenh264) ile kk-mice-e3'u sistem kokune paket kurmadan calistirir.
# G126 chroot'suz ld-linux-aarch64.so.1 deseni.
set -u
R=${KK_DENEME_KOK:-/var/lib/kk-deneme/sid}
LP=$R/usr/lib/aarch64-linux-gnu
LD=$LP/ld-linux-aarch64.so.1
BIN=${KK_MICE_E3_BIN:-/usr/local/sbin/kk-mice-e3}

if [ -x "$LD" ] && [ -d "$LP" ]; then
	exec "$LD" --inhibit-cache --library-path "$LP:/usr/lib/aarch64-linux-gnu:/lib/aarch64-linux-gnu" "$BIN" "$@"
fi
exec "$BIN" "$@"
