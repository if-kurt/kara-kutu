// SPDX-License-Identifier: GPL-2.0
/*
 * kk-dokun (G121): iki araç tek ikilide.
 *  kk-dokun taklit dokun X Y [ms] | kaydir X1 Y1 X2 Y2 [ms] | iki X1 Y1 X2 Y2 [ms] | tus sesup|sesdn
 *  kk-dokun taklit seri BAS_MS ARA_MS X1 Y1 [X2 Y2 ...]   dokunuş dizisi (her biri BAS_MS basılı, aralarında ARA_MS)
 *      uinput "kk-dokun-taklit" aygıtı; KEY_POWER BİLEREK YOK (logind poweroff riski). Her dokunuş /run/kk-idle/taklit-say ++.
 *  kk-dokun cift-izle [--bir]
 *      kk-nvt-dokun ve kk-dokun-taklit evdev'lerini dinler (yeni aygıtları 0,5 sn'de bir yeniden tarar).
 *      Dokunuş: tek parmak, basılı <= 250 ms. Çift: iki dokunuş, ilk kalkış -> ikinci iniş <= 400 ms, iki iniş noktası
 *      arası <= 150 px. Çiftte /run/kk-idle/cift-say ++ (bekçi okur). --bir: ilk çiftte çık (sınama).
 *      G122: çiftte ayrıca bekçinin olay FIFO'suna (/run/kk-idle/olay) tek kayıt: EV_KEY KEY_WAKEUP 1 (olay tabanlı
 *      uyanma; FIFO yoksa/okuyucu yoksa sessizce atlanır, sayaç yolu yedek).
 *  kk-dokun olc N            G122 sınama: ışık kipinde N kez (bekçiyle ışık söndür, çift dokunuş taklidi) ikinci
 *      kalkıştan cift-say artışına ve arka ışığın yanmasına kadar geçen süre (CLOCK_MONOTONIC, 1 ms yoklama).
 *  kk-dokun olc-guc N        aynısı, güç tuşu kaydını doğrudan olay FIFO'suna yazarak (evdev->aktarıcı aşaması hariç).
 * Yalnız okuma (evdev) ve /run altına sayaç/olay yazması; çekirdeğe başka yazma yok.
 * Derleme: aarch64-linux-gnu-gcc -O2 -Wall -std=gnu17 -Wl,-z,max-page-size=4096 (GLIBC <= 2.34).
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <poll.h>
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
#define RUN "/run/kk-idle"
#define BAS_AZAMI_MS 250
#define ARA_AZAMI_MS 400
#define UZAK_AZAMI_PX 150

/* ---------------- ortak ---------------- */
static void ms_bekle(int ms)
{
	struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };

	nanosleep(&t, NULL);
}

static void say_arttir(const char *ad)
{
	char p[64];
	FILE *f;
	long n = 0;

	snprintf(p, sizeof(p), RUN "/%s", ad);
	mkdir(RUN, 0755);
	f = fopen(p, "r");
	if (f) {
		if (fscanf(f, "%ld", &n) != 1)
			n = 0;
		fclose(f);
	}
	f = fopen(p, "w");
	if (f) {
		fprintf(f, "%ld\n", n + 1);
		fclose(f);
	}
}

/* G122: bekçi olay FIFO'suna tek 24 B kayıt (PIPE_BUF altında, bölünmez); yalnız FIFO ise, beklemeden */
static void olay_yaz(int t, int c, int v)
{
	struct input_event e;
	struct stat st;
	int f = open(RUN "/olay", O_WRONLY | O_NONBLOCK | O_CLOEXEC);

	if (f < 0)
		return;
	if (fstat(f, &st) == 0 && S_ISFIFO(st.st_mode)) {
		memset(&e, 0, sizeof(e));
		gettimeofday(&e.time, NULL);
		e.type = t; e.code = c; e.value = v;
		if (write(f, &e, sizeof(e)) != (ssize_t)sizeof(e))
			;	/* dolu: sayaç yolu yedek */
	}
	close(f);
}

static long long mono_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (long long)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static long dosya_sayi(const char *p)
{
	char b[32];
	int f = open(p, O_RDONLY | O_CLOEXEC);
	ssize_t r;

	if (f < 0)
		return -1;
	r = read(f, b, sizeof(b) - 1);
	close(f);
	if (r <= 0)
		return -1;
	b[r] = 0;
	return strtol(b, NULL, 10);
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

/* ---------------- taklit (uinput) ---------------- */
static int fd = -1, iz;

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
	ms_bekle(2500);		/* izleyiciler yeni aygıtı görsün (cift-izle 0,5 sn, kabuk 2 sn tarama) */
	iz = (int)(time(NULL) & 0x7fff);
}

