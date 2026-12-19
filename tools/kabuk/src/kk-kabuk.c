// SPDX-License-Identifier: GPL-2.0
/*
 * kk-kabuk: Kara Kutu arayuz kabugu (LVGL v9.2.2, fbdev + evdev).
 *
 *  - Ekran: /dev/fb0 mmap (XRGB8888); FBIOBLANK / DPMS / DRM master YOK. Yalniz okuma ioctl'leri.
 *  - Konsol: /dev/tty0 KDSETMODE KD_GRAPHICS (cikista KD_TEXT); --konsol-yok ile kapatilir.
 *  - Girdi: "kk-nvt-dokun" ve "kk-dokun-taklit" evdev (MT-B, ilk yuva), 2 sn'de bir yeniden taranir.
 *    Arka isik kapaliyken (brightness == 0) baslayan dokunus, tum parmaklar kalkana kadar yutulur.
 *  - Bekci: /run/kk-idle/uyanik-tut ilk satir = bitis (uptime sn) = simdi + 120; yalniz son girdiden
 *    beri <= 60 sn ise, 30 sn'de bir. Ekrani acmaz, DPMS'e dokunmaz.
 *  - Arka isik: kabuk YAZMAZ. Parlaklik istegi /run/kk-idle/olay FIFO'suna input_event (EV_MSC/MSC_RAW)
 *    olarak gonderilir; uygulamak bekcinin isi.
 *  - Isik kapali (brightness == 0) ya da kirin710-drm askida=1 iken cizim yapilmaz.
 * Kullanim: kk-kabuk [--konsol-yok] [--sure SN]  |  kk-kabuk --konsol-metin  |  kk-kabuk --dene
 * Sinama icin ortam: KK_FB KK_FB_SINAMA=1 KK_GIRDI=yol[:yol] KK_BL KK_DRM_DURUM KK_PIL KK_SENSOR
 *                    KK_WIRELESS KK_OPERSTATE KK_RUN KK_TEMA KK_SINAMA_LOG
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "lvgl.h"
#include "parlak_tablo.h"

extern const unsigned char yazi_ttf[];
extern const unsigned int yazi_ttf_len;
extern const unsigned char kalin_ttf[];
extern const unsigned int kalin_ttf_len;

_Static_assert(sizeof(struct input_event) == 24, "input_event 24 bayt olmali");

#define PARLAK_MAX 7020
#define PANEL_H 820
#define UST_H 120
#define KENAR 56
#define KART_W 968
#define KART_H 220
#define UYANIK_EK_SN 120
#define GIRDI_PENCERE_MS 60000
#define YAZ_ARALIK_SN 30
#define PAR_ARALIK_MS 100
#define MAXG 4
#define MAXSLOT 10

/* ---------------------------------------------------------------- yardimcilar */
static const char *yol(const char *env, const char *varsayilan)
{
	const char *v = getenv(env);
	return (v && *v) ? v : varsayilan;
}

static int oku(const char *p, char *b, size_t n)
{
	int fd = open(p, O_RDONLY | O_CLOEXEC);
	ssize_t r;

	if (fd < 0)
		return -1;
	r = read(fd, b, n - 1);
	close(fd);
	if (r < 0)
		return -1;
	b[r] = 0;
	return (int)r;
}

static uint32_t mono_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

static long uptime_sn(void)
{
	char b[64];

	if (oku("/proc/uptime", b, sizeof(b)) < 0)
		return 0;
	return strtol(b, NULL, 10);
}

static volatile sig_atomic_t g_dur;
static void sinyal(int s) { (void)s; g_dur = 1; }

/* "ad=deger" belirteci (bosluk ayracli) */
static int alan_al(const char *b, const char *ad, char *dg, size_t n)
{
	size_t l = strlen(ad);
	const char *p = b;

	while (*p) {
		const char *e;

		while (*p == ' ' || *p == '\t' || *p == '\n')
			p++;
		e = p;
		while (*e && *e != ' ' && *e != '\t' && *e != '\n')
			e++;
		if ((size_t)(e - p) > l && !strncmp(p, ad, l) && p[l] == '=') {
			size_t m = (size_t)(e - p) - l - 1;

			if (m >= n)
				m = n - 1;
			memcpy(dg, p + l + 1, m);
			dg[m] = 0;
			return 1;
		}
		p = e;
	}
	return 0;
}

/* ---------------------------------------------------------------- konsol */
static int g_tty = -1;

static void konsol_mod(int mod)
{
	int fd = open("/dev/tty0", O_RDWR | O_NOCTTY | O_CLOEXEC);

	if (fd < 0) {
		fprintf(stderr, "kk-kabuk: /dev/tty0 acilamadi: %s\n", strerror(errno));
		return;
	}
	if (ioctl(fd, KDSETMODE, mod) < 0)
		fprintf(stderr, "kk-kabuk: KDSETMODE: %s\n", strerror(errno));
	if (mod == KD_GRAPHICS && g_tty < 0)
		g_tty = fd;	/* acik kalir; surec olunce bile KD_GRAPHICS kalir -> --konsol-metin */
	else
		close(fd);
}

/* ---------------------------------------------------------------- ekran (fbdev) */
static struct {
	int fd;
	uint8_t *p;
	size_t boy;
	uint32_t satir, xoff, yoff, w, h;
} g_fb = { .fd = -1 };

static volatile int g_pasif;	/* askida ya da isik kapali: cizim yok */

static int fb_ac(void)
{
	struct fb_fix_screeninfo fx;
	struct fb_var_screeninfo vr;
	const char *yl = yol("KK_FB", "/dev/fb0");

	g_fb.fd = open(yl, O_RDWR | O_CLOEXEC);
	if (g_fb.fd < 0) {
		fprintf(stderr, "kk-kabuk: %s acilamadi: %s\n", yl, strerror(errno));
		return -1;
	}
	if (ioctl(g_fb.fd, FBIOGET_FSCREENINFO, &fx) == 0 && ioctl(g_fb.fd, FBIOGET_VSCREENINFO, &vr) == 0) {
		if (vr.bits_per_pixel != 32) {
			fprintf(stderr, "kk-kabuk: fb %u bpp, 32 bekleniyordu\n", vr.bits_per_pixel);
			return -1;
		}
		g_fb.satir = fx.line_length;
		g_fb.boy = fx.smem_len;
		g_fb.w = vr.xres;
		g_fb.h = vr.yres;
		g_fb.xoff = vr.xoffset;
		g_fb.yoff = vr.yoffset;
	} else if (getenv("KK_FB_SINAMA")) {	/* masa sinamasi: duz dosya */
		g_fb.w = 1080;
		g_fb.h = 2312;
		g_fb.satir = g_fb.w * 4;
		g_fb.boy = (size_t)g_fb.satir * g_fb.h;
		if (ftruncate(g_fb.fd, (off_t)g_fb.boy) < 0)
			return -1;
	} else {
		fprintf(stderr, "kk-kabuk: fb bilgisi okunamadi\n");
		return -1;
	}
	g_fb.p = mmap(NULL, g_fb.boy, PROT_READ | PROT_WRITE, MAP_SHARED, g_fb.fd, 0);
	if (g_fb.p == MAP_FAILED) {
		fprintf(stderr, "kk-kabuk: mmap: %s\n", strerror(errno));
		g_fb.p = NULL;
		return -1;
	}
	return 0;
}

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
	int32_t w = lv_area_get_width(a), y;

	if (!g_pasif && g_fb.p && a->x2 >= 0 && a->y2 >= 0 && a->x1 < (int32_t)g_fb.w && a->y1 < (int32_t)g_fb.h) {
		for (y = a->y1; y <= a->y2; y++) {
			size_t off = (size_t)(y + g_fb.yoff) * g_fb.satir + (size_t)(a->x1 + g_fb.xoff) * 4;

			memcpy(g_fb.p + off, px, (size_t)w * 4);
			px += (size_t)w * 4;
		}
	}
	lv_display_flush_ready(d);
}

static uint32_t tick_cb(void) { return mono_ms(); }

/* ---------------------------------------------------------------- arka isik (yalniz okuma) */
static int parlak_oku(void)
{
	char b[32];

	if (oku(yol("KK_BL", "/sys/class/backlight/kirin710-bl/brightness"), b, sizeof(b)) < 0)
		return -1;
	return (int)strtol(b, NULL, 10);
}

/* seviye (1..7020) -> en yakin kaydirici konumu: once kod (en buyuk i, map[i] <= seviye), sonra en yakin kod */
static int par_kod_den_seviye(int seviye)
{
	int lo = 0, hi = KK_KOD_TAVAN;

	while (lo < hi) {
		int m = (lo + hi + 1) / 2;

		if (kk_kod_seviye[m] <= seviye)
			lo = m;
		else
			hi = m - 1;
	}
	return lo;
}

static int par_slider_den_seviye(int s)
{
	if (s < 0) s = 0;
	if (s > KK_PAR_ADIM) s = KK_PAR_ADIM;
	return kk_par_seviye[s];
}

static int par_seviye_den_slider(int seviye)
{
	int kod = par_kod_den_seviye(seviye), v, en = 0, fark = 1 << 30;

	for (v = 0; v <= KK_PAR_ADIM; v++) {
		int f = abs((int)kk_par_kod[v] - kod);

		if (f < fark) { fark = f; en = v; }
	}
	return en;
}

