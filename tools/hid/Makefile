# kk-hid derleme: host (x86_64) ve cihaz (aarch64, GLIBC <= 2.36)
CFLAGS  := -O2 -std=c11 -Wall -Wextra -Werror -ffunction-sections -fdata-sections
LDFLAGS := -Wl,--as-needed -Wl,-z,max-page-size=4096 -Wl,--gc-sections -Wl,-z,relro,-z,now

all: build-host/kk-hid build-a64/kk-hid

build-host/kk-hid: kk-hid.c
	@mkdir -p build-host
	gcc $(CFLAGS) $(LDFLAGS) -o $@ $<

build-a64/kk-hid: kk-hid.c
	@mkdir -p build-a64
	aarch64-linux-gnu-gcc $(CFLAGS) $(LDFLAGS) -o $@.unstripped $<
	aarch64-linux-gnu-strip -o $@ $@.unstripped
	@rm -f $@.unstripped

test: build-host/kk-hid
	./build-host/kk-hid --dene

check-glibc: build-a64/kk-hid
	@echo "En yuksek GLIBC surumleri (<= 2.36 olmali):"
	@aarch64-linux-gnu-objdump -T build-a64/kk-hid | grep -oE 'GLIBC_[0-9.]+' | sort -uV
	@bad=$$(aarch64-linux-gnu-objdump -T build-a64/kk-hid | grep -oE 'GLIBC_[0-9.]+' | awk -F_ '{split($$2,a,"."); if (a[1]*100+a[2] > 236) print $$0}'); \
	if [ -n "$$bad" ]; then echo "HATA: GLIBC > 2.36: $$bad"; exit 1; else echo "GLIBC DENETIMI: TAMAM (<= 2.36)"; fi

clean:
	rm -rf build-host build-a64

.PHONY: all test check-glibc clean
