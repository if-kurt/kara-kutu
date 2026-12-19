// SPDX-License-Identifier: GPL-2.0
/*
 * kk-dokun-taklit (G118): uinput ile "kk-dokun-taklit" sanal giriş aygıtı; MT-B dokunma ve ses tuşu olayı üretir.
 *   kk-dokun-taklit dokun X Y [ms=80]
 *   kk-dokun-taklit kaydir X1 Y1 X2 Y2 [ms=400]   (20 ms adım)
 *   kk-dokun-taklit iki X1 Y1 X2 Y2 [ms=150]      (iki parmak aynı anda)
 *   kk-dokun-taklit tus sesup|sesdn
 * KEY_POWER BİLEREK YOK (logind poweroff riski; ana hatta poweroff yasak).
 * Sınır: donanım dokunuşu taklit edilmez; olaylar kk-nvt-dokun'dan değil ayrı aygıttan gelir, sürücünün 'dokunma' sayacı
 * artmaz. Bekçi sınama yolu: her dokunma /run/kk-idle/taklit-say'ı 1 arttırır (bekçi dok_say bunu ekler).
 * Ekran 0-1079 x 0-2309 (kk-nvt-dokun ile aynı). Derleme: aarch64-linux-gnu-gcc -static -O2 -Wall
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define XM 1079
#define YM 2309
#define SAY "/run/kk-idle/taklit-say"

static int fd = -1, iz;

static void ms_bekle(int ms)
{
	struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };

	nanosleep(&t, NULL);
}

static void ev(int t, int c, int v)
{
	struct input_event e;

	memset(&e, 0, sizeof(e));
	gettimeofday(&e.time, NULL);
	e.type = t;
	e.code = c;
	e.value = v;
	if (write(fd, &e, sizeof(e)) != sizeof(e)) {
		perror("write");
		exit(3);
	}
}

static void syn(void) { ev(EV_SYN, SYN_REPORT, 0); }

static void abs_kur(int c, int mx)
{
	struct uinput_abs_setup a;

	memset(&a, 0, sizeof(a));
	a.code = c;
	a.absinfo.maximum = mx;
	if (ioctl(fd, UI_SET_ABSBIT, c) || ioctl(fd, UI_ABS_SETUP, &a)) {
		perror("abs");
		exit(2);
	}
}

static void ac(void)
{
	struct uinput_setup u;

	fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
	if (fd < 0) {
		perror("/dev/uinput");
		exit(2);
	}
	if (ioctl(fd, UI_SET_EVBIT, EV_KEY) || ioctl(fd, UI_SET_EVBIT, EV_ABS) || ioctl(fd, UI_SET_KEYBIT, BTN_TOUCH) ||
	    ioctl(fd, UI_SET_KEYBIT, KEY_VOLUMEUP) || ioctl(fd, UI_SET_KEYBIT, KEY_VOLUMEDOWN) ||
	    ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_DIRECT)) {
		perror("ioctl");
		exit(2);
	}
	abs_kur(ABS_MT_SLOT, 9);
	abs_kur(ABS_MT_TRACKING_ID, 65535);
	abs_kur(ABS_MT_POSITION_X, XM);
	abs_kur(ABS_MT_POSITION_Y, YM);
	memset(&u, 0, sizeof(u));
	u.id.bustype = BUS_VIRTUAL;
	u.id.vendor = 0x4b4b;
	u.id.product = 0x0118;
	u.id.version = 1;
	strcpy(u.name, "kk-dokun-taklit");
	if (ioctl(fd, UI_DEV_SETUP, &u) || ioctl(fd, UI_DEV_CREATE)) {
		perror("create");
		exit(2);
	}
	ms_bekle(500);
	iz = (int)(time(NULL) & 0x7fff);
}

static void kapat(void)
{
	ms_bekle(200);
	ioctl(fd, UI_DEV_DESTROY);
	close(fd);
}

static void say(void)
{
	FILE *f;
	long n = 0;

	mkdir("/run/kk-idle", 0755);
	f = fopen(SAY, "r");
	if (f) {
		if (fscanf(f, "%ld", &n) != 1)
			n = 0;
		fclose(f);
	}
	f = fopen(SAY, "w");
	if (f) {
		fprintf(f, "%ld\n", n + 1);
		fclose(f);
	}
}

static int kor(const char *s, int mx)
{
	char *e;
	long v = strtol(s, &e, 10);

	if (*e || v < 0 || v > mx) {
		fprintf(stderr, "aralik disi: %s (0-%d)\n", s, mx);
		exit(64);
	}
	return (int)v;
}

static void inis(int yuva, int x, int y)
{
	ev(EV_ABS, ABS_MT_SLOT, yuva);
	ev(EV_ABS, ABS_MT_TRACKING_ID, ++iz);
	ev(EV_ABS, ABS_MT_POSITION_X, x);
	ev(EV_ABS, ABS_MT_POSITION_Y, y);
}

static void kalkis(int yuva)
{
	ev(EV_ABS, ABS_MT_SLOT, yuva);
	ev(EV_ABS, ABS_MT_TRACKING_ID, -1);
}

int main(int c, char **a)
{
	int ms, i, n, x1, y1, x2, y2;

	if (c < 2)
		goto kullanim;
	if (!strcmp(a[1], "dokun") && c >= 4) {
		x1 = kor(a[2], XM); y1 = kor(a[3], YM); ms = c > 4 ? kor(a[4], 10000) : 80;
		ac();
		inis(0, x1, y1); ev(EV_KEY, BTN_TOUCH, 1); syn(); ms_bekle(ms);
		kalkis(0); ev(EV_KEY, BTN_TOUCH, 0); syn(); say();
	} else if (!strcmp(a[1], "kaydir") && c >= 6) {
		x1 = kor(a[2], XM); y1 = kor(a[3], YM); x2 = kor(a[4], XM); y2 = kor(a[5], YM);
		ms = c > 6 ? kor(a[6], 10000) : 400; n = ms / 20 < 2 ? 2 : ms / 20;
		ac();
		inis(0, x1, y1); ev(EV_KEY, BTN_TOUCH, 1); syn();
		for (i = 1; i <= n; i++) {
			ms_bekle(20);
			ev(EV_ABS, ABS_MT_POSITION_X, x1 + (x2 - x1) * i / n);
			ev(EV_ABS, ABS_MT_POSITION_Y, y1 + (y2 - y1) * i / n);
			syn();
		}
		kalkis(0); ev(EV_KEY, BTN_TOUCH, 0); syn(); say();
	} else if (!strcmp(a[1], "iki") && c >= 6) {
		x1 = kor(a[2], XM); y1 = kor(a[3], YM); x2 = kor(a[4], XM); y2 = kor(a[5], YM);
		ms = c > 6 ? kor(a[6], 10000) : 150;
		ac();
		inis(0, x1, y1); inis(1, x2, y2); ev(EV_KEY, BTN_TOUCH, 1); syn(); ms_bekle(ms);
		kalkis(0); kalkis(1); ev(EV_KEY, BTN_TOUCH, 0); syn(); say(); say();
	} else if (!strcmp(a[1], "tus") && c >= 3) {
		int k = !strcmp(a[2], "sesup") ? KEY_VOLUMEUP : !strcmp(a[2], "sesdn") ? KEY_VOLUMEDOWN : -1;

		if (k < 0) {
			fprintf(stderr, "tus: yalniz sesup|sesdn (guc bilerek yok)\n");
			return 64;
		}
		ac();
		ev(EV_KEY, k, 1); syn(); ms_bekle(100); ev(EV_KEY, k, 0); syn();
	} else {
		goto kullanim;
	}
	kapat();
	return 0;
kullanim:
	fprintf(stderr, "kullanim: kk-dokun-taklit dokun X Y [ms] | kaydir X1 Y1 X2 Y2 [ms] | iki X1 Y1 X2 Y2 [ms] | tus sesup|sesdn\n");
	return 64;
}