/* ---------------------------------------------------------------- girdi (evdev, MT-B) */
struct girdi {
	int fd, ev;
	int mt, izlek, slot, bas, x, y, maxx, maxy;
	unsigned act;	/* yuva bit maskesi (temas eden) */
	int nact;
	int yut;	/* bu hareket yutuluyor (isik kapaliyken basladi) */
	int yut_bitir;	/* son parmak kalkti: yutma bu SYN'den sonra biter */
};
static struct girdi g_g[MAXG];
static int g_ng;
static uint32_t g_son_girdi;	/* mono ms; 0 = hic */
static lv_indev_t *g_indev;

struct olay { int16_t x, y; uint8_t bas; };
#define RING 64
static struct olay g_ring[RING];
static unsigned g_rb, g_rs;	/* basi, sonu */
static struct olay g_son;

static void ring_ekle(struct girdi *d)
{
	struct olay o;
	int w = (int)lv_display_get_horizontal_resolution(NULL), h = (int)lv_display_get_vertical_resolution(NULL);

	o.x = (int16_t)(d->maxx > 0 ? (long)d->x * (w - 1) / d->maxx : d->x);
	o.y = (int16_t)(d->maxy > 0 ? (long)d->y * (h - 1) / d->maxy : d->y);
	if (o.x < 0) o.x = 0;
	if (o.y < 0) o.y = 0;
	if (o.x > w - 1) o.x = (int16_t)(w - 1);
	if (o.y > h - 1) o.y = (int16_t)(h - 1);
	o.bas = (uint8_t)d->bas;
	if (g_rs - g_rb < RING)
		g_ring[g_rs++ % RING] = o;
	g_son_girdi = mono_ms() | 1;
}

/* Bir parmagin inisi/kalkisi. Ilk inis (0 -> 1) anında arka isik okunur: 0 ise hareket yutulur. */
static void temas(struct girdi *d, int slot, int var)
{
	int once = d->nact;

	if (slot < 0 || slot >= MAXSLOT)
		return;
	if (var)
		d->act |= 1u << slot;
	else
		d->act &= ~(1u << slot);
	d->nact = __builtin_popcount(d->act);
	if (once == 0 && d->nact > 0)
		d->yut = parlak_oku() == 0;
	else if (d->nact == 0)
		d->yut_bitir = 1;
}

static void girdi_oku(struct girdi *d)
{
	struct input_event e[32];
	ssize_t r;
	int i;

	while ((r = read(d->fd, e, sizeof(e))) > 0) {
		for (i = 0; i < (int)(r / sizeof(e[0])); i++) {
			switch (e[i].type) {
			case EV_ABS:
				if (e[i].code == ABS_MT_SLOT) {
					d->slot = e[i].value;
					d->mt = 1;
				} else if (e[i].code == ABS_MT_TRACKING_ID) {
					d->mt = d->izlek = 1;
					temas(d, d->slot, e[i].value >= 0);
					if (d->slot == 0)
						d->bas = e[i].value >= 0;
				} else if (d->slot != 0) {
					break;
				} else if (e[i].code == ABS_MT_POSITION_X) { d->mt = 1; d->x = e[i].value; }
				else if (e[i].code == ABS_MT_POSITION_Y) { d->mt = 1; d->y = e[i].value; }
				else if (!d->mt && e[i].code == ABS_X) d->x = e[i].value;
				else if (!d->mt && e[i].code == ABS_Y) d->y = e[i].value;
				break;
			case EV_KEY:
				if (e[i].code == BTN_TOUCH && !d->izlek) {
					d->bas = e[i].value != 0;
					temas(d, 0, d->bas);
				}
				break;
			case EV_SYN:
				if (e[i].code == SYN_REPORT) {
					if (!d->yut)
						ring_ekle(d);
					if (d->yut_bitir)
						d->yut = d->yut_bitir = 0;
				}
				break;
			}
		}
	}
	if (r < 0 && errno != EAGAIN && errno != EINTR) {	/* aygit gitti */
		close(d->fd);
		d->fd = -1;
	}
}

static void indev_read_cb(lv_indev_t *in, lv_indev_data_t *data)
{
	int i;

	for (i = 0; i < g_ng; i++)
		if (g_g[i].fd >= 0)
			girdi_oku(&g_g[i]);
	if (g_rb != g_rs)
		g_son = g_ring[g_rb++ % RING];
	data->point.x = g_son.x;
	data->point.y = g_son.y;
	data->state = g_son.bas ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
	data->continue_reading = g_rb != g_rs;
	/* Bosta okuma zamanlayicisi seyrek, basiliyken sik (uzun basma/surukleme icin) */
	lv_timer_set_period(lv_indev_get_read_timer(in), (g_son.bas || g_rb != g_rs) ? 16 : 60000);
}

static int girdi_acik(int ev)
{
	int i;

	for (i = 0; i < g_ng; i++)
		if (g_g[i].fd >= 0 && g_g[i].ev == ev)
			return 1;
	return 0;
}

static void girdi_ekle(const char *p, int ev, int rdwr)
{
	struct input_absinfo ai;
	struct girdi *d = NULL;
	int i, fd = open(p, (rdwr ? O_RDWR : O_RDONLY) | O_NONBLOCK | O_CLOEXEC);

	if (fd < 0)
		return;
	for (i = 0; i < g_ng; i++)
		if (g_g[i].fd < 0) { d = &g_g[i]; break; }
	if (!d && g_ng < MAXG)
		d = &g_g[g_ng++];
	if (!d) { close(fd); return; }
	memset(d, 0, sizeof(*d));
	d->fd = fd;
	d->ev = ev;
	d->maxx = 1079;
	d->maxy = 2309;
	if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ai) == 0 && ai.maximum > 0) d->maxx = ai.maximum;
	if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ai) == 0 && ai.maximum > 0) d->maxy = ai.maximum;
}

static void girdi_tara(void)
{
	const char *sinama = getenv("KK_GIRDI");	/* "yol:yol" -> adla aramak yerine bu yollar (FIFO sinamasi) */
	DIR *dd;
	struct dirent *de;

	if (sinama) {
		char kopya[256], *s, *sp;
		int n = 1000;

		if (g_ng)
			return;
		snprintf(kopya, sizeof(kopya), "%s", sinama);
		for (s = strtok_r(kopya, ":", &sp); s; s = strtok_r(NULL, ":", &sp))
			girdi_ekle(s, n++, 1);
		return;
	}
	dd = opendir("/sys/class/input");
	if (!dd)
		return;
	while ((de = readdir(dd))) {
		char p[320], ad[64];
		int ev;

		if (sscanf(de->d_name, "event%d", &ev) != 1 || girdi_acik(ev))
			continue;
		snprintf(p, sizeof(p), "/sys/class/input/%s/device/name", de->d_name);
		if (oku(p, ad, sizeof(ad)) < 0)
			continue;
		ad[strcspn(ad, "\n")] = 0;
		if (strcmp(ad, "kk-nvt-dokun") && strcmp(ad, "kk-dokun-taklit"))
			continue;
		snprintf(p, sizeof(p), "/dev/input/%s", de->d_name);
		girdi_ekle(p, ev, 0);
	}
	closedir(dd);
}

/* ---------------------------------------------------------------- sensorler */
struct wifi { int bagli, dbm_var, dbm; };
struct pil { int var, mv, ocv, yuzde, sarj, c_var, c10; };	/* c10: onda bir derece */

/* /proc/net/wireless "wlan0: durum kalite seviye gurultu ..." -> dBm. Seviye 0 / aralik disi = yok. */
static int wifi_ayrisitir(const char *b, int *dbm)
{
	const char *l = strstr(b, "wlan0:");
	char *e;
	double q, lv;

	if (!l)
		return 0;
	l += 6;
	(void)strtoul(l, &e, 16);	/* durum (onaltili) */
	if (e == l)
		return 0;
	l = e;
	q = strtod(l, &e);
	if (e == l)
		return 0;
	(void)q;
	l = e;
	if (*l == '.')
		l++;
	lv = strtod(l, &e);
	if (e == l)
		return 0;
	if (lv >= 128 && lv <= 255)	/* iaret biti yerine isaretsiz bayt */
		lv -= 256;
	if (lv < 0 && lv > -120) {
		*dbm = (int)lv;
		return 1;
	}
	return 0;
}

static void wifi_oku(struct wifi *w)
{
	char b[1024];

	memset(w, 0, sizeof(*w));
	if (oku(yol("KK_OPERSTATE", "/sys/class/net/wlan0/operstate"), b, sizeof(b)) > 0)
		w->bagli = strncmp(b, "up", 2) == 0;
	if (w->bagli && oku(yol("KK_WIRELESS", "/proc/net/wireless"), b, sizeof(b)) > 0)
		w->dbm_var = wifi_ayrisitir(b, &w->dbm);
	/* Cekirdekte WEXT yok -> /proc/net/wireless olusmaz. Wi-Fi bekcisi dakikada bir (kendi iw cagrisindan) yalniz
	 * dBm sayisini /run/kk-wifi/b3-sinyal'e yazar; 180 sn'den eskiyse kullanilmaz (cipe kabuktan sorgu yok). */
	if (w->bagli && !w->dbm_var) {
		const char *p = yol("KK_SINYAL", "/run/kk-wifi/b3-sinyal");
		struct stat st;
		struct timespec t;
		char *s;
		long v;

		clock_gettime(CLOCK_REALTIME, &t);
		if (stat(p, &st) == 0 && t.tv_sec - st.st_mtime <= 180 && oku(p, b, sizeof(b)) > 0) {
			v = strtol(b, &s, 10);
			if (s != b && v < 0 && v > -120) {
				w->dbm = (int)v;
				w->dbm_var = 1;
			}
		}
	}
}

