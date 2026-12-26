CFLAGS := -O2 -Wall -Wextra -Werror -std=gnu11

all: kk-arac-host kk-arac-arm64

kk-arac-host: kk-arac.c
	gcc $(CFLAGS) -o $@ $<

kk-arac-arm64: kk-arac.c
	aarch64-linux-gnu-gcc $(CFLAGS) -Wl,-z,max-page-size=4096 -Wl,-z,relro,-z,now -o $@ $<
	aarch64-linux-gnu-strip $@

test: kk-arac-host
	./kk-arac-host --dene

clean:
	rm -f kk-arac-host kk-arac-arm64
