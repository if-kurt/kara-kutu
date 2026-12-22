# kk-nl80211 derleme: cihaz (aarch64, GLIBC <= 2.36) ve statik QEMU ikilisi
CFLAGS  := -O2 -Wall -Wextra -ffunction-sections -fdata-sections -iquote .
LDFLAGS := -Wl,--as-needed -Wl,-z,max-page-size=4096 -Wl,--gc-sections -Wl,-z,relro,-z,now

all: build-a64/kk-nl80211

build-a64/kk-nl80211: kk-nl80211.c kk_p2p_e1b.h
	@mkdir -p build-a64
	aarch64-linux-gnu-gcc $(CFLAGS) $(LDFLAGS) -o $@.unstripped kk-nl80211.c
	aarch64-linux-gnu-strip -o $@ $@.unstripped
	@rm -f $@.unstripped

build-a64-static/kk-nl80211: kk-nl80211.c kk_p2p_e1b.h
	@mkdir -p build-a64-static
	aarch64-linux-gnu-gcc -O2 -Wall -Wextra -iquote . -static -o $@ kk-nl80211.c

check-glibc: build-a64/kk-nl80211
	@echo "En yuksek GLIBC surumleri (<= 2.36 olmali):"
	@aarch64-linux-gnu-objdump -T build-a64/kk-nl80211 | grep -oE 'GLIBC_[0-9.]+' | sort -uV
	@bad=$$(aarch64-linux-gnu-objdump -T build-a64/kk-nl80211 | grep -oE 'GLIBC_[0-9.]+' | awk -F_ '{split($$2,a,"."); if (a[1]*100+a[2] > 236) print $$0}'); \
	if [ -n "$$bad" ]; then echo "HATA: GLIBC > 2.36: $$bad"; exit 1; else echo "GLIBC DENETIMI: TAMAM (<= 2.36)"; fi

clean:
	rm -rf build-a64 build-a64-static

.PHONY: all check-glibc clean