/* bagli ama seviye bilinmiyorsa: 4 cubuk, soluk (seviye yok) */
static int cubuk_sayisi(const struct wifi *w, int *soluk)
{
	*soluk = 0;
	if (!w->bagli)
		return 0;
	if (!w->dbm_var) {
		*soluk = 1;
		return 4;
	}
	if (w->dbm >= -55) return 4;
	if (w->dbm >= -65) return 3;
	if (w->dbm >= -75) return 2;
	return 1;
}

static const struct { int yuzde, mv; } k_pil_tablo[] = {
	{ 0, 3200 }, { 1, 3358 }, { 2, 3447 }, { 3, 3510 }, { 4, 3563 }, { 5, 3607 }, { 10, 3666 }, { 15, 3695 },
	{ 20, 3726 }, { 25, 3747 }, { 30, 3767 }, { 35, 3784 }, { 40, 3801 }, { 45, 3820 }, { 50, 3844 },
	{ 55, 3875 }, { 60, 3918 }, { 65, 3966 }, { 70, 4012 }, { 75, 4060 }, { 80, 4112 }, { 85, 4168 },
	{ 90, 4225 }, { 95, 4284 }, { 100, 4349 },
};

/* desaysony_3240_110k_4400_25 (25 C) tablosu, dogrusal ara deger */
static int pil_yuzde(int mv)
{
	int i, n = (int)(sizeof(k_pil_tablo) / sizeof(k_pil_tablo[0]));

	if (mv <= k_pil_tablo[0].mv) return 0;
	if (mv >= k_pil_tablo[n - 1].mv) return 100;
	for (i = 1; i < n; i++)
		if (mv <= k_pil_tablo[i].mv) {
			int m0 = k_pil_tablo[i - 1].mv, m1 = k_pil_tablo[i].mv;
			int y0 = k_pil_tablo[i - 1].yuzde, y1 = k_pil_tablo[i].yuzde;

			return y0 + ((y1 - y0) * (mv - m0) * 2 + (m1 - m0)) / ((m1 - m0) * 2);
		}
	return 100;
}

/* /sys/bus/i2c/devices/0-006b/sarj/durum: "durum=BEKLE ... vbat=3941 ... pil=24992 ocv=3941 CHG_EN=0" */
static void pil_ayrisitir(const char *b, struct pil *p)
{
	char v[32];
	long x;

	memset(p, 0, sizeof(*p));
	if (alan_al(b, "vbat", v, sizeof(v)))
		p->mv = (int)strtol(v, NULL, 10);
	if (alan_al(b, "ocv", v, sizeof(v)))
		p->ocv = (int)strtol(v, NULL, 10);
	if (alan_al(b, "pil", v, sizeof(v))) {
		x = strtol(v, NULL, 10);
		if (x > -40000 && x < 120000) {
			p->c_var = 1;
			p->c10 = (int)((x >= 0 ? x + 50 : x - 50) / 100);
		}
	}
	if (alan_al(b, "durum", v, sizeof(v)) && !strcmp(v, "SARJ"))
		p->sarj = 1;
	if (alan_al(b, "CHG_EN", v, sizeof(v)) && !strcmp(v, "1"))
		p->sarj = 1;
	if (p->ocv > 0)
		p->yuzde = pil_yuzde(p->ocv);
	else if (p->mv > 0)
		p->yuzde = pil_yuzde(p->mv);
	p->var = p->ocv > 0 || p->mv > 0;
	if (p->mv <= 0 && p->ocv > 0)
		p->mv = p->ocv;
}

static void pil_oku(struct pil *p)
{
	char b[1024];

	if (oku(yol("KK_PIL", "/sys/bus/i2c/devices/0-006b/sarj/durum"), b, sizeof(b)) < 0) {
		memset(p, 0, sizeof(*p));
		return;
	}
	pil_ayrisitir(b, p);
}

/* sensor-okuma durum: "... soc: max=45.000" -> islemci sicakligi (tamsayi derece), yoksa -1000 */
static int islemci_sicaklik(void)
{
	char b[1024], *s;

	if (oku(yol("KK_SENSOR", "/sys/bus/platform/devices/e896b000.sensor-okuma/durum"), b, sizeof(b)) < 0)
		return -1000;
	s = strstr(b, "soc:");
	s = strstr(s ? s : b, "max=");
	if (!s)
		return -1000;
	{
		double d = strtod(s + 4, NULL);

		return (int)(d >= 0 ? d + 0.5 : d - 0.5);
	}
}

static int drm_askida(void)
{
	char b[512];

	if (oku(yol("KK_DRM_DURUM", "/sys/bus/platform/drivers/kirin710-drm/e8600000.kirin710-drm/durum"), b, sizeof(b)) < 0)
		return 0;
	return strstr(b, "askida=1") != NULL;
}

/* ---------------------------------------------------------------- saat / tarih (TZ yalniz kabukta) */
static const char *k_ay[12] = { "Ocak", "Şubat", "Mart", "Nisan", "Mayıs", "Haziran", "Temmuz", "Ağustos",
				"Eylül", "Ekim", "Kasım", "Aralık" };
static const char *k_gun[7] = { "Pazar", "Pazartesi", "Salı", "Çarşamba", "Perşembe", "Cuma", "Cumartesi" };

/* zoneinfo varsa Europe/Istanbul, yoksa sabit UTC+3 (Turkiye 2016'dan beri +03, DST yok) */
static void tz_kur(int zoneinfo_dene)
{
	if (zoneinfo_dene && access("/usr/share/zoneinfo/Europe/Istanbul", R_OK) == 0)
		setenv("TZ", "Europe/Istanbul", 1);
	else
		setenv("TZ", "<+03>-3", 1);
	tzset();
}

static void zaman_yaz(time_t t, char *saat, size_t sn, char *tarih, size_t tn)
{
	struct tm tm;

	localtime_r(&t, &tm);
	snprintf(saat, sn, "%02d:%02d", tm.tm_hour, tm.tm_min);
	snprintf(tarih, tn, "%d %s %s", tm.tm_mday, k_ay[tm.tm_mon % 12], k_gun[tm.tm_wday % 7]);
}

static void uptime_yazi(long sn, char *b, size_t n)
{
	long g = sn / 86400, s = (sn % 86400) / 3600, d = (sn % 3600) / 60;

	if (g > 0) snprintf(b, n, "%ld g %ld sa", g, s);
	else if (s > 0) snprintf(b, n, "%ld sa %ld dk", s, d);
	else snprintf(b, n, "%ld dk", d);
}

/* ---------------------------------------------------------------- tema */
struct tema {
	uint32_t zemin;
	uint32_t kart[3], kart_bas[3], kenar;
	int kenar_w, chip_var;
	uint32_t chip[3], simge;
	uint32_t baslik_k, alt_k;	/* kart ici yazilar */
	uint32_t sayfa_metin, sayfa_alt;
	uint32_t pill_bg, pill_tx;
	uint32_t vurgu, pasif, soluk;
	uint32_t panel, panel_kenar, seg_kapali, seg_acik_tx;
	uint32_t serit_bg, toast_bg;
};

static const struct tema k_tema[2] = {
	{	/* A: koyu */
		.zemin = 0x0E131A,
		.kart = { 0x161E29, 0x161E29, 0x161E29 }, .kart_bas = { 0x0F1620, 0x0F1620, 0x0F1620 }, .kenar = 0x233041,
		.kenar_w = 2, .chip_var = 1, .chip = { 0x22D3EE, 0x34D399, 0x94A3B8 }, .simge = 0x0B0F14,
		.baslik_k = 0xF1F5F9, .alt_k = 0x8B98A9, .sayfa_metin = 0xF1F5F9, .sayfa_alt = 0x8B98A9,
		.pill_bg = 0x233041, .pill_tx = 0x8B98A9,
		.vurgu = 0x34D399, .pasif = 0x2B3646, .soluk = 0x8B98A9,
		.panel = 0x161E29, .panel_kenar = 0x233041, .seg_kapali = 0x233041, .seg_acik_tx = 0x0B0F14,
		.serit_bg = 0x161E29, .toast_bg = 0x233041,
	},
	{	/* B: renkli */
		.zemin = 0x0D1F45,
		.kart = { 0x22D3EE, 0x2DD4BF, 0x93C5FD }, .kart_bas = { 0x1BA9BE, 0x24AA99, 0x769ECA }, .kenar = 0,
		.kenar_w = 0, .chip_var = 0, .chip = { 0, 0, 0 }, .simge = 0x0B1B33,
		.baslik_k = 0x0B1B33, .alt_k = 0x1E3A5F, .sayfa_metin = 0xF1F5F9, .sayfa_alt = 0x93C5FD,
		.pill_bg = 0x0B1B33, .pill_tx = 0x93C5FD,
		.vurgu = 0x2DD4BF, .pasif = 0x2B4A85, .soluk = 0x93C5FD,
		.panel = 0x132B5E, .panel_kenar = 0x2B4A85, .seg_kapali = 0x1D3C78, .seg_acik_tx = 0x0B1B33,
		.serit_bg = 0x132B5E, .toast_bg = 0x0B1B33,
	},
};
static int g_ti;	/* gecerli tema (0 = A, 1 = B) */
#define TM (k_tema[g_ti])