static void kapat(void)
{
	ms_bekle(200);
	ioctl(fd, UI_DEV_DESTROY);
	close(fd);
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

static void dokunus(int x, int y, int ms)
{
	inis(0, x, y); ev(EV_KEY, BTN_TOUCH, 1); syn(); ms_bekle(ms);
	kalkis(0); ev(EV_KEY, BTN_TOUCH, 0); syn(); say_arttir("taklit-say");
}

static int taklit(int c, char **a)
{
	int ms, i, n, x1, y1, x2, y2;

	if (c < 1)
		return 64;
	if (!strcmp(a[0], "dokun") && c >= 3) {
		x1 = kor(a[1], XM); y1 = kor(a[2], YM); ms = c > 3 ? kor(a[3], 10000) : 80;
		ac(); dokunus(x1, y1, ms);
	} else if (!strcmp(a[0], "seri") && c >= 5 && (c - 3) % 2 == 0) {
		int bas = kor(a[1], 10000), ara = kor(a[2], 10000);

		ac();
		for (i = 3; i < c; i += 2) {
			if (i > 3)
				ms_bekle(ara);
			dokunus(kor(a[i], XM), kor(a[i + 1], YM), bas);
		}
	} else if (!strcmp(a[0], "kaydir") && c >= 5) {
		/* G122: gerçek parmak gibi: iniş, 60 ms bekle, ~8 ms aralıkla yumuşak (smoothstep) hareket + ±1 px titreme,
		 * sonda 50 ms dur, kalk. */
		x1 = kor(a[1], XM); y1 = kor(a[2], YM); x2 = kor(a[3], XM); y2 = kor(a[4], YM);
		ms = c > 5 ? kor(a[5], 10000) : 400; n = ms / 8 < 4 ? 4 : ms / 8;
		ac();
		inis(0, x1, y1); ev(EV_KEY, BTN_TOUCH, 1); syn(); ms_bekle(60);
		for (i = 1; i <= n; i++) {
			long long t1000 = (long long)i * 1000 / n, f = t1000 * t1000 * (3000 - 2 * t1000) / 1000000;	/* binde */
			int jx = i < n ? (i % 3) - 1 : 0, jy = i < n ? ((i / 3) % 3) - 1 : 0, x, y;

			ms_bekle(8);
			x = x1 + (int)((x2 - x1) * f / 1000) + jx; y = y1 + (int)((y2 - y1) * f / 1000) + jy;
			ev(EV_ABS, ABS_MT_POSITION_X, x < 0 ? 0 : x > XM ? XM : x);
			ev(EV_ABS, ABS_MT_POSITION_Y, y < 0 ? 0 : y > YM ? YM : y);
			syn();
		}
		ms_bekle(50);
		kalkis(0); ev(EV_KEY, BTN_TOUCH, 0); syn(); say_arttir("taklit-say");
	} else if (!strcmp(a[0], "iki") && c >= 5) {
		x1 = kor(a[1], XM); y1 = kor(a[2], YM); x2 = kor(a[3], XM); y2 = kor(a[4], YM);
		ms = c > 5 ? kor(a[5], 10000) : 150;
		ac();
		inis(0, x1, y1); inis(1, x2, y2); ev(EV_KEY, BTN_TOUCH, 1); syn(); ms_bekle(ms);
		kalkis(0); kalkis(1); ev(EV_KEY, BTN_TOUCH, 0); syn(); say_arttir("taklit-say"); say_arttir("taklit-say");
	} else if (!strcmp(a[0], "tus") && c >= 2) {
		int k = !strcmp(a[1], "sesup") ? KEY_VOLUMEUP : !strcmp(a[1], "sesdn") ? KEY_VOLUMEDOWN : -1;

		if (k < 0) {
			fprintf(stderr, "tus: yalniz sesup|sesdn (guc bilerek yok)\n");
			return 64;
		}
		ac();
		ev(EV_KEY, k, 1); syn(); ms_bekle(100); ev(EV_KEY, k, 0); syn();
	} else {
		return 64;
	}
	kapat();
	return 0;
}

/* ---------------- cift-izle ---------------- */
#define AZ 8
struct dk {
	int fd;
	char yol[32];
	int basili, yuva, aktif, x, y, ilk_konum;	/* aktif: basılı yuva sayısı (MT-B) */
	long long t_inis;
	int coklu;				/* bu dokunuşta > 1 parmak görüldü */
};
static struct dk d[AZ];
static long long son_kalkis = -1;	/* önceki geçerli tek dokunuşun kalkışı (ms); -1 yok */
static int son_x, son_y;

static long long tms(const struct input_event *e) { return (long long)e->time.tv_sec * 1000 + e->time.tv_usec / 1000; }

static int acik_mi(const char *yol)
{
	for (int i = 0; i < AZ; i++)
		if (d[i].fd >= 0 && !strcmp(d[i].yol, yol))
			return 1;
	return 0;
}

static void tara(void)
{
	DIR *dr = opendir("/sys/class/input");
	struct dirent *e;

	if (!dr)
		return;
	while ((e = readdir(dr))) {
		char p[300], ad[64] = "", yol[32];
		FILE *f;

		if (strncmp(e->d_name, "event", 5))
			continue;
		snprintf(p, sizeof(p), "/sys/class/input/%s/device/name", e->d_name);
		f = fopen(p, "r");
		if (!f)
			continue;
		if (!fgets(ad, sizeof(ad), f))
			ad[0] = 0;
		fclose(f);
		ad[strcspn(ad, "\n")] = 0;
		if (strcmp(ad, "kk-nvt-dokun") && strcmp(ad, "kk-dokun-taklit"))
			continue;
		snprintf(yol, sizeof(yol), "/dev/input/%.20s", e->d_name);
		if (acik_mi(yol))
			continue;
		for (int i = 0; i < AZ; i++) {
			if (d[i].fd >= 0)
				continue;
			d[i].fd = open(yol, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
			if (d[i].fd >= 0) {
				strcpy(d[i].yol, yol);
				d[i].basili = d[i].aktif = d[i].yuva = 0;
			}
			break;
		}
	}
	closedir(dr);
}

static int isle(struct dk *k, const struct input_event *e)	/* 1 = çift dokunma */
{
	if (e->type == EV_ABS && e->code == ABS_MT_SLOT) {
		k->yuva = e->value;
	} else if (e->type == EV_ABS && e->code == ABS_MT_TRACKING_ID) {
		if (e->value >= 0) {
			k->aktif++;
			if (k->aktif > 1)
				k->coklu = 1;
		} else if (k->aktif > 0) {
			k->aktif--;
		}
	} else if (e->type == EV_ABS && (e->code == ABS_MT_POSITION_X || e->code == ABS_MT_POSITION_Y)) {
		if (!k->basili || !k->ilk_konum) {	/* iniş karesinde konum BTN_TOUCH'tan önce gelir */
			if (e->code == ABS_MT_POSITION_X)
				k->x = e->value;
			else
				k->y = e->value;
		}
	} else if (e->type == EV_KEY && e->code == BTN_TOUCH) {
		if (e->value) {
			k->basili = 1; k->t_inis = tms(e); k->coklu = k->aktif > 1; k->ilk_konum = 0;
		} else if (k->basili) {
			long long t = tms(e), bas = t - k->t_inis;
			int cift = 0;

			k->basili = 0;
			if (bas > BAS_AZAMI_MS || k->coklu) {
				son_kalkis = -1;		/* uzun basış ya da çok parmak: dizi bozulur */
				return 0;
			}
			if (son_kalkis >= 0 && k->t_inis - son_kalkis <= ARA_AZAMI_MS &&
			    (long long)(k->x - son_x) * (k->x - son_x) + (long long)(k->y - son_y) * (k->y - son_y) <=
				    (long long)UZAK_AZAMI_PX * UZAK_AZAMI_PX)
				cift = 1;
			if (cift) {
				son_kalkis = -1;
			} else {
				son_kalkis = t; son_x = k->x; son_y = k->y;
			}
			return cift;
		}
	} else if (e->type == EV_SYN && e->code == SYN_REPORT) {
		if (k->basili)
			k->ilk_konum = 1;	/* iniş karesindeki konum sabitlendi */
	}
	return 0;
}

static int cift_izle(int bir)
{
	struct pollfd p[AZ];
	int n, i, j;

	for (i = 0; i < AZ; i++)
		d[i].fd = -1;
	for (;;) {
		tara();
		for (n = 0, i = 0; i < AZ; i++)
			if (d[i].fd >= 0) {
				p[n].fd = d[i].fd; p[n].events = POLLIN; p[n].revents = 0; n++;
			}
		if (poll(p, n, 500) <= 0)
			continue;
		for (j = 0; j < n; j++) {
			struct dk *k = NULL;
			struct input_event e[32];
			ssize_t r;

			if (!p[j].revents)
				continue;
			for (i = 0; i < AZ; i++)
				if (d[i].fd == p[j].fd)
					k = &d[i];
			r = read(p[j].fd, e, sizeof(e));
			if (r < 0 && errno != EAGAIN) {		/* aygıt gitti (taklit) */
				close(k->fd); k->fd = -1;
				continue;
			}
			for (i = 0; r > 0 && i < (int)(r / sizeof(e[0])); i++)
				if (isle(k, &e[i])) {
					say_arttir("cift-say");
					olay_yaz(EV_KEY, KEY_WAKEUP, 1);
					if (bir)
						return 0;
				}
		}
	}
}

/* ---------------- olc (G122 sınama) ---------------- */
#define BL "/sys/class/backlight/kirin710-bl/brightness"
static int olc(int n, int guc)
{
	int i;

	if (!guc)
		ac();
	for (i = 1; i <= n; i++) {
		long long t0, tc = -1, tb = -1, son;
		long c0;

		if (system("/usr/local/sbin/kk-idle-bekci ekran 0 >/dev/null 2>&1") != 0)
			;	/* zaten sönük olabilir */
		for (son = mono_us() + 5000000; dosya_sayi(BL) != 0 && mono_us() < son;)
			ms_bekle(10);
		if (dosya_sayi(BL) != 0) {
			printf("%d HATA isik-sonmedi\n", i);
			continue;
		}
		ms_bekle(1500);		/* bekçinin iki eylem arası >= 1 sn kuralı */
		c0 = dosya_sayi(RUN "/cift-say");
		if (guc) {
			olay_yaz(EV_KEY, KEY_POWER, 1);	/* ışık kipinde yalnız basış işlenir; bırakış ölçümden sonra */
			t0 = mono_us();
			olay_yaz(EV_SYN, SYN_REPORT, 0);
		} else {
			dokunus(540, 1150, 80);
			ms_bekle(150);
			inis(0, 540, 1150); ev(EV_KEY, BTN_TOUCH, 1); syn(); ms_bekle(80);
			kalkis(0); ev(EV_KEY, BTN_TOUCH, 0); syn();
			t0 = mono_us();	/* ikinci kalkışın SYN'i yazıldı */
			say_arttir("taklit-say");
		}
		for (son = t0 + 3000000; mono_us() < son && tb < 0;) {
			long long t = mono_us();

			if (tc < 0 && !guc && dosya_sayi(RUN "/cift-say") != c0)
				tc = t;
			if (dosya_sayi(BL) > 0)
				tb = t;
			ms_bekle(1);
		}
		if (guc) {
			olay_yaz(EV_KEY, KEY_POWER, 0);
			olay_yaz(EV_SYN, SYN_REPORT, 0);
		}
		printf("%d %s kalkis->cift %lld ms kalkis->isik %lld ms\n", i, guc ? "guc" : "cift",
		       tc < 0 ? -1 : (tc - t0) / 1000, tb < 0 ? -1 : (tb - t0) / 1000);
		fflush(stdout);
		ms_bekle(1200);
	}
	if (!guc)
		kapat();
	return 0;
}

int main(int c, char **a)
{
	if (c >= 3 && (!strcmp(a[1], "olc") || !strcmp(a[1], "olc-guc")))
		return olc(kor(a[2], 100), !strcmp(a[1], "olc-guc"));
	if (c >= 2 && !strcmp(a[1], "taklit") && taklit(c - 2, a + 2) == 0)
		return 0;
	if (c >= 2 && !strcmp(a[1], "test")) {	/* birim: stdin'den struct input_event dizisi, çift sayısını basar */
		struct input_event e;
		int s = 0;

		d[0].fd = 0;
		while (fread(&e, sizeof(e), 1, stdin) == 1)
			s += isle(&d[0], &e);
		printf("%d\n", s);
		return 0;
	}
	if (c >= 2 && !strcmp(a[1], "cift-izle"))
		return cift_izle(c >= 3 && !strcmp(a[2], "--bir"));
	fprintf(stderr, "kullanim: kk-dokun taklit dokun X Y [ms] | seri BAS ARA X1 Y1 [X2 Y2..] | kaydir X1 Y1 X2 Y2 [ms] |"
			" iki X1 Y1 X2 Y2 [ms] | tus sesup|sesdn\n          kk-dokun cift-izle [--bir] | olc N | olc-guc N\n");
	return 64;
}
