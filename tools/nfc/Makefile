CFLAGS := -O2 -Wall -Wextra -Werror -std=gnu11
LDFLAGS := -Wl,-z,max-page-size=4096 -Wl,-z,relro,-z,now

all: kk-nfc-host kk-nfc-arm64

kk-nfc-host: kk-nfc.c
	gcc $(CFLAGS) -o $@ $<

kk-nfc-arm64: kk-nfc.c
	aarch64-linux-gnu-gcc $(CFLAGS) $(LDFLAGS) -o $@ $<
	aarch64-linux-gnu-strip $@

clean:
	rm -f kk-nfc-host kk-nfc-arm64

.PHONY: all clean
