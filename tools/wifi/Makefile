# kk-nl80211, kk-mice-e2 ve kk-mice-e3 derleme: cihaz (aarch64, GLIBC <= 2.36) ve statik QEMU ikilisi
CFLAGS  := -O2 -std=gnu17 -Wall -Wextra -ffunction-sections -fdata-sections -iquote .
CFLAGS3 := -O3 -std=gnu11 -Wall -Wextra -Werror -ffunction-sections -fdata-sections -iquote . -I/usr/include/libdrm
LDFLAGS := -Wl,--as-needed -Wl,-z,max-page-size=4096 -Wl,--gc-sections -Wl,-z,relro,-z,now

all: build-a64/kk-nl80211 build-a64/kk-mice-e2 build-a64/kk-mice-e3

build-a64/kk-nl80211: kk-nl80211.c kk_p2p_e1b.h
	@mkdir -p build-a64
	aarch64-linux-gnu-gcc $(CFLAGS) $(LDFLAGS) -o $@.unstripped kk-nl80211.c
	aarch64-linux-gnu-strip -o $@ $@.unstripped
	@rm -f $@.unstripped

build-a64/kk-mice-e2: kk-mice-e2.c kk_mice_mdns.h
	@mkdir -p build-a64
	aarch64-linux-gnu-gcc $(CFLAGS) $(LDFLAGS) -o $@.unstripped kk-mice-e2.c
	aarch64-linux-gnu-strip -o $@ $@.unstripped
	@rm -f $@.unstripped

build-a64/kk-mice-e3: kk-mice-e3.c kk_mice_mdns.h kk_mpegts.h kk_h264_dec.h kk_fb_sunum.h kk_gpu_sunum.h kk_edid.h kk_imlec.h kk_uibc.h
	@mkdir -p build-a64
	aarch64-linux-gnu-gcc $(CFLAGS3) $(LDFLAGS) -o $@.unstripped kk-mice-e3.c -ldl -lpthread
	aarch64-linux-gnu-strip -o $@ $@.unstripped
	@rm -f $@.unstripped

build-a64-static/kk-nl80211: kk-nl80211.c kk_p2p_e1b.h
	@mkdir -p build-a64-static
	aarch64-linux-gnu-gcc -O2 -std=gnu17 -Wall -Wextra -iquote . -static -o $@ kk-nl80211.c

check-glibc: build-a64/kk-nl80211 build-a64/kk-mice-e2 build-a64/kk-mice-e3
	@echo "En yuksek GLIBC surumleri (<= 2.36 olmali):"
	@for b in build-a64/kk-nl80211 build-a64/kk-mice-e2 build-a64/kk-mice-e3; do \
		echo "=== $$b ==="; \
		aarch64-linux-gnu-objdump -T $$b | grep -oE 'GLIBC_[0-9.]+' | sort -uV; \
		bad=$$(aarch64-linux-gnu-objdump -T $$b | grep -oE 'GLIBC_[0-9.]+' | awk -F_ '{split($$2,a,"."); if (a[1]*100+a[2] > 236) print $$0}'); \
		if [ -n "$$bad" ]; then echo "HATA: $$b GLIBC > 2.36: $$bad"; exit 1; fi; \
	done
	@echo "GLIBC DENETIMI: TAMAM (<= 2.36)"

clean:
	rm -rf build-a64 build-a64-static

.PHONY: all check-glibc clean