static int tema_oku(void)
{
	char b[16];

	if (oku(yol("KK_TEMA", "/var/lib/kk-kok/kabuk-tema"), b, sizeof(b)) > 0 && (b[0] == 'B' || b[0] == 'b'))
		return 1;
	return 0;
}

static void tema_yaz(int ti)
{
	const char *p = yol("KK_TEMA", "/var/lib/kk-kok/kabuk-tema");
	char gecici[320];
	int fd;

	snprintf(gecici, sizeof(gecici), "%s.tmp", p);
	fd = open(gecici, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return;
	if (write(fd, ti ? "B\n" : "A\n", 2) == 2) {
		close(fd);
		if (rename(gecici, p) != 0)
			unlink(gecici);
		return;
	}
	close(fd);
	unlink(gecici);
}

/* ---------------------------------------------------------------- arayuz nesneleri */
struct kart {
	lv_obj_t *k, *chip, *simge, *baslik, *alt, *ok, *pill, *pill_et;
};

static lv_display_t *g_disp;
static lv_font_t *f_26, *f_28, *f_30, *f_32, *f_34, *f_46, *f_k26, *f_k30, *f_k40, *f_k46, *f_k64;
static lv_obj_t *g_scr, *g_saat, *g_wbar[4], *g_pil_yazi, *g_pil_govde, *g_pil_uc, *g_pil_dolgu, *g_pil_et;
static lv_obj_t *g_simsek, *g_baslik, *g_tarih, *g_serit, *g_serit_et, *g_toast, *g_toast_et;
static lv_obj_t *g_panel, *g_slider, *g_par_et, *g_par_yuzde, *g_wifi_et, *g_tut, *g_tema_et;
static lv_obj_t *g_seg[2], *g_seg_et[2];
static struct kart g_kart[3];
static lv_timer_t *g_toast_t, *g_par_t;
static int32_t g_panel_y = -PANEL_H, g_surukle_bas;
static int g_surukle_acik;
static struct wifi g_w;
static struct pil g_p;
static int g_cpu = -1000;

static void yazi_if(lv_obj_t *o, const char *s)
{
	if (strcmp(lv_label_get_text(o), s))
		lv_label_set_text(o, s);
}

static void toast_gizle(lv_timer_t *t)
{
	(void)t;
	lv_obj_add_flag(g_toast, LV_OBJ_FLAG_HIDDEN);
	g_toast_t = NULL;	/* tek atimlik zamanlayici kendiliginden silinir */
}

static void toast_goster(const char *s)
{
	lv_label_set_text(g_toast_et, s);
	lv_obj_remove_flag(g_toast, LV_OBJ_FLAG_HIDDEN);
	if (g_toast_t) {
		lv_timer_reset(g_toast_t);
	} else {
		g_toast_t = lv_timer_create(toast_gizle, 2000, NULL);
		lv_timer_set_repeat_count(g_toast_t, 1);
	}
}

static void panel_y_ayarla(int32_t y)
{
	if (y < -PANEL_H) y = -PANEL_H;
	if (y > 0) y = 0;
	g_panel_y = y;
	if (y > -PANEL_H) lv_obj_remove_flag(g_panel, LV_OBJ_FLAG_HIDDEN);
	lv_obj_set_y(g_panel, y);
}

static void anim_y_cb(void *o, int32_t v) { (void)o; panel_y_ayarla(v); }

static void anim_bitti(lv_anim_t *a)
{
	(void)a;
	if (g_panel_y <= -PANEL_H)
		lv_obj_add_flag(g_panel, LV_OBJ_FLAG_HIDDEN);
	g_surukle_acik = g_panel_y > -PANEL_H;
}

static void panel_ac_kapa(int ac)
{
	lv_anim_t a;
	int b;

	if (ac && (b = parlak_oku()) > 0) {
		int s = par_seviye_den_slider(b);

		lv_slider_set_value(g_slider, s, LV_ANIM_OFF);
		lv_label_set_text_fmt(g_par_yuzde, "%%%d", s);
	}
	lv_anim_init(&a);
	lv_anim_set_var(&a, g_panel);
	lv_anim_set_exec_cb(&a, anim_y_cb);
	lv_anim_set_values(&a, g_panel_y, ac ? 0 : -PANEL_H);
	lv_anim_set_duration(&a, 180);
	lv_anim_set_completed_cb(&a, anim_bitti);
	lv_anim_start(&a);
	g_surukle_acik = ac;
}

/* Ust cubuk ve panel ayni surukleme islevini kullanir */
static void surukle_cb(lv_event_t *e)
{
	lv_event_code_t k = lv_event_get_code(e);
	lv_point_t v;

	if (k == LV_EVENT_PRESSED) {
		lv_anim_delete(g_panel, anim_y_cb);
		g_surukle_bas = g_panel_y;
	} else if (k == LV_EVENT_PRESSING) {
		lv_indev_get_vect(lv_indev_active(), &v);
		if (v.y)
			panel_y_ayarla(g_panel_y + v.y);
	} else if (k == LV_EVENT_RELEASED || k == LV_EVENT_PRESS_LOST) {
		int32_t fark = g_panel_y - g_surukle_bas;

		if (g_surukle_bas <= -PANEL_H)
			panel_ac_kapa(fark > PANEL_H / 4);
		else
			panel_ac_kapa(!(fark < -PANEL_H / 5));
	}
}

/* ---------------------------------------------------------------- parlaklik istegi (FIFO) */
static int g_par_bekleyen = -1, g_par_giden = -1;
static uint32_t g_par_son_ms;

static void par_log(int s, int seviye)
{
	const char *p = getenv("KK_SINAMA_LOG");
	FILE *f;

	if (!p || !*p)
		return;
	f = fopen(p, "a");
	if (f) {
		fprintf(f, "gonder v=%d seviye=%d\n", s, seviye);
		fclose(f);
	}
}

/* bekci /run/kk-idle/olay FIFO'sunu olusturur; okuyan yoksa (ENXIO) ya da dolu ise (EAGAIN) sessizce birak */
static void par_gonder(int seviye)
{
	char p[320];
	struct input_event ev;
	int fd;

	snprintf(p, sizeof(p), "%s/olay", yol("KK_RUN", "/run/kk-idle"));
	fd = open(p, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return;
	memset(&ev, 0, sizeof(ev));
	ev.type = EV_MSC;
	ev.code = MSC_RAW;
	ev.value = seviye;
	if (write(fd, &ev, sizeof(ev)) < 0) { /* EAGAIN/EPIPE: istek dusurulur */ }
	close(fd);
}

static void par_planla(void);

static void par_zamanlayici(lv_timer_t *t)
{
	(void)t;
	g_par_t = NULL;	/* tek atimlik */
	par_planla();
}

/* en cok 10 istek/sn; bekleyen son deger mutlaka gider */
static void par_planla(void)
{
	uint32_t simdi = mono_ms(), gec = simdi - g_par_son_ms;

	if (g_par_bekleyen < 0 || g_par_bekleyen == g_par_giden)
		return;
	if (g_par_son_ms == 0 || gec >= PAR_ARALIK_MS) {
		g_par_giden = g_par_bekleyen;
		g_par_son_ms = simdi | 1;
		par_gonder(par_slider_den_seviye(g_par_giden));
		par_log(g_par_giden, par_slider_den_seviye(g_par_giden));
		return;
	}
	if (!g_par_t) {
		g_par_t = lv_timer_create(par_zamanlayici, PAR_ARALIK_MS - gec + 5, NULL);
		lv_timer_set_repeat_count(g_par_t, 1);
	}
}

static void slider_cb(lv_event_t *e)
{
	lv_event_code_t k = lv_event_get_code(e);
	int s = (int)lv_slider_get_value(g_slider);

	if (k == LV_EVENT_VALUE_CHANGED) {
		char b[16];

		snprintf(b, sizeof(b), "%%%d", s);
		yazi_if(g_par_yuzde, b);
		g_par_bekleyen = s;
		par_planla();
	} else if (k == LV_EVENT_RELEASED || k == LV_EVENT_PRESS_LOST) {
		g_par_bekleyen = s;
		par_planla();
	}
}

/* ---------------------------------------------------------------- tema uygulama */
static void tema_uygula(void);

static void tema_sec_cb(lv_event_t *e)
{
	int ti = (int)(intptr_t)lv_event_get_user_data(e);

	if (ti == g_ti)
		return;
	g_ti = ti;
	tema_yaz(ti);	/* yalniz degisince */
	tema_uygula();
}

static void kart_cb(lv_event_t *e)
{
	int i = (int)(intptr_t)lv_event_get_user_data(e);

	if (i == 2)
		panel_ac_kapa(1);	/* Ayarlar: hizli paneli ac */
	else
		toast_goster(i == 0 ? "Kablosuz ekran: yakında" : "Modem modu: yakında");
}

/* ---------------------------------------------------------------- simgeler (cizim ilkelleri) */
static void cizgi(lv_layer_t *ly, int32_t ox, int32_t oy, int x1, int y1, int x2, int y2, int w, uint32_t renk, int yuvarlak)
{
	lv_draw_line_dsc_t d;

	lv_draw_line_dsc_init(&d);
	d.p1.x = ox + x1; d.p1.y = oy + y1;
	d.p2.x = ox + x2; d.p2.y = oy + y2;
	d.width = w;
	d.color = lv_color_hex(renk);
	d.opa = LV_OPA_COVER;
	d.round_start = d.round_end = yuvarlak;
	lv_draw_line(ly, &d);
}

static void yay(lv_layer_t *ly, int32_t ox, int32_t oy, int cx, int cy, int r, int a0, int a1, int w, uint32_t renk)
{
	lv_draw_arc_dsc_t d;

	lv_draw_arc_dsc_init(&d);
	d.center.x = ox + cx; d.center.y = oy + cy;
	d.radius = (uint16_t)r;
	d.start_angle = a0; d.end_angle = a1;
	d.width = w;
	d.color = lv_color_hex(renk);
	d.opa = LV_OPA_COVER;
	d.rounded = 1;
	lv_draw_arc(ly, &d);
}

static void daire(lv_layer_t *ly, int32_t ox, int32_t oy, int cx, int cy, int r, int kalin, uint32_t renk)
{
	lv_draw_rect_dsc_t d;
	lv_area_t a;

	lv_draw_rect_dsc_init(&d);
	d.radius = LV_RADIUS_CIRCLE;
	if (kalin > 0) {
		d.bg_opa = LV_OPA_TRANSP;
		d.border_width = kalin;
		d.border_color = lv_color_hex(renk);
		d.border_opa = LV_OPA_COVER;
	} else {
		d.bg_opa = LV_OPA_COVER;
		d.bg_color = lv_color_hex(renk);
	}
	a.x1 = ox + cx - r; a.y1 = oy + cy - r; a.x2 = ox + cx + r - 1; a.y2 = oy + cy + r - 1;
	lv_draw_rect(ly, &d, &a);
}

static void simge_cizim(lv_event_t *e)
{
	lv_obj_t *o = lv_event_get_target_obj(e);
	lv_layer_t *ly = lv_event_get_layer(e);
	int tur = (int)(intptr_t)lv_event_get_user_data(e), i;
	uint32_t c = TM.simge;
	lv_area_t a;
	int32_t ox, oy;

	lv_obj_get_coords(o, &a);
	ox = a.x1; oy = a.y1;
	if (tur == 0) {	/* kablosuz ekran: ekran + dalgalar */
		cizgi(ly, ox, oy, 24, 40, 24, 62, 8, c, 1);
		cizgi(ly, ox, oy, 24, 36, 96, 36, 8, c, 1);
		cizgi(ly, ox, oy, 96, 36, 96, 86, 8, c, 1);
		cizgi(ly, ox, oy, 96, 86, 62, 86, 8, c, 1);
		daire(ly, ox, oy, 24, 86, 5, 0, c);
		yay(ly, ox, oy, 24, 86, 16, 270, 360, 7, c);
		yay(ly, ox, oy, 24, 86, 32, 270, 360, 7, c);
	} else if (tur == 1) {	/* modem: anten */
		daire(ly, ox, oy, 60, 36, 7, 0, c);
		yay(ly, ox, oy, 60, 36, 22, 320, 40, 7, c);
		yay(ly, ox, oy, 60, 36, 22, 140, 220, 7, c);
		yay(ly, ox, oy, 60, 36, 38, 320, 40, 7, c);
		yay(ly, ox, oy, 60, 36, 38, 140, 220, 7, c);
		cizgi(ly, ox, oy, 60, 48, 40, 98, 8, c, 1);
		cizgi(ly, ox, oy, 60, 48, 80, 98, 8, c, 1);
		cizgi(ly, ox, oy, 49, 80, 71, 80, 7, c, 1);
	} else {	/* ayarlar: disli */
		/* 8 dis, 45 derecelik adimlar; cos/sin x 1000 tablosu (libm gerekmesin) */
		static const int cs[8] = { 1000, 707, 0, -707, -1000, -707, 0, 707 };
		static const int sn[8] = { 0, 707, 1000, 707, 0, -707, -1000, -707 };

		for (i = 0; i < 8; i++)
			cizgi(ly, ox, oy, 60 + 26 * cs[i] / 1000, 60 + 26 * sn[i] / 1000, 60 + 43 * cs[i] / 1000,
			      60 + 43 * sn[i] / 1000, 15, c, 0);
		daire(ly, ox, oy, 60, 60, 34, 13, c);
	}
}

/* ---------------------------------------------------------------- nesne kurucular */
static lv_obj_t *kutu(lv_obj_t *ata, int w, int h, uint32_t renk, int yaricap)
{
	lv_obj_t *o = lv_obj_create(ata);

	lv_obj_set_size(o, w, h);
	lv_obj_set_style_bg_color(o, lv_color_hex(renk), 0);
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(o, yaricap, 0);
	lv_obj_set_style_border_width(o, 0, 0);
	lv_obj_set_style_pad_all(o, 0, 0);
	lv_obj_set_style_shadow_width(o, 0, 0);
	lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
	return o;
}

static lv_obj_t *etiket(lv_obj_t *ata, lv_font_t *f, uint32_t renk, const char *s)
{
	lv_obj_t *l = lv_label_create(ata);

	lv_obj_set_style_text_font(l, f, 0);
	lv_obj_set_style_text_color(l, lv_color_hex(renk), 0);
	lv_label_set_text(l, s);
	return l;
}

static void yazi_renk(lv_obj_t *o, uint32_t c)
{
	lv_obj_set_style_text_color(o, lv_color_hex(c), 0);
}

static void kart_kur(lv_obj_t *ata, struct kart *k, int i, const char *baslik, const char *alt, int yakinda)
{
	k->k = kutu(ata, KART_W, KART_H, 0x000000, 40);
	lv_obj_add_flag(k->k, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(k->k, kart_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
	k->chip = kutu(k->k, 120, 120, 0x000000, 32);
	lv_obj_align(k->chip, LV_ALIGN_LEFT_MID, 40, 0);
	k->simge = kutu(k->chip, 120, 120, 0x000000, 0);
	lv_obj_set_style_bg_opa(k->simge, LV_OPA_TRANSP, 0);
	lv_obj_center(k->simge);
	lv_obj_add_event_cb(k->simge, simge_cizim, LV_EVENT_DRAW_MAIN_END, (void *)(intptr_t)i);
	k->baslik = etiket(k->k, f_k46, 0, baslik);
	lv_obj_align(k->baslik, LV_ALIGN_TOP_LEFT, 200, 50);
	k->alt = etiket(k->k, f_32, 0, alt);
	lv_obj_align(k->alt, LV_ALIGN_TOP_LEFT, 200, 124);
	k->ok = etiket(k->k, f_k64, 0, "›");
	lv_obj_align(k->ok, LV_ALIGN_RIGHT_MID, -36, -6);
	if (yakinda) {
		k->pill = kutu(k->k, 150, 46, 0, 23);
		lv_obj_align(k->pill, LV_ALIGN_TOP_RIGHT, -96, 20);
		k->pill_et = etiket(k->pill, f_26, 0, "yakında");
		lv_obj_center(k->pill_et);
	}
}

static void arayuz_kur(void)
{
	static const char *ad[3] = { "Kablosuz ekran", "Modem modu", "Ayarlar" };
	static const char *alt[3] = { "Win+K ile yansıt", "SIM ile internet paylaş", "Parlaklık, Wi-Fi, sistem" };
	lv_obj_t *top = lv_layer_top(), *ust;
	int W = (int)lv_display_get_horizontal_resolution(g_disp), i;

	g_scr = lv_screen_active();
	lv_obj_set_style_bg_opa(g_scr, LV_OPA_COVER, 0);
	lv_obj_remove_flag(g_scr, LV_OBJ_FLAG_SCROLLABLE);

	/* ust cubuk: saat + Wi-Fi | sicaklik + gerilim + pil (centik x 440-640 bos) */
	ust = kutu(g_scr, W, UST_H, 0, 0);
	lv_obj_set_style_bg_opa(ust, LV_OPA_TRANSP, 0);
	lv_obj_set_pos(ust, 0, 0);
	lv_obj_add_flag(ust, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(ust, surukle_cb, LV_EVENT_ALL, NULL);
	g_saat = etiket(ust, f_k40, 0, "--:--");
	lv_obj_align(g_saat, LV_ALIGN_LEFT_MID, KENAR, 2);
	for (i = 0; i < 4; i++) {
		g_wbar[i] = kutu(ust, 11, 12 + i * 8, 0, 3);
		lv_obj_set_pos(g_wbar[i], 228 + i * 18, 80 - (12 + i * 8));
	}
	g_pil_uc = kutu(ust, 8, 22, 0, 3);
	lv_obj_align(g_pil_uc, LV_ALIGN_RIGHT_MID, -KENAR, 2);
	g_pil_govde = kutu(ust, 108, 50, 0, 12);
	lv_obj_set_style_border_width(g_pil_govde, 4, 0);
	lv_obj_align(g_pil_govde, LV_ALIGN_RIGHT_MID, -KENAR - 8, 2);
	g_pil_dolgu = kutu(g_pil_govde, 100, 42, 0, 7);
	lv_obj_set_pos(g_pil_dolgu, 0, 0);
	g_simsek = etiket(g_pil_govde, f_k26, 0xFACC15, "⚡");
	lv_obj_align(g_simsek, LV_ALIGN_LEFT_MID, 6, 0);
	lv_obj_add_flag(g_simsek, LV_OBJ_FLAG_HIDDEN);
	g_pil_et = etiket(g_pil_govde, f_k26, 0xFFFFFF, "%--");
	lv_obj_center(g_pil_et);
	g_pil_yazi = etiket(ust, f_28, 0, "");
	lv_obj_align(g_pil_yazi, LV_ALIGN_RIGHT_MID, -KENAR - 8 - 108 - 16, 2);

	/* baslik + tarih */
	g_baslik = etiket(g_scr, f_k64, 0, "Kara Kutu");
	lv_obj_set_pos(g_baslik, KENAR, 190);
	g_tarih = etiket(g_scr, f_34, 0, "");
	lv_obj_set_pos(g_tarih, KENAR, 280);

	/* uc kart */
	for (i = 0; i < 3; i++) {
		kart_kur(g_scr, &g_kart[i], i, ad[i], alt[i], i < 2);
		lv_obj_set_pos(g_kart[i].k, KENAR, 400 + i * (KART_H + 32));
	}

	/* durum seridi */
	g_serit = kutu(g_scr, KART_W, 84, 0, 42);
	lv_obj_set_pos(g_serit, KENAR, 2312 - KENAR - 84 - 20);
	g_serit_et = etiket(g_serit, f_30, 0, "");
	lv_obj_center(g_serit_et);

	/* iletisi */
	g_toast = kutu(g_scr, W - 240, 110, 0, 55);
	lv_obj_set_pos(g_toast, 120, 2312 - KENAR - 84 - 20 - 150);
	g_toast_et = etiket(g_toast, f_34, 0xFFFFFF, "");
	lv_obj_center(g_toast_et);
	lv_obj_add_flag(g_toast, LV_OBJ_FLAG_HIDDEN);

	/* hizli panel: ust katmanda, yukaridan cekilir */
	g_panel = kutu(top, W, PANEL_H, 0, 48);
	lv_obj_set_pos(g_panel, 0, -PANEL_H);
	lv_obj_add_flag(g_panel, LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_panel, surukle_cb, LV_EVENT_ALL, NULL);
	g_par_et = etiket(g_panel, f_k46, 0, "Parlaklık");
	lv_obj_set_pos(g_par_et, KENAR, 150);
	g_par_yuzde = etiket(g_panel, f_46, 0, "%50");
	lv_obj_align(g_par_yuzde, LV_ALIGN_TOP_RIGHT, -KENAR, 150);
	g_slider = lv_slider_create(g_panel);
	lv_obj_set_size(g_slider, W - 2 * KENAR - 40, 36);
	lv_slider_set_range(g_slider, 0, KK_PAR_ADIM);
	lv_slider_set_value(g_slider, 50, LV_ANIM_OFF);
	lv_obj_align(g_slider, LV_ALIGN_TOP_MID, 0, 262);
	lv_obj_set_style_pad_all(g_slider, 16, LV_PART_KNOB);
	lv_obj_add_event_cb(g_slider, slider_cb, LV_EVENT_ALL, NULL);
	g_tema_et = etiket(g_panel, f_k46, 0, "Tema");
	lv_obj_set_pos(g_tema_et, KENAR, 360);
	for (i = 0; i < 2; i++) {
		g_seg[i] = kutu(g_panel, (KART_W - 32) / 2, 110, 0, 36);
		lv_obj_add_flag(g_seg[i], LV_OBJ_FLAG_CLICKABLE);
		lv_obj_set_pos(g_seg[i], KENAR + i * ((KART_W - 32) / 2 + 32), 440);
		lv_obj_add_event_cb(g_seg[i], tema_sec_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		g_seg_et[i] = etiket(g_seg[i], f_k46, 0, i ? "Renkli" : "Koyu");
		lv_obj_center(g_seg_et[i]);
	}
	g_wifi_et = etiket(g_panel, f_46, 0, "Wi-Fi");
	lv_obj_set_pos(g_wifi_et, KENAR, 600);
	g_tut = kutu(g_panel, 180, 14, 0, 7);
	lv_obj_align(g_tut, LV_ALIGN_BOTTOM_MID, 0, -36);
}

static void cubuk_boya(void)
{
	int soluk, n = cubuk_sayisi(&g_w, &soluk), i;

	for (i = 0; i < 4; i++)
		lv_obj_set_style_bg_color(g_wbar[i], lv_color_hex(i < n ? (soluk ? TM.soluk : TM.vurgu) : TM.pasif), 0);
}

static void pil_boya(void)
{
	int y = g_p.yuzde, w;
	uint32_t c = y < 15 ? 0xC0392B : (y < 30 ? 0xB7791F : 0x1F9D6B);

	lv_obj_set_style_bg_color(g_pil_dolgu, lv_color_hex(c), 0);
	w = g_p.var ? (100 * y) / 100 : 0;
	if (w < 8 && g_p.var) w = 8;
	lv_obj_set_width(g_pil_dolgu, w);
}

static void tema_uygula(void)
{
	const struct tema *t = &TM;
	int i;
	uint32_t bar = t->pasif;

	lv_obj_set_style_bg_color(g_scr, lv_color_hex(t->zemin), 0);
	yazi_renk(g_saat, t->sayfa_metin);
	yazi_renk(g_pil_yazi, t->sayfa_alt);
	yazi_renk(g_baslik, t->sayfa_metin);
	yazi_renk(g_tarih, t->sayfa_alt);
	lv_obj_set_style_border_color(g_pil_govde, lv_color_hex(t->sayfa_alt), 0);
	lv_obj_set_style_bg_color(g_pil_govde, lv_color_hex(bar), 0);
	lv_obj_set_style_bg_color(g_pil_uc, lv_color_hex(t->sayfa_alt), 0);
	for (i = 0; i < 3; i++) {
		struct kart *k = &g_kart[i];

		lv_obj_set_style_bg_color(k->k, lv_color_hex(t->kart[i]), 0);
		lv_obj_set_style_bg_color(k->k, lv_color_hex(t->kart_bas[i]), LV_STATE_PRESSED);
		lv_obj_set_style_border_width(k->k, t->kenar_w, 0);
		lv_obj_set_style_border_color(k->k, lv_color_hex(t->kenar), 0);
		lv_obj_set_style_bg_opa(k->chip, t->chip_var ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
		lv_obj_set_style_bg_color(k->chip, lv_color_hex(t->chip[i]), 0);
		yazi_renk(k->baslik, t->baslik_k);
		yazi_renk(k->alt, t->alt_k);
		yazi_renk(k->ok, t->alt_k);
		if (k->pill) {
			lv_obj_set_style_bg_color(k->pill, lv_color_hex(t->pill_bg), 0);
			yazi_renk(k->pill_et, t->pill_tx);
		}
		lv_obj_invalidate(k->simge);
	}
	lv_obj_set_style_bg_color(g_serit, lv_color_hex(t->serit_bg), 0);
	yazi_renk(g_serit_et, t->sayfa_alt);
	lv_obj_set_style_bg_color(g_toast, lv_color_hex(t->toast_bg), 0);
	lv_obj_set_style_bg_color(g_panel, lv_color_hex(t->panel), 0);
	lv_obj_set_style_border_width(g_panel, 2, 0);
	lv_obj_set_style_border_color(g_panel, lv_color_hex(t->panel_kenar), 0);
	yazi_renk(g_par_et, t->sayfa_metin);
	yazi_renk(g_par_yuzde, t->sayfa_alt);
	yazi_renk(g_tema_et, t->sayfa_metin);
	yazi_renk(g_wifi_et, t->sayfa_metin);
	lv_obj_set_style_bg_color(g_slider, lv_color_hex(t->pasif), LV_PART_MAIN);
	lv_obj_set_style_bg_color(g_slider, lv_color_hex(t->vurgu), LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(g_slider, lv_color_hex(t->sayfa_metin), LV_PART_KNOB);
	lv_obj_set_style_bg_opa(g_slider, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_bg_color(g_tut, lv_color_hex(t->pasif), 0);
	for (i = 0; i < 2; i++) {
		int acik = i == g_ti;

		lv_obj_set_style_bg_color(g_seg[i], lv_color_hex(acik ? t->vurgu : t->seg_kapali), 0);
		yazi_renk(g_seg_et[i], acik ? t->seg_acik_tx : t->sayfa_metin);
	}
	cubuk_boya();
	pil_boya();
	lv_obj_invalidate(g_scr);
	lv_obj_invalidate(lv_layer_top());
}

/* ---------------------------------------------------------------- veri -> arayuz */
static void sensor_yenile(int pil_de)
{
	char b[160], u[48];
	int c;

	wifi_oku(&g_w);
	cubuk_boya();
	if (g_w.bagli && g_w.dbm_var)
		snprintf(b, sizeof(b), "Wi-Fi: bağlı · −%d dBm", -g_w.dbm);
	else
		snprintf(b, sizeof(b), "Wi-Fi: %s", g_w.bagli ? "bağlı" : "bağlı değil");
	yazi_if(g_wifi_et, b);

	if (pil_de) {
		pil_oku(&g_p);
		g_cpu = islemci_sicaklik();
		if (g_p.var) {
			char s[48];

			if (g_p.c_var)
				snprintf(s, sizeof(s), "%s%d,%d °C · %d,%02d V", g_p.c10 < 0 ? "−" : "", abs(g_p.c10) / 10,
					 abs(g_p.c10) % 10, g_p.mv / 1000, (g_p.mv % 1000) / 10);
			else
				snprintf(s, sizeof(s), "%d,%02d V", g_p.mv / 1000, (g_p.mv % 1000) / 10);
			yazi_if(g_pil_yazi, s);
			snprintf(s, sizeof(s), "%%%d", g_p.yuzde);
			yazi_if(g_pil_et, s);
		} else {
			yazi_if(g_pil_yazi, "");
			yazi_if(g_pil_et, "%—");
		}
		if (g_p.sarj && g_p.var) {
			lv_obj_remove_flag(g_simsek, LV_OBJ_FLAG_HIDDEN);
			lv_obj_align(g_pil_et, LV_ALIGN_RIGHT_MID, -8, 0);
		} else {
			lv_obj_add_flag(g_simsek, LV_OBJ_FLAG_HIDDEN);
			lv_obj_align(g_pil_et, LV_ALIGN_CENTER, 0, 0);
		}
		pil_boya();
	}
	uptime_yazi(uptime_sn(), u, sizeof(u));
	c = g_cpu;
	if (g_w.bagli && g_w.dbm_var)
		snprintf(b, sizeof(b), "Çalışma %s · Wi-Fi −%d dBm · İşlemci ", u, -g_w.dbm);
	else
		snprintf(b, sizeof(b), "Çalışma %s · Wi-Fi %s · İşlemci ", u, g_w.bagli ? "bağlı" : "yok");
	if (c > -1000)
		snprintf(b + strlen(b), sizeof(b) - strlen(b), "%d °C", c);
	else
		snprintf(b + strlen(b), sizeof(b) - strlen(b), "—");
	yazi_if(g_serit_et, b);
}

/* ---------------------------------------------------------------- bekci bagi */
static long g_son_yaz = -1000;

static void uyanik_yaz(void)
{
	const char *rd = yol("KK_RUN", "/run/kk-idle");
	char gecici[300], hedef[300], b[32];
	long simdi = uptime_sn();
	int fd, n;

	if (!g_son_girdi || mono_ms() - (g_son_girdi & ~1u) > GIRDI_PENCERE_MS || simdi - g_son_yaz < YAZ_ARALIK_SN)
		return;
	snprintf(gecici, sizeof(gecici), "%s/uyanik-tut.tmp", rd);
	snprintf(hedef, sizeof(hedef), "%s/uyanik-tut", rd);
	fd = open(gecici, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return;	/* dizin yoksa (bekci kurulu degil) sessizce gec */
	n = snprintf(b, sizeof(b), "%ld\n", simdi + UYANIK_EK_SN);
	if (write(fd, b, (size_t)n) == n) {
		close(fd);
		if (rename(gecici, hedef) == 0)
			g_son_yaz = simdi;
		return;
	}
	close(fd);
	unlink(gecici);
}

static void uyanik_sil(void)
{
	char hedef[300];

	snprintf(hedef, sizeof(hedef), "%s/uyanik-tut", yol("KK_RUN", "/run/kk-idle"));
	unlink(hedef);
}

/* ---------------------------------------------------------------- 1 sn'lik is */
static int g_dk = -1;
static long g_son_sensor, g_son_pil;
static unsigned g_tur;

static void tik_cb(lv_timer_t *t)
{
	time_t zt = time(NULL);
	char saat[16], tarih[64];
	int ask = drm_askida(), bl = parlak_oku();
	int pasif = ask || bl == 0;
	long up = uptime_sn();
	int dk;

	(void)t;
	if (pasif != g_pasif) {
		g_pasif = pasif;
		lv_display_enable_invalidation(g_disp, !pasif);
		if (!pasif) {	/* uyanis: her seyi yeniden ciz, olcumleri tazele */
			lv_obj_invalidate(lv_screen_active());
			lv_obj_invalidate(lv_layer_top());
			g_dk = -1;
			g_son_sensor = 0;
		}
	}
	/* girdi taramasi: isik varken 2 sn'de bir, kapaliyken 10 sn'de bir */
	if (++g_tur % (pasif ? 10 : 2) == 0)
		girdi_tara();
	if (pasif)
		return;	/* isik kapali / askida: cizim, etiket ve sensor yok */
	zaman_yaz(zt, saat, sizeof(saat), tarih, sizeof(tarih));
	dk = (int)((zt / 60) & 0x7fffffff);
	if (dk != g_dk) {
		g_dk = dk;
		yazi_if(g_saat, saat);
		yazi_if(g_tarih, tarih);
	}
	if (up - g_son_sensor >= (g_panel_y > -PANEL_H ? 5 : 30)) {
		int pil_de = up - g_son_pil >= 30 || !g_son_pil;

		g_son_sensor = up;
		if (pil_de)
			g_son_pil = up;
		sensor_yenile(pil_de);
	}
	uyanik_yaz();
}

/* ---------------------------------------------------------------- birim sinamasi (--dene) */
static int g_dn, g_dh;

#define DENE(kosul, ad) do { g_dn++; if (!(kosul)) { g_dh++; printf("HATA: %s\n", ad); } } while (0)

static int dene(void)
{
	static const uint32_t k_tr[] = { 0xE7, 0x11F, 0x131, 0x130, 0xF6, 0x15F, 0xFC, 0xC7, 0x11E, 0xD6, 0x15E, 0xDC, 0x2212, 0x203A, 0xB7, 0xB0, 0x26A1 };
	int dbm = 0, soluk, i, v, onceki = -1;
	struct wifi w;
	struct pil p;
	char s[64], t[96], u[32];
	lv_font_t *fl[2] = { f_30, f_k30 };
	lv_font_glyph_dsc_t g;

	/* Wi-Fi ayristirma + cubuk */
	DENE(wifi_ayrisitir(" wlan0: 0000   70.  -52.  -256        0      0      0      0      0        0\n", &dbm) && dbm == -52,
	     "wireless: -52.");
	DENE(wifi_ayrisitir("Inter-| sta-|\n face | tus |\n  wlan0: 0000   70   -52   -256   0\n", &dbm) && dbm == -52,
	     "wireless: noktasiz");
	DENE(wifi_ayrisitir("  wlan0: 0000   40.  204.  -256   0\n", &dbm) && dbm == -52, "wireless: isaretsiz 204");
	DENE(!wifi_ayrisitir("  wlan0: 0000   40.  0.  -256   0\n", &dbm), "wireless: seviye 0 = yok");
	DENE(!wifi_ayrisitir("Inter-| sta-|\n face | tus |\n", &dbm), "wireless: wlan0 satiri yok");
	DENE(!wifi_ayrisitir("  wlan1: 0000   40.  -50.  -256   0\n", &dbm), "wireless: baska arayuz");
	w.bagli = 1; w.dbm_var = 1;
	w.dbm = -48; DENE(cubuk_sayisi(&w, &soluk) == 4 && !soluk, "cubuk -48");
	w.dbm = -55; DENE(cubuk_sayisi(&w, &soluk) == 4, "cubuk -55");
	w.dbm = -56; DENE(cubuk_sayisi(&w, &soluk) == 3, "cubuk -56");
	w.dbm = -65; DENE(cubuk_sayisi(&w, &soluk) == 3, "cubuk -65");
	w.dbm = -66; DENE(cubuk_sayisi(&w, &soluk) == 2, "cubuk -66");
	w.dbm = -75; DENE(cubuk_sayisi(&w, &soluk) == 2, "cubuk -75");
	w.dbm = -76; DENE(cubuk_sayisi(&w, &soluk) == 1, "cubuk -76");
	w.dbm_var = 0; DENE(cubuk_sayisi(&w, &soluk) == 4 && soluk, "cubuk: bagli, seviye yok");
	w.bagli = 0; DENE(cubuk_sayisi(&w, &soluk) == 0, "cubuk: bagli degil");

	/* pil */
	DENE(pil_yuzde(3200) == 0 && pil_yuzde(3000) == 0, "pil %0");
	DENE(pil_yuzde(4349) == 100 && pil_yuzde(4500) == 100, "pil %100");
	DENE(pil_yuzde(3844) == 50 && pil_yuzde(3918) == 60, "pil dugum");
	DENE(pil_yuzde(3941) == 62, "pil 3941 -> 62");
	DENE(pil_yuzde(3856) == 52 && pil_yuzde(3860) == 53, "pil ara");
	pil_ayrisitir("durum=BEKLE dolduruyor=0 vbat=3941 ibat=0 pil=24992 ocv=3941 CHG_EN=0 wdt=1", &p);
	DENE(p.var && p.mv == 3941 && p.yuzde == 62 && !p.sarj && p.c_var && p.c10 == 250, "sarj durum: BEKLE");
	pil_ayrisitir("durum=SARJ dolduruyor=1 vbat=3700 ibat=800 pil=31250 ocv=-1 CHG_EN=1", &p);
	DENE(p.var && p.sarj && p.yuzde == pil_yuzde(3700) && p.c10 == 313, "sarj durum: SARJ, ocv -1 -> vbat");
	pil_ayrisitir("durum=BEKLE vbat=3800 pil=20000 ocv=3801 CHG_EN=1", &p);
	DENE(p.sarj && p.yuzde == 40, "CHG_EN=1 -> sarj");
	pil_ayrisitir("durum=BEKLE", &p);
	DENE(!p.var, "sarj durum: veri yok");

	/* saat / tarih (TZ yalniz kabukta; UTC 2026-12-19 23:30 = 02:30 20 Aralik, Pazar) */
	setenv("TZ", "UTC", 1);
	tzset();
	tz_kur(0);
	zaman_yaz((time_t)1797723000, s, sizeof(s), t, sizeof(t));
	DENE(!strcmp(s, "02:30") && !strcmp(t, "20 Aralık Pazar"), "saat: sabit +03");
	setenv("TZ", "UTC", 1);
	tzset();
	tz_kur(1);
	zaman_yaz((time_t)1797723000, s, sizeof(s), t, sizeof(t));
	DENE(!strcmp(s, "02:30") && !strcmp(t, "20 Aralık Pazar"), "saat: zoneinfo ya da +03");
	zaman_yaz((time_t)1798761600 /* 2027-01-01 00:00 UTC = 03:00 */, s, sizeof(s), t, sizeof(t));
	DENE(!strcmp(s, "03:00") && !strcmp(t, "1 Ocak Cuma"), "tarih: 1 Ocak");
	uptime_yazi(3 * 86400 + 4 * 3600 + 120, u, sizeof(u));
	DENE(!strcmp(u, "3 g 4 sa"), "uptime gun");
	uptime_yazi(4 * 3600 + 12 * 60, u, sizeof(u));
	DENE(!strcmp(u, "4 sa 12 dk"), "uptime saat");
	uptime_yazi(540, u, sizeof(u));
	DENE(!strcmp(u, "9 dk"), "uptime dakika");

	/* parlaklik tablosu */
	for (v = 0; v <= KK_PAR_ADIM; v++) {
		int sv = par_slider_den_seviye(v);

		DENE(sv >= 1 && sv <= PARLAK_MAX, "tablo: seviye araliginda");
		DENE(sv >= onceki, "tablo: tekdüze");
		onceki = sv;
		DENE(kk_par_kod[v] >= KK_KOD_ALT && kk_par_kod[v] <= KK_KOD_TAVAN, "tablo: kod araliginda");
		/* ters yon: ayni seviyeyi veren kaydirici konumlarindan biri (alt uc yassi) */
		DENE(abs(par_slider_den_seviye(par_seviye_den_slider(sv)) - sv) <= 1 || abs(par_seviye_den_slider(sv) - v) <= 3, "tablo: ters yon");
	}
	DENE(par_slider_den_seviye(0) == kk_kod_seviye[KK_KOD_ALT], "tablo: alt = map[KOD_ALT]");
	DENE(par_slider_den_seviye(KK_PAR_ADIM) == kk_kod_seviye[KK_KOD_TAVAN], "tablo: ust = map[tavan]");
	DENE(par_kod_den_seviye(7020) == KK_KOD_TAVAN && par_kod_den_seviye(1) == 0, "kod: sinirlar");
	printf("parlak: 881 -> slider %d; slider 50 -> seviye %d; slider 0 -> %d; 100 -> %d\n", par_seviye_den_slider(881),
	       par_slider_den_seviye(50), par_slider_den_seviye(0), par_slider_den_seviye(100));

	/* Turkce glifler (normal + kalin yazi tipi) */
	for (v = 0; v < 2; v++)
		for (i = 0; i < (int)(sizeof(k_tr) / sizeof(k_tr[0])); i++)
			DENE(lv_font_get_glyph_dsc(fl[v], &g, k_tr[i], 0), "glif");
	printf("kk-kabuk --dene: %d denetim, %d hata\n", g_dn, g_dh);
	return g_dh ? 1 : 0;
}

/* ---------------------------------------------------------------- ana */
int main(int argc, char **argv)
{
	int konsol = 1, i, dene_modu = 0;
	long sure = 0, bitis = 0;
	uint8_t *tampon;
	size_t tboy;
	struct sigaction sa;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--konsol-yok")) konsol = 0;
		else if (!strcmp(argv[i], "--konsol-metin")) { konsol_mod(KD_TEXT); return 0; }
		else if (!strcmp(argv[i], "--dene")) dene_modu = 1;
		else if (!strcmp(argv[i], "--sure") && i + 1 < argc) sure = strtol(argv[++i], NULL, 10);
		else { fprintf(stderr, "kullanim: kk-kabuk [--konsol-yok] [--sure SN] | --konsol-metin | --dene\n"); return 2; }
	}
	if (getenv("KK_FB_SINAMA"))
		konsol = 0;
	tz_kur(1);	/* saat yalniz kabukta Istanbul; sistem/kayit UTC kalir */
	if (!dene_modu && fb_ac() < 0)
		return 1;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = sinyal;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	lv_init();
	lv_tick_set_cb(tick_cb);
	g_disp = lv_display_create(dene_modu ? 1080 : (int32_t)g_fb.w, dene_modu ? 2312 : (int32_t)g_fb.h);
	lv_display_set_color_format(g_disp, LV_COLOR_FORMAT_XRGB8888);
	tboy = (size_t)1080 * 200 * 4;	/* 200 satirlik seritler */
	if (!dene_modu)
		tboy = (size_t)g_fb.w * 200 * 4;
	tampon = aligned_alloc(64, (tboy + 63) & ~(size_t)63);
	if (!tampon)
		return 1;
	lv_display_set_buffers(g_disp, tampon, NULL, (uint32_t)tboy, LV_DISPLAY_RENDER_MODE_PARTIAL);
	lv_display_set_flush_cb(g_disp, flush_cb);

	f_26 = lv_tiny_ttf_create_data(yazi_ttf, yazi_ttf_len, 26);
	f_28 = lv_tiny_ttf_create_data(yazi_ttf, yazi_ttf_len, 28);
	f_30 = lv_tiny_ttf_create_data(yazi_ttf, yazi_ttf_len, 30);
	f_32 = lv_tiny_ttf_create_data(yazi_ttf, yazi_ttf_len, 32);
	f_34 = lv_tiny_ttf_create_data(yazi_ttf, yazi_ttf_len, 34);
	f_46 = lv_tiny_ttf_create_data(yazi_ttf, yazi_ttf_len, 46);
	f_k26 = lv_tiny_ttf_create_data(kalin_ttf, kalin_ttf_len, 26);
	f_k30 = lv_tiny_ttf_create_data(kalin_ttf, kalin_ttf_len, 30);
	f_k40 = lv_tiny_ttf_create_data(kalin_ttf, kalin_ttf_len, 40);
	f_k46 = lv_tiny_ttf_create_data(kalin_ttf, kalin_ttf_len, 46);
	f_k64 = lv_tiny_ttf_create_data(kalin_ttf, kalin_ttf_len, 64);
	if (!f_26 || !f_28 || !f_30 || !f_32 || !f_34 || !f_46 || !f_k26 || !f_k30 || !f_k40 || !f_k46 || !f_k64)
		return 1;
	if (dene_modu)
		return dene();
	lv_display_set_theme(g_disp, lv_theme_default_init(g_disp, lv_palette_main(LV_PALETTE_BLUE),
							    lv_palette_main(LV_PALETTE_RED), true, f_46));

	g_indev = lv_indev_create();
	lv_indev_set_type(g_indev, LV_INDEV_TYPE_POINTER);
	lv_indev_set_read_cb(g_indev, indev_read_cb);
	lv_timer_set_period(lv_indev_get_read_timer(g_indev), 60000);

	g_ti = tema_oku();
	arayuz_kur();
	tema_uygula();
	g_pasif = drm_askida() || parlak_oku() == 0;
	if (g_pasif)
		lv_display_enable_invalidation(g_disp, false);
	girdi_tara();
	lv_timer_create(tik_cb, 1000, NULL);
	tik_cb(NULL);	/* ilk degerler */

	if (konsol)
		konsol_mod(KD_GRAPHICS);
	if (sure > 0)
		bitis = (long)(mono_ms() / 1000) + sure;

	while (!g_dur) {
		struct pollfd pf[MAXG];
		int n = 0, ms, gelen = 0;
		uint32_t gec = lv_timer_handler();

		ms = (gec == LV_NO_TIMER_READY || gec > 1000) ? 1000 : (int)gec;
		for (i = 0; i < g_ng; i++)
			if (g_g[i].fd >= 0) { pf[n].fd = g_g[i].fd; pf[n].events = POLLIN; pf[n].revents = 0; n++; }
		if (poll(pf, (nfds_t)n, ms) > 0)
			for (i = 0; i < n; i++)
				if (pf[i].revents & (POLLIN | POLLERR | POLLHUP))
					gelen = 1;
		if (gelen)
			lv_timer_ready(lv_indev_get_read_timer(g_indev));
		if (bitis && (long)(mono_ms() / 1000) >= bitis)
			break;
	}

	uyanik_sil();
	if (konsol)
		konsol_mod(KD_TEXT);
	if (g_tty >= 0)
		close(g_tty);
	return 0;
}
