// SPDX-License-Identifier: GPL-2.0
/*
 * kk-kabuk: Kara Kutu arayuz kabugu (LVGL v9.2.2, fbdev + evdev).
 *
 *  - Ekran: /dev/fb0 mmap (XRGB8888); FBIOBLANK / DPMS / DRM master YOK. Yalniz okuma ioctl'leri.
 *  - Konsol: /dev/tty0 (etkin VT) imlec kapali + KDSETMODE KD_GRAPHICS (cikista KD_TEXT + imlec acik); --konsol-yok ile kapatilir.
 *  - Girdi: "kk-nvt-dokun" ve "kk-dokun-taklit" evdev (MT-B, ilk yuva), 2 sn'de bir yeniden taranir.
 *    Arka isik kapaliyken (brightness == 0) baslayan dokunus, tum parmaklar kalkana kadar yutulur.
 *  - Bekci: /run/kk-idle/uyanik-tut ilk satir = bitis (uptime sn) = simdi + 120; yalniz son girdiden
 *    beri <= 60 sn ise, 30 sn'de bir. Ekrani acmaz, DPMS'e dokunmaz.
 *  - Arka isik: kabuk YAZMAZ. Parlaklik istegi /run/kk-idle/olay FIFO'suna input_event (EV_MSC/MSC_RAW)
 *    olarak gonderilir; uygulamak bekcinin isi.
 *  - Isik kapali (brightness == 0) ya da kirin710-drm askida=1 iken cizim yapilmaz.
 *  - Sayfalar (G123): ust cubugun sag grubu / Ayarlar > Pil -> pil sayfasi; Ayarlar karti -> ayarlar sayfasi.
 *    Pil sayfasi yalniz okur (sarj/ dizini sysfs, onbellekli); tek yazma yolu: onayli sarj kipi (sarj/kip + kalici dosya).
 *    Parlaklik kalici: surukleme bittikten 5 sn sonra tek yazma (yalniz degisince).
 * Kullanim: kk-kabuk [--konsol-yok] [--sure SN]  |  kk-kabuk --konsol-metin  |  kk-kabuk --dene
 * Sinama icin ortam: KK_FB KK_FB_SINAMA=1 KK_GIRDI=yol[:yol] KK_BL KK_DRM_DURUM KK_SARJ(dizin) KK_SENSOR
 *                    KK_WIRELESS KK_OPERSTATE KK_RUN KK_TEMA KK_SINAMA_LOG KK_SARJ_KIP KK_PARLAK_DOSYA
 *                    KK_KABUK_KOK (usb: sysfs/configfs/var/run koku) KK_KABUK_USB_KIP (arac yolu)
 *                    KK_MAKRO_CONF (/etc/kk-makro.conf) KK_HID_ARAC (/usr/local/bin/kk-hid)
 *                    KK_HID_ANAHTAR (/run/kk-hid/gonderim-acik)
 *                    KK_TTY (konsol aygiti) KK_GUNLUK (/run/kk-gunluk) KK_SDIO_DURUM (/run/kk-wifi/sdio-durum)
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
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/wait.h>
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
#define KABUK_SURUM "G131-8"
#define KAP_VARSAYILAN 3291	/* mAh (FCC); sarj/kapasite_mah yoksa */
#define NOMINAL_MV 3850	/* kalan enerji = kalan_mah x ~3,85 V */
#define SAYFA_ARALIK_SN 4	/* sayfa acikken sensor/pil okumasi (<= 5 sn) */
#define PAR_KALICI_MS 5000	/* surukleme bittikten sonra tek yazma */
#define KIP_ONAY_MS 10000
#define TIK_AKTIF_MS 1000	/* isik varken zamanlayici */
#define TIK_PASIF_MS 250	/* karanlikta: uyanisi hizli yakala (uyanis gecikmesi <= 250 ms) */
#define BIL_Y 366		/* bildirim satiri: tarih (~350) ile kartlar arasi */
#define BIL_H 72
#define UYARI_RENK 0xFBBF24	/* uyari: kehribar (durum cubugu "!" ve Sistem uyari karti) */
#define PIN_MIN 4
#define PIN_MAX 8
#define KILIT_HAK 5	/* ardisik yanlis PIN */
#define KILIT_BEKLEME_MS 30000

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

/* konsol_mod sonuc dallari (masa sinamasi --dene hangi dalin calistigini denetler) */
enum { KONSOL_TAMAM = 0, KONSOL_ATLA = 1, KONSOL_ACILMADI = 2, KONSOL_IOCTL = 3 };
static int g_kd_sahte, g_kd_son = -1;	/* yalniz --dene: KDSETMODE yerine sahte cagri (gercek tty yok) */

static int kd_ayarla(int fd, int mod)
{
	if (g_kd_sahte) {
		g_kd_son = mod;
		return 0;
	}
	return ioctl(fd, KDSETMODE, mod);
}

/* mod = KD_GRAPHICS: imlec kapat (\033[?25l) + grafik kip; KD_TEXT: metin kip + imlec ac (\033[?25h).
 * KD_GRAPHICS tek basina fbcon'u susturur (fbcon_is_inactive: vc_mode != KD_TEXT -> putcs/cursor cizmez);
 * imlec kodu yalniz ioctl'den once gecen kisa pencereyi kapatir ve zararsizdir. Basarisizlikta tek satir log, kabuk surer. */
static int konsol_mod(int mod)
{
	const char *yl = yol("KK_TTY", "/dev/tty0");
	int fd, r;

	if (getenv("KK_FB_SINAMA") && !getenv("KK_TTY"))	/* masa: gercek tty yok */
		return KONSOL_ATLA;
	fd = open(yl, O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "kk-kabuk: konsol: %s acilamadi: %s (konsol kipi degismedi)\n", yl, strerror(errno));
		return KONSOL_ACILMADI;
	}
	if (mod == KD_GRAPHICS && write(fd, "\033[?25l", 6) < 0) {
		/* imlec kodu yazilamadi: onemsiz, grafik kip yine denenir */
	}
	r = kd_ayarla(fd, mod);
	if (r < 0)
		fprintf(stderr, "kk-kabuk: konsol: KDSETMODE %s: %s (kabuk surer)\n", mod == KD_GRAPHICS ? "KD_GRAPHICS" : "KD_TEXT",
			strerror(errno));
	if (mod == KD_TEXT && write(fd, "\033[?25h", 6) < 0) {
		/* onemsiz */
	}
	if (r == 0 && mod == KD_GRAPHICS && g_tty < 0) {
		g_tty = fd;	/* acik kalir; surec olunce bile KD_GRAPHICS kalir -> --konsol-metin */
		return KONSOL_TAMAM;
	}
	close(fd);
	return r < 0 ? KONSOL_IOCTL : KONSOL_TAMAM;
}

/* G125: konsol grafik kipte mi? KD_TEXT'e dusmusse (baska bir surec / VT sifirlamasi) geri al; 1 = duzeltildi.
 * fbcon KD_TEXT'te fb'ye konsol yazisi cizer; uyanista "yazi ekrani" gorunmesinin tek kabuk-tarafi sebebi budur. */
static int konsol_denetle(void)
{
	int m = KD_GRAPHICS;

	if (g_tty < 0)
		return 0;
	if (ioctl(g_tty, KDGETMODE, &m) == 0 && m == KD_GRAPHICS)
		return 0;
	if (ioctl(g_tty, KDSETMODE, KD_GRAPHICS) < 0)
		return 0;
	fprintf(stderr, "kk-kabuk: konsol KD_TEXT idi, grafik kipe geri alindi\n");
	return 1;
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

/* G125: karanlik gecisleri. Karanlikta fb siyaha boyanir (eski kare / konsol yazisi uyanista gorunmesin, kilit
 * ekraninda onceki sayfa sizmasin); uyanista seyrek bir tarama (her 23. satir, her 4. piksel; ~27 bin okuma),
 * fb'ye karanlikta baska birinin yazdigini (konsol yazisi) gosterir ve gunluge yazilir. */
static void fb_siyah(void)
{
	if (g_fb.p && g_fb.boy)
		memset(g_fb.p, 0, g_fb.boy);
}

static int fb_siyah_degil(void)
{
	uint32_t r, c;

	if (!g_fb.p || !g_fb.w || !g_fb.h)
		return 0;
	for (r = 3; r < g_fb.h; r += 23)
		for (c = 0; c < g_fb.w; c += 4) {
			size_t off = (size_t)(r + g_fb.yoff) * g_fb.satir + (size_t)(c + g_fb.xoff) * 4;

			if (off + 4 <= g_fb.boy && (*(volatile uint32_t *)(g_fb.p + off) & 0x00ffffff))
				return 1;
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
/* /run/kk-wifi/sdio-durum (tek satir): "kip=2 dustu=0 sayi=0"; dustu=1 -> SDIO guvenli kip (yavas) */
struct sdio_d { int var, kip, dustu, sayi; };
struct wifi { int bagli, dbm_var, dbm; int yas_var, yas_sn; struct sdio_d sdio; };	/* yas: dBm ornegi yasi (sn); yas_var=0 -> olcum yok */
struct pil {
	int var, mv, ocv, yuzde, sarj, c_var, c10;	/* c10: onda bir derece */
	int kest;			/* 1: yuzde OCV tablosundan kestirim (sarj/yuzde yok ya da henuz -1) */
	int ibat_var, ibat;		/* mA; + = pilden cekiliyor, - = sarj */
	int kalan_var, kalan_mah, kap_mah;
	int kip;			/* 0 yok (sarj/kip yok), 1 sunucu, 2 mobil */
};

/* dustu zorunlu (0/1); kip ve sayi yoksa -1 / 0. Bozuk ya da eksik -> var=0 (uyari yok). */
static int sdio_ayrisitir(const char *b, struct sdio_d *d)
{
	char v[16], *e;
	long x;

	memset(d, 0, sizeof(*d));
	d->kip = -1;
	if (!alan_al(b, "dustu", v, sizeof(v)))
		return 0;
	x = strtol(v, &e, 10);
	if (e == v || *e || (x != 0 && x != 1))
		return 0;
	d->dustu = (int)x;
	if (alan_al(b, "sayi", v, sizeof(v))) {
		x = strtol(v, &e, 10);
		if (e == v || *e || x < 0 || x > 99)
			return 0;
		d->sayi = (int)x;
	}
	if (alan_al(b, "kip", v, sizeof(v))) {
		x = strtol(v, &e, 10);
		if (e != v && !*e && x >= 0 && x <= 9)
			d->kip = (int)x;
	}
	d->var = 1;
	return 1;
}

static void sdio_oku(struct sdio_d *d)
{
	char b[128];

	memset(d, 0, sizeof(*d));
	d->kip = -1;
	if (oku(yol("KK_SDIO_DURUM", "/run/kk-wifi/sdio-durum"), b, sizeof(b)) > 0)
		sdio_ayrisitir(b, d);
}

/* uyari metni: 1 = uyari var (ust + alt satir). sayi <= 1 -> yeniden denenecek; >= 2 -> kalici */
static int sdio_uyari_metin(const struct sdio_d *d, char *ust, size_t un, char *alt, size_t an)
{
	if (!d->var || !d->dustu)
		return 0;
	snprintf(ust, un, "Wi-Fi yavaş kipte (SDIO güvenli kip)");
	snprintf(alt, an, "%s", d->sayi >= 2 ? "Kalıcı; elle düzeltme gerekir." : "24 sa sonra yeniden denenecek.");
	return 1;
}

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
	sdio_oku(&w->sdio);
	if (oku(yol("KK_OPERSTATE", "/sys/class/net/wlan0/operstate"), b, sizeof(b)) > 0)
		w->bagli = strncmp(b, "up", 2) == 0;
	if (w->bagli && oku(yol("KK_WIRELESS", "/proc/net/wireless"), b, sizeof(b)) > 0)
		w->dbm_var = wifi_ayrisitir(b, &w->dbm);
	/* Cekirdekte WEXT yok -> /proc/net/wireless olusmaz. Wi-Fi bekcisi dakikada bir (kendi iw cagrisindan) yalniz
	 * dBm sayisini /run/kk-wifi/b3-sinyal'e yazar; 180 sn'den eskiyse kullanilmaz (cipe kabuktan sorgu yok). */
	if (w->bagli && w->dbm_var) {
		w->yas_var = 1;	/* /proc/net/wireless: anlik */
		w->yas_sn = 0;
	}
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
				w->yas_var = 1;
				w->yas_sn = (int)(t.tv_sec > st.st_mtime ? t.tv_sec - st.st_mtime : 0);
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

/* G127: seviye adi (cubuk sayisiyla ayni esikler: >= -55 / -65 / -75) */
static const char *wifi_seviye_adi(int cubuk)
{
	static const char *const ad[5] = { "—", "Çok zayıf", "Zayıf", "Orta", "İyi" };

	return ad[cubuk < 0 || cubuk > 4 ? 0 : cubuk];
}

/* "İyi · 4/4 · −52 dBm"; bagli degil -> "Bağlı değil"; bagli ama dBm yok -> "Bağlı · seviye bilinmiyor" */
static void wifi_seviye_yazi(const struct wifi *w, char *o, size_t n)
{
	int soluk, c = cubuk_sayisi(w, &soluk);

	if (!w->bagli)
		snprintf(o, n, "Bağlı değil");
	else if (!w->dbm_var)
		snprintf(o, n, "Bağlı · seviye bilinmiyor");
	else
		snprintf(o, n, "%s · %d/4 · −%d dBm", wifi_seviye_adi(c), c, -w->dbm);
}

/* ornek yasi: ayri bir ornek yoksa "ölçüm yok"; < 60 sn "az önce"; sonra "N dk önce" */
static void wifi_yas_yazi(const struct wifi *w, char *o, size_t n)
{
	if (!w->bagli || !w->yas_var || w->yas_sn < 0)
		snprintf(o, n, "ölçüm yok");
	else if (w->yas_sn < 60)
		snprintf(o, n, "az önce");
	else
		snprintf(o, n, "%d dk önce", w->yas_sn / 60);
}

/* alim/gonderim hizi: wlan0 sayaclarinin farki. Durum onceki ornegi tutar. */
struct hiz {
	int var;			/* onceki ornek var */
	unsigned long long rx, tx;
	uint32_t ms;
	int gor;			/* hiz satiri gorunur */
	unsigned long long rx_bps, tx_bps;	/* bayt/sn */
};

#define HIZ_MIN_MS 1000		/* bundan sik ornek yok: durum aynen kalir */
#define HIZ_MAKS_MS 30000	/* bundan eskiyse taban yenilenir (satir gizli) */

/* sayac_var=0 (wlan0 yok / okunamadi) -> durum sifirlanir. Taşma, geri gitme ya da durmus sayac hata degil: satir gizlenir. */
static void hiz_ornek(struct hiz *h, int sayac_var, unsigned long long rx, unsigned long long tx, uint32_t ms)
{
	uint32_t dt;
	int ilerledi;

	if (!sayac_var) {
		memset(h, 0, sizeof(*h));
		return;
	}
	dt = ms - h->ms;
	if (h->var && dt < HIZ_MIN_MS)
		return;
	if (!h->var || dt > HIZ_MAKS_MS || rx < h->rx || tx < h->tx) {
		h->gor = 0;
	} else {
		ilerledi = rx != h->rx || tx != h->tx;
		h->gor = ilerledi;
		if (ilerledi) {
			h->rx_bps = (rx - h->rx) * 1000ull / dt;
			h->tx_bps = (tx - h->tx) * 1000ull / dt;
		}
	}
	h->var = 1;
	h->rx = rx;
	h->tx = tx;
	h->ms = ms;
}

/* 0-999 KB/s: "340 KB/s"; >= 1000 KB/s: "1,2 MB/s" (ondalik 1 hane, 1000 tabanli) */
static void hiz_yazi(unsigned long long bps, char *o, size_t n)
{
	if (bps < 1000000ull)
		snprintf(o, n, "%llu KB/s", bps / 1000ull);
	else
		snprintf(o, n, "%llu,%llu MB/s", bps / 1000000ull, (bps % 1000000ull) / 100000ull);
}

static void hiz_satir(const struct hiz *h, char *o, size_t n)
{
	char a[32], g[32];

	o[0] = 0;
	if (!h->gor)
		return;
	hiz_yazi(h->rx_bps, a, sizeof(a));
	hiz_yazi(h->tx_bps, g, sizeof(g));
	snprintf(o, n, "Alım %s · Gönderim %s", a, g);
}

static int sayac_oku(const char *env, const char *vars, unsigned long long *v)
{
	char b[32], *e;

	if (oku(yol(env, vars), b, sizeof(b)) <= 0)
		return 0;
	*v = strtoull(b, &e, 10);
	return e != b && (*e == '\n' || *e == 0);
}

/* yalniz Wi-Fi/Sistem sayfasi acikken cagrilir: wlan0 istatistik sayaclari (yalniz host bellegi) */
static void hiz_guncelle(const struct wifi *w, struct hiz *h, uint32_t ms)
{
	unsigned long long rx, tx;

	if (w->bagli && sayac_oku("KK_WLAN_RX", "/sys/class/net/wlan0/statistics/rx_bytes", &rx) &&
	    sayac_oku("KK_WLAN_TX", "/sys/class/net/wlan0/statistics/tx_bytes", &tx))
		hiz_ornek(h, 1, rx, tx, ms);
	else
		hiz_ornek(h, 0, 0, 0, ms);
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
	if (alan_al(b, "ibat", v, sizeof(v))) {
		x = strtol(v, NULL, 10);
		if (x > -10000 && x < 10000) {
			p->ibat_var = 1;
			p->ibat = (int)x;
		}
	}
	if (alan_al(b, "pil", v, sizeof(v)) && !strstr(v, "gecersiz")) {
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
	p->kest = p->var;
	if (p->mv <= 0 && p->ocv > 0)
		p->mv = p->ocv;
}

/* sarj/ dizini (sysfs); sinamada KK_SARJ */
static const char *sarj_yol(const char *ad, char *b, size_t n)
{
	snprintf(b, n, "%s/%s", yol("KK_SARJ", "/sys/bus/i2c/devices/0-006b/sarj"), ad);
	return b;
}

static int tamsayi_dosya(const char *ad, int *deger)
{
	char y[320], b[48];
	char *e;
	long v;

	if (oku(sarj_yol(ad, y, sizeof(y)), b, sizeof(b)) <= 0)
		return 0;
	v = strtol(b, &e, 10);
	if (e == b)
		return 0;
	*deger = (int)v;
	return 1;
}

static int kip_oku(void)
{
	char y[320], b[24];

	if (oku(sarj_yol("kip", y, sizeof(y)), b, sizeof(b)) <= 0)
		return 0;
	if (!strncmp(b, "sunucu", 6))
		return 1;
	if (!strncmp(b, "mobil", 5))
		return 2;
	return 0;
}

/* gunluk 20 alanlari (yuzde, kalan_mah, kapasite_mah, kip); yoksa gunluk 19 davranisi (OCV kestirimi, kip bolumu gizli) */
static void pil_sarj_oku(struct pil *p)
{
	int x;

	p->kip = kip_oku();
	if (tamsayi_dosya("kapasite_mah", &x) && x >= 500 && x <= 20000)
		p->kap_mah = x;
	if (tamsayi_dosya("yuzde", &x) && x >= 0 && x <= 100) {
		p->yuzde = x;
		p->kest = 0;
	}
	if (tamsayi_dosya("kalan_mah", &x) && x >= 0 && x <= 20000) {
		p->kalan_var = 1;
		p->kalan_mah = x;
	}
}

static void pil_oku(struct pil *p)
{
	char b[1024];

	char y[320];
	const char *dp = getenv("KK_PIL");

	if (oku(dp && *dp ? dp : sarj_yol("durum", y, sizeof(y)), b, sizeof(b)) < 0) {
		memset(p, 0, sizeof(*p));
		return;
	}
	pil_ayrisitir(b, p);
	pil_sarj_oku(p);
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

/* ---------------------------------------------------------------- guc (pil gucu) ve sure tahmini */
static int64_t mono64(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* sinif: 0 pilde, 1 harici (sarj degil), 2 sarj oluyor. guc = /run/kk-idle/guc ("harici" | "pil" | "belirsiz") */
static int guc_sinif(const struct pil *p, const char *guc)
{
	if (p->sarj)
		return 2;
	if (!strncmp(guc, "harici", 6))
		return 1;
	if (!strncmp(guc, "pil", 3))
		return 0;
	return (p->ibat_var && p->ibat > 30) ? 0 : 1;	/* belirsiz: pilden >30 mA cekiliyorsa pilde */
}

static void guc_oku(char *b, size_t n)
{
	char p[320];

	snprintf(p, sizeof(p), "%s/guc", yol("KK_RUN", "/run/kk-idle"));
	if (oku(p, b, n) <= 0)
		b[0] = 0;
}

struct gs { int64_t t; int mw, ma; };
#define GHN 128
static struct gs g_gh[GHN];
static int g_gn, g_gk;		/* dolu sayi, sonraki yazma */
static double g_ema_mw, g_ema_ma;
static int64_t g_ema_t;
static int g_ema_ok, g_sinif = -1;

static void guc_sifirla(void)
{
	g_gn = g_gk = 0;
	g_ema_ok = 0;
}

static int yuvarla(double x) { return (int)(x >= 0 ? x + 0.5 : x - 0.5); }

/* ornek ekle: ~10 sn zaman sabitli ustel yumusatma + 5 dk halka. Sinif degisince (pilde/harici/sarj) bastan baslar. */
static void guc_ekle(int64_t t, int mw, int ma, int sinif)
{
	struct gs *son;

	if (sinif != g_sinif) {
		guc_sifirla();
		g_sinif = sinif;
	}
	son = g_gn ? &g_gh[(g_gk + GHN - 1) % GHN] : NULL;
	if (son && t - son->t < 1000) {
		son->t = t; son->mw = mw; son->ma = ma;
	} else {
		g_gh[g_gk].t = t; g_gh[g_gk].mw = mw; g_gh[g_gk].ma = ma;
		g_gk = (g_gk + 1) % GHN;
		if (g_gn < GHN)
			g_gn++;
	}
	if (!g_ema_ok || t - g_ema_t > 120000) {
		g_ema_mw = mw;
		g_ema_ma = ma;
		g_ema_ok = 1;
	} else {
		double dt = (double)(t - g_ema_t) / 1000.0, a = dt / (dt + 10.0);

		g_ema_mw += a * (mw - g_ema_mw);
		g_ema_ma += a * (ma - g_ema_ma);
	}
	g_ema_t = t;
}

/* son 300 sn zaman agirlikli ortalama (her ornek bir sonrakine dek, en cok 90 sn); doner: kapsama ms */
static int64_t guc_ort(int64_t simdi, int *mw, int *ma)
{
	double sw = 0, sm = 0, sa = 0;
	int i, ilk = (g_gk + GHN - g_gn) % GHN;

	for (i = 0; i < g_gn; i++) {
		const struct gs *s = &g_gh[(ilk + i) % GHN];
		int64_t t1 = i + 1 < g_gn ? g_gh[(ilk + i + 1) % GHN].t : simdi;
		int64_t a = s->t < simdi - 300000 ? simdi - 300000 : s->t, w;

		if (t1 > simdi)
			t1 = simdi;
		w = t1 - a;
		if (w <= 0)
			continue;
		if (w > 90000)
			w = 90000;
		sw += (double)w;
		sm += (double)w * s->mw;
		sa += (double)w * s->ma;
	}
	if (sw <= 0)
		return 0;
	*mw = yuvarla(sm / sw);
	*ma = yuvarla(sa / sw);
	return (int64_t)sw;
}

static void w_yazi(int mw, char *b, size_t n)
{
	int d = (abs(mw) + 50) / 100;

	snprintf(b, n, "%d,%d W", d / 10, d % 10);
}

/* dk -> "35 dk" | "4 sa 45 dk" | "2 g 3 sa"; 1 saatten uzunlar 5 dk'ya yuvarlanir */
static void sure_yazi(long dk, char *b, size_t n)
{
	if (dk < 0)
		dk = 0;
	if (dk >= 60)
		dk = (dk + 2) / 5 * 5;
	if (dk < 60)
		snprintf(b, n, "%ld dk", dk);
	else if (dk < 24 * 60)
		snprintf(b, n, "%ld sa %ld dk", dk / 60, dk % 60);
	else
		snprintf(b, n, "%ld g %ld sa", dk / 1440, (dk % 1440) / 60);
}

/* pilde kalan sure (dk) = kalan mAh x ~3,85 V / ortalama guc; bilinmiyorsa -1 */
static long kalan_dk(int kalan_mah, int ort_mw)
{
	if (kalan_mah <= 0 || ort_mw < 50)
		return -1;
	return (long)(((int64_t)kalan_mah * NOMINAL_MV * 60 + (int64_t)500 * ort_mw) / ((int64_t)1000 * ort_mw));
}

static int hedef_yuzde(int kip) { return kip == 2 ? 95 : (kip == 1 ? 62 : 0); }

/* sarjda hedefe kalan sure (dk): -1 bilinmiyor, 0 hedefte */
static long hedef_dk(const struct pil *p, int sarj_ma)
{
	int hy = hedef_yuzde(p->kip), kap, kalan, hedef;

	if (!hy || sarj_ma < 20)
		return -1;
	kap = p->kap_mah > 0 ? p->kap_mah : KAP_VARSAYILAN;
	kalan = p->kalan_var ? p->kalan_mah : p->yuzde * kap / 100;
	hedef = kap * hy / 100;
	if (kalan >= hedef)
		return 0;
	return (long)((int64_t)(hedef - kalan) * 60 / sarj_ma);
}

/* ---------------------------------------------------------------- kalici dosyalar (tmp + rename) */
static int dosya_yaz(const char *p, const char *icerik)
{
	char gecici[330];
	size_t n = strlen(icerik);
	int fd;

	snprintf(gecici, sizeof(gecici), "%s.tmp", p);
	fd = open(gecici, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return -1;
	if (write(fd, icerik, n) == (ssize_t)n) {
		close(fd);
		if (rename(gecici, p) == 0)
			return 0;
		unlink(gecici);
		return -1;
	}
	close(fd);
	unlink(gecici);
	return -1;
}

/* parlaklik: surukleme bittikten PAR_KALICI_MS sonra tek yazma, yalniz degisince */
static const char *par_dosya(void) { return yol("KK_PARLAK_DOSYA", "/var/lib/kk-kok/ekran-parlaklik"); }
static int g_par_kalici = -1;		/* diskteki (ya da son yazilan) seviye */
static int g_par_kal_bek = -1;		/* bekleyen kaydirici konumu */
static uint32_t g_par_kal_ms;		/* son kaydirici etkinligi */
static int g_slider_basili;
static uint32_t g_slider_son;

static int par_dosya_oku(void)
{
	char b[64], v[16];
	int x;

	if (oku(par_dosya(), b, sizeof(b)) <= 0 || !alan_al(b, "SEVIYE", v, sizeof(v)))
		return -1;
	x = (int)strtol(v, NULL, 10);
	return (x >= 1 && x <= PARLAK_MAX) ? x : -1;
}

/* masa sinamasi: sayfa gecisi (yalniz KK_SINAMA_LOG verilmisse) */
static void sayfa_log(int sayfa)
{
	const char *p = getenv("KK_SINAMA_LOG");
	FILE *f;

	if (!p || !*p)
		return;
	f = fopen(p, "a");
	if (f) {
		fprintf(f, "sayfa=%d\n", sayfa);
		fclose(f);
	}
}

static void par_log_kalici(int seviye)
{
	const char *p = getenv("KK_SINAMA_LOG");
	FILE *f;

	if (!p || !*p)
		return;
	f = fopen(p, "a");
	if (f) {
		fprintf(f, "kalici seviye=%d\n", seviye);
		fclose(f);
	}
}

/* tik_cb her sn cagirir; sinamada zaman parametreyle */
static void par_kalici_tik(uint32_t simdi)
{
	int sv;
	char b[32];

	if (g_par_kal_bek < 0 || g_slider_basili || simdi - g_par_kal_ms < PAR_KALICI_MS)
		return;
	sv = par_slider_den_seviye(g_par_kal_bek);
	g_par_kal_bek = -1;
	if (sv == g_par_kalici)
		return;	/* degismedi: yazma yok */
	snprintf(b, sizeof(b), "SEVIYE=%d\n", sv);
	if (dosya_yaz(par_dosya(), b) == 0) {
		g_par_kalici = sv;
		par_log_kalici(sv);
	}
}

/* sarj kipi: sarj/kip'e yaz + geri oku, sonra kalici dosya (yalniz degisince). Cagiran yalniz onaydan sonra. */
static const char *k_kip_ad[3] = { "", "sunucu", "mobil" };
static const char *kip_kalici_dosya(void) { return yol("KK_SARJ_KIP", "/var/lib/kk-kok/sarj-kip"); }

static int kip_sysfs_yaz(int k)
{
	char y[320], b[24];
	int fd, n;
	ssize_t r;

	if (k < 1 || k > 2)
		return -1;
	n = snprintf(b, sizeof(b), "%s\n", k_kip_ad[k]);
	fd = open(sarj_yol("kip", y, sizeof(y)), O_WRONLY | O_TRUNC | O_CLOEXEC);
	if (fd < 0)
		return -1;
	r = write(fd, b, (size_t)n);
	close(fd);
	if (r != n)
		return -1;
	return kip_oku() == k ? 0 : -1;	/* geri okuma */
}

static int kip_kalici_yaz(int k)
{
	char b[64], v[16], t[32];

	if (oku(kip_kalici_dosya(), b, sizeof(b)) > 0 && alan_al(b, "KIP", v, sizeof(v)) && !strcmp(v, k_kip_ad[k]))
		return 0;	/* ayni: yazma yok */
	snprintf(t, sizeof(t), "KIP=%s\n", k_kip_ad[k]);
	return dosya_yaz(kip_kalici_dosya(), t);
}

/* ---------------------------------------------------------------- USB onyukleme: mantik (G124) */
/* Kabuk yalniz kk-usb-kip'i fork+execv ile calistirir (kabuk ve system() yok); baska yazma yolu yok.
 * Durum yalniz dosyadan okunur (aracin kendisi yoklanmaz): configfs mass_storage.usb0 baglantisi,
 * lun.0/file, /sys/class/udc/<ad>/state, /run/kk-usb-kip.durum. Kokler KK_KABUK_KOK, arac KK_KABUK_USB_KIP. */
#define USB_IMAJ_MAX 4
#define USB_TARA_MAX 64
#define USB_ISTEK_MS 20000
#define USB_AD_MAX 96
#define USB_AD_GOR_BAYT 32
#define USB_ONAY_MS 10000

struct usb_imaj {
	char ad[USB_AD_MAX];	/* dosya adi (<ad>.img) */
	char gor[USB_AD_MAX];	/* gorunen ad: <ad>.ad (<= 32 bayt) ya da dosya adi */
	long long boyut;
};

struct usb_dur {
	int msc;		/* configs/c.1/mass_storage.usb0 baglantisi var */
	int hid;		/* configs/c.1/hid.usb0 baglantisi var (G131) */
	int bagli;		/* udc durumu configured (bilgisayar bagli) */
	int yalniz;		/* /run/kk-usb-kip.durum: yalniz_msc=1 */
	char dosya[160];	/* lun.0/file */
};

static const char *usb_kok(void) { return yol("KK_KABUK_KOK", ""); }
static const char *usb_arac(void) { return yol("KK_KABUK_USB_KIP", "/usr/local/sbin/kk-usb-kip"); }

/* sinirli kopya (kesme bilerek; bicim kesme uyarisi uretmez) */
static void usb_kopya(char *o, size_t n, const char *s)
{
	size_t k = strlen(s);

	if (!n)
		return;
	if (k >= n)
		k = n - 1;
	memcpy(o, s, k);
	o[k] = 0;
}

static const char *usb_yol(char *b, size_t n, const char *alt)
{
	snprintf(b, n, "%s%s", usb_kok(), alt);
	return b;
}

/* imaj adi: [A-Za-z0-9._-]+\.img, bastaki '.' ve ".." yok (arac ayni kurali uygular) */
static int usb_ad_gecerli(const char *s)
{
	size_t n = s ? strlen(s) : 0, i;

	if (n < 5 || n >= USB_AD_MAX || s[0] == '.' || strcmp(s + n - 4, ".img"))
		return 0;
	for (i = 0; i < n; i++) {
		char c = s[i];

		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
		      c == '-'))
			return 0;
	}
	return strstr(s, "..") == NULL;
}

/* <ad>.ad metninden gorunen ad: ilk satir, bas/son bosluk kirpilir, <= 32 bayt (UTF-8 sinirinda), kontrol karakteri bosluk */
static void usb_ad_metni(const char *ham, char *o, size_t n)
{
	char b[160];
	const char *s;
	size_t k, i;

	snprintf(b, sizeof(b), "%s", ham);
	for (i = 0; b[i]; i++)
		if (b[i] == '\n' || b[i] == '\r') {
			b[i] = 0;
			break;
		}
	s = b;
	while (*s == ' ' || *s == '\t')
		s++;
	k = strlen(s);
	if (k > USB_AD_GOR_BAYT) {
		k = USB_AD_GOR_BAYT;
		while (k && ((unsigned char)s[k] & 0xC0) == 0x80)
			k--;
	}
	while (k && (s[k - 1] == ' ' || s[k - 1] == '\t'))
		k--;
	for (i = 0; i < k && i + 1 < n; i++)
		o[i] = (unsigned char)s[i] < 0x20 ? ' ' : s[i];
	o[i] = 0;
}

static void usb_gorunen(const char *dizin, const char *ad, char *o, size_t n)
{
	char y[300], b[160];

	size_t k = strlen(ad) - 4;

	usb_kopya(y, sizeof(y), dizin);
	strncat(y, "/", sizeof(y) - strlen(y) - 1);
	strncat(y, ad, k < sizeof(y) - strlen(y) - 1 ? k : sizeof(y) - strlen(y) - 1);
	strncat(y, ".ad", sizeof(y) - strlen(y) - 1);
	o[0] = 0;
	if (oku(y, b, sizeof(b)) > 0)
		usb_ad_metni(b, o, n);
	if (!o[0])
		snprintf(o, n, "%s", ad);
}

/* ondalik GB ("28,9 GB"); kucuk dosyalar MB/KB */
static void usb_boyut_yazi(long long b, char *o, size_t n)
{
	if (b >= 1000000000LL) {
		long long d = (b + 50000000LL) / 100000000LL;

		snprintf(o, n, "%lld,%lld GB", d / 10, d % 10);
	} else if (b >= 1000000LL) {
		snprintf(o, n, "%lld MB", (b + 500000LL) / 1000000LL);
	} else {
		snprintf(o, n, "%lld KB", (b + 500LL) / 1000LL);
	}
}

static int usb_cmp(const void *a, const void *b)
{
	const struct usb_imaj *x = a, *y = b;
	int r = strcasecmp(x->ad, y->ad);

	return r ? r : strcmp(x->ad, y->ad);
}

/* Dizin taramasi: gecerli ad, duz dosya (symlink degil), boyut > 0 ve 512'nin kati (arac ayni sartlari ister).
 * Alfabetik ilk `maks` imaj; donus = sayi. */
static int usb_tara(struct usb_imaj *l, int maks)
{
	char d[300], y[420];
	struct usb_imaj *t;
	struct dirent *e;
	struct stat st;
	DIR *dp;
	int n = 0, i;

	usb_yol(d, sizeof(d), "/var/lib/kk-onyukleme");
	dp = opendir(d);
	if (!dp)
		return 0;
	t = calloc(USB_TARA_MAX, sizeof(*t));
	if (!t) {
		closedir(dp);
		return 0;
	}
	while ((e = readdir(dp)) && n < USB_TARA_MAX) {
		if (!usb_ad_gecerli(e->d_name))
			continue;
		usb_kopya(y, sizeof(y), d);
		strncat(y, "/", sizeof(y) - strlen(y) - 1);
		strncat(y, e->d_name, sizeof(y) - strlen(y) - 1);
		if (lstat(y, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || (st.st_size % 512) != 0)
			continue;
		usb_kopya(t[n].ad, sizeof(t[n].ad), e->d_name);
		t[n].boyut = (long long)st.st_size;
		n++;
	}
	closedir(dp);
	qsort(t, (size_t)n, sizeof(*t), usb_cmp);
	if (n > maks)
		n = maks;
	for (i = 0; i < n; i++) {
		usb_gorunen(d, t[i].ad, t[i].gor, sizeof(t[i].gor));
		l[i] = t[i];
	}
	free(t);
	return n;
}

static void usb_ilk_satir(char *b)
{
	char *e = strpbrk(b, "\r\n");

	if (e)
		*e = 0;
}

static int usb_yalniz_mi(const char *durum_metni)
{
	return durum_metni && strstr(durum_metni, "yalniz_msc=1") != NULL;
}

/* durum: yalniz dosya okumasi */
static void usb_durum_oku(struct usb_dur *d)
{
	char y[360], b[200], ad[96];
	struct stat st;
	struct dirent *e;
	DIR *dp;

	memset(d, 0, sizeof(*d));
	usb_yol(y, sizeof(y), "/sys/kernel/config/usb_gadget/kk/configs/c.1/mass_storage.usb0");
	d->msc = lstat(y, &st) == 0;
	usb_yol(y, sizeof(y), "/sys/kernel/config/usb_gadget/kk/configs/c.1/hid.usb0");
	d->hid = lstat(y, &st) == 0;
	usb_yol(y, sizeof(y), "/sys/kernel/config/usb_gadget/kk/functions/mass_storage.usb0/lun.0/file");
	if (oku(y, b, sizeof(b)) > 0) {
		usb_ilk_satir(b);
		usb_kopya(d->dosya, sizeof(d->dosya), b);
	}
	ad[0] = 0;
	usb_yol(y, sizeof(y), "/sys/class/udc");
	dp = opendir(y);
	if (dp) {
		while ((e = readdir(dp)))
			if (e->d_name[0] != '.') {
				usb_kopya(ad, sizeof(ad), e->d_name);
				break;
			}
		closedir(dp);
	}
	if (ad[0]) {
		snprintf(y, sizeof(y), "%s/sys/class/udc/%s/state", usb_kok(), ad);
		if (oku(y, b, sizeof(b)) > 0)
			d->bagli = strncmp(b, "configured", 10) == 0;
	}
	usb_yol(y, sizeof(y), "/run/kk-usb-kip.durum");
	if (oku(y, b, sizeof(b)) > 0)
		d->yalniz = usb_yalniz_mi(b);
}

static int usb_acik(const struct usb_dur *d) { return d->msc && d->dosya[0]; }

static const char *usb_taban(const char *p)
{
	const char *s = strrchr(p, '/');

	return s ? s + 1 : p;
}

/* durum satiri: Hata > istek suruyor > Acik > Kapali */
static void usb_metin(const struct usb_dur *d, int tur, const char *hata, const char *gor, char *o, size_t n)
{
	if (hata && hata[0])
		snprintf(o, n, "Hata: %s", hata);
	else if (tur == 1)
		snprintf(o, n, "Açılıyor…");
	else if (tur == 2)
		snprintf(o, n, "Kapatılıyor…");
	else if (usb_acik(d))
		snprintf(o, n, "Açık: %s (%s)", gor, d->bagli ? "bilgisayar bağlı" : "bağlantı bekleniyor");
	else
		snprintf(o, n, "Kapalı");
}

/* argv: tur 1 = onyukleme <ad> [yalniz-msc]; tur 2 = ag; tur 3 = hid (asla --vm-sinama yok). */
static int usb_argv_kur(const char **av, int tur, const char *ad, int yalniz)
{
	int n = 0;

	av[n++] = usb_arac();
	if (tur == 2) {
		av[n++] = "ag";
	} else if (tur == 3) {
		av[n++] = "hid";
	} else if (tur == 1 && usb_ad_gecerli(ad)) {
		av[n++] = "onyukleme";
		av[n++] = ad;
		if (yalniz)
			av[n++] = "yalniz-msc";
	} else {
		return -1;
	}
	av[n] = NULL;
	return n;
}

/* arac ciktisinin son dolu satiri; "HATA:" oneki atilir; kontrol karakteri bosluk; <= 90 bayt */
static void usb_son_satir(const char *b, char *o, size_t n)
{
	const char *e = b + strlen(b), *s;
	size_t k, i;

	while (e > b && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'))
		e--;
	s = e;
	while (s > b && s[-1] != '\n' && s[-1] != '\r')
		s--;
	if (!strncmp(s, "HATA:", 5)) {
		s += 5;
		while (s < e && *s == ' ')
			s++;
	}
	k = (size_t)(e - s);
	if (k > 90)
		k = 90;
	for (i = 0; i < k && i + 1 < n; i++)
		o[i] = (unsigned char)s[i] < 0x20 ? ' ' : s[i];
	o[i] = 0;
}

/* ---- istek (tek seferde bir) */
static struct usb_imaj g_ui[USB_IMAJ_MAX];
static int g_ui_n, g_ui_sec, g_ub_var;
static char g_ui_secad[USB_AD_MAX];
static struct usb_dur g_ud;
static pid_t g_ub_pid;
static int g_ub_fd = -1, g_ub_tur, g_ub_oldur, g_ub_bekle, g_ub_cik_n;
static uint32_t g_ub_ms, g_ub_son_ms;
static char g_ub_ad[USB_AD_MAX], g_ub_hata[96], g_ub_cikti[256];
static void usb_ui(void);

static void usb_log(const char *s)
{
	const char *p = getenv("KK_SINAMA_LOG");
	FILE *f;

	if (!p || !*p)
		return;
	f = fopen(p, "a");
	if (f) {
		fprintf(f, "usb: %s\n", s);
		fclose(f);
	}
}

static void usb_cikti_ekle(const char *b, ssize_t n)
{
	size_t m = sizeof(g_ub_cikti) - 1;

	if ((size_t)n >= m) {
		b += (size_t)n - m;
		n = (ssize_t)m;
		g_ub_cik_n = 0;
	}
	if ((size_t)g_ub_cik_n + (size_t)n > m) {
		size_t at = (size_t)g_ub_cik_n + (size_t)n - m;

		memmove(g_ub_cikti, g_ub_cikti + at, (size_t)g_ub_cik_n - at);
		g_ub_cik_n -= (int)at;
	}
	memcpy(g_ub_cikti + g_ub_cik_n, b, (size_t)n);
	g_ub_cik_n += (int)n;
	g_ub_cikti[g_ub_cik_n] = 0;
}

static int usb_mesgul(void) { return g_ub_pid > 0 || g_ub_bekle; }

static int usb_baslat(int tur, const char *ad, int yalniz)
{
	const char *av[5];
	int p[2], fd;
	pid_t pid;
	char l[160];

	if (usb_mesgul())
		return -1;
	if (usb_argv_kur(av, tur, ad, yalniz) < 0)
		return -1;
	g_ub_hata[0] = 0;
	g_ub_cik_n = 0;
	g_ub_cikti[0] = 0;
	g_ub_oldur = 0;
	if (pipe(p) < 0) {
		snprintf(g_ub_hata, sizeof(g_ub_hata), "işlem başlatılamadı");
		return -1;
	}
	pid = fork();
	if (pid < 0) {
		close(p[0]);
		close(p[1]);
		snprintf(g_ub_hata, sizeof(g_ub_hata), "işlem başlatılamadı");
		return -1;
	}
	if (pid == 0) {	/* cocuk: kabuk yok; SIGPIPE varsayilan; stdout+stderr boruya; fd'ler kapali */
		sigset_t bos;

		signal(SIGPIPE, SIG_DFL);
		sigemptyset(&bos);
		sigprocmask(SIG_SETMASK, &bos, NULL);
		dup2(p[1], 1);
		dup2(p[1], 2);
		fd = open("/dev/null", O_RDONLY);
		if (fd >= 0)
			dup2(fd, 0);
		for (fd = 3; fd < 256; fd++)
			close(fd);
		execv(av[0], (char *const *)av);
		_exit(127);
	}
	close(p[1]);
	fcntl(p[0], F_SETFL, O_NONBLOCK);
	fcntl(p[0], F_SETFD, FD_CLOEXEC);
	g_ub_fd = p[0];
	g_ub_pid = pid;
	g_ub_tur = tur;
	g_ub_bekle = 1;
	g_ub_ms = mono_ms();
	snprintf(g_ub_ad, sizeof(g_ub_ad), "%s", tur == 1 ? ad : "");
	snprintf(l, sizeof(l), "calistir %s %s%s", tur == 3 ? "hid" : (tur == 2 ? "ag" : "onyukleme"), tur == 1 ? ad : "",
		 tur == 1 && yalniz ? " yalniz-msc" : "");
	usb_log(l);
	return 0;
}

static void usb_hata_ayarla(int st, int bitti)
{
	char s[96];

	if (g_ub_oldur) {
		snprintf(g_ub_hata, sizeof(g_ub_hata), "zaman aşımı");
	} else if (bitti && WIFEXITED(st) && WEXITSTATUS(st) == 0) {
		return;
	} else {
		usb_son_satir(g_ub_cikti, s, sizeof(s));
		if (s[0])
			snprintf(g_ub_hata, sizeof(g_ub_hata), "%s", s);
		else if (bitti && WIFEXITED(st))
			snprintf(g_ub_hata, sizeof(g_ub_hata), "çıkış kodu %d", WEXITSTATUS(st));
		else
			snprintf(g_ub_hata, sizeof(g_ub_hata), "işlem sonlandı");
	}
	g_ub_bekle = 0;
}

/* cocugu bloklamadan topla (zamanlayicida; karanlikta da cagrilir ki zombi kalmasin) */
static void usb_toplama(void)
{
	int st = 0;
	pid_t r;
	ssize_t n;
	char b[128];

	if (g_ub_pid <= 0)
		return;
	while (g_ub_fd >= 0 && (n = read(g_ub_fd, b, sizeof(b))) > 0)
		usb_cikti_ekle(b, n);
	r = waitpid(g_ub_pid, &st, WNOHANG);
	if (r == 0) {
		if (!g_ub_oldur && mono_ms() - g_ub_ms >= USB_ISTEK_MS) {
			kill(g_ub_pid, SIGKILL);
			g_ub_oldur = 1;
		}
		return;
	}
	while (g_ub_fd >= 0 && (n = read(g_ub_fd, b, sizeof(b))) > 0)
		usb_cikti_ekle(b, n);
	if (g_ub_fd >= 0)
		close(g_ub_fd);
	g_ub_fd = -1;
	g_ub_pid = 0;
	if (r < 0) {
		snprintf(g_ub_hata, sizeof(g_ub_hata), "işlem sonucu alınamadı");
		g_ub_bekle = 0;
	} else {
		usb_hata_ayarla(st, 1);
	}
	{
		char l[160];

		snprintf(l, sizeof(l), "bitti kod=%d hata=%s", r > 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1, g_ub_hata);
		usb_log(l);
	}
	usb_ui();
}

/* durum + liste okuma; beklenen duruma ulasildiysa istegi kapatir, 20 sn dolduysa "kip değişmedi" */
static void usb_oku_simdi(void)
{
	struct usb_imaj yeni[USB_IMAJ_MAX];
	int n, i;

	memset(yeni, 0, sizeof(yeni));
	n = usb_tara(yeni, USB_IMAJ_MAX);

	memcpy(g_ui, yeni, (size_t)n * sizeof(yeni[0]));
	g_ui_n = n;
	for (i = 0; i < n; i++)
		if (!strcmp(g_ui[i].ad, g_ui_secad))
			break;
	g_ui_sec = i < n ? i : 0;
	usb_kopya(g_ui_secad, sizeof(g_ui_secad), n ? g_ui[g_ui_sec].ad : "");
	usb_durum_oku(&g_ud);
	g_ub_var = 1;
	g_ub_son_ms = mono_ms();
	if (g_ub_bekle) {
		int es = g_ub_tur == 1 ? (usb_acik(&g_ud) && !strcmp(usb_taban(g_ud.dosya), g_ub_ad))
				       : (g_ub_tur == 3 ? g_ud.hid : (!g_ud.msc && !g_ud.hid));

		if (es) {
			g_ub_bekle = 0;
			usb_log(g_ub_tur == 1 ? "durum: acik" : (g_ub_tur == 3 ? "durum: hid" : "durum: kapali"));
		} else if (g_ub_pid <= 0 && mono_ms() - g_ub_ms >= USB_ISTEK_MS) {
			g_ub_bekle = 0;
			snprintf(g_ub_hata, sizeof(g_ub_hata), "kip değişmedi");
			usb_log("hata: kip degismedi");
		}
	}
	usb_ui();
}

/* ---------------------------------------------------------------- Makro ve HID mantigi (G131) */
#define MAKRO_MAX 12
#define MAKRO_AD_MAX 36
#define MAKRO_DIZI_MAX 256
#define HID_ISTEK_MS 5000
#define PAD_TIK_YOL 18
#define PAD_TIK_MS 350
#define PAD_GONDER_MS 50

struct makro_dugme {
	char ad[MAKRO_AD_MAX];
	char dizi[MAKRO_DIZI_MAX];
	int gecerli;
};

static struct makro_dugme g_mk[MAKRO_MAX];
static int g_mk_n;
static int g_hid_gonderim;	/* 0 = varsayilan kapali; yalniz kullanici anahtari ile acilir */
static pid_t g_hid_pid;
static int g_hid_fd = -1, g_hid_oldur;
static uint32_t g_hid_ms;
static char g_hid_hata[96], g_hid_son[64], g_hid_cikti[256];
static int g_hid_cik_n;
static void makro_ui(void);

static const char *makro_conf_yol(void) { return yol("KK_MAKRO_CONF", "/etc/kk-makro.conf"); }
static const char *hid_arac_yol(void) { return yol("KK_HID_ARAC", "/usr/local/bin/kk-hid"); }
static const char *hid_anahtar_yol(void) { return yol("KK_HID_ANAHTAR", "/run/kk-hid/gonderim-acik"); }

static void hid_log(const char *s)
{
	const char *p = getenv("KK_SINAMA_LOG");
	FILE *f;

	if (!p || !*p)
		return;
	f = fopen(p, "a");
	if (f) {
		fprintf(f, "hid: %s\n", s);
		fclose(f);
	}
}

static int kucuk_var(const char *hay, const char *needle)
{
	size_t nl = strlen(needle), i;

	if (!nl)
		return 1;
	for (; *hay; hay++) {
		for (i = 0; i < nl; i++) {
			unsigned char a = (unsigned char)hay[i], b = (unsigned char)needle[i];

			if (!a)
				return 0;
			if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
			if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
			if (a != b)
				break;
		}
		if (i == nl)
			return 1;
	}
	return 0;
}

static int makro_adim_gecerli(const char *s, size_t n)
{
	char b[MAKRO_DIZI_MAX];
	char *p, *arg, *e;
	long ms;

	while (n && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')) { s++; n--; }
	while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) n--;
	if (!n)
		return 0;	/* bos adim */
	if (n >= sizeof(b))
		return -1;
	memcpy(b, s, n);
	b[n] = 0;
	p = b;
	arg = p;
	while (*arg && *arg != ' ' && *arg != '\t')
		arg++;
	if (*arg) {
		*arg++ = 0;
		while (*arg == ' ' || *arg == '\t')
			arg++;
	}
	if (!*arg)
		return -1;
	if (!strcasecmp(p, "tus")) {
		if (kucuk_var(arg, "sysrq") || kucuk_var(arg, "printscreen") || kucuk_var(arg, "prtsc") ||
		    kucuk_var(arg, "0x46"))
			return -1;
		return 1;
	}
	if (!strcasecmp(p, "yaz") || !strcasecmp(p, "fare") || !strcasecmp(p, "medya"))
		return 1;
	if (!strcasecmp(p, "bekle")) {
		ms = strtol(arg, &e, 10);
		if (e == arg || *e || ms < 1 || ms > 5000)
			return -1;
		return 1;
	}
	return -1;
}

/* ';'-ayrik makro dizisi dogrulamasi: 1..32 gecerli adim; SysRq ve bilinmeyen komut -> 0 */
static int makro_dizi_gecerli(const char *dizi)
{
	const char *p = dizi, *q;
	int n = 0;

	if (!dizi || !*dizi || strlen(dizi) >= MAKRO_DIZI_MAX)
		return 0;
	while (*p) {
		int r;

		q = strchr(p, ';');
		r = makro_adim_gecerli(p, q ? (size_t)(q - p) : strlen(p));
		if (r < 0)
			return 0;
		if (r > 0 && ++n > 32)
			return 0;
		if (!q)
			break;
		p = q + 1;
	}
	return n > 0;
}

/* conf satiri: "Ad | dizi" veya "Ad | simge | dizi"; yorum/bos -> 0, dugme -> 1 */
static int makro_satir_ayris(const char *satir, struct makro_dugme *m)
{
	const char *p = satir, *sep1, *sep2, *d_bas, *e;
	size_t al, dl;
	char ham_ad[128];

	memset(m, 0, sizeof(*m));
	while (*p == ' ' || *p == '\t')
		p++;
	if (!*p || *p == '#' || *p == '\r' || *p == '\n')
		return 0;
	sep1 = strchr(p, '|');
	if (!sep1)
		return 0;
	e = sep1;
	while (e > p && (e[-1] == ' ' || e[-1] == '\t'))
		e--;
	al = (size_t)(e - p);
	if (!al)
		return 0;
	if (al >= sizeof(ham_ad))
		al = sizeof(ham_ad) - 1;
	memcpy(ham_ad, p, al);
	ham_ad[al] = 0;
	usb_ad_metni(ham_ad, m->ad, sizeof(m->ad));
	if (!m->ad[0])
		return 0;
	/* 3 sutun varsa son '|' sonrasi dizidir; yoksa ilk '|' sonrasi */
	sep2 = strrchr(sep1 + 1, '|');
	d_bas = (sep2 ? sep2 : sep1) + 1;
	while (*d_bas == ' ' || *d_bas == '\t')
		d_bas++;
	e = d_bas + strlen(d_bas);
	while (e > d_bas && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
		e--;
	dl = (size_t)(e - d_bas);
	if (dl >= sizeof(m->dizi))
		dl = sizeof(m->dizi) - 1;
	memcpy(m->dizi, d_bas, dl);
	m->dizi[dl] = 0;
	m->gecerli = makro_dizi_gecerli(m->dizi);
	return 1;
}

static int makro_yukle_dosya(const char *yol_p, struct makro_dugme *l, int maks)
{
	FILE *f = fopen(yol_p, "r");
	char sat[512];
	int n = 0;

	if (!f)
		return 0;
	while (n < maks && fgets(sat, sizeof(sat), f)) {
		if (makro_satir_ayris(sat, &l[n]))
			n++;
	}
	fclose(f);
	return n;
}

static void makro_yukle(void)
{
	g_mk_n = makro_yukle_dosya(makro_conf_yol(), g_mk, MAKRO_MAX);
}

/* /run/kk-hid/gonderim-acik dosyasini atomik yaz (1) ya da kaldir (0) */
static int hid_anahtar_yaz(int acik)
{
	const char *p = hid_anahtar_yol();
	char dir[300], tmp[320];
	char *sl;
	int fd;

	if (!acik) {
		unlink(p);
		return 0;
	}
	usb_kopya(dir, sizeof(dir), p);
	sl = strrchr(dir, '/');
	if (sl && sl != dir) {
		*sl = 0;
		mkdir(dir, 0755);
	}
	snprintf(tmp, sizeof(tmp), "%s.tmp", p);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return -1;
	if (write(fd, "1\n", 2) == 2) {
		close(fd);
		if (rename(tmp, p) == 0)
			return 0;
	} else {
		close(fd);
	}
	unlink(tmp);
	return -1;
}

static int hid_gonderim_ayarla(int acik)
{
	if (acik) {
		if (hid_anahtar_yaz(1) != 0) {
			snprintf(g_hid_hata, sizeof(g_hid_hata), "anahtar yazılamadı");
			return -1;
		}
		g_hid_gonderim = 1;
		g_hid_hata[0] = 0;
		hid_log("gonderim=1");
	} else {
		g_hid_gonderim = 0;
		hid_anahtar_yaz(0);
		hid_log("gonderim=0");
	}
	return 0;
}

static int hid_calistir(const char *const *av, const char *etiket)
{
	int p[2], fd;
	pid_t pid;
	char l[160];

	if (!g_hid_gonderim || g_pasif)
		return -1;
	if (g_hid_pid > 0)
		return -1;
	g_hid_hata[0] = 0;
	g_hid_cik_n = 0;
	g_hid_cikti[0] = 0;
	g_hid_oldur = 0;
	if (pipe(p) < 0) {
		snprintf(g_hid_hata, sizeof(g_hid_hata), "işlem başlatılamadı");
		return -1;
	}
	pid = fork();
	if (pid < 0) {
		close(p[0]);
		close(p[1]);
		snprintf(g_hid_hata, sizeof(g_hid_hata), "işlem başlatılamadı");
		return -1;
	}
	if (pid == 0) {
		sigset_t bos;

		signal(SIGPIPE, SIG_DFL);
		sigemptyset(&bos);
		sigprocmask(SIG_SETMASK, &bos, NULL);
		dup2(p[1], 1);
		dup2(p[1], 2);
		fd = open("/dev/null", O_RDONLY);
		if (fd >= 0)
			dup2(fd, 0);
		for (fd = 3; fd < 256; fd++)
			close(fd);
		execv(av[0], (char *const *)av);
		_exit(127);
	}
	close(p[1]);
	fcntl(p[0], F_SETFL, O_NONBLOCK);
	fcntl(p[0], F_SETFD, FD_CLOEXEC);
	g_hid_fd = p[0];
	g_hid_pid = pid;
	g_hid_ms = mono_ms();
	usb_kopya(g_hid_son, sizeof(g_hid_son), etiket ? etiket : "");
	snprintf(l, sizeof(l), "calistir %s %s", av[1] ? av[1] : "", av[2] ? av[2] : "");
	hid_log(l);
	return 0;
}

static void hid_toplama(void)
{
	int st = 0;
	pid_t r;
	ssize_t n;
	char b[128], s[96];

	if (g_hid_pid <= 0)
		return;
	while (g_hid_fd >= 0 && (n = read(g_hid_fd, b, sizeof(b))) > 0) {
		size_t m = sizeof(g_hid_cikti) - 1;

		if ((size_t)n > m - (size_t)g_hid_cik_n)
			n = (ssize_t)(m - (size_t)g_hid_cik_n);
		if (n > 0) {
			memcpy(g_hid_cikti + g_hid_cik_n, b, (size_t)n);
			g_hid_cik_n += (int)n;
			g_hid_cikti[g_hid_cik_n] = 0;
		}
	}
	r = waitpid(g_hid_pid, &st, WNOHANG);
	if (r == 0) {
		if (!g_hid_oldur && mono_ms() - g_hid_ms >= HID_ISTEK_MS) {
			kill(g_hid_pid, SIGKILL);
			g_hid_oldur = 1;
		}
		return;
	}
	if (g_hid_fd >= 0)
		close(g_hid_fd);
	g_hid_fd = -1;
	g_hid_pid = 0;
	if (g_hid_oldur) {
		snprintf(g_hid_hata, sizeof(g_hid_hata), "zaman aşımı");
	} else if (r > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0) {
		g_hid_hata[0] = 0;
	} else {
		usb_son_satir(g_hid_cikti, s, sizeof(s));
		if (s[0])
			snprintf(g_hid_hata, sizeof(g_hid_hata), "%s", s);
		else if (r > 0 && WIFEXITED(st))
			snprintf(g_hid_hata, sizeof(g_hid_hata), "çıkış kodu %d", WEXITSTATUS(st));
		else
			snprintf(g_hid_hata, sizeof(g_hid_hata), "gönderilemedi");
	}
	makro_ui();
}

static int pad_kisa_tik_mi(int yol_px, uint32_t sure_ms)
{
	return yol_px < PAD_TIK_YOL && sure_ms < PAD_TIK_MS;
}

static int hid_fare_gonder(int dx, int dy, const char *dugme, int teker)
{
	char sx[16], sy[16], sw[16];
	const char *av[7];
	int n = 0;

	snprintf(sx, sizeof(sx), "%d", dx);
	snprintf(sy, sizeof(sy), "%d", dy);
	av[n++] = hid_arac_yol();
	av[n++] = "fare";
	av[n++] = sx;
	av[n++] = sy;
	if (dugme && *dugme) {
		av[n++] = dugme;
		if (teker != 0) {
			snprintf(sw, sizeof(sw), "%d", teker);
			av[n++] = sw;
		}
	}
	av[n] = NULL;
	return hid_calistir(av, dugme && strcmp(dugme, "yok") ? dugme : "fare");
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

/* ---------------------------------------------------------------- sistem bilgisi (G125: yalniz procfs/statvfs) */
struct sistem {
	long up_sn;
	char imaj[32], cekirdek[65], yuk[40];
	int soc_var, soc_c, pil_var, pil_c10;
	long long bel_top_kb, bel_mus_kb, disk_top, disk_bos;
	struct sdio_d sdio;
	char wifi_sev[48], wifi_yas[24], wifi_hiz[64];	/* G127: onbellekten (cagiran doldurur); hiz bossa satir gizli */
};

static int meminfo_ayrisitir(const char *b, long long *top_kb, long long *mus_kb)
{
	const char *p;

	*top_kb = *mus_kb = -1;
	p = strstr(b, "MemTotal:");
	if (p)
		*top_kb = strtoll(p + 9, NULL, 10);
	p = strstr(b, "MemAvailable:");
	if (p)
		*mus_kb = strtoll(p + 13, NULL, 10);
	return *top_kb > 0 && *mus_kb >= 0;
}

/* "0.12 0.08 0.05 1/234 5678" -> "0,12 0,08 0,05" */
static int yuk_ayrisitir(const char *b, char *o, size_t n)
{
	char t[3][16];
	const char *p = b;
	int i, k;

	for (i = 0; i < 3; i++) {
		while (*p == ' ')
			p++;
		k = 0;
		while (*p && *p != ' ' && *p != '\n' && k < 9) {
			if (!((*p >= '0' && *p <= '9') || *p == '.'))
				return 0;
			t[i][k++] = *p == '.' ? ',' : *p;
			p++;
		}
		t[i][k] = 0;
		if (!k)
			return 0;
	}
	snprintf(o, n, "%.9s %.9s %.9s", t[0], t[1], t[2]);
	return 1;
}

/* /run/kk-gunluk (bekci acilista yazar): tek satir, <= 32 bayt (ornek "22 (G126)"); yok/bos/gecersiz -> "—".
 * Yalniz yazdirilabilir ASCII; en cok n-1 (<= 31) karakter, sondaki bosluklar atilir. */
static void gunluk_oku(char *o, size_t n)
{
	char b[64];
	size_t i, k = 0;

	snprintf(o, n, "—");
	if (oku(yol("KK_GUNLUK", "/run/kk-gunluk"), b, sizeof(b)) <= 0)
		return;
	for (i = 0; b[i] && b[i] != '\n' && k + 1 < n; i++)
		if (b[i] >= 0x20 && b[i] < 0x7f)
			o[k++] = b[i];
	while (k && o[k - 1] == ' ')
		k--;
	o[k] = 0;
	if (!k)
		snprintf(o, n, "—");
}

static void sistem_topla(struct sistem *s)
{
	char b[2048];
	struct statvfs sv;

	memset(s, 0, sizeof(*s));
	s->up_sn = uptime_sn();
	gunluk_oku(s->imaj, sizeof(s->imaj));
	sdio_oku(&s->sdio);
	s->bel_top_kb = s->bel_mus_kb = -1;
	if (oku(yol("KK_MEMINFO", "/proc/meminfo"), b, sizeof(b)) > 0)
		meminfo_ayrisitir(b, &s->bel_top_kb, &s->bel_mus_kb);
	if (oku(yol("KK_LOADAVG", "/proc/loadavg"), b, sizeof(b)) <= 0 || !yuk_ayrisitir(b, s->yuk, sizeof(s->yuk)))
		snprintf(s->yuk, sizeof(s->yuk), "—");
	s->disk_top = s->disk_bos = -1;
	if (statvfs(yol("KK_DISK", "/"), &sv) == 0) {
		s->disk_top = (long long)sv.f_blocks * (long long)sv.f_frsize;
		s->disk_bos = (long long)sv.f_bavail * (long long)sv.f_frsize;
	}
}

#define SIS_N 12
#define SIS_V 72
static const char *const k_sis_ad[SIS_N] = { "Çalışma süresi", "Günlük imaj", "Çekirdek", "Kabuk", "SoC sıcaklığı",
	"Pil sıcaklığı", "Yük ortalaması (1 / 5 / 15 dk)", "Bellek (boş / toplam)", "Kök disk (boş / toplam)",
	"Wi-Fi seviyesi", "Wi-Fi ölçümü", "Wi-Fi hızı" };

/* Sistem sayfasi satir degerleri; cekirdek/soc/pil alanlarini cagiran doldurur */
static void sistem_alanlar(const struct sistem *s, char v[SIS_N][SIS_V])
{
	char c[32], d[32];

	uptime_yazi(s->up_sn, v[0], SIS_V);
	snprintf(v[1], SIS_V, "%s", s->imaj);
	snprintf(v[2], SIS_V, "%s", s->cekirdek[0] ? s->cekirdek : "—");
	snprintf(v[3], SIS_V, "%s", KABUK_SURUM);
	if (s->soc_var)
		snprintf(v[4], SIS_V, "%d °C", s->soc_c);
	else
		snprintf(v[4], SIS_V, "—");
	if (s->pil_var)
		snprintf(v[5], SIS_V, "%s%d,%d °C", s->pil_c10 < 0 ? "−" : "", abs(s->pil_c10) / 10, abs(s->pil_c10) % 10);
	else
		snprintf(v[5], SIS_V, "—");
	snprintf(v[6], SIS_V, "%s", s->yuk);
	snprintf(v[7], SIS_V, "—");
	if (s->bel_top_kb > 0) {
		usb_boyut_yazi(s->bel_mus_kb * 1024, c, sizeof(c));
		usb_boyut_yazi(s->bel_top_kb * 1024, d, sizeof(d));
		snprintf(v[7], SIS_V, "%s / %s", c, d);
	}
	snprintf(v[8], SIS_V, "—");
	if (s->disk_top > 0) {
		usb_boyut_yazi(s->disk_bos, c, sizeof(c));
		usb_boyut_yazi(s->disk_top, d, sizeof(d));
		snprintf(v[8], SIS_V, "%s / %s", c, d);
	}
	snprintf(v[9], SIS_V, "%s", s->wifi_sev[0] ? s->wifi_sev : "—");
	snprintf(v[10], SIS_V, "%s", s->wifi_yas[0] ? s->wifi_yas : "ölçüm yok");
	snprintf(v[11], SIS_V, "%s", s->wifi_hiz);	/* bos: satir gizlenir */
}

/* masa sinamasi icin tek metin (satirlar \n ile) */
static void sistem_metin(const struct sistem *s, char *o, size_t n)
{
	char v[SIS_N][SIS_V], ust[64], alt[64];
	size_t k = 0;
	int i;

	sistem_alanlar(s, v);
	o[0] = 0;
	for (i = 0; i < SIS_N && k + 1 < n; i++) {
		if (i == SIS_N - 1 && !v[i][0])
			continue;	/* hiz satiri gizli */
		k += (size_t)snprintf(o + k, n - k, "%s%s: %s", i ? "\n" : "", k_sis_ad[i], v[i]);
	}
	if (sdio_uyari_metin(&s->sdio, ust, sizeof(ust), alt, sizeof(alt)) && k + 1 < n)
		snprintf(o + k, n - k, "\nUyarı: %s | %s", ust, alt);
}

/* ---------------------------------------------------------------- ana ekran bildirim satiri (G127) */
/* Oncelik (ustteki kazanir): 1 Wi-Fi yok, 2 SDIO guvenli kip, 3 pil dusuk, 4 sicak (uyarilar, kehribar);
 * 5 USB onyukleme acik, 6 son guc degisimi 10 dk (bilgi). Yalniz kabugun zaten okudugu degerler. */
enum { BIL_YOK, BIL_WIFI, BIL_SDIO, BIL_PIL, BIL_SICAK, BIL_USB, BIL_GUC };
#define BIL_GUC_SN 600		/* guc olayi 10 dk gorunur */
#define BIL_PIL_ESIK 20		/* yuzde <= 20 ve pilde */
#define BIL_SICAK_ESIK 55	/* SoC >= 55 C */

/* harici <-> pil gecisi (gsn 0 = pilde; 1/2 harici/sarj). Ilk ornek olay degil. */
struct guc_olay {
	int onceki;		/* -1: henuz ornek yok */
	int var, pile;		/* son olay: pile = pile gecti */
	long up;		/* olay anindaki uptime sn */
	time_t zt;		/* olay anindaki duvar saati */
};

static void guc_olay_isle(struct guc_olay *o, int gsn, long up, time_t zt)
{
	if (o->onceki >= 0 && (o->onceki == 0) != (gsn == 0)) {
		o->var = 1;
		o->pile = gsn == 0;
		o->up = up;
		o->zt = zt;
	}
	o->onceki = gsn;
}

struct bil_g {
	int wifi_yok;
	int sdio_dustu;
	int pil_var, yuzde, gsn;
	int soc_var, soc_c;
	char usb_ad[USB_AD_MAX + 4];	/* bos: onyukleme kapali */
	const struct guc_olay *guc;
	long up;
};

/* donus: BIL_*; metin ve uyari (1: kehribar) doldurulur */
static int bildirim_sec(const struct bil_g *g, char *o, size_t n, int *uyari)
{
	*uyari = 1;
	o[0] = 0;
	if (g->wifi_yok) {
		snprintf(o, n, "Wi-Fi bağlı değil");
		return BIL_WIFI;
	}
	if (g->sdio_dustu) {
		snprintf(o, n, "Wi-Fi yavaş kipte (SDIO)");
		return BIL_SDIO;
	}
	if (g->pil_var && g->yuzde <= BIL_PIL_ESIK && g->gsn == 0) {
		snprintf(o, n, "Pil düşük · %%%d", g->yuzde);
		return BIL_PIL;
	}
	if (g->soc_var && g->soc_c >= BIL_SICAK_ESIK) {
		snprintf(o, n, "İşlemci sıcak · %d °C", g->soc_c);
		return BIL_SICAK;
	}
	*uyari = 0;
	if (g->usb_ad[0]) {
		snprintf(o, n, "USB önyükleme: %.48s", g->usb_ad);
		return BIL_USB;
	}
	if (g->guc && g->guc->var && g->up >= g->guc->up && g->up - g->guc->up < BIL_GUC_SN) {
		char sa[16], ta[8];

		zaman_yaz(g->guc->zt, sa, sizeof(sa), ta, sizeof(ta));	/* tarih kullanilmaz */
		snprintf(o, n, "%s · %s", sa, g->guc->pile ? "Pile geçti" : "Harici güce geçti");
		return BIL_GUC;
	}
	return BIL_YOK;
}

/* dokununca acilacak sayfa (sayfa_ac): Wi-Fi -> Ayarlar (1), SDIO/sicak -> Sistem (4), pil/guc -> Pil (2), USB (3) */
static int bildirim_hedef(int tur)
{
	switch (tur) {
	case BIL_WIFI: return 1;
	case BIL_SDIO:
	case BIL_SICAK: return 4;
	case BIL_PIL:
	case BIL_GUC: return 2;
	case BIL_USB: return 3;
	}
	return 0;
}

/* ---------------------------------------------------------------- kilit ekrani: SHA-256 + PIN ozeti (G125) */
static const uint32_t k_sha_k[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

#define ROR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha_blok(uint32_t *h, const uint8_t *p)
{
	uint32_t w[64], a, b, c, d, e, f, g, hh, t1, t2;
	int i;

	for (i = 0; i < 16; i++)
		w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
	for (i = 16; i < 64; i++) {
		uint32_t s0 = ROR32(w[i - 15], 7) ^ ROR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
		uint32_t s1 = ROR32(w[i - 2], 17) ^ ROR32(w[i - 2], 19) ^ (w[i - 2] >> 10);

		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4]; f = h[5]; g = h[6]; hh = h[7];
	for (i = 0; i < 64; i++) {
		t1 = hh + (ROR32(e, 6) ^ ROR32(e, 11) ^ ROR32(e, 25)) + ((e & f) ^ (~e & g)) + k_sha_k[i] + w[i];
		t2 = (ROR32(a, 2) ^ ROR32(a, 13) ^ ROR32(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
		hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
	}
	h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

/* tek atis SHA-256 (girdi <= 4 KB); cikti 64 hex + NUL */
static void sha256_hex(const void *m, size_t n, char *out)
{
	uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
	uint8_t blok[128];
	const uint8_t *p = m;
	size_t i, kalan = n % 64, tam = n - kalan, son;
	uint64_t bit = (uint64_t)n * 8;

	for (i = 0; i < tam; i += 64)
		sha_blok(h, p + i);
	memset(blok, 0, sizeof(blok));
	memcpy(blok, p + tam, kalan);
	blok[kalan] = 0x80;
	son = kalan < 56 ? 64 : 128;
	for (i = 0; i < 8; i++)
		blok[son - 1 - i] = (uint8_t)(bit >> (8 * i));
	sha_blok(h, blok);
	if (son == 128)
		sha_blok(h, blok + 64);
	for (i = 0; i < 8; i++)
		snprintf(out + 8 * i, 9, "%08x", h[i]);
}

/* OZET = sha256(TUZ_ASCII + PIN_ASCII) (TUZ'un 16 hex karakteri metin olarak; SSH'den: printf '%s%s' TUZ PIN | sha256sum) */
static void kilit_ozet(const char *tuz, const char *pin, char *out)
{
	char b[64];

	snprintf(b, sizeof(b), "%.16s%.12s", tuz, pin);
	sha256_hex(b, strlen(b), out);
	memset(b, 0, sizeof(b));
}

static int hex_mi(const char *s, size_t n)
{
	size_t i;

	if (strlen(s) != n)
		return 0;
	for (i = 0; i < n; i++)
		if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
			return 0;
	return 1;
}

static int kilit_tuz_uret(char *out)
{
	uint8_t r[8];
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC), i;
	ssize_t k;

	if (fd < 0)
		return -1;
	k = read(fd, r, sizeof(r));
	close(fd);
	if (k != (ssize_t)sizeof(r))
		return -1;
	for (i = 0; i < 8; i++)
		snprintf(out + 2 * i, 3, "%02x", r[i]);
	return 0;
}

/* dosya: "ETKIN=0|1" + (PIN varsa) "TUZ=<hex16>" "OZET=<hex64>"; yok ya da bozuk -> kapali, PIN yok */
static void kilit_ayrisitir(const char *b, int *etkin, char *tuz, char *ozet, int *pin_var)
{
	char v[80];

	*etkin = 0;
	*pin_var = 0;
	tuz[0] = ozet[0] = 0;
	if (alan_al(b, "ETKIN", v, sizeof(v)) && v[0] == '1' && !v[1])
		*etkin = 1;
	if (alan_al(b, "TUZ", v, sizeof(v)) && hex_mi(v, 16)) {
		char t[17];

		memcpy(t, v, 16);
		t[16] = 0;
		if (alan_al(b, "OZET", v, sizeof(v)) && hex_mi(v, 64)) {
			memcpy(tuz, t, 17);
			memcpy(ozet, v, 64);
			ozet[64] = 0;
			*pin_var = 1;
		}
	}
}

static int g_k_etkin, g_k_pin_var;
static char g_k_tuz[17], g_k_ozet[65];

static const char *kilit_yol(void)
{
	return yol("KK_KILIT", "/var/lib/kk-kok/kabuk-kilit");
}

static void kilit_yukle(void)
{
	char b[512];

	if (oku(kilit_yol(), b, sizeof(b)) > 0)
		kilit_ayrisitir(b, &g_k_etkin, g_k_tuz, g_k_ozet, &g_k_pin_var);
	else {
		g_k_etkin = g_k_pin_var = 0;
		g_k_tuz[0] = g_k_ozet[0] = 0;
	}
}

/* tmp + rename, mod 0600; 0 = tamam */
static int kilit_kaydet(int etkin, int pin_var, const char *tuz, const char *ozet)
{
	const char *p = kilit_yol();
	char gecici[320], b[200];
	int fd, n;

	snprintf(gecici, sizeof(gecici), "%s.tmp", p);
	n = snprintf(b, sizeof(b), "ETKIN=%d\n", etkin ? 1 : 0);
	if (pin_var)
		n += snprintf(b + n, sizeof(b) - (size_t)n, "TUZ=%s\nOZET=%s\n", tuz, ozet);
	fd = open(gecici, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return -1;
	if (fchmod(fd, 0600) != 0 || write(fd, b, (size_t)n) != n || fsync(fd) != 0) {
		close(fd);
		unlink(gecici);
		return -1;
	}
	close(fd);
	if (rename(gecici, p) != 0) {
		unlink(gecici);
		return -1;
	}
	return 0;
}

static int kilit_pin_dogru(const char *pin)
{
	char o[65];
	unsigned fark = 0;
	int i;

	if (!g_k_pin_var)
		return 0;
	kilit_ozet(g_k_tuz, pin, o);
	for (i = 0; i < 64; i++)
		fark |= (unsigned)(o[i] ^ g_k_ozet[i]);
	memset(o, 0, sizeof(o));
	return fark == 0;
}

/* yanlis sayaci: 5 ardisik yanlis -> 30 sn bekleme (bekleme sirasinda girdi islenmez); basarida sifirlanir */
struct kilit_say {
	int yanlis, bekliyor;
	uint32_t bitis;
};

static int kilit_yanlis_isle(struct kilit_say *k, uint32_t simdi)	/* 1 = bekleme basladi */
{
	if (++k->yanlis >= KILIT_HAK) {
		k->yanlis = 0;
		k->bekliyor = 1;
		k->bitis = simdi + KILIT_BEKLEME_MS;
		return 1;
	}
	return 0;
}

static int kilit_bekle_sn(struct kilit_say *k, uint32_t simdi)	/* kalan sn (0 = bekleme yok) */
{
	int32_t kalan;

	if (!k->bekliyor)
		return 0;
	kalan = (int32_t)(k->bitis - simdi);
	if (kalan <= 0) {
		k->bekliyor = 0;
		return 0;
	}
	return (kalan + 999) / 1000;
}

static void kilit_log(const char *s)	/* yalniz masa sinamasi (KK_SINAMA_LOG); PIN hicbir yere yazilmaz */
{
	const char *p = getenv("KK_SINAMA_LOG");
	FILE *f;

	if (!p || !*p)
		return;
	f = fopen(p, "a");
	if (f) {
		fprintf(f, "kilit: %s\n", s);
		fclose(f);
	}
}

/* ---------------------------------------------------------------- tema */
struct tema {
	uint32_t zemin;
	uint32_t kart[5], kart_bas[5], kenar;
	int kenar_w, chip_var;
	uint32_t chip[5], simge;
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
		.kart = { 0x161E29, 0x161E29, 0x161E29, 0x161E29, 0x161E29 },
		.kart_bas = { 0x0F1620, 0x0F1620, 0x0F1620, 0x0F1620, 0x0F1620 }, .kenar = 0x233041,
		.kenar_w = 2, .chip_var = 1, .chip = { 0x22D3EE, 0x34D399, 0x94A3B8, 0xFBBF24, 0xA78BFA }, .simge = 0x0B0F14,
		.baslik_k = 0xF1F5F9, .alt_k = 0x8B98A9, .sayfa_metin = 0xF1F5F9, .sayfa_alt = 0x8B98A9,
		.pill_bg = 0x233041, .pill_tx = 0x8B98A9,
		.vurgu = 0x34D399, .pasif = 0x2B3646, .soluk = 0x8B98A9,
		.panel = 0x161E29, .panel_kenar = 0x233041, .seg_kapali = 0x233041, .seg_acik_tx = 0x0B0F14,
		.serit_bg = 0x161E29, .toast_bg = 0x233041,
	},
	{	/* B: renkli */
		.zemin = 0x0D1F45,
		.kart = { 0x22D3EE, 0x2DD4BF, 0x93C5FD, 0xC4B5FD, 0xFDBA74 },
		.kart_bas = { 0x1BA9BE, 0x24AA99, 0x769ECA, 0xA394D9, 0xE59A54 }, .kenar = 0,
		.kenar_w = 0, .chip_var = 0, .chip = { 0, 0, 0, 0, 0 }, .simge = 0x0B1B33,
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
static lv_font_t *f_k120;
static lv_font_t *f_26, *f_28, *f_30, *f_32, *f_34, *f_46, *f_k26, *f_k30, *f_k40, *f_k46, *f_k64;
static lv_obj_t *g_sdio_uy;
static lv_obj_t *g_scr, *g_saat, *g_wbar[4], *g_pil_yazi, *g_pil_govde, *g_pil_uc, *g_pil_dolgu, *g_pil_et;
static lv_obj_t *g_simsek, *g_baslik, *g_tarih, *g_serit, *g_serit_et, *g_toast, *g_toast_et;
static lv_obj_t *g_panel, *g_slider, *g_par_et, *g_par_yuzde, *g_wifi_et, *g_tut, *g_tema_et;
static lv_obj_t *g_seg[2], *g_seg_et[2];
static struct kart g_kart[5];
static lv_timer_t *g_toast_t, *g_par_t;
static int32_t g_panel_y = -PANEL_H, g_surukle_bas;
static int g_surukle_acik;
static struct wifi g_w;
static struct hiz g_hz;
static struct guc_olay g_guc = { .onceki = -1 };
static lv_obj_t *g_bil, *g_bil_et, *g_bil_ok;	/* ana ekran bildirim satiri */
static int g_bil_tur;
static void bildirim_yenile(void);
static void bil_cb(lv_event_t *e);
static struct pil g_p;
static int g_cpu = -1000;
static int g_klt_acik, g_kilitli;	/* kilit katmani gorunur / kilitli (PIN ayarlama akisinda gorunur ama kilitli degil) */

/* sayfalar: 0 ana, 1 ayarlar, 2 pil, 3 usb, 4 sistem, 5 makro, 6 dokunmatik yuzey */
static int g_sayfa, g_pil_geri;
static int32_t g_surukle_yol;
static lv_obj_t *g_pg_ayar, *g_pg_pil, *g_pg_sis, *g_pg_makro, *g_pg_pad, *g_pil_alan;
static lv_obj_t *g_slider2, *g_par_yuzde2, *g_seg2[2], *g_seg2_et[2];
#define NREG 512
static lv_obj_t *g_rk[NREG], *g_rm[NREG], *g_ra[NREG];	/* tema kayitlari: kart, ana yazi, ikincil yazi */
static int g_nrk, g_nrm, g_nra;
static lv_obj_t *g_ay_pil_v, *g_ay_wifi_v, *g_ay_wifi_y, *g_ay_wifi_h;
static lv_obj_t *g_pg_yuzde, *g_pg_durum, *g_pg_kart[2];
static lv_obj_t *g_pg_sl[2][3], *g_pg_sv[2][3];
static lv_obj_t *g_kip_blok, *g_kseg[2], *g_kseg_ad[2], *g_kseg_alt[2], *g_kip_onay, *g_kip_onay_et, *g_kip_onay_alt;
static lv_obj_t *g_kip_ok, *g_kip_ok_et, *g_kip_vaz, *g_kip_vaz_et, *g_kip_not;
static int g_kip_bek;		/* onay bekleyen kip (1/2), 0 yok */
static uint32_t g_kip_bek_ms;
static char g_surum_uname[65];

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
	if (!g_toast)
		return;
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

static void par_ui_esitle(int s, const lv_obj_t *kaynak);

static void panel_ac_kapa(int ac)
{
	lv_anim_t a;
	int b;

	if (ac && (b = parlak_oku()) > 0)
		par_ui_esitle(par_seviye_den_slider(b), NULL);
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
		g_surukle_yol = 0;
	} else if (k == LV_EVENT_PRESSING) {
		lv_indev_get_vect(lv_indev_active(), &v);
		g_surukle_yol += abs(v.x) + abs(v.y);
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

/* iki kaydirici (hizli panel + Ayarlar) birbirine esitlenir; kalici yazma tek kuyruktan */
static void par_ui_esitle(int s, const lv_obj_t *kaynak)
{
	char b[16];

	snprintf(b, sizeof(b), "%%%d", s);
	if (g_slider && g_slider != kaynak)
		lv_slider_set_value(g_slider, s, LV_ANIM_OFF);
	if (g_slider2 && g_slider2 != kaynak)
		lv_slider_set_value(g_slider2, s, LV_ANIM_OFF);
	if (g_par_yuzde)
		yazi_if(g_par_yuzde, b);
	if (g_par_yuzde2)
		yazi_if(g_par_yuzde2, b);
}

static void slider_cb(lv_event_t *e)
{
	lv_event_code_t k = lv_event_get_code(e);
	lv_obj_t *sl = lv_event_get_target_obj(e);
	int s = (int)lv_slider_get_value(sl);

	if (k == LV_EVENT_PRESSED) {
		g_slider_basili = 1;
		g_slider_son = mono_ms();
	} else if (k == LV_EVENT_VALUE_CHANGED) {
		par_ui_esitle(s, sl);
		g_par_bekleyen = s;
		par_planla();
		g_par_kal_bek = s;
		g_par_kal_ms = g_slider_son = mono_ms();
	} else if (k == LV_EVENT_RELEASED || k == LV_EVENT_PRESS_LOST) {
		g_slider_basili = 0;
		g_slider_son = mono_ms();
		g_par_bekleyen = s;
		par_planla();
		if (g_par_kal_bek >= 0)
			g_par_kal_ms = mono_ms();	/* 5 sn bu andan baslar */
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

static void sayfa_ac(int s);
static int tap_ok(void);

static void kart_cb(lv_event_t *e)
{
	int i = (int)(intptr_t)lv_event_get_user_data(e);

	if (!tap_ok())
		return;
	if (i == 2)
		sayfa_ac(1);	/* Ayarlar sayfasi */
	else if (i == 3)
		sayfa_ac(3);	/* USB onyukleme sayfasi */
	else if (i == 4)
		sayfa_ac(5);	/* Makro sayfasi */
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
	} else if (tur == 3) {	/* usb: bellek cubugu */
		cizgi(ly, ox, oy, 40, 56, 80, 56, 8, c, 1);
		cizgi(ly, ox, oy, 40, 56, 40, 104, 8, c, 1);
		cizgi(ly, ox, oy, 80, 56, 80, 104, 8, c, 1);
		cizgi(ly, ox, oy, 40, 104, 80, 104, 8, c, 1);
		cizgi(ly, ox, oy, 48, 24, 72, 24, 8, c, 1);
		cizgi(ly, ox, oy, 48, 24, 48, 56, 8, c, 1);
		cizgi(ly, ox, oy, 72, 24, 72, 56, 8, c, 1);
		daire(ly, ox, oy, 60, 84, 8, 0, c);
	} else if (tur == 4) {	/* makro: tus izgarasi */
		int r, k;

		cizgi(ly, ox, oy, 22, 30, 98, 30, 7, c, 1);
		cizgi(ly, ox, oy, 22, 90, 98, 90, 7, c, 1);
		cizgi(ly, ox, oy, 22, 30, 22, 90, 7, c, 1);
		cizgi(ly, ox, oy, 98, 30, 98, 90, 7, c, 1);
		for (r = 0; r < 2; r++)
			for (k = 0; k < 3; k++)
				daire(ly, ox, oy, 38 + k * 22, 48 + r * 24, 6, 0, c);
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

/* ---------------------------------------------------------------- sayfalar: Ayarlar ve Pil (G123) */
static lv_obj_t *g_pg_ipucu, *g_ay_sys;
static int g_gsn;	/* son guc sinifi: 0 pilde, 1 harici, 2 sarj oluyor */
static long g_son_sensor, g_son_pil;

static void sensor_yenile(int pil_de);
static void sayfa_yenile(void);

/* dokunus mu (jest degil)? jestten sonra gelen CLICKED yok sayilir */
static int g_sw_x0, g_sw_y0, g_sw_aktif, g_sw_oldu;	/* sayfadan sagdan kaydirma ile geri */

static int tap_ok(void)
{
	return !g_sw_oldu;
}

static void reg_k(lv_obj_t *o) { if (g_nrk < NREG) g_rk[g_nrk++] = o; }

static lv_obj_t *mk_et(lv_obj_t *ata, lv_font_t *f, int alt, const char *s)
{
	lv_obj_t *l = etiket(ata, f, 0, s);

	if (alt) {
		if (g_nra < NREG) g_ra[g_nra++] = l;
	} else if (g_nrm < NREG) {
		g_rm[g_nrm++] = l;
	}
	return l;
}

static lv_obj_t *mk_kart(lv_obj_t *ata, int x, int y, int w, int h)
{
	lv_obj_t *o = kutu(ata, w, h, 0, 36);

	lv_obj_set_pos(o, x, y);
	reg_k(o);
	return o;
}

static lv_obj_t *mk_dugme(lv_obj_t *ata, int x, int y, int w, int h, lv_event_cb_t cb, int ud)
{
	lv_obj_t *o = kutu(ata, w, h, 0, 36);

	lv_obj_set_pos(o, x, y);
	lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, (void *)(intptr_t)ud);
	return o;
}

static void ana_goster(int g)
{
	lv_obj_t *o[8] = { g_baslik, g_tarih, g_serit, g_kart[0].k, g_kart[1].k, g_kart[2].k, g_kart[3].k, g_kart[4].k };
	int i;

	for (i = 0; i < 8; i++) {
		if (g)
			lv_obj_remove_flag(o[i], LV_OBJ_FLAG_HIDDEN);
		else
			lv_obj_add_flag(o[i], LV_OBJ_FLAG_HIDDEN);
	}
	if (g_bil) {	/* bildirim satiri: yalniz ana ekranda ve gosterilecek bir sey varsa */
		if (g && g_bil_tur)
			lv_obj_remove_flag(g_bil, LV_OBJ_FLAG_HIDDEN);
		else
			lv_obj_add_flag(g_bil, LV_OBJ_FLAG_HIDDEN);
	}
}

/* ---- sarj kipi: iki adimli onay; yazma yalniz Onayla'da */
static int kip_uygula(int k)
{
	if (kip_sysfs_yaz(k) != 0)
		return -1;
	kip_kalici_yaz(k);	/* kalici dosya basarisiz olsa da kip uygulandi */
	return 0;
}

static void kip_vazgec(void)
{
	g_kip_bek = 0;
	if (g_kip_onay) {
		lv_obj_add_flag(g_kip_onay, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_y(g_kip_not, 260);
	}
}

static void kip_zaman(uint32_t simdi)
{
	if (g_kip_bek && simdi - g_kip_bek_ms >= KIP_ONAY_MS)
		kip_vazgec();
}

static void kip_iste(int k)
{
	char b[80];

	if (!g_kip_onay || k < 1 || k > 2 || k == g_p.kip)
		return;
	g_kip_bek = k;
	g_kip_bek_ms = mono_ms();
	snprintf(b, sizeof(b), "Şarj kipi %s olsun mu?", k == 2 ? "Mobil" : "Sunucu");
	lv_label_set_text(g_kip_onay_et, b);
	lv_label_set_text(g_kip_onay_alt, k == 2 ? "Pil %90–95 arasına kadar şarj olur. 10 sn içinde onaylanmazsa vazgeçilir."
						 : "Şarj %50–62'de durur, pil boşalmaz. 10 sn içinde onaylanmazsa vazgeçilir.");
	lv_obj_remove_flag(g_kip_onay, LV_OBJ_FLAG_HIDDEN);
	lv_obj_set_y(g_kip_not, 540);
}

static void kip_onayla(void)
{
	int k = g_kip_bek;

	if (!k)
		return;
	kip_vazgec();
	if (kip_uygula(k) == 0) {
		g_p.kip = k;
		toast_goster(k == 2 ? "Şarj kipi: Mobil" : "Şarj kipi: Sunucu");
	} else {
		toast_goster("Şarj kipi yazılamadı");
	}
	sayfa_yenile();
}

static void kseg_cb(lv_event_t *e)
{
	if (tap_ok())
		kip_iste((int)(intptr_t)lv_event_get_user_data(e) + 1);
}

static void kip_ok_cb(lv_event_t *e) { (void)e; if (tap_ok()) kip_onayla(); }
static void kip_vaz_cb(lv_event_t *e) { (void)e; kip_vazgec(); }

static lv_obj_t *g_pg_usb;
static void usb_onay_vazgec(void);

/* ---- sayfa gecisleri */
static void sayfa_ac(int s)
{
	if (s == g_sayfa)
		return;
	if (g_sayfa == 2 && s != 2)
		kip_vazgec();
	if (g_sayfa == 3 && s != 3)
		usb_onay_vazgec();
	g_sayfa = s;
	sayfa_log(s);
	ana_goster(s == 0);
	if (s == 1)
		lv_obj_remove_flag(g_pg_ayar, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(g_pg_ayar, LV_OBJ_FLAG_HIDDEN);
	if (s == 2)
		lv_obj_remove_flag(g_pg_pil, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(g_pg_pil, LV_OBJ_FLAG_HIDDEN);
	if (s == 3)
		lv_obj_remove_flag(g_pg_usb, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(g_pg_usb, LV_OBJ_FLAG_HIDDEN);
	if (s == 4)
		lv_obj_remove_flag(g_pg_sis, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(g_pg_sis, LV_OBJ_FLAG_HIDDEN);
	if (s == 5)
		lv_obj_remove_flag(g_pg_makro, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(g_pg_makro, LV_OBJ_FLAG_HIDDEN);
	if (s == 6)
		lv_obj_remove_flag(g_pg_pad, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(g_pg_pad, LV_OBJ_FLAG_HIDDEN);
	if (s) {
		if (g_pasif)
			return;	/* karanlikta okuma yok; uyaninca tik_cb yeniler */
		g_son_sensor = g_son_pil = uptime_sn();
		sensor_yenile(1);
		if (s == 3 || s == 5 || s == 6)
			usb_oku_simdi();
		if (s == 5) {
			makro_yukle();
			makro_ui();
		} else if (s == 6) {
			makro_ui();
		}
		lv_obj_invalidate(g_scr);
	}
}

static void sayfa_geri(void)
{
	if ((g_sayfa == 2 && g_pil_geri) || g_sayfa == 4)
		sayfa_ac(1);
	else if (g_sayfa == 6)
		sayfa_ac(5);
	else
		sayfa_ac(0);
}

static void geri_cb(lv_event_t *e) { (void)e; if (tap_ok()) sayfa_geri(); }

/* LVGL jesti yerine kendi denetimimiz: basma ve birakma noktalari (indev olaylari) */
static void sw_cb(lv_event_t *e)
{
	lv_indev_t *i = lv_indev_active();
	lv_point_t p;
	lv_event_code_t c = lv_event_get_code(e);
	int dx, dy;

	if (!i)
		return;
	lv_indev_get_point(i, &p);
	if (c == LV_EVENT_PRESSED) {
		g_sw_x0 = p.x;
		g_sw_y0 = p.y;
		g_sw_aktif = g_sayfa > 0 && g_sayfa != 6 && !g_klt_acik;
		g_sw_oldu = 0;
		return;
	}
	if (c != LV_EVENT_RELEASED || !g_sw_aktif || g_slider_basili || mono_ms() - g_slider_son < 500)
		return;
	dx = p.x - g_sw_x0;
	dy = p.y - g_sw_y0;
	if (dx > 200 && abs(dy) * 2 < dx) {
		g_sw_aktif = 0;
		g_sw_oldu = 1;
		sayfa_geri();
	}
}

static void ay_pil_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok())
		return;
	g_pil_geri = 1;
	sayfa_ac(2);
}

static void ay_sis_cb(lv_event_t *e)
{
	(void)e;
	if (tap_ok())
		sayfa_ac(4);
}

static void ust_pil_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok() || g_surukle_yol > 30 || g_surukle_acik)
		return;
	g_pil_geri = 0;
	if (g_sayfa != 2)
		sayfa_ac(2);
}

static void kseg_boya(void)
{
	const struct tema *t = &TM;
	int i;

	if (!g_kseg[0])
		return;
	for (i = 0; i < 2; i++) {
		int acik = g_p.kip == i + 1;

		lv_obj_set_style_bg_color(g_kseg[i], lv_color_hex(acik ? t->vurgu : t->seg_kapali), 0);
		yazi_renk(g_kseg_ad[i], acik ? t->seg_acik_tx : t->sayfa_metin);
		yazi_renk(g_kseg_alt[i], acik ? t->seg_acik_tx : t->sayfa_alt);
	}
}

static lv_obj_t *sayfa_kap(lv_obj_t *ata, int W, const char *baslik)
{
	lv_obj_t *pg = kutu(ata, W, 2312 - UST_H, 0, 0), *geri, *l;

	lv_obj_set_pos(pg, 0, UST_H);
	lv_obj_add_flag(pg, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	geri = mk_dugme(pg, 0, 4, 190, 112, geri_cb, 0);
	lv_obj_set_style_bg_opa(geri, LV_OPA_TRANSP, 0);
	l = mk_et(geri, f_k64, 0, "‹");
	lv_obj_align(l, LV_ALIGN_LEFT_MID, KENAR, -4);
	l = mk_et(pg, f_k46, 0, baslik);
	lv_obj_set_pos(l, KENAR + 90, 30);
	return pg;
}

static void kart_baslik(lv_obj_t *k, const char *ad, int h, lv_obj_t **deger)
{
	lv_obj_t *l = mk_et(k, f_k40, 0, ad);

	if (deger) {
		lv_obj_set_pos(l, 40, 24);
		*deger = mk_et(k, f_32, 1, "");
		lv_obj_set_pos(*deger, 40, h - 66);
	} else {
		lv_obj_align(l, LV_ALIGN_LEFT_MID, 40, 0);
	}
}

/* ---------------------------------------------------------------- USB onyukleme sayfasi (G124) */
static lv_obj_t *g_ub_sat[USB_IMAJ_MAX], *g_ub_sat_ad[USB_IMAJ_MAX], *g_ub_sat_bo[USB_IMAJ_MAX];
static lv_obj_t *g_ub_nokta[USB_IMAJ_MAX], *g_ub_bos, *g_ub_sw, *g_ub_sw_dugme, *g_ub_durum, *g_ub_dugme, *g_ub_dugme_et;
static lv_obj_t *g_ub_onay, *g_ub_onay_et, *g_ub_onay_alt, *g_ub_ok, *g_ub_ok_et, *g_ub_vaz, *g_ub_vaz_et;
static int g_ub_sw_acik, g_ub_onay_var, g_ub_onay_yalniz;
static uint32_t g_ub_onay_ms;
static char g_ub_onay_ad[USB_AD_MAX];

#define USB_HATA_RENK 0xF87171

/* ana ekran karti: imaj yoksa sonuk; mod aciksa vurgu renginde "Açık" rozeti */
static void usb_kart_boya(void)
{
	const struct tema *t = &TM;
	struct kart *k = &g_kart[3];
	int yok = g_ui_n == 0 && !usb_acik(&g_ud), acik = g_ub_var && usb_acik(&g_ud);
	lv_color_t zem = lv_color_hex(t->zemin);

	if (!k->k)
		return;
	if (yok) {	/* sonuk: renkler zemine dogru karisir (nesne saydamligi kullanilmaz) */
		lv_obj_set_style_bg_color(k->k, lv_color_mix(lv_color_hex(t->kart[3]), zem, 90), 0);
		lv_obj_set_style_bg_color(k->k, lv_color_mix(lv_color_hex(t->kart_bas[3]), zem, 90), LV_STATE_PRESSED);
		lv_obj_set_style_border_color(k->k, lv_color_mix(lv_color_hex(t->kenar), zem, 90), 0);
		lv_obj_set_style_bg_color(k->chip, lv_color_mix(lv_color_hex(t->chip[3]), zem, 80), 0);
		lv_obj_set_style_text_color(k->baslik, lv_color_mix(lv_color_hex(t->baslik_k), zem, 120), 0);
		lv_obj_set_style_text_color(k->alt, lv_color_mix(lv_color_hex(t->alt_k), zem, 120), 0);
		lv_obj_set_style_text_color(k->ok, lv_color_mix(lv_color_hex(t->alt_k), zem, 100), 0);
	} else {
		lv_obj_set_style_bg_color(k->k, lv_color_hex(t->kart[3]), 0);
		lv_obj_set_style_bg_color(k->k, lv_color_hex(t->kart_bas[3]), LV_STATE_PRESSED);
		lv_obj_set_style_border_color(k->k, lv_color_hex(t->kenar), 0);
		lv_obj_set_style_bg_color(k->chip, lv_color_hex(t->chip[3]), 0);
		yazi_renk(k->baslik, t->baslik_k);
		yazi_renk(k->alt, t->alt_k);
		yazi_renk(k->ok, t->alt_k);
	}
	lv_obj_set_style_bg_color(k->pill, lv_color_hex(t->vurgu), 0);
	yazi_renk(k->pill_et, t->seg_acik_tx);
	if (acik)
		lv_obj_remove_flag(k->pill, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(k->pill, LV_OBJ_FLAG_HIDDEN);
	lv_obj_invalidate(k->simge);
}

static void usb_boya(void)
{
	const struct tema *t = &TM;
	int i, acik, devre, sw;

	if (!g_pg_usb)
		return;
	acik = usb_acik(&g_ud);
	devre = usb_mesgul() || (!acik && g_ui_n == 0);
	sw = acik ? g_ud.yalniz : g_ub_sw_acik;
	lv_obj_set_style_bg_color(g_pg_usb, lv_color_hex(t->zemin), 0);
	for (i = 0; i < USB_IMAJ_MAX; i++) {
		int sec = i == g_ui_sec;

		lv_obj_set_style_bg_color(g_ub_sat[i], lv_color_hex(sec ? t->vurgu : t->seg_kapali), 0);
		yazi_renk(g_ub_sat_ad[i], sec ? t->seg_acik_tx : t->sayfa_metin);
		yazi_renk(g_ub_sat_bo[i], sec ? t->seg_acik_tx : t->sayfa_alt);
		lv_obj_set_style_bg_color(g_ub_nokta[i], lv_color_hex(t->seg_acik_tx), 0);
		lv_obj_set_style_bg_opa(g_ub_nokta[i], sec ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
	}
	lv_obj_set_style_bg_color(g_ub_sw, lv_color_hex(sw ? t->vurgu : t->pasif), 0);
	lv_obj_set_style_bg_color(g_ub_sw_dugme, lv_color_hex(sw ? t->seg_acik_tx : t->sayfa_metin), 0);
	lv_obj_set_x(g_ub_sw_dugme, sw ? 130 - 56 - 6 : 6);
	yazi_renk(g_ub_durum, g_ub_hata[0] ? USB_HATA_RENK : (acik && !usb_mesgul() ? t->vurgu : t->sayfa_alt));
	lv_obj_set_style_bg_color(g_ub_dugme, lv_color_hex(devre ? t->seg_kapali : t->vurgu), 0);
	yazi_renk(g_ub_dugme_et, devre ? t->sayfa_alt : t->seg_acik_tx);
	lv_obj_set_style_bg_color(g_ub_ok, lv_color_hex(t->vurgu), 0);
	yazi_renk(g_ub_ok_et, t->seg_acik_tx);
	lv_obj_set_style_bg_color(g_ub_vaz, lv_color_hex(t->seg_kapali), 0);
	yazi_renk(g_ub_vaz_et, t->sayfa_metin);
	usb_kart_boya();
}

/* liste, durum satiri, ana kart alt yazisi; veri ya da istek degisince */
/* onyukleme acikken kullaniciya gorunen imaj adi (listede 'gor', yoksa dosya tabani); kapaliyken bos */
static void usb_acik_gorunen(char *g, size_t n)
{
	int i;

	g[0] = 0;
	if (!usb_acik(&g_ud))
		return;
	usb_kopya(g, n, usb_taban(g_ud.dosya));
	for (i = 0; i < g_ui_n; i++)
		if (!strcmp(g_ui[i].ad, g))
			snprintf(g, n, "%s", g_ui[i].gor);
}

static void usb_ui(void)
{
	char b[200], g[USB_AD_MAX + 4], bo[24];
	int i, acik = usb_acik(&g_ud), tur = usb_mesgul() ? g_ub_tur : 0;

	if (!g_pg_usb || !g_ub_var)
		return;
	for (i = 0; i < USB_IMAJ_MAX; i++) {
		if (i < g_ui_n) {
			lv_obj_remove_flag(g_ub_sat[i], LV_OBJ_FLAG_HIDDEN);
			yazi_if(g_ub_sat_ad[i], g_ui[i].gor);
			usb_boyut_yazi(g_ui[i].boyut, bo, sizeof(bo));
			yazi_if(g_ub_sat_bo[i], bo);
		} else {
			lv_obj_add_flag(g_ub_sat[i], LV_OBJ_FLAG_HIDDEN);
		}
	}
	if (g_ui_n)
		lv_obj_add_flag(g_ub_bos, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_remove_flag(g_ub_bos, LV_OBJ_FLAG_HIDDEN);
	usb_acik_gorunen(g, sizeof(g));
	usb_metin(&g_ud, tur, g_ub_hata, g, b, sizeof(b));
	yazi_if(g_ub_durum, b);
	yazi_if(g_ub_dugme_et, acik ? "Kapat" : "Aç");
	yazi_if(g_kart[3].alt, acik ? g : (g_ui_n ? g_ui[g_ui_sec].gor : "imaj yok"));
	usb_boya();
	makro_ui();
}

/* ---- onay karti (sarj kipi onayinin aynisi: Onayla/Vazgec, 10 sn zaman asimi) */
static void usb_onay_vazgec(void)
{
	g_ub_onay_var = 0;
	if (!g_ub_onay)
		return;
	lv_obj_add_flag(g_ub_onay, LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(g_ub_dugme, LV_OBJ_FLAG_HIDDEN);
}

static void usb_onay_zaman(uint32_t simdi)
{
	if (g_ub_onay_var && simdi - g_ub_onay_ms >= USB_ONAY_MS)
		usb_onay_vazgec();
}

static void usb_onay_ac(void)
{
	char b[260];

	if (!g_ub_onay || g_ui_n == 0 || usb_mesgul() || usb_acik(&g_ud))
		return;
	snprintf(g_ub_onay_ad, sizeof(g_ub_onay_ad), "%s", g_ui[g_ui_sec].ad);
	g_ub_onay_yalniz = g_ub_sw_acik;
	g_ub_onay_var = 1;
	g_ub_onay_ms = mono_ms();
	snprintf(b, sizeof(b), "%s salt okunur disk olarak bağlı bilgisayarda görünecek. %s", g_ui[g_ui_sec].gor,
		 g_ub_onay_yalniz ? "USB ağı 20 dk kapanır." : "USB ağı açık kalır.");
	lv_label_set_text(g_ub_onay_alt, b);
	lv_obj_add_flag(g_ub_dugme, LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(g_ub_onay, LV_OBJ_FLAG_HIDDEN);
}

static void usb_onayla(void)
{
	char ad[USB_AD_MAX];
	int y = g_ub_onay_yalniz;

	if (!g_ub_onay_var)
		return;
	snprintf(ad, sizeof(ad), "%s", g_ub_onay_ad);
	usb_onay_vazgec();
	usb_baslat(1, ad, y);
	usb_ui();
}

static void usb_sat_cb(lv_event_t *e)
{
	int i = (int)(intptr_t)lv_event_get_user_data(e);

	if (!tap_ok() || usb_mesgul() || usb_acik(&g_ud) || g_ub_onay_var || i >= g_ui_n)
		return;
	g_ui_sec = i;
	snprintf(g_ui_secad, sizeof(g_ui_secad), "%s", g_ui[i].ad);
	usb_ui();
}

static void usb_sw_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok() || usb_mesgul() || usb_acik(&g_ud) || g_ub_onay_var)
		return;
	g_ub_sw_acik = !g_ub_sw_acik;
	usb_boya();
	makro_ui();
}

static void usb_dugme_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok() || usb_mesgul())
		return;
	if (usb_acik(&g_ud)) {
		usb_baslat(2, "", 0);	/* Kapat: onay yok */
		usb_ui();
	} else {
		usb_onay_ac();
	}
}

static void usb_ok_cb(lv_event_t *e) { (void)e; if (tap_ok()) usb_onayla(); }
static void usb_vaz_cb(lv_event_t *e) { (void)e; usb_onay_vazgec(); }

static void usb_sayfa_kur(int W)
{
	lv_obj_t *k, *l;
	int i;

	g_pg_usb = sayfa_kap(g_scr, W, "USB önyükleme");
	k = mk_kart(g_pg_usb, KENAR, 140, KART_W, 508);	/* imaj listesi (en cok 4 satir) */
	for (i = 0; i < USB_IMAJ_MAX; i++) {
		g_ub_sat[i] = mk_dugme(k, 24, 12 + i * 124, KART_W - 48, 112, usb_sat_cb, i);
		lv_obj_add_flag(g_ub_sat[i], LV_OBJ_FLAG_HIDDEN);
		g_ub_nokta[i] = kutu(g_ub_sat[i], 36, 36, 0, 18);
		lv_obj_align(g_ub_nokta[i], LV_ALIGN_LEFT_MID, 28, 0);
		g_ub_sat_ad[i] = etiket(g_ub_sat[i], f_k40, 0, "");
		lv_label_set_long_mode(g_ub_sat_ad[i], LV_LABEL_LONG_DOT);
		lv_obj_set_width(g_ub_sat_ad[i], 600);
		lv_obj_align(g_ub_sat_ad[i], LV_ALIGN_LEFT_MID, 92, 0);
		g_ub_sat_bo[i] = etiket(g_ub_sat[i], f_32, 0, "");
		lv_obj_align(g_ub_sat_bo[i], LV_ALIGN_RIGHT_MID, -32, 0);
	}
	g_ub_bos = mk_et(k, f_k40, 1, "Önce imaj aktarılmalı");
	lv_obj_center(g_ub_bos);

	k = mk_kart(g_pg_usb, KENAR, 680, KART_W, 120);	/* Yalniz disk anahtari */
	lv_obj_add_flag(k, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(k, usb_sw_cb, LV_EVENT_CLICKED, NULL);
	l = mk_et(k, f_k40, 0, "Yalnız disk");
	lv_obj_align(l, LV_ALIGN_LEFT_MID, 40, 0);
	g_ub_sw = kutu(k, 130, 68, 0, 34);
	lv_obj_align(g_ub_sw, LV_ALIGN_RIGHT_MID, -40, 0);
	g_ub_sw_dugme = kutu(g_ub_sw, 56, 56, 0, 28);
	lv_obj_set_pos(g_ub_sw_dugme, 6, 6);
	l = mk_et(g_pg_usb, f_28, 1, "Bilgisayar diski görmezse işe yarar. USB ağı kapanır; 20 dk sonra kendiliğinden geri gelir.");
	lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(l, KART_W);
	lv_obj_set_pos(l, KENAR, 820);

	k = mk_kart(g_pg_usb, KENAR, 930, KART_W, 150);	/* durum satiri */
	g_ub_durum = etiket(k, f_32, 0, "Kapalı");
	lv_label_set_long_mode(g_ub_durum, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(g_ub_durum, KART_W - 80);
	lv_obj_align(g_ub_durum, LV_ALIGN_LEFT_MID, 40, 0);

	g_ub_dugme = mk_dugme(g_pg_usb, KENAR, 1110, KART_W, 130, usb_dugme_cb, 0);
	g_ub_dugme_et = etiket(g_ub_dugme, f_k46, 0, "Aç");
	lv_obj_center(g_ub_dugme_et);

	g_ub_onay = mk_kart(g_pg_usb, KENAR, 1110, KART_W, 340);	/* onay karti */
	lv_obj_add_flag(g_ub_onay, LV_OBJ_FLAG_HIDDEN);
	g_ub_onay_et = mk_et(g_ub_onay, f_k40, 0, "USB önyükleme açılsın mı?");
	lv_obj_set_pos(g_ub_onay_et, 32, 22);
	g_ub_onay_alt = mk_et(g_ub_onay, f_28, 1, "");
	lv_label_set_long_mode(g_ub_onay_alt, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(g_ub_onay_alt, KART_W - 64);
	lv_obj_set_pos(g_ub_onay_alt, 32, 84);
	g_ub_ok = mk_dugme(g_ub_onay, 32, 230, 436, 80, usb_ok_cb, 0);
	g_ub_ok_et = etiket(g_ub_ok, f_k40, 0, "Onayla");
	lv_obj_center(g_ub_ok_et);
	g_ub_vaz = mk_dugme(g_ub_onay, 500, 230, 436, 80, usb_vaz_cb, 0);
	g_ub_vaz_et = etiket(g_ub_vaz, f_k40, 0, "Vazgeç");
	lv_obj_center(g_ub_vaz_et);
}

/* zamanlayici: istek toplama (karanlikta da) + okuma aralik: sayfa acikken 2 sn, istek varken 1 sn, kapaliyken 30 sn */
static void usb_tik(void)
{
	uint32_t simdi = mono_ms();
	uint32_t ara = usb_mesgul() ? 1000 : ((g_sayfa == 3 || g_sayfa == 5) ? 2000 : 30000);

	if (g_ub_var && simdi - g_ub_son_ms + 300 < ara)
		return;
	usb_oku_simdi();
}

/* ---------------------------------------------------------------- Makro ve Dokunmatik yuzey sayfalari (G131) */
static lv_obj_t *g_mk_sw, *g_mk_sw_d, *g_mk_sw_alt, *g_mk_usb_d, *g_mk_usb_et, *g_mk_pad_d, *g_mk_pad_et;
static lv_obj_t *g_mk_durum, *g_mk_bos;
static lv_obj_t *g_mk_btn[MAKRO_MAX], *g_mk_btn_ad[MAKRO_MAX], *g_mk_btn_alt[MAKRO_MAX];
static lv_obj_t *g_pd_sw, *g_pd_sw_d, *g_pd_sw_alt, *g_pd_alan, *g_pd_ipucu;
static lv_obj_t *g_pd_btn[5], *g_pd_btn_et[5];
static int g_pd_bas, g_pd_x0, g_pd_y0, g_pd_yol, g_pd_dx, g_pd_dy;
static uint32_t g_pd_t0, g_pd_son_ms;

static void makro_kart_boya(void)
{
	const struct tema *t = &TM;
	struct kart *k = &g_kart[4];

	if (!k->k)
		return;
	lv_obj_set_style_bg_color(k->pill, lv_color_hex(t->vurgu), 0);
	yazi_renk(k->pill_et, t->seg_acik_tx);
	if (g_hid_gonderim)
		lv_obj_remove_flag(k->pill, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(k->pill, LV_OBJ_FLAG_HIDDEN);
}

static void makro_boya(void)
{
	const struct tema *t = &TM;
	int i, acik = g_hid_gonderim, hid_var = g_ud.hid;

	if (!g_pg_makro || !g_pg_pad)
		return;
	lv_obj_set_style_bg_color(g_pg_makro, lv_color_hex(t->zemin), 0);
	lv_obj_set_style_bg_color(g_pg_pad, lv_color_hex(t->zemin), 0);
	lv_obj_set_style_bg_color(g_mk_sw, lv_color_hex(acik ? t->vurgu : t->pasif), 0);
	lv_obj_set_style_bg_color(g_mk_sw_d, lv_color_hex(acik ? t->seg_acik_tx : t->sayfa_metin), 0);
	lv_obj_set_x(g_mk_sw_d, acik ? 130 - 56 - 6 : 6);
	lv_obj_set_style_bg_color(g_pd_sw, lv_color_hex(acik ? t->vurgu : t->pasif), 0);
	lv_obj_set_style_bg_color(g_pd_sw_d, lv_color_hex(acik ? t->seg_acik_tx : t->sayfa_metin), 0);
	lv_obj_set_x(g_pd_sw_d, acik ? 130 - 56 - 6 : 6);
	lv_obj_set_style_bg_color(g_mk_usb_d, lv_color_hex(hid_var ? t->vurgu : t->seg_kapali), 0);
	yazi_renk(g_mk_usb_et, hid_var ? t->seg_acik_tx : t->sayfa_metin);
	lv_obj_set_style_bg_color(g_mk_pad_d, lv_color_hex(t->seg_kapali), 0);
	yazi_renk(g_mk_pad_et, t->sayfa_metin);
	yazi_renk(g_mk_durum, (g_hid_hata[0] || g_ub_hata[0]) ? USB_HATA_RENK : (acik ? t->vurgu : t->sayfa_alt));
	for (i = 0; i < MAKRO_MAX; i++) {
		int ok = i < g_mk_n && g_mk[i].gecerli && acik;

		lv_obj_set_style_bg_color(g_mk_btn[i], lv_color_hex(ok ? t->panel : t->seg_kapali), 0);
		lv_obj_set_style_border_width(g_mk_btn[i], 2, 0);
		lv_obj_set_style_border_color(g_mk_btn[i], lv_color_hex(ok ? t->vurgu : t->panel_kenar), 0);
		yazi_renk(g_mk_btn_ad[i], ok ? t->sayfa_metin : t->sayfa_alt);
		yazi_renk(g_mk_btn_alt[i], t->sayfa_alt);
	}
	lv_obj_set_style_bg_color(g_pd_alan, lv_color_hex(t->panel), 0);
	lv_obj_set_style_border_width(g_pd_alan, 3, 0);
	lv_obj_set_style_border_color(g_pd_alan, lv_color_hex(acik ? t->vurgu : t->panel_kenar), 0);
	yazi_renk(g_pd_ipucu, t->sayfa_alt);
	for (i = 0; i < 5; i++) {
		lv_obj_set_style_bg_color(g_pd_btn[i], lv_color_hex(acik ? t->panel : t->seg_kapali), 0);
		lv_obj_set_style_border_width(g_pd_btn[i], 2, 0);
		lv_obj_set_style_border_color(g_pd_btn[i], lv_color_hex(acik ? t->vurgu : t->panel_kenar), 0);
		yazi_renk(g_pd_btn_et[i], acik ? t->sayfa_metin : t->sayfa_alt);
	}
	makro_kart_boya();
}

static void makro_ui(void)
{
	char b[160], alt[64];
	int i;

	if (!g_pg_makro || !g_pg_pad)
		return;
	yazi_if(g_mk_sw_alt, g_hid_gonderim ? "Açık · tuşlar bağlı cihaza gider" : "Kapalı · varsayılan güvenli durum");
	yazi_if(g_pd_sw_alt, g_hid_gonderim ? "Gönderim açık" : "Gönderim kapalı");
	yazi_if(g_pd_ipucu, g_hid_gonderim ? "Sürükle: imleç · Kısa dokun: sol tık" : "Önce yukarıdan gönderimi açın");
	yazi_if(g_mk_usb_et, usb_mesgul() ? "USB HID…" : (g_ud.hid ? "USB HID: Açık" : "USB HID: Kapalı"));
	if (g_hid_hata[0])
		snprintf(b, sizeof(b), "Hata: %s", g_hid_hata);
	else if (g_ub_hata[0] && g_ub_tur == 3)
		snprintf(b, sizeof(b), "USB Hata: %s", g_ub_hata);
	else if (!g_hid_gonderim)
		snprintf(b, sizeof(b), "Gönderim kapalı · %d düğme yüklü", g_mk_n);
	else if (g_hid_son[0])
		snprintf(b, sizeof(b), "Son: %s", g_hid_son);
	else
		snprintf(b, sizeof(b), "Hazır · %s", g_ud.hid ? "USB HID bağlı" : "USB HID açılmalı");
	yazi_if(g_mk_durum, b);
	for (i = 0; i < MAKRO_MAX; i++) {
		if (i < g_mk_n) {
			lv_obj_remove_flag(g_mk_btn[i], LV_OBJ_FLAG_HIDDEN);
			yazi_if(g_mk_btn_ad[i], g_mk[i].ad);
			yazi_if(g_mk_btn_alt[i], g_mk[i].gecerli ? g_mk[i].dizi : "geçersiz");
		} else {
			lv_obj_add_flag(g_mk_btn[i], LV_OBJ_FLAG_HIDDEN);
		}
	}
	if (g_mk_n)
		lv_obj_add_flag(g_mk_bos, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_remove_flag(g_mk_bos, LV_OBJ_FLAG_HIDDEN);
	if (g_hid_gonderim)
		snprintf(alt, sizeof(alt), "Gönderim açık · %d düğme", g_mk_n);
	else if (g_mk_n)
		snprintf(alt, sizeof(alt), "Kapalı · %d düğme", g_mk_n);
	else
		snprintf(alt, sizeof(alt), "Kısayol ve dokunmatik");
	yazi_if(g_kart[4].alt, alt);
	makro_boya();
}

static void makro_sw_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok())
		return;
	hid_gonderim_ayarla(!g_hid_gonderim);
	makro_ui();
}

static void makro_usb_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok() || usb_mesgul())
		return;
	if (g_ud.hid) {
		hid_gonderim_ayarla(0);
		usb_baslat(2, "", 0);	/* ag */
	} else {
		usb_baslat(3, "", 0);	/* hid (ana makine varsa kk-usb-kip reddeder) */
	}
	makro_ui();
}

static void makro_pad_ac_cb(lv_event_t *e)
{
	(void)e;
	if (tap_ok())
		sayfa_ac(6);
}

static void makro_dugme_cb(lv_event_t *e)
{
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	const char *av[4];

	if (!tap_ok() || i < 0 || i >= g_mk_n)
		return;
	if (!g_mk[i].gecerli) {
		toast_goster("Geçersiz makro satırı");
		return;
	}
	if (!g_hid_gonderim) {
		toast_goster("Önce gönderimi açın");
		return;
	}
	av[0] = hid_arac_yol();
	av[1] = "makro";
	av[2] = g_mk[i].dizi;
	av[3] = NULL;
	if (hid_calistir(av, g_mk[i].ad) == 0)
		makro_ui();
}

static void pad_cb(lv_event_t *e)
{
	lv_event_code_t c = lv_event_get_code(e);
	lv_indev_t *in = lv_indev_active();
	lv_point_t p, v;
	uint32_t simdi = mono_ms();

	if (!in || !g_hid_gonderim || g_pasif)
		return;
	lv_indev_get_point(in, &p);
	if (c == LV_EVENT_PRESSED) {
		g_pd_bas = 1;
		g_pd_x0 = p.x;
		g_pd_y0 = p.y;
		g_pd_yol = g_pd_dx = g_pd_dy = 0;
		g_pd_t0 = simdi;
		g_pd_son_ms = simdi;
	} else if (c == LV_EVENT_PRESSING && g_pd_bas) {
		lv_indev_get_vect(in, &v);
		g_pd_yol += abs(v.x) + abs(v.y);
		g_pd_dx += v.x;
		g_pd_dy += v.y;
		if ((g_pd_dx || g_pd_dy) && simdi - g_pd_son_ms >= PAD_GONDER_MS && g_hid_pid <= 0) {
			if (hid_fare_gonder(g_pd_dx, g_pd_dy, "yok", 0) == 0) {
				g_pd_dx = g_pd_dy = 0;
				g_pd_son_ms = simdi;
			}
		}
	} else if ((c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) && g_pd_bas) {
		g_pd_bas = 0;
		if (pad_kisa_tik_mi(g_pd_yol, simdi - g_pd_t0)) {
			g_pd_dx = g_pd_dy = 0;
			hid_fare_gonder(0, 0, "sol-tik", 0);
		} else if (g_pd_dx || g_pd_dy) {
			if (hid_fare_gonder(g_pd_dx, g_pd_dy, "yok", 0) == 0)
				g_pd_dx = g_pd_dy = 0;
		}
	}
}

static void pad_tik_cb(lv_event_t *e)
{
	int id = (int)(intptr_t)lv_event_get_user_data(e);

	if (!tap_ok())
		return;
	if (!g_hid_gonderim) {
		toast_goster("Önce gönderimi açın");
		return;
	}
	if (id == 0) hid_fare_gonder(0, 0, "sol-tik", 0);
	else if (id == 1) hid_fare_gonder(0, 0, "orta-tik", 0);
	else if (id == 2) hid_fare_gonder(0, 0, "sag-tik", 0);
	else if (id == 3) hid_fare_gonder(0, 0, "yok", 3);
	else if (id == 4) hid_fare_gonder(0, 0, "yok", -3);
}

static void makro_sayfa_kur(int W)
{
	lv_obj_t *k, *l;
	int i, cw = (KART_W - 44) / 3, ch = 300;

	g_pg_makro = sayfa_kap(g_scr, W, "Makro");
	k = mk_kart(g_pg_makro, KENAR, 136, KART_W, 132);	/* Gonderim acik anahtari */
	lv_obj_add_flag(k, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(k, makro_sw_cb, LV_EVENT_CLICKED, NULL);
	l = mk_et(k, f_k40, 0, "Gönderim açık");
	lv_obj_set_pos(l, 36, 22);
	g_mk_sw_alt = mk_et(k, f_28, 1, "Kapalı · varsayılan güvenli durum");
	lv_obj_set_pos(g_mk_sw_alt, 36, 78);
	g_mk_sw = kutu(k, 130, 68, 0, 34);
	lv_obj_align(g_mk_sw, LV_ALIGN_RIGHT_MID, -36, 0);
	g_mk_sw_d = kutu(g_mk_sw, 56, 56, 0, 28);
	lv_obj_set_pos(g_mk_sw_d, 6, 6);

	g_mk_usb_d = mk_dugme(g_pg_makro, KENAR, 290, (KART_W - 24) / 2, 114, makro_usb_cb, 0);
	g_mk_usb_et = etiket(g_mk_usb_d, f_k30, 0, "USB HID: Kapalı");
	lv_obj_center(g_mk_usb_et);
	g_mk_pad_d = mk_dugme(g_pg_makro, KENAR + (KART_W - 24) / 2 + 24, 290, (KART_W - 24) / 2, 114, makro_pad_ac_cb, 0);
	g_mk_pad_et = etiket(g_mk_pad_d, f_k30, 0, "Dokunmatik yüzey ›");
	lv_obj_center(g_mk_pad_et);

	g_mk_durum = etiket(g_pg_makro, f_28, 0, "Gönderim kapalı");
	lv_label_set_long_mode(g_mk_durum, LV_LABEL_LONG_DOT);
	lv_obj_set_width(g_mk_durum, KART_W);
	lv_obj_set_pos(g_mk_durum, KENAR, 424);

	for (i = 0; i < MAKRO_MAX; i++) {
		int col = i % 3, row = i / 3;

		g_mk_btn[i] = mk_dugme(g_pg_makro, KENAR + col * (cw + 22), 482 + row * (ch + 24), cw, ch, makro_dugme_cb, i);
		lv_obj_add_flag(g_mk_btn[i], LV_OBJ_FLAG_HIDDEN);
		g_mk_btn_ad[i] = etiket(g_mk_btn[i], f_k30, 0, "");
		lv_label_set_long_mode(g_mk_btn_ad[i], LV_LABEL_LONG_WRAP);
		lv_obj_set_width(g_mk_btn_ad[i], cw - 28);
		lv_obj_set_style_text_align(g_mk_btn_ad[i], LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_align(g_mk_btn_ad[i], LV_ALIGN_CENTER, 0, -24);
		g_mk_btn_alt[i] = etiket(g_mk_btn[i], f_26, 0, "");
		lv_label_set_long_mode(g_mk_btn_alt[i], LV_LABEL_LONG_DOT);
		lv_obj_set_width(g_mk_btn_alt[i], cw - 28);
		lv_obj_set_style_text_align(g_mk_btn_alt[i], LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_align(g_mk_btn_alt[i], LV_ALIGN_BOTTOM_MID, 0, -28);
	}
	g_mk_bos = mk_et(g_pg_makro, f_k40, 1, "Yapılandırma yok (/etc/kk-makro.conf)");
	lv_label_set_long_mode(g_mk_bos, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(g_mk_bos, KART_W);
	lv_obj_set_style_text_align(g_mk_bos, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_pos(g_mk_bos, KENAR, 820);
}

static void pad_sayfa_kur(int W)
{
	static const char *ad[5] = { "Sol tık", "Orta", "Sağ tık", "Kaydır ▲", "Kaydır ▼" };
	lv_obj_t *k;
	int i, bw3 = (KART_W - 44) / 3, bw2 = (KART_W - 24) / 2;

	g_pg_pad = sayfa_kap(g_scr, W, "Dokunmatik yüzey");
	k = mk_kart(g_pg_pad, KENAR, 136, KART_W, 110);
	lv_obj_add_flag(k, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(k, makro_sw_cb, LV_EVENT_CLICKED, NULL);
	g_pd_sw_alt = mk_et(k, f_k30, 0, "Gönderim kapalı");
	lv_obj_align(g_pd_sw_alt, LV_ALIGN_LEFT_MID, 36, 0);
	g_pd_sw = kutu(k, 130, 68, 0, 34);
	lv_obj_align(g_pd_sw, LV_ALIGN_RIGHT_MID, -36, 0);
	g_pd_sw_d = kutu(g_pd_sw, 56, 56, 0, 28);
	lv_obj_set_pos(g_pd_sw_d, 6, 6);

	g_pd_alan = kutu(g_pg_pad, KART_W, 1360, 0, 40);
	lv_obj_set_pos(g_pd_alan, KENAR, 272);
	lv_obj_add_flag(g_pd_alan, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_pd_alan, pad_cb, LV_EVENT_ALL, NULL);
	g_pd_ipucu = etiket(g_pd_alan, f_32, 0, "Önce yukarıdan gönderimi açın");
	lv_obj_center(g_pd_ipucu);

	for (i = 0; i < 3; i++) {
		g_pd_btn[i] = mk_dugme(g_pg_pad, KENAR + i * (bw3 + 22), 1662, bw3, 136, pad_tik_cb, i);
		g_pd_btn_et[i] = etiket(g_pd_btn[i], f_k30, 0, ad[i]);
		lv_obj_center(g_pd_btn_et[i]);
	}
	for (i = 0; i < 2; i++) {
		g_pd_btn[3 + i] = mk_dugme(g_pg_pad, KENAR + i * (bw2 + 24), 1822, bw2, 118, pad_tik_cb, 3 + i);
		g_pd_btn_et[3 + i] = etiket(g_pd_btn[3 + i], f_k30, 0, ad[3 + i]);
		lv_obj_center(g_pd_btn_et[3 + i]);
	}
}

/* ---------------------------------------------------------------- kilit ekrani ve Sistem sayfasi (G125) */
enum { KM_YUZ, KM_GIR, KM_AYAR1, KM_AYAR2 };
static lv_obj_t *g_klt, *g_kl_yuz, *g_kl_pad, *g_kl_saat, *g_kl_tarih, *g_kl_ipucu;
static lv_obj_t *g_kl_baslik, *g_kl_yildiz, *g_kl_mesaj, *g_kl_tus[13], *g_kl_tus_et[13];
static lv_obj_t *g_kl_sw, *g_kl_knob, *g_kl_pd[2], *g_kl_pd_et[2];
static int g_kl_mod, g_kl_y0, g_kl_bas, g_kl_bek_gost;
static char g_kl_giris[PIN_MAX + 1], g_kl_ilk[PIN_MAX + 1];
static struct kilit_say g_kl_say;

static void sil_bellek(void *p, size_t n)
{
	volatile unsigned char *q = p;

	while (n--)
		*q++ = 0;
}

static void kilit_mesaj(const char *s)
{
	yazi_if(g_kl_mesaj, s);
}

static void kilit_yildiz_yaz(void)
{
	char b[PIN_MAX * 2 + 2];
	size_t n = strlen(g_kl_giris), i, k = 0;

	for (i = 0; i < n; i++) {
		b[k++] = '*';
		b[k++] = ' ';
	}
	if (k)
		k--;
	b[k] = 0;
	yazi_if(g_kl_yildiz, k ? b : " ");
}

static void kilit_bekle_yaz(int sn)
{
	char b[96];

	snprintf(b, sizeof(b), "Çok fazla yanlış deneme. %d sn bekleyin.", sn);
	kilit_mesaj(b);
	g_kl_bek_gost = 1;
}

static void kilit_goster(int mod)
{
	int sn;

	g_kl_mod = mod;
	sil_bellek(g_kl_giris, sizeof(g_kl_giris));
	kilit_yildiz_yaz();
	g_kl_bek_gost = 0;
	lv_obj_remove_flag(g_klt, LV_OBJ_FLAG_HIDDEN);
	g_klt_acik = 1;
	if (mod == KM_YUZ) {
		char saat[16], tarih[64];

		zaman_yaz(time(NULL), saat, sizeof(saat), tarih, sizeof(tarih));
		yazi_if(g_kl_saat, saat);
		yazi_if(g_kl_tarih, tarih);
		lv_obj_remove_flag(g_kl_yuz, LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(g_kl_pad, LV_OBJ_FLAG_HIDDEN);
		return;
	}
	lv_obj_add_flag(g_kl_yuz, LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(g_kl_pad, LV_OBJ_FLAG_HIDDEN);
	yazi_if(g_kl_baslik, mod == KM_GIR ? "PIN girin" : (mod == KM_AYAR1 ? "Yeni PIN" : "PIN'i tekrar girin"));
	yazi_if(g_kl_tus_et[12], mod == KM_GIR ? "Geri" : "Vazgeç");
	if (mod == KM_GIR && (sn = kilit_bekle_sn(&g_kl_say, mono_ms())) > 0)
		kilit_bekle_yaz(sn);
	else
		kilit_mesaj(mod == KM_GIR ? "" : (mod == KM_AYAR1 ? "4–8 rakam seçin" : "Aynı PIN'i yeniden girin"));
}

static void kilit_kapat(void)
{
	g_klt_acik = g_kilitli = 0;
	g_kl_mod = KM_YUZ;
	sil_bellek(g_kl_giris, sizeof(g_kl_giris));
	sil_bellek(g_kl_ilk, sizeof(g_kl_ilk));
	kilit_yildiz_yaz();
	if (g_klt)
		lv_obj_add_flag(g_klt, LV_OBJ_FLAG_HIDDEN);
}

/* ekran karardi: kilit etkinse kilit ekranini kur; PIN ayarlama akisi acik kaldiysa iptal */
static void kilit_kilitle(void)
{
	if (!g_klt)
		return;
	if (g_klt_acik && !g_kilitli)
		kilit_kapat();
	if (!g_k_etkin)
		return;
	lv_anim_delete(g_panel, anim_y_cb);
	panel_y_ayarla(-PANEL_H);
	lv_obj_add_flag(g_panel, LV_OBJ_FLAG_HIDDEN);
	g_surukle_acik = 0;
	kip_vazgec();
	usb_onay_vazgec();
	hid_gonderim_ayarla(0);
	sayfa_ac(0);
	g_kilitli = 1;
	kilit_goster(KM_YUZ);
	kilit_log("kilitlendi");
}

static void kilit_onay(void)
{
	size_t n = strlen(g_kl_giris);

	if (n < PIN_MIN) {
		kilit_mesaj("En az 4 rakam girin");
		return;
	}
	if (g_kl_mod == KM_GIR) {
		if (kilit_bekle_sn(&g_kl_say, mono_ms()) > 0)
			return;
		if (kilit_pin_dogru(g_kl_giris)) {
			g_kl_say.yanlis = 0;
			kilit_log("pin dogru, acildi");
			kilit_kapat();
			return;
		}
		sil_bellek(g_kl_giris, sizeof(g_kl_giris));
		kilit_yildiz_yaz();
		if (kilit_yanlis_isle(&g_kl_say, mono_ms())) {
			kilit_log("5 yanlis, bekleme basladi");
			kilit_bekle_yaz(kilit_bekle_sn(&g_kl_say, mono_ms()));
		} else {
			kilit_log("pin yanlis");
			kilit_mesaj("Yanlış PIN");
		}
	} else if (g_kl_mod == KM_AYAR1) {
		memcpy(g_kl_ilk, g_kl_giris, sizeof(g_kl_ilk));
		kilit_goster(KM_AYAR2);
	} else if (g_kl_mod == KM_AYAR2) {
		char tuz[17], ozet[65];

		if (strcmp(g_kl_ilk, g_kl_giris)) {
			sil_bellek(g_kl_ilk, sizeof(g_kl_ilk));
			kilit_goster(KM_AYAR1);
			kilit_mesaj("PIN'ler eşleşmedi, yeniden girin");
			return;
		}
		if (kilit_tuz_uret(tuz) == 0) {
			kilit_ozet(tuz, g_kl_ilk, ozet);
			if (kilit_kaydet(g_k_etkin, 1, tuz, ozet) == 0) {
				snprintf(g_k_tuz, sizeof(g_k_tuz), "%s", tuz);
				snprintf(g_k_ozet, sizeof(g_k_ozet), "%s", ozet);
				g_k_pin_var = 1;
				kilit_log("pin ayarlandi");
				kilit_kapat();
				toast_goster("PIN ayarlandı");
				return;
			}
		}
		kilit_kapat();
		toast_goster("PIN kaydedilemedi");
	}
}

static void kilit_tus_cb(lv_event_t *e)
{
	int t = (int)(intptr_t)lv_event_get_user_data(e);
	size_t n = strlen(g_kl_giris);

	if (g_kl_mod == KM_YUZ)
		return;
	if (t == 12) {
		if (g_kl_mod == KM_GIR)
			kilit_goster(KM_YUZ);
		else
			kilit_kapat();
		return;
	}
	if (g_kl_mod == KM_GIR && kilit_bekle_sn(&g_kl_say, mono_ms()) > 0)
		return;
	if (t == 11) {
		kilit_onay();
		return;
	}
	if (t <= 9) {
		if (n < PIN_MAX) {
			g_kl_giris[n] = (char)('0' + t);
			g_kl_giris[n + 1] = 0;
		}
		if (n == 0 || g_kl_bek_gost)
			kilit_mesaj(g_kl_mod == KM_GIR ? "" : (g_kl_mod == KM_AYAR1 ? "4–8 rakam seçin" : "Aynı PIN'i yeniden girin"));
		g_kl_bek_gost = 0;
	} else if (n) {
		g_kl_giris[n - 1] = 0;
	}
	kilit_yildiz_yaz();
}

static void kilit_yukari(void)
{
	if (g_k_pin_var)
		kilit_goster(KM_GIR);
	else {
		kilit_log("kaydirma, acildi");
		kilit_kapat();
	}
}

static void kilit_yuz_cb(lv_event_t *e)
{
	lv_indev_t *i = lv_indev_active();
	lv_event_code_t c = lv_event_get_code(e);
	lv_point_t p;

	if (!i)
		return;
	lv_indev_get_point(i, &p);
	if (c == LV_EVENT_PRESSED) {
		g_kl_y0 = p.y;
		g_kl_bas = 1;
	} else if (c == LV_EVENT_RELEASED && g_kl_bas) {
		g_kl_bas = 0;
		if (g_kl_mod == KM_YUZ && g_kl_y0 - p.y > 300)
			kilit_yukari();
	}
}

/* her saniye (isik varken): bekleme geri sayimi ve kilit saati */
static void kilit_tik(const char *saat, const char *tarih)
{
	int sn;

	if (!g_klt_acik)
		return;
	if (g_kl_mod == KM_YUZ) {
		yazi_if(g_kl_saat, saat);
		yazi_if(g_kl_tarih, tarih);
	} else if (g_kl_mod == KM_GIR) {
		sn = kilit_bekle_sn(&g_kl_say, mono_ms());
		if (sn > 0)
			kilit_bekle_yaz(sn);
		else if (g_kl_bek_gost) {
			kilit_mesaj("Tekrar deneyebilirsiniz");
			g_kl_bek_gost = 0;
		}
	}
}

static void kilit_ayar_boya(void)
{
	const struct tema *t = &TM;
	int var = g_k_pin_var;

	if (!g_kl_sw)
		return;
	lv_obj_set_style_bg_color(g_kl_sw, lv_color_hex(g_k_etkin ? t->vurgu : t->pasif), 0);
	lv_obj_set_style_bg_color(g_kl_knob, lv_color_hex(t->sayfa_metin), 0);
	lv_obj_set_pos(g_kl_knob, g_k_etkin ? 80 : 10, 10);
	lv_obj_set_style_bg_color(g_kl_pd[0], lv_color_hex(t->seg_kapali), 0);
	lv_obj_set_style_bg_color(g_kl_pd[1], lv_color_hex(t->seg_kapali), 0);
	yazi_if(g_kl_pd_et[0], var ? "PIN değiştir" : "PIN ayarla");
	yazi_renk(g_kl_pd_et[0], t->sayfa_metin);
	yazi_renk(g_kl_pd_et[1], var ? t->sayfa_metin : t->sayfa_alt);
}

static void kilit_ust_boya(void)
{
	const struct tema *t = &TM;
	int i;

	if (!g_klt)
		return;
	lv_obj_set_style_bg_color(g_klt, lv_color_hex(t->zemin), 0);
	for (i = 0; i < 13; i++) {
		int ok = i == 11;

		lv_obj_set_style_bg_color(g_kl_tus[i], lv_color_hex(ok ? t->vurgu : t->seg_kapali), 0);
		yazi_renk(g_kl_tus_et[i], ok ? t->seg_acik_tx : t->sayfa_metin);
	}
}

static void kl_sw_cb(lv_event_t *e)
{
	int yeni = !g_k_etkin;

	(void)e;
	if (!tap_ok())
		return;
	if (kilit_kaydet(yeni, g_k_pin_var, g_k_tuz, g_k_ozet) == 0) {
		g_k_etkin = yeni;
		kilit_log(yeni ? "kilit ekrani acildi" : "kilit ekrani kapandi");
		toast_goster(yeni ? "Kilit ekranı açık" : "Kilit ekranı kapalı");
	} else {
		toast_goster("Kilit ayarı kaydedilemedi");
	}
	kilit_ayar_boya();
}

static void kl_pin_cb(lv_event_t *e)
{
	int i = (int)(intptr_t)lv_event_get_user_data(e);

	if (!tap_ok())
		return;
	if (i == 0) {
		kilit_goster(KM_AYAR1);
	} else if (g_k_pin_var) {
		if (kilit_kaydet(g_k_etkin, 0, "", "") == 0) {
			g_k_pin_var = 0;
			g_k_tuz[0] = g_k_ozet[0] = 0;
			kilit_log("pin kaldirildi");
			toast_goster("PIN kaldırıldı");
		} else {
			toast_goster("PIN kaldırılamadı");
		}
		kilit_ayar_boya();
	}
}

static void kilit_kur(int W)
{
	static const char *ad[13] = { "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "Sil", "Tamam", "Geri" };
	static const int dizi[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 0, 11 };
	lv_obj_t *top = lv_layer_top();
	int i;

	g_klt = kutu(top, W, 2312, 0, 0);
	lv_obj_set_pos(g_klt, 0, 0);
	lv_obj_add_flag(g_klt, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);

	g_kl_yuz = kutu(g_klt, W, 2312, 0, 0);
	lv_obj_set_style_bg_opa(g_kl_yuz, LV_OPA_TRANSP, 0);
	lv_obj_add_flag(g_kl_yuz, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_kl_yuz, kilit_yuz_cb, LV_EVENT_ALL, NULL);
	g_kl_saat = mk_et(g_kl_yuz, f_k120, 0, "--:--");
	lv_obj_align(g_kl_saat, LV_ALIGN_TOP_MID, 0, 640);
	g_kl_tarih = mk_et(g_kl_yuz, f_46, 1, "");
	lv_obj_align(g_kl_tarih, LV_ALIGN_TOP_MID, 0, 800);
	g_kl_ipucu = mk_et(g_kl_yuz, f_34, 1, "Açmak için yukarı kaydır");
	lv_obj_align(g_kl_ipucu, LV_ALIGN_TOP_MID, 0, 1900);

	g_kl_pad = kutu(g_klt, W, 2312, 0, 0);
	lv_obj_set_style_bg_opa(g_kl_pad, LV_OPA_TRANSP, 0);
	g_kl_baslik = mk_et(g_kl_pad, f_k64, 0, "PIN girin");
	lv_obj_align(g_kl_baslik, LV_ALIGN_TOP_MID, 0, 250);
	g_kl_mesaj = mk_et(g_kl_pad, f_34, 1, "");
	lv_obj_set_width(g_kl_mesaj, KART_W);
	lv_obj_set_style_text_align(g_kl_mesaj, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(g_kl_mesaj, LV_ALIGN_TOP_MID, 0, 370);
	g_kl_yildiz = mk_et(g_kl_pad, f_k64, 0, " ");
	lv_obj_set_width(g_kl_yildiz, KART_W);
	lv_obj_set_style_text_align(g_kl_yildiz, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(g_kl_yildiz, LV_ALIGN_TOP_MID, 0, 480);
	for (i = 0; i < 12; i++) {
		int t = dizi[i];

		g_kl_tus[t] = mk_dugme(g_kl_pad, KENAR + (i % 3) * 336, 640 + (i / 3) * 200, 296, 170, kilit_tus_cb, t);
		g_kl_tus_et[t] = etiket(g_kl_tus[t], t <= 9 ? f_k64 : f_k46, 0, ad[t]);
		lv_obj_center(g_kl_tus_et[t]);
	}
	g_kl_tus[12] = mk_dugme(g_kl_pad, KENAR, 1500, KART_W, 110, kilit_tus_cb, 12);
	g_kl_tus_et[12] = etiket(g_kl_tus[12], f_k46, 0, ad[12]);
	lv_obj_center(g_kl_tus_et[12]);
	lv_obj_add_flag(g_kl_pad, LV_OBJ_FLAG_HIDDEN);
	kilit_ust_boya();
}

/* Ayarlar > Ekran kartindaki kilit satirlari (karta eklenir) */
static void kilit_ayar_kur(lv_obj_t *k)
{
	lv_obj_t *l;
	int i;

	l = mk_et(k, f_32, 1, "Kilit ekranı");
	lv_obj_set_pos(l, 40, 462);
	g_kl_sw = kutu(k, 150, 80, 0, 40);
	lv_obj_add_flag(g_kl_sw, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_align(g_kl_sw, LV_ALIGN_TOP_RIGHT, -40, 440);
	lv_obj_add_event_cb(g_kl_sw, kl_sw_cb, LV_EVENT_CLICKED, NULL);
	g_kl_knob = kutu(g_kl_sw, 60, 60, 0, 30);
	lv_obj_set_pos(g_kl_knob, 10, 10);
	l = mk_et(k, f_28, 1, "Ekran karardıktan sonra açılışta kaydırma ister.");
	lv_obj_set_pos(l, 40, 540);
	for (i = 0; i < 2; i++) {
		g_kl_pd[i] = kutu(k, 420, 90, 0, 34);
		lv_obj_add_flag(g_kl_pd[i], LV_OBJ_FLAG_CLICKABLE);
		lv_obj_set_pos(g_kl_pd[i], 40 + i * 468, 610);
		lv_obj_add_event_cb(g_kl_pd[i], kl_pin_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		g_kl_pd_et[i] = etiket(g_kl_pd[i], f_k40, 0, i ? "PIN kaldır" : "PIN ayarla");
		lv_obj_center(g_kl_pd_et[i]);
	}
}

/* ---- Sistem sayfasi (sayfa 4): yalniz procfs/statvfs ve onbellek; sayfa aciksa <= 5 sn */
static lv_obj_t *g_sis_v[SIS_N], *g_sis_l[SIS_N], *g_sis_uy, *g_sis_uy_ust, *g_sis_uy_alt;

static void sistem_sayfa_kur(int W)
{
	lv_obj_t *k, *l;
	int i;

	g_pg_sis = sayfa_kap(g_scr, W, "Sistem");
	k = mk_kart(g_pg_sis, KENAR, 140, KART_W, SIS_N * 112 + 40);
	for (i = 0; i < SIS_N; i++) {
		l = mk_et(k, f_28, 1, k_sis_ad[i]);
		g_sis_l[i] = l;
		lv_obj_set_pos(l, 40, 24 + i * 112);
		g_sis_v[i] = mk_et(k, f_k40, 0, "—");
		lv_label_set_long_mode(g_sis_v[i], LV_LABEL_LONG_CLIP);
		lv_obj_set_width(g_sis_v[i], KART_W - 80);
		lv_obj_set_pos(g_sis_v[i], 40, 24 + i * 112 + 38);
	}
	/* SDIO guvenli kip uyarisi (yalniz dustu=1 iken gorunur; ana kartin altinda) */
	g_sis_uy = mk_kart(g_pg_sis, KENAR, 140 + SIS_N * 112 + 40 + 28, KART_W, 190);
	lv_obj_set_style_border_width(g_sis_uy, 3, 0);
	lv_obj_set_style_border_color(g_sis_uy, lv_color_hex(UYARI_RENK), 0);
	g_sis_uy_ust = etiket(g_sis_uy, f_k30, UYARI_RENK, "");
	lv_obj_set_pos(g_sis_uy_ust, 40, 36);
	lv_label_set_long_mode(g_sis_uy_ust, LV_LABEL_LONG_CLIP);
	lv_obj_set_width(g_sis_uy_ust, KART_W - 80);
	g_sis_uy_alt = mk_et(g_sis_uy, f_30, 1, "");
	lv_obj_set_pos(g_sis_uy_alt, 40, 100);
	lv_label_set_long_mode(g_sis_uy_alt, LV_LABEL_LONG_CLIP);
	lv_obj_set_width(g_sis_uy_alt, KART_W - 80);
	lv_obj_add_flag(g_sis_uy, LV_OBJ_FLAG_HIDDEN);
}

static void sistem_sayfa_yenile(void)
{
	struct sistem s;
	char v[SIS_N][SIS_V];
	const char *lg = getenv("KK_SINAMA_LOG");
	int i;

	if (lg && *lg) {	/* yalniz masa sinamasi: sayfa acikken okuma sayisi */
		FILE *f = fopen(lg, "a");

		if (f) {
			fputs("sistem: okundu\n", f);
			fclose(f);
		}
	}
	sistem_topla(&s);
	snprintf(s.cekirdek, sizeof(s.cekirdek), "%s", g_surum_uname);
	s.soc_var = g_cpu > -1000;
	s.soc_c = g_cpu;
	s.pil_var = g_p.var && g_p.c_var;
	s.pil_c10 = g_p.c10;
	wifi_seviye_yazi(&g_w, s.wifi_sev, sizeof(s.wifi_sev));
	wifi_yas_yazi(&g_w, s.wifi_yas, sizeof(s.wifi_yas));
	hiz_satir(&g_hz, s.wifi_hiz, sizeof(s.wifi_hiz));
	sistem_alanlar(&s, v);
	for (i = 0; i < SIS_N; i++)
		yazi_if(g_sis_v[i], v[i]);
	if (v[SIS_N - 1][0]) {	/* hiz satiri: sayac ilerlemiyorsa / geri gittiyse / wlan0 yoksa gizli */
		lv_obj_remove_flag(g_sis_l[SIS_N - 1], LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(g_sis_v[SIS_N - 1], LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_add_flag(g_sis_l[SIS_N - 1], LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(g_sis_v[SIS_N - 1], LV_OBJ_FLAG_HIDDEN);
	}
	{
		char ust[64], alt[64];

		if (sdio_uyari_metin(&s.sdio, ust, sizeof(ust), alt, sizeof(alt))) {
			yazi_if(g_sis_uy_ust, ust);
			yazi_if(g_sis_uy_alt, alt);
			lv_obj_remove_flag(g_sis_uy, LV_OBJ_FLAG_HIDDEN);
		} else {
			lv_obj_add_flag(g_sis_uy, LV_OBJ_FLAG_HIDDEN);
		}
	}
}

static void ayarlar_kur(int W)
{
	static const char *yak[3] = { "Bluetooth", "Ağ ve modem", "Güncellemeler" };
	lv_obj_t *k, *l;
	int i;

	g_pg_ayar = sayfa_kap(g_scr, W, "Ayarlar");

	k = mk_kart(g_pg_ayar, KENAR, 140, KART_W, 150);	/* Pil */
	lv_obj_add_flag(k, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(k, ay_pil_cb, LV_EVENT_CLICKED, NULL);
	kart_baslik(k, "Pil", 150, &g_ay_pil_v);
	l = mk_et(k, f_k64, 1, "›");
	lv_obj_align(l, LV_ALIGN_RIGHT_MID, -36, -6);

	k = mk_kart(g_pg_ayar, KENAR, 310, KART_W, 760);	/* Ekran */
	l = mk_et(k, f_k40, 0, "Ekran");
	lv_obj_set_pos(l, 40, 24);
	l = mk_et(k, f_32, 1, "Parlaklık");
	lv_obj_set_pos(l, 40, 100);
	g_par_yuzde2 = mk_et(k, f_32, 1, "%50");
	lv_obj_align(g_par_yuzde2, LV_ALIGN_TOP_RIGHT, -40, 100);
	g_slider2 = lv_slider_create(k);
	lv_obj_set_size(g_slider2, KART_W - 100, 36);
	lv_slider_set_range(g_slider2, 0, KK_PAR_ADIM);
	lv_slider_set_value(g_slider2, 50, LV_ANIM_OFF);
	lv_obj_set_pos(g_slider2, 50, 170);
	lv_obj_set_style_pad_all(g_slider2, 16, LV_PART_KNOB);
	lv_obj_add_event_cb(g_slider2, slider_cb, LV_EVENT_ALL, NULL);
	l = mk_et(k, f_32, 1, "Tema");
	lv_obj_set_pos(l, 40, 250);
	for (i = 0; i < 2; i++) {
		g_seg2[i] = kutu(k, 420, 100, 0, 34);
		lv_obj_add_flag(g_seg2[i], LV_OBJ_FLAG_CLICKABLE);
		lv_obj_set_pos(g_seg2[i], 40 + i * 468, 308);
		lv_obj_add_event_cb(g_seg2[i], tema_sec_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		g_seg2_et[i] = etiket(g_seg2[i], f_k40, 0, i ? "Renkli" : "Koyu");
		lv_obj_center(g_seg2_et[i]);
	}
	kilit_ayar_kur(k);

	k = mk_kart(g_pg_ayar, KENAR, 1090, KART_W, 250);	/* Wi-Fi (G127: seviye, olcum yasi, hiz) */
	l = mk_et(k, f_k40, 0, "Wi-Fi");
	lv_obj_set_pos(l, 40, 24);
	g_ay_wifi_v = mk_et(k, f_32, 1, "");
	lv_obj_set_pos(g_ay_wifi_v, 40, 84);
	g_ay_wifi_y = mk_et(k, f_32, 1, "");
	lv_obj_set_pos(g_ay_wifi_y, 40, 132);
	g_ay_wifi_h = mk_et(k, f_32, 1, "");
	lv_obj_set_pos(g_ay_wifi_h, 40, 180);
	lv_label_set_long_mode(g_ay_wifi_h, LV_LABEL_LONG_CLIP);
	lv_obj_set_width(g_ay_wifi_h, KART_W - 80);

	k = mk_kart(g_pg_ayar, KENAR, 1360, KART_W, 150);	/* Sistem */
	lv_obj_add_flag(k, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(k, ay_sis_cb, LV_EVENT_CLICKED, NULL);
	kart_baslik(k, "Sistem", 150, &g_ay_sys);
	l = mk_et(k, f_k64, 1, "›");
	lv_obj_align(l, LV_ALIGN_RIGHT_MID, -36, -6);

	for (i = 0; i < 3; i++) {
		k = mk_kart(g_pg_ayar, KENAR, 1530 + i * 120, KART_W, 100);	/* yakinda */
		kart_baslik(k, yak[i], 100, NULL);
		l = mk_et(k, f_28, 1, "yakında");
		lv_obj_align(l, LV_ALIGN_RIGHT_MID, -40, 0);
	}
}

static void pil_sayfa_kur(int W)
{
	static const char *bas[2] = { "Gerilim", "Sıcaklık" };
	lv_obj_t *k, *l;
	int i;

	(void)W;
	g_pg_pil = sayfa_kap(g_scr, W, "Pil");
	g_pg_yuzde = mk_et(g_pg_pil, f_k120, 0, "%—");
	lv_obj_align(g_pg_yuzde, LV_ALIGN_TOP_MID, 0, 128);
	g_pg_durum = etiket(g_pg_pil, f_k46, 0, "");
	lv_obj_align(g_pg_durum, LV_ALIGN_TOP_MID, 0, 300);
	for (i = 0; i < 2; i++) {
		k = mk_kart(g_pg_pil, KENAR + i * 500, 390, 468, 150);
		g_pg_kart[i] = k;
		g_pg_sl[1][i] = mk_et(k, f_28, 1, bas[i]);
		lv_obj_set_pos(g_pg_sl[1][i], 32, 22);
		g_pg_sv[1][i] = mk_et(k, f_k46, 0, "—");
		lv_obj_set_pos(g_pg_sv[1][i], 32, 74);
	}
	k = mk_kart(g_pg_pil, KENAR, 570, KART_W, 350);
	for (i = 0; i < 3; i++) {
		g_pg_sl[0][i] = mk_et(k, f_32, 1, "");
		lv_obj_set_pos(g_pg_sl[0][i], 40, 36 + i * 108);
		g_pg_sv[0][i] = mk_et(k, f_k40, 0, "");
		lv_obj_align(g_pg_sv[0][i], LV_ALIGN_TOP_RIGHT, -40, 30 + i * 108);
	}
	g_pg_ipucu = mk_et(g_pg_pil, f_28, 1, "");
	lv_label_set_long_mode(g_pg_ipucu, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(g_pg_ipucu, KART_W);
	lv_obj_set_pos(g_pg_ipucu, KENAR, 940);

	/* sarj kipi (sarj/kip yoksa gizli) */
	g_kip_blok = kutu(g_pg_pil, KART_W, 700, 0, 0);
	lv_obj_set_style_bg_opa(g_kip_blok, LV_OPA_TRANSP, 0);
	lv_obj_set_pos(g_kip_blok, KENAR, 1070);
	l = mk_et(g_kip_blok, f_k46, 0, "Şarj kipi");
	lv_obj_set_pos(l, 0, 0);
	for (i = 0; i < 2; i++) {
		g_kseg[i] = mk_dugme(g_kip_blok, i * 500, 70, 468, 170, kseg_cb, i);
		g_kseg_ad[i] = etiket(g_kseg[i], f_k40, 0, i ? "Mobil" : "Sunucu");
		lv_obj_set_pos(g_kseg_ad[i], 32, 36);
		g_kseg_alt[i] = etiket(g_kseg[i], f_26, 0, i ? "%90–95 · taşınırken" : "%50–62 · pil ömrü için");
		lv_obj_set_pos(g_kseg_alt[i], 32, 102);
	}
	g_kip_onay = kutu(g_kip_blok, KART_W, 250, 0, 36);
	reg_k(g_kip_onay);
	lv_obj_set_pos(g_kip_onay, 0, 260);
	lv_obj_add_flag(g_kip_onay, LV_OBJ_FLAG_HIDDEN);
	g_kip_onay_et = mk_et(g_kip_onay, f_k40, 0, "");
	lv_obj_set_pos(g_kip_onay_et, 32, 22);
	g_kip_onay_alt = mk_et(g_kip_onay, f_28, 1, "");
	lv_label_set_long_mode(g_kip_onay_alt, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(g_kip_onay_alt, KART_W - 64);
	lv_obj_set_pos(g_kip_onay_alt, 32, 80);
	g_kip_ok = mk_dugme(g_kip_onay, 32, 150, 436, 80, kip_ok_cb, 0);
	g_kip_ok_et = etiket(g_kip_ok, f_k40, 0, "Onayla");
	lv_obj_center(g_kip_ok_et);
	g_kip_vaz = mk_dugme(g_kip_onay, 500, 150, 436, 80, kip_vaz_cb, 0);
	g_kip_vaz_et = etiket(g_kip_vaz, f_k40, 0, "Vazgeç");
	lv_obj_center(g_kip_vaz_et);
	g_kip_not = mk_et(g_kip_blok, f_28, 1,
			  "Sunucu kipi şarjı durdurur, pili boşaltmaz; pil pilde çalışınca iner.");
	lv_label_set_long_mode(g_kip_not, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(g_kip_not, KART_W);
	lv_obj_set_pos(g_kip_not, 0, 260);
	lv_obj_add_flag(g_kip_blok, LV_OBJ_FLAG_HIDDEN);
}

static void sayfalar_kur(int W)
{
	struct utsname u;

	ayarlar_kur(W);
	pil_sayfa_kur(W);
	usb_sayfa_kur(W);
	g_surum_uname[0] = 0;
	if (uname(&u) == 0)
		snprintf(g_surum_uname, sizeof(g_surum_uname), "%.64s", u.release);
	sistem_sayfa_kur(W);
	makro_sayfa_kur(W);
	pad_sayfa_kur(W);
}

/* ---- sayfa icerigi */
static void satir(int i, const char *ad, const char *v)
{
	if (!ad) {
		lv_obj_add_flag(g_pg_sl[0][i], LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(g_pg_sv[0][i], LV_OBJ_FLAG_HIDDEN);
		return;
	}
	lv_obj_remove_flag(g_pg_sl[0][i], LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(g_pg_sv[0][i], LV_OBJ_FLAG_HIDDEN);
	yazi_if(g_pg_sl[0][i], ad);
	yazi_if(g_pg_sv[0][i], v);
}

static void pil_sayfa_yenile(void)
{
	char b[128], c[128], d[96];
	int sn = g_gsn, mw, ma, kap = g_p.kap_mah ? g_p.kap_mah : KAP_VARSAYILAN, n = 0;
	int64_t kapsama;

	if (g_p.var)
		snprintf(b, sizeof(b), "%s%%%d", g_p.kest ? "≈" : "", g_p.yuzde);
	else
		snprintf(b, sizeof(b), "%%—");
	yazi_if(g_pg_yuzde, b);
	yazi_if(g_pg_durum, sn == 2 ? "Şarj oluyor" : (sn == 1 ? "Harici güç" : "Pilde"));
	if (g_p.var)
		snprintf(b, sizeof(b), "%d,%02d V", g_p.mv / 1000, (g_p.mv % 1000) / 10);
	else
		snprintf(b, sizeof(b), "—");
	yazi_if(g_pg_sv[1][0], b);
	if (g_p.c_var)
		snprintf(b, sizeof(b), "%s%d,%d °C", g_p.c10 < 0 ? "−" : "", abs(g_p.c10) / 10, abs(g_p.c10) % 10);
	else
		snprintf(b, sizeof(b), "—");
	yazi_if(g_pg_sv[1][1], b);

	if (!g_p.var || !g_p.ibat_var) {
		satir(0, "Güç", "ölçülemiyor");
		satir(1, NULL, NULL);
		satir(2, NULL, NULL);
		yazi_if(g_pg_ipucu, "");
	} else if (sn == 0) {
		int anlik = g_ema_ok ? yuvarla(g_ema_mw) : (int)((int64_t)g_p.mv * abs(g_p.ibat) / 1000);

		kapsama = guc_ort(mono64(), &mw, &ma);
		w_yazi(anlik, b, sizeof(b));
		satir(n++, "Anlık güç (10 sn ort.)", b);
		if (kapsama >= 20000) {
			int km = g_p.kalan_var ? g_p.kalan_mah : g_p.yuzde * kap / 100;
			long dk = kalan_dk(km, mw);

			w_yazi(mw, b, sizeof(b));
			satir(n++, "Son 5 dk ortalaması", b);
			if (dk >= 0) {
				sure_yazi(dk, c, sizeof(c));
				snprintf(d, sizeof(d), "~%.60s", c);
			} else {
				snprintf(d, sizeof(d), "—");
			}
			satir(n++, "Kalan süre (şu anki kullanımla)", d);
		} else {
			satir(n++, "Son 5 dk ortalaması", "ölçülüyor…");
			satir(n++, "Kalan süre (şu anki kullanımla)", "ölçülüyor…");
		}
		yazi_if(g_pg_ipucu, "Kalan süre tahmindir: şu anki kullanım (son 5 dk ortalaması) sürerse pilin yetmesi beklenen süre. Kullanım değişirse süre de değişir.");
	} else {
		int anlik = g_ema_ok ? yuvarla(g_ema_mw) : (int)((int64_t)g_p.mv * g_p.ibat / 1000);
		int mamp = g_ema_ok ? yuvarla(g_ema_ma) : g_p.ibat;

		w_yazi(anlik, b, sizeof(b));
		snprintf(c, sizeof(c), "%.40s%s", b, anlik < -50 ? " giren" : (anlik > 50 ? " çıkan" : ""));
		satir(n++, sn == 2 ? "Pile giren güç" : "Pile giren/çıkan güç", c);
		if (sn == 2 && g_p.kip) {
			long dk = hedef_dk(&g_p, -mamp);

			snprintf(c, sizeof(c), "Hedefe kalan süre (%%%d, tahmin)", hedef_yuzde(g_p.kip));
			if (dk > 0) {
				sure_yazi(dk, d, sizeof(d));
				snprintf(b, sizeof(b), "~%s", d);
			} else {
				snprintf(b, sizeof(b), dk == 0 ? "hedefte" : "—");
			}
			satir(n++, c, b);
		}
		while (n < 3)
			satir(n++, NULL, NULL);
		yazi_if(g_pg_ipucu, "Harici güçte sistem tüketimi ölçülemez; gösterilen: pile giren/çıkan güç.");
	}
	if (g_p.kip)
		lv_obj_remove_flag(g_kip_blok, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(g_kip_blok, LV_OBJ_FLAG_HIDDEN);
	yazi_if(g_kip_not, g_p.kip == 2 ? "Mobil kip pili %90–95'e kadar doldurur. Uzun süre prizdeyse Sunucu kipi pil ömrü için daha iyidir."
					: "Sunucu kipi şarjı durdurur, pili boşaltmaz; pil pilde çalışınca iner.");
	kseg_boya();
}

static void ayar_sayfa_yenile(void)
{
	char b[160], u[48];

	if (g_p.var)
		snprintf(b, sizeof(b), "%s%%%d · %s", g_p.kest ? "≈" : "", g_p.yuzde,
			 g_gsn == 2 ? "Şarj oluyor" : (g_gsn == 1 ? "Harici güç" : "Pilde"));
	else
		snprintf(b, sizeof(b), "—");
	yazi_if(g_ay_pil_v, b);
	wifi_seviye_yazi(&g_w, b, sizeof(b));
	yazi_if(g_ay_wifi_v, b);
	wifi_yas_yazi(&g_w, u, sizeof(u));
	if (g_w.bagli && g_w.yas_var)
		snprintf(b, sizeof(b), "Son ölçüm: %s", u);
	else
		snprintf(b, sizeof(b), "%s", u);
	yazi_if(g_ay_wifi_y, b);
	hiz_satir(&g_hz, b, sizeof(b));
	yazi_if(g_ay_wifi_h, b);
	if (b[0])
		lv_obj_remove_flag(g_ay_wifi_h, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(g_ay_wifi_h, LV_OBJ_FLAG_HIDDEN);
	uptime_yazi(uptime_sn(), u, sizeof(u));
	snprintf(b, sizeof(b), "Çalışma süresi %s · %s", u, KABUK_SURUM);
	yazi_if(g_ay_sys, b);
	kilit_ayar_boya();
}

static void sayfa_yenile(void)
{
	if (g_sayfa == 2)
		pil_sayfa_yenile();
	else if (g_sayfa == 1)
		ayar_sayfa_yenile();
	else if (g_sayfa == 4)
		sistem_sayfa_yenile();
}

static void sayfa_tema(void)
{
	const struct tema *t = &TM;
	int i;

	for (i = 0; i < g_nrk; i++) {
		lv_obj_set_style_bg_color(g_rk[i], lv_color_hex(t->panel), 0);
		lv_obj_set_style_border_width(g_rk[i], t->kenar_w ? 2 : 0, 0);
		lv_obj_set_style_border_color(g_rk[i], lv_color_hex(t->panel_kenar), 0);
	}
	for (i = 0; i < g_nrm; i++)
		yazi_renk(g_rm[i], t->sayfa_metin);
	for (i = 0; i < g_nra; i++)
		yazi_renk(g_ra[i], t->sayfa_alt);
	lv_obj_set_style_bg_color(g_pg_ayar, lv_color_hex(t->zemin), 0);
	lv_obj_set_style_bg_color(g_pg_pil, lv_color_hex(t->zemin), 0);
	lv_obj_set_style_bg_color(g_pg_sis, lv_color_hex(t->zemin), 0);
	/* kayitli kartlarin kenari temaya uyar; SDIO uyari karti iki temada da kehribar kenarli */
	lv_obj_set_style_border_width(g_sis_uy, 3, 0);
	lv_obj_set_style_border_color(g_sis_uy, lv_color_hex(UYARI_RENK), 0);
	kilit_ust_boya();
	kilit_ayar_boya();
	usb_boya();
	makro_boya();
	yazi_renk(g_pg_durum, t->vurgu);
	lv_obj_set_style_bg_color(g_slider2, lv_color_hex(t->pasif), LV_PART_MAIN);
	lv_obj_set_style_bg_color(g_slider2, lv_color_hex(t->vurgu), LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(g_slider2, lv_color_hex(t->sayfa_metin), LV_PART_KNOB);
	lv_obj_set_style_bg_opa(g_slider2, LV_OPA_COVER, LV_PART_MAIN);
	for (i = 0; i < 2; i++) {
		int acik = i == g_ti;

		lv_obj_set_style_bg_color(g_seg2[i], lv_color_hex(acik ? t->vurgu : t->seg_kapali), 0);
		yazi_renk(g_seg2_et[i], acik ? t->seg_acik_tx : t->sayfa_metin);
	}
	lv_obj_set_style_bg_color(g_kip_ok, lv_color_hex(t->vurgu), 0);
	yazi_renk(g_kip_ok_et, t->seg_acik_tx);
	lv_obj_set_style_bg_color(g_kip_vaz, lv_color_hex(t->seg_kapali), 0);
	yazi_renk(g_kip_vaz_et, t->sayfa_metin);
	kseg_boya();
}

static void arayuz_kur(void)
{
	static const char *ad[5] = { "Kablosuz ekran", "Modem modu", "Ayarlar", "USB önyükleme", "Makro" };
	static const char *alt[5] = { "Win+K ile yansıt", "SIM ile internet paylaş", "Parlaklık, Wi-Fi, sistem", "imaj yok", "Kısayol ve dokunmatik" };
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
	g_sdio_uy = etiket(ust, f_k40, UYARI_RENK, "!");	/* SDIO guvenli kip uyarisi: Wi-Fi cubuklarinin yaninda (x 310-340) */
	lv_obj_set_pos(g_sdio_uy, 312, 38);
	lv_obj_add_flag(g_sdio_uy, LV_OBJ_FLAG_HIDDEN);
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
	/* sag grubun tamami: pil sayfasi dokunma alani (420x110; centik x440-640 disinda) */
	g_pil_alan = kutu(ust, 420, 110, 0, 0);
	lv_obj_set_style_bg_opa(g_pil_alan, LV_OPA_TRANSP, 0);
	lv_obj_set_pos(g_pil_alan, W - 420, 0);
	lv_obj_add_flag(g_pil_alan, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_EVENT_BUBBLE);
	lv_obj_add_event_cb(g_pil_alan, ust_pil_cb, LV_EVENT_CLICKED, NULL);

	/* baslik + tarih */
	g_baslik = etiket(g_scr, f_k120, 0, "--:--");
	lv_obj_set_pos(g_baslik, KENAR, 140);
	g_tarih = etiket(g_scr, f_46, 0, "");
	lv_obj_set_pos(g_tarih, KENAR + 4, 296);

	/* bes kart */
	for (i = 0; i < 5; i++) {
		kart_kur(g_scr, &g_kart[i], i, ad[i], alt[i], i < 2 || i == 3 || i == 4);
		lv_obj_set_pos(g_kart[i].k, KENAR, BIL_Y + BIL_H + 20 + i * (KART_H + 32));
	}
	/* bildirim satiri (G127): tarihin altinda, kartlarin ustunde; yoksa gizli, kartlar yerinde kalir */
	g_bil = kutu(g_scr, KART_W, BIL_H, 0, BIL_H / 2);
	lv_obj_set_pos(g_bil, KENAR, BIL_Y);
	lv_obj_add_flag(g_bil, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_bil, bil_cb, LV_EVENT_CLICKED, NULL);
	g_bil_et = etiket(g_bil, f_k30, 0, "");
	lv_label_set_long_mode(g_bil_et, LV_LABEL_LONG_CLIP);
	lv_obj_set_width(g_bil_et, KART_W - 120);
	lv_obj_align(g_bil_et, LV_ALIGN_LEFT_MID, 32, 0);
	g_bil_ok = etiket(g_bil, f_k40, 0, "›");
	lv_obj_align(g_bil_ok, LV_ALIGN_RIGHT_MID, -28, -2);
	lv_obj_add_flag(g_bil, LV_OBJ_FLAG_HIDDEN);

	lv_label_set_text(g_kart[3].pill_et, "Açık");
	lv_obj_add_flag(g_kart[3].pill, LV_OBJ_FLAG_HIDDEN);
	lv_label_set_text(g_kart[4].pill_et, "Açık");
	lv_obj_add_flag(g_kart[4].pill, LV_OBJ_FLAG_HIDDEN);

	/* durum seridi */
	g_serit = kutu(g_scr, KART_W, 84, 0, 42);
	lv_obj_set_pos(g_serit, KENAR, 2312 - KENAR - 84 - 20);
	g_serit_et = etiket(g_serit, f_30, 0, "");
	lv_obj_center(g_serit_et);

	sayfalar_kur(W);

	/* iletisi (ust katman: sayfalarin ustunde) */
	g_toast = kutu(top, W - 240, 110, 0, 55);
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

	kilit_kur(W);	/* en ustte: panel ve toast'in da ustunde */
}

static void cubuk_boya(void)
{
	int soluk, n = cubuk_sayisi(&g_w, &soluk), i;

	for (i = 0; i < 4; i++)
		lv_obj_set_style_bg_color(g_wbar[i], lv_color_hex(i < n ? (soluk ? TM.soluk : TM.vurgu) : TM.pasif), 0);
}

/* girdiler onbellekten (g_w, g_p, g_gsn, g_cpu, USB durumu, guc olayi); okuma yok */
static void bildirim_yenile(void)
{
	static int son_uy = -1, son_ti = -1;
	struct bil_g g;
	char m[96];
	int uy, tur;

	if (!g_bil)
		return;
	memset(&g, 0, sizeof(g));
	g.wifi_yok = !g_w.bagli;
	g.sdio_dustu = g_w.sdio.var && g_w.sdio.dustu;
	g.pil_var = g_p.var;
	g.yuzde = g_p.yuzde;
	g.gsn = g_gsn;
	g.soc_var = g_cpu > -1000;
	g.soc_c = g_cpu;
	if (g_ub_var)
		usb_acik_gorunen(g.usb_ad, sizeof(g.usb_ad));
	g.guc = &g_guc;
	g.up = uptime_sn();
	tur = bildirim_sec(&g, m, sizeof(m), &uy);
	g_bil_tur = tur;
	yazi_if(g_bil_et, m);
	if (uy != son_uy || g_ti != son_ti) {	/* her saniye ayni stili yeniden yazma: gereksiz cizim olmasin */
		son_uy = uy;
		son_ti = g_ti;
		yazi_renk(g_bil_et, uy ? UYARI_RENK : TM.sayfa_metin);
		yazi_renk(g_bil_ok, uy ? UYARI_RENK : TM.sayfa_alt);
		lv_obj_set_style_bg_color(g_bil, lv_color_hex(TM.panel), 0);
		lv_obj_set_style_border_width(g_bil, uy ? 3 : 2, 0);
		lv_obj_set_style_border_color(g_bil, lv_color_hex(uy ? UYARI_RENK : TM.panel_kenar), 0);
	}
	if (g_sayfa == 0) {
		int gizli = lv_obj_has_flag(g_bil, LV_OBJ_FLAG_HIDDEN);

		if (tur && gizli)
			lv_obj_remove_flag(g_bil, LV_OBJ_FLAG_HIDDEN);
		else if (!tur && !gizli)
			lv_obj_add_flag(g_bil, LV_OBJ_FLAG_HIDDEN);
	}
}

static void bil_cb(lv_event_t *e)
{
	int h = bildirim_hedef(g_bil_tur);

	(void)e;
	if (!tap_ok() || !h)
		return;
	g_pil_geri = 0;	/* Pil sayfasindan geri = ana ekran */
	sayfa_ac(h);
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
	for (i = 0; i < 5; i++) {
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
	usb_kart_boya();
	makro_kart_boya();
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
	sayfa_tema();
	cubuk_boya();
	pil_boya();
	bildirim_yenile();
	lv_obj_invalidate(g_scr);
	lv_obj_invalidate(lv_layer_top());
}

/* ---------------------------------------------------------------- veri -> arayuz */
static void sensor_yenile(int pil_de)
{
	char b[160], u[48];
	int c;
	long up_ilk = uptime_sn();

	wifi_oku(&g_w);
	if (g_sayfa == 1 || g_sayfa == 4)	/* hiz: yalniz Ayarlar/Sistem acikken (sayaclar yalniz host bellegi) */
		hiz_guncelle(&g_w, &g_hz, mono_ms());
	else if (g_hz.var)
		hiz_ornek(&g_hz, 0, 0, 0, 0);
	cubuk_boya();
	if (g_w.sdio.var && g_w.sdio.dustu)
		lv_obj_remove_flag(g_sdio_uy, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(g_sdio_uy, LV_OBJ_FLAG_HIDDEN);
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
		if (g_p.var && g_p.ibat_var) {
			char gs[24];

			guc_oku(gs, sizeof(gs));
			g_gsn = guc_sinif(&g_p, gs);
			guc_ekle(mono64(), (int)((int64_t)g_p.mv * g_p.ibat / 1000), g_p.ibat, g_gsn);
		} else if (g_p.var) {
			char gs[24];

			guc_oku(gs, sizeof(gs));
			g_gsn = guc_sinif(&g_p, gs);
		}
		if (g_p.var)
			guc_olay_isle(&g_guc, g_gsn, up_ilk, time(NULL));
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
	bildirim_yenile();
	sayfa_yenile();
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
static unsigned g_tur;
static lv_timer_t *g_tik_t;
static int g_fb_uyari;	/* karanlikta fb'ye baska birinin yazdigi: gunluge en cok 5 kez */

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
		lv_timer_set_period(g_tik_t, pasif ? TIK_PASIF_MS : TIK_AKTIF_MS);
		if (pasif) {	/* karardi: fb siyah (eski kare / konsol yazisi uyanista gorunmesin), kilit kurulur */
			konsol_denetle();
			kilit_kilitle();
			fb_siyah();
			g_fb_uyari = 0;
		} else {	/* uyanis: konsol grafik kipte mi, her seyi yeniden ciz, olcumleri tazele */
			if (konsol_denetle() || fb_siyah_degil())
				fprintf(stderr, "kk-kabuk: uyanista fb ya da konsol kirliydi, yeniden cizildi\n");
			lv_obj_invalidate(lv_screen_active());
			lv_obj_invalidate(lv_layer_top());
			lv_refr_now(g_disp);
			g_dk = -1;
			g_son_sensor = 0;
			g_ub_son_ms = 0;
		}
	} else if (pasif && ask == 0 && g_fb_uyari < 5 && (konsol_denetle() || fb_siyah_degil())) {
		/* karanlikta fb'ye ya da konsola baska biri yazdi: tekrar siyaha al, gunluge yaz (tani) */
		fprintf(stderr, "kk-kabuk: karanlikta fb/konsol degisti, siyaha alindi\n");
		g_fb_uyari++;
		fb_siyah();
	}
	/* girdi taramasi: isik varken 2 sn'de bir, kapaliyken 10 sn'de bir */
	if (++g_tur % (pasif ? (10000 / TIK_PASIF_MS) : 2) == 0)
		girdi_tara();
	par_kalici_tik(mono_ms());	/* surukleme bittikten 5 sn sonra tek yazma */
	kip_zaman(mono_ms());
	usb_toplama();	/* cocuk islem karanlikta da toplanir (zombi kalmaz) */
	hid_toplama();
	usb_onay_zaman(mono_ms());
	if (pasif)
		return;	/* isik kapali / askida: cizim, etiket ve sensor yok */
	usb_tik();
	zaman_yaz(zt, saat, sizeof(saat), tarih, sizeof(tarih));
	dk = (int)((zt / 60) & 0x7fffffff);
	if (dk != g_dk) {
		g_dk = dk;
		yazi_if(g_saat, saat);
		yazi_if(g_baslik, saat);
		yazi_if(g_tarih, tarih);
	}
	kilit_tik(saat, tarih);
	if (g_sayfa == 0)
		bildirim_yenile();	/* onbellekten; guc olayinin 10 dk sonunda dusmesi ve USB degisimi icin */
	if (up - g_son_sensor >= (g_sayfa ? SAYFA_ARALIK_SN : (g_panel_y > -PANEL_H ? 5 : 30))) {
		int pil_de = g_sayfa || up - g_son_pil >= 30 || !g_son_pil;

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
	static const uint32_t k_tr[] = { 0xE7, 0x11F, 0x131, 0x130, 0xF6, 0x15F, 0xFC, 0xC7, 0x11E, 0xD6, 0x15E, 0xDC, 0x2212, 0x203A, 0xB7, 0xB0, 0x26A1, 0x2248, 0x2039, 0x2013, 0x2026 };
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

	/* G123: yeni alanlar, guc/kalan sure, kip, kalici parlaklik */
	pil_ayrisitir("durum=DINLENME vbat=3800 ibat=-450 pil=-1(gecersiz) ocv=3801 CHG_EN=0", &p);
	DENE(p.ibat_var && p.ibat == -450 && !p.c_var && p.kest && !p.sarj, "ayristir: ibat -, pil gecersiz");
	pil_ayrisitir("durum=BEKLE vbat=3800 ibat=20000 pil=25000 ocv=3801", &p);
	DENE(!p.ibat_var && p.c_var, "ayristir: ibat aralik disi");
	DENE(guc_sinif(&p, "harici") == 1 && guc_sinif(&p, "pil") == 0, "guc sinifi harici/pil");
	p.ibat_var = 1; p.ibat = 200;
	DENE(guc_sinif(&p, "belirsiz") == 0 && guc_sinif(&p, "") == 0, "guc sinifi belirsiz + >30 mA");
	p.ibat = 10;
	DENE(guc_sinif(&p, "belirsiz") == 1, "guc sinifi belirsiz + az akim");
	p.sarj = 1;
	DENE(guc_sinif(&p, "pil") == 2, "guc sinifi sarj");
	{
		int mw = 0, ma = 0, k;
		int64_t t0 = 1000000;

		guc_sifirla();
		g_sinif = -1;
		for (k = 0; k <= 60; k++)
			guc_ekle(t0 + k * 5000, 1200, 310, 0);
		DENE(guc_ort(t0 + 300000, &mw, &ma) >= 290000 && mw == 1200 && ma == 310, "5 dk ortalama sabit guc");
		DENE(yuvarla(g_ema_mw) == 1200, "ema sabit");
		guc_ekle(t0 + 305000, 2400, 620, 0);
		guc_ekle(t0 + 310000, 2400, 620, 0);
		DENE(yuvarla(g_ema_mw) > 1700 && yuvarla(g_ema_mw) < 2100, "ema ~10 sn zaman sabiti");
		guc_ort(t0 + 310000, &mw, &ma);
		DENE(mw > 1200 && mw < 1400, "ortalama basamaktan az etkilenir");
		guc_ekle(t0 + 315000, 800, 200, 2);
		DENE(g_gn == 1 && yuvarla(g_ema_mw) == 800, "sinif degisince sifirla");
		DENE(guc_ort(t0 + 315000, &mw, &ma) == 0, "tek ornek kapsama yok");
	}
	DENE(kalan_dk(1480, 1200) == 285, "kalan sure 1480 mAh / 1200 mW = 285 dk");
	sure_yazi(285, s, sizeof(s));
	DENE(!strcmp(s, "4 sa 45 dk"), "sure 4 sa 45 dk");
	sure_yazi(35, s, sizeof(s));
	DENE(!strcmp(s, "35 dk"), "sure 35 dk");
	sure_yazi(1500, s, sizeof(s));
	DENE(!strcmp(s, "1 g 1 sa"), "sure 1 g 1 sa");
	DENE(kalan_dk(0, 1200) == -1 && kalan_dk(1000, 10) == -1, "kalan sure: veri yok");
	w_yazi(1234, s, sizeof(s));
	DENE(!strcmp(s, "1,2 W"), "w_yazi 1,2");
	w_yazi(-2150, s, sizeof(s));
	DENE(!strcmp(s, "2,2 W"), "w_yazi mutlak");
	memset(&p, 0, sizeof(p));
	p.kip = 2; p.yuzde = 50; p.kap_mah = 3291;
	DENE(hedef_dk(&p, 500) == 177, "hedefe kalan sure mobil");
	p.yuzde = 96;
	DENE(hedef_dk(&p, 500) == 0, "hedefte");
	p.kip = 0;
	DENE(hedef_dk(&p, 500) == -1, "kip yok -> hedef yok");

	{
		char dir[] = "/tmp/kk-dene-XXXXXX", y[300], b[64];
		struct stat s1, s2;
		FILE *f;

		if (mkdtemp(dir)) {
			snprintf(y, sizeof(y), "%s/sarj-kip", dir);
			setenv("KK_SARJ", dir, 1);
			setenv("KK_SARJ_KIP", y, 1);
			snprintf(y, sizeof(y), "%s/ekran-parlaklik", dir);
			setenv("KK_PARLAK_DOSYA", y, 1);
			DENE(kip_oku() == 0, "kip: alan yok -> 0 (bolum gizli)");
			DENE(kip_sysfs_yaz(1) < 0, "kip: sysfs dosyasi yoksa yazma olmaz");
			snprintf(y, sizeof(y), "%s/kip", dir);
			f = fopen(y, "w"); fputs("sunucu\n", f); fclose(f);
			snprintf(y, sizeof(y), "%s/yuzde", dir);
			f = fopen(y, "w"); fputs("57\n", f); fclose(f);
			snprintf(y, sizeof(y), "%s/kalan_mah", dir);
			f = fopen(y, "w"); fputs("1480\n", f); fclose(f);
			snprintf(y, sizeof(y), "%s/kapasite_mah", dir);
			f = fopen(y, "w"); fputs("3291\n", f); fclose(f);
			snprintf(y, sizeof(y), "%s/durum", dir);
			f = fopen(y, "w"); fputs("durum=BEKLE dolduruyor=0 vbat=3900 ibat=250 pil=24000 ocv=3900 CHG_EN=0\n", f); fclose(f);
			unsetenv("KK_PIL");
			pil_oku(&p);
			DENE(p.var && p.kip == 1 && p.yuzde == 57 && !p.kest && p.kalan_var && p.kalan_mah == 1480 && p.kap_mah == 3291,
			     "sarj alanlari: yuzde/kalan/kapasite/kip");
			DENE(kip_sysfs_yaz(0) < 0 && kip_sysfs_yaz(3) < 0, "kip: gecersiz deger reddi");
			DENE(kip_uygula(2) == 0 && kip_oku() == 2, "kip yazimi + geri okuma (mobil)");
			snprintf(y, sizeof(y), "%s/sarj-kip", dir);
			DENE(oku(y, b, sizeof(b)) > 0 && !strncmp(b, "KIP=mobil", 9), "kip kalici dosya KIP=mobil");
			DENE(stat(y, &s1) == 0, "kip dosyasi var");
			DENE(kip_uygula(2) == 0, "kip ayni deger");
			DENE(stat(y, &s2) == 0 && s1.st_ino == s2.st_ino && s1.st_mtim.tv_nsec == s2.st_mtim.tv_nsec,
			     "kip kalici: ayni degerde yazma yok");
			DENE(kip_uygula(1) == 0 && kip_oku() == 1 && oku(y, b, sizeof(b)) > 0 && !strncmp(b, "KIP=sunucu", 10),
			     "kip degisince yeniden yazilir");
			/* kalici parlaklik: 5 sn sonra tek yazma, degismediyse yok */
			snprintf(y, sizeof(y), "%s/ekran-parlaklik", dir);
			g_par_kalici = -1; g_slider_basili = 0;
			g_par_kal_bek = 50; g_par_kal_ms = 1000;
			par_kalici_tik(1000 + PAR_KALICI_MS - 1);
			DENE(stat(y, &s1) != 0, "parlaklik: 5 sn dolmadan yazma yok");
			g_slider_basili = 1;
			par_kalici_tik(1000 + PAR_KALICI_MS + 100);
			DENE(stat(y, &s1) != 0, "parlaklik: parmak basiliyken yazma yok");
			g_slider_basili = 0;
			par_kalici_tik(1000 + PAR_KALICI_MS);
			DENE(stat(y, &s1) == 0 && par_dosya_oku() == par_slider_den_seviye(50) && g_par_kal_bek < 0,
			     "parlaklik: 5 sn sonra tek yazma SEVIYE=");
			DENE(oku(y, b, sizeof(b)) > 0 && !strncmp(b, "SEVIYE=", 7), "parlaklik dosya bicimi");
			g_par_kal_bek = 50; g_par_kal_ms = 1000;
			par_kalici_tik(1000 + PAR_KALICI_MS);
			DENE(stat(y, &s2) == 0 && s1.st_ino == s2.st_ino, "parlaklik: degismediyse yazma yok");
			g_par_kal_bek = 80; g_par_kal_ms = 1000;
			par_kalici_tik(1000 + PAR_KALICI_MS);
			DENE(par_dosya_oku() == par_slider_den_seviye(80), "parlaklik: yeni deger yazildi");
			snprintf(b, sizeof(b), "rm -rf %s", dir);
			if (system(b)) { /* gecici dizin */ }
		} else {
			DENE(0, "gecici dizin");
		}
	}
	/* USB onyukleme: ad dogrulama, .ad, boyut, durum, argv, tarama */
	{
		char dir[] = "/tmp/kkusbdeneXXXXXX", y[300], o[200], tmp[200];
		const char *av[6];
		struct usb_imaj l[USB_IMAJ_MAX];
		struct usb_dur d;
		FILE *f;
		int n, i;
		struct stat st;

		DENE(usb_ad_gecerli("Win-PE_1.2.img") && usb_ad_gecerli("a.img") && usb_ad_gecerli("A.b-c_d.img"), "usb ad: gecerli");
		DENE(!usb_ad_gecerli("") && !usb_ad_gecerli(".img") && !usb_ad_gecerli(".x.img") && !usb_ad_gecerli("a..img"),
		     "usb ad: bos/nokta/..");
		DENE(!usb_ad_gecerli("a/b.img") && !usb_ad_gecerli("../a.img") && !usb_ad_gecerli("a b.img") && !usb_ad_gecerli("a.iso") &&
			     !usb_ad_gecerli("a.img\n") && !usb_ad_gecerli("a;b.img") && !usb_ad_gecerli("a$b.img") && !usb_ad_gecerli(NULL),
		     "usb ad: ayirici/uzanti/NULL");
		DENE(!usb_ad_gecerli("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.img"),
		     "usb ad: cok uzun");

		usb_ad_metni("  Windows PE \t \nikinci satir", o, sizeof(o));
		DENE(!strcmp(o, "Windows PE"), "usb .ad: bas/son kirpma + tek satir");
		usb_ad_metni("abcdefghijklmnopqrstuvwxyz0123456789ABCDEF", o, sizeof(o));
		DENE(strlen(o) == 32 && !strncmp(o, "abcdefghij", 10), "usb .ad: 32 bayt siniri");
		usb_ad_metni("a\xC4\x9F\xC4\x9F\xC4\x9F\xC4\x9F\xC4\x9F\xC4\x9F\xC4\x9F\xC4\x9F\xC4\x9F\xC4\x9F\xC4\x9F\xC4\x9F\xC4\x9F\xC4\x9F\xC4\x9F\xC4\x9F\xC4\x9F",
			     o, sizeof(o));
		DENE(strlen(o) == 31 && ((unsigned char)o[30] == 0x9F), "usb .ad: UTF-8 ortasindan kesilmez");
		usb_ad_metni("\n", o, sizeof(o));
		DENE(o[0] == 0, "usb .ad: bos satir -> bos");

		usb_boyut_yazi(28900000000LL, o, sizeof(o));
		DENE(!strcmp(o, "28,9 GB"), "usb boyut: 28,9 GB");
		usb_boyut_yazi(1000000000LL, o, sizeof(o));
		DENE(!strcmp(o, "1,0 GB"), "usb boyut: 1,0 GB");
		usb_boyut_yazi(500000000LL, o, sizeof(o));
		DENE(!strcmp(o, "500 MB"), "usb boyut: MB");
		usb_boyut_yazi(1536LL, o, sizeof(o));
		DENE(!strcmp(o, "2 KB"), "usb boyut: KB");

		DENE(usb_yalniz_mi("onyukleme x.img yalniz_msc=1 2026") && !usb_yalniz_mi("onyukleme x.img yalniz_msc=0 2026") &&
			     !usb_yalniz_mi("ag 2026") && !usb_yalniz_mi(NULL),
		     "usb durum dosyasi: yalniz_msc");
		usb_son_satir("kk-usb-kip: istek\nHATA: UDC ayrilamadi\n\n", o, sizeof(o));
		DENE(!strcmp(o, "UDC ayrilamadi"), "usb arac cikti: son dolu satir, HATA: atilir");
		usb_son_satir("", o, sizeof(o));
		DENE(o[0] == 0, "usb arac cikti: bos");

		if (mkdtemp(dir)) {
			setenv("KK_KABUK_KOK", dir, 1);
			setenv("KK_KABUK_USB_KIP", "/yok/kk-usb-kip", 1);
			DENE(usb_tara(l, USB_IMAJ_MAX) == 0, "usb tara: dizin yok -> 0");
			snprintf(y, sizeof(y), "%s/var", dir); mkdir(y, 0755);
			snprintf(y, sizeof(y), "%s/var/lib", dir); mkdir(y, 0755);
			snprintf(y, sizeof(y), "%s/var/lib/kk-onyukleme", dir); mkdir(y, 0755);
			DENE(usb_tara(l, USB_IMAJ_MAX) == 0, "usb tara: bos dizin -> 0");
			/* gecerli: b.img (1024), a.img (2048) + a.ad; gecersiz: c.img (1000), d.txt, .gizli.img, e.img symlink, f.img bos */
			snprintf(y, sizeof(y), "%s/var/lib/kk-onyukleme/b.img", dir);
			f = fopen(y, "w"); if (f) { char z[1024] = { 0 }; fwrite(z, 1, sizeof(z), f); fclose(f); }
			snprintf(y, sizeof(y), "%s/var/lib/kk-onyukleme/a.img", dir);
			f = fopen(y, "w"); if (f) { char z[2048] = { 0 }; fwrite(z, 1, sizeof(z), f); fclose(f); }
			snprintf(y, sizeof(y), "%s/var/lib/kk-onyukleme/a.ad", dir);
			f = fopen(y, "w"); if (f) { fputs("  Windows PE  \n", f); fclose(f); }
			snprintf(y, sizeof(y), "%s/var/lib/kk-onyukleme/c.img", dir);
			f = fopen(y, "w"); if (f) { char z[1000] = { 0 }; fwrite(z, 1, sizeof(z), f); fclose(f); }
			snprintf(y, sizeof(y), "%s/var/lib/kk-onyukleme/d.txt", dir);
			f = fopen(y, "w"); if (f) { fputs("x", f); fclose(f); }
			snprintf(y, sizeof(y), "%s/var/lib/kk-onyukleme/.gizli.img", dir);
			f = fopen(y, "w"); if (f) { char z[512] = { 0 }; fwrite(z, 1, sizeof(z), f); fclose(f); }
			snprintf(y, sizeof(y), "%s/var/lib/kk-onyukleme/f.img", dir);
			f = fopen(y, "w"); if (f) fclose(f);
			snprintf(tmp, sizeof(tmp), "%s/var/lib/kk-onyukleme/a.img", dir);
			snprintf(y, sizeof(y), "%s/var/lib/kk-onyukleme/e.img", dir);
			if (symlink(tmp, y)) { /* sembolik baglanti sinamasi */ }
			n = usb_tara(l, USB_IMAJ_MAX);
			DENE(n == 2, "usb tara: yalniz gecerli duz dosyalar (2)");
			DENE(n == 2 && !strcmp(l[0].ad, "a.img") && !strcmp(l[1].ad, "b.img"), "usb tara: alfabetik, ilk = varsayilan");
			DENE(n == 2 && !strcmp(l[0].gor, "Windows PE") && !strcmp(l[1].gor, "b.img"), "usb tara: .ad varsa gorunen ad, yoksa dosya adi");
			DENE(n == 2 && l[0].boyut == 2048 && l[1].boyut == 1024, "usb tara: boyutlar");
			for (i = 0; i < 6; i++) {
				snprintf(y, sizeof(y), "%s/var/lib/kk-onyukleme/z%d.img", dir, i);
				f = fopen(y, "w"); if (f) { char z[512] = { 0 }; fwrite(z, 1, sizeof(z), f); fclose(f); }
			}
			DENE(usb_tara(l, USB_IMAJ_MAX) == 4, "usb tara: en cok 4 satir");
			DENE(usb_tara(l, 1) == 1 && !strcmp(l[0].ad, "a.img"), "usb tara: sinir 1");

			/* durum: configfs baglantisi + lun dosyasi + udc durumu + durum dosyasi */
			usb_durum_oku(&d);
			DENE(!d.msc && !d.bagli && !d.yalniz && !d.dosya[0] && !usb_acik(&d), "usb durum: dosya yok -> kapali");
			{
				static const char *ag[] = { "/sys", "/sys/kernel", "/sys/kernel/config", "/sys/kernel/config/usb_gadget",
					"/sys/kernel/config/usb_gadget/kk", "/sys/kernel/config/usb_gadget/kk/configs",
					"/sys/kernel/config/usb_gadget/kk/configs/c.1", "/sys/kernel/config/usb_gadget/kk/functions",
					"/sys/kernel/config/usb_gadget/kk/functions/mass_storage.usb0",
					"/sys/kernel/config/usb_gadget/kk/functions/mass_storage.usb0/lun.0", "/sys/class", "/sys/class/udc",
					"/sys/class/udc/fake.dwc3", "/run" };
				for (i = 0; i < (int)(sizeof(ag) / sizeof(ag[0])); i++) {
					snprintf(y, sizeof(y), "%s%s", dir, ag[i]);
					mkdir(y, 0755);
				}
			}
			snprintf(y, sizeof(y), "%s/sys/kernel/config/usb_gadget/kk/functions/mass_storage.usb0/lun.0/file", dir);
			f = fopen(y, "w"); if (f) { fputs("/var/lib/kk-onyukleme/a.img\n", f); fclose(f); }
			usb_durum_oku(&d);
			DENE(!d.msc && !usb_acik(&d), "usb durum: baglanti yoksa kapali (dosya yazili olsa da)");
			snprintf(tmp, sizeof(tmp), "%s/sys/kernel/config/usb_gadget/kk/functions/mass_storage.usb0", dir);
			snprintf(y, sizeof(y), "%s/sys/kernel/config/usb_gadget/kk/configs/c.1/mass_storage.usb0", dir);
			if (symlink(tmp, y)) { /* baglanti */ }
			snprintf(y, sizeof(y), "%s/sys/class/udc/fake.dwc3/state", dir);
			f = fopen(y, "w"); if (f) { fputs("not attached\n", f); fclose(f); }
			usb_durum_oku(&d);
			DENE(d.msc && usb_acik(&d) && !d.bagli && !strcmp(usb_taban(d.dosya), "a.img"), "usb durum: acik, baglanti bekleniyor");
			f = fopen(y, "w"); if (f) { fputs("configured\n", f); fclose(f); }
			snprintf(y, sizeof(y), "%s/run/kk-usb-kip.durum", dir);
			f = fopen(y, "w"); if (f) { fputs("onyukleme a.img yalniz_msc=1 2026-12-20T00:00:00Z\n", f); fclose(f); }
			usb_durum_oku(&d);
			DENE(d.msc && d.bagli && d.yalniz, "usb durum: bilgisayar bagli, yalniz disk");
			usb_metin(&d, 0, "", "Windows PE", o, sizeof(o));
			DENE(!strcmp(o, "Açık: Windows PE (bilgisayar bağlı)"), "usb metin: acik + bagli");
			d.bagli = 0;
			usb_metin(&d, 0, "", "Windows PE", o, sizeof(o));
			DENE(!strcmp(o, "Açık: Windows PE (bağlantı bekleniyor)"), "usb metin: acik + bekleniyor");
			usb_metin(&d, 1, "", "x", o, sizeof(o));
			DENE(!strcmp(o, "Açılıyor…"), "usb metin: acilirken");
			usb_metin(&d, 0, "UDC ayrilamadi", "x", o, sizeof(o));
			DENE(!strcmp(o, "Hata: UDC ayrilamadi"), "usb metin: hata onceliklidir");
			memset(&d, 0, sizeof(d));
			usb_metin(&d, 0, "", "x", o, sizeof(o));
			DENE(!strcmp(o, "Kapalı"), "usb metin: kapali");

			DENE(usb_argv_kur(av, 1, "a.img", 0) == 3 && !strcmp(av[0], "/yok/kk-usb-kip") && !strcmp(av[1], "onyukleme") &&
				     !strcmp(av[2], "a.img") && !av[3],
			     "usb argv: onyukleme <ad>");
			DENE(usb_argv_kur(av, 1, "a.img", 1) == 4 && !strcmp(av[3], "yalniz-msc") && !av[4], "usb argv: yalniz-msc");
			DENE(usb_argv_kur(av, 2, "", 0) == 2 && !strcmp(av[1], "ag") && !av[2], "usb argv: ag");
			DENE(usb_argv_kur(av, 1, "../x.img", 0) < 0 && usb_argv_kur(av, 1, "x.sh", 0) < 0 && usb_argv_kur(av, 1, "a b.img", 0) < 0,
			     "usb argv: gecersiz ad reddi");
			DENE(usb_argv_kur(av, 4, "a.img", 0) < 0, "usb argv: bilinmeyen tur reddi");
			unsetenv("KK_KABUK_USB_KIP");
			DENE(usb_argv_kur(av, 2, "", 0) == 2 && !strcmp(av[0], "/usr/local/sbin/kk-usb-kip"), "usb argv: varsayilan arac yolu");
			unsetenv("KK_KABUK_KOK");
			DENE(!strcmp(usb_yol(o, sizeof(o), "/sys/class/udc"), "/sys/class/udc"), "usb yol: varsayilan kok bos");
			snprintf(tmp, sizeof(tmp), "rm -rf %s", dir);
			if (system(tmp)) { /* gecici dizin */ }
			(void)st;
		} else {
			DENE(0, "usb gecici dizin");
		}
	}
	/* UI yokken guvenli (dene modunda nesne yok) */
	toast_goster("x");
	kip_vazgec();
	kip_iste(2);
	DENE(g_kip_bek == 0, "kip_iste: arayuz yokken etkisiz");

	/* G125: SHA-256 (RFC 6234 vektorleri) + kilit ozeti */
	{
		char h[65], o2[65], tuz[17], oz[65];
		int et, pv;
		struct kilit_say ks = { 0, 0, 0 };
		char sm[640];
		struct sistem si;
		long long tk, mk;

		sha256_hex("", 0, h);
		DENE(!strcmp(h, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"), "sha256: bos");
		sha256_hex("abc", 3, h);
		DENE(!strcmp(h, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), "sha256: abc");
		sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, h);
		DENE(!strcmp(h, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"), "sha256: 56 bayt (iki blok dolgusu)");
		kilit_ozet("a1b2c3d4e5f60718", "4821", h);
		DENE(!strcmp(h, "475a442e2865418f26fffff03fb133d9975c8d03d64f4561d3e1a224307d34d0"), "kilit ozet: tuz+pin (sha256sum ile ayni)");
		kilit_ozet("a1b2c3d4e5f60718", "12345678", h);
		DENE(!strcmp(h, "9838b4096a98f9f57c6a5eb6f2c0be4df9455190833bbfcec5879db17d4e4c6a"), "kilit ozet: 8 hane");
		kilit_ozet("a1b2c3d4e5f60719", "4821", o2);
		kilit_ozet("a1b2c3d4e5f60718", "4821", h);
		DENE(strcmp(h, o2) != 0, "kilit ozet: tuz degisince ozet degisir");
		DENE(hex_mi("a1b2c3d4e5f60718", 16) && !hex_mi("A1B2C3D4E5F60718", 16) && !hex_mi("a1b2", 16) && !hex_mi("g1b2c3d4e5f60718", 16),
		     "hex_mi");
		DENE(kilit_tuz_uret(tuz) == 0 && hex_mi(tuz, 16), "kilit tuz: 16 hex");
		DENE(kilit_tuz_uret(oz) == 0 && strcmp(tuz, oz) != 0, "kilit tuz: iki cagri farkli");

		/* dosya ayristirma */
		kilit_ayrisitir("", &et, tuz, oz, &pv);
		DENE(!et && !pv, "kilit dosya: bos = kapali, PIN yok");
		kilit_ayrisitir("ETKIN=1\n", &et, tuz, oz, &pv);
		DENE(et && !pv, "kilit dosya: acik, PIN yok");
		kilit_ayrisitir("ETKIN=1\nTUZ=a1b2c3d4e5f60718\nOZET=475a442e2865418f26fffff03fb133d9975c8d03d64f4561d3e1a224307d34d0\n", &et, tuz, oz, &pv);
		DENE(et && pv && !strcmp(tuz, "a1b2c3d4e5f60718") && !strncmp(oz, "475a442e", 8) && strlen(oz) == 64, "kilit dosya: acik + PIN");
		kilit_ayrisitir("ETKIN=0\nTUZ=a1b2c3d4e5f60718\nOZET=475a\n", &et, tuz, oz, &pv);
		DENE(!et && !pv && !tuz[0], "kilit dosya: kisa ozet = PIN yok");
		kilit_ayrisitir("ETKIN=2\nTUZ=zz\n", &et, tuz, oz, &pv);
		DENE(!et && !pv, "kilit dosya: bozuk deger = kapali");

		/* yanlis sayaci + bekleme */
		DENE(kilit_bekle_sn(&ks, 1000) == 0, "kilit: bekleme yok");
		for (i = 0; i < KILIT_HAK - 1; i++)
			DENE(kilit_yanlis_isle(&ks, 1000) == 0 && kilit_bekle_sn(&ks, 1000) == 0, "kilit: ilk 4 yanlista bekleme yok");
		DENE(kilit_yanlis_isle(&ks, 1000) == 1, "kilit: 5. yanlista bekleme baslar");
		DENE(kilit_bekle_sn(&ks, 1000) == 30 && kilit_bekle_sn(&ks, 16000) == 15 && kilit_bekle_sn(&ks, 30999) == 1,
		     "kilit: 30 sn geri sayim");
		DENE(kilit_bekle_sn(&ks, 31000) == 0 && kilit_bekle_sn(&ks, 40000) == 0, "kilit: bekleme biter");
		DENE(kilit_yanlis_isle(&ks, 40000) == 0, "kilit: sayac sifirlandi");
		ks.yanlis = 0; ks.bekliyor = 1; ks.bitis = 5;	/* mono_ms sarmasi: 2^32 civari */
		DENE(kilit_bekle_sn(&ks, 0xFFFFFF00u) == 1, "kilit: zaman sarmasi");

		/* sistem sayfasi ayristiricilari */
		DENE(meminfo_ayrisitir("MemTotal:        3898920 kB\nMemFree:  100 kB\nMemAvailable:    2500000 kB\n", &tk, &mk) && tk == 3898920 &&
			     mk == 2500000,
		     "meminfo");
		DENE(!meminfo_ayrisitir("MemTotal: 5 kB\n", &tk, &mk), "meminfo: MemAvailable yok");
		DENE(yuk_ayrisitir("0.52 0.40 0.31 1/234 5678\n", sm, sizeof(sm)) && !strcmp(sm, "0,52 0,40 0,31"), "loadavg");
		DENE(!yuk_ayrisitir("x y z\n", sm, sizeof(sm)) && !yuk_ayrisitir("0.5 0.4\n", sm, sizeof(sm)), "loadavg: bozuk");
		memset(&si, 0, sizeof(si));
		si.up_sn = 3 * 3600 + 5 * 60;
		snprintf(si.imaj, sizeof(si.imaj), "21");
		snprintf(si.cekirdek, sizeof(si.cekirdek), "6.12.117-kk");
		si.soc_var = 1; si.soc_c = 47;
		si.pil_var = 1; si.pil_c10 = 312;
		snprintf(si.yuk, sizeof(si.yuk), "0,52 0,40 0,31");
		si.bel_top_kb = 3898920; si.bel_mus_kb = 2500000;
		si.disk_top = 21000000000LL; si.disk_bos = 14500000000LL;
		sistem_metin(&si, sm, sizeof(sm));
		DENE(strstr(sm, "Çalışma süresi: 3 sa 5 dk") && strstr(sm, "Günlük imaj: 21") && strstr(sm, "Çekirdek: 6.12.117-kk") &&
			     strstr(sm, "SoC sıcaklığı: 47 °C") && strstr(sm, "Pil sıcaklığı: 31,2 °C") &&
			     strstr(sm, "Yük ortalaması (1 / 5 / 15 dk): 0,52 0,40 0,31") && strstr(sm, "Bellek (boş / toplam): 2,6 GB / 4,0 GB") &&
			     strstr(sm, "Kök disk (boş / toplam): 14,5 GB / 21,0 GB"),
		     "sistem metni: tam");
		si.soc_var = 0; si.pil_var = 0; si.bel_top_kb = -1; si.disk_top = -1; si.imaj[0] = 0;
		sistem_metin(&si, sm, sizeof(sm));
		DENE(strstr(sm, "SoC sıcaklığı: —") && strstr(sm, "Pil sıcaklığı: —") && strstr(sm, "Bellek (boş / toplam): —") &&
			     strstr(sm, "Kök disk (boş / toplam): —"),
		     "sistem metni: eksik veri '—'");
		si.pil_var = 1; si.pil_c10 = -35;
		sistem_metin(&si, sm, sizeof(sm));
		DENE(strstr(sm, "Pil sıcaklığı: −3,5 °C"), "sistem metni: eksi sicaklik");
	}

	/* G126: /run/kk-gunluk, sdio-durum, konsol dallari */
	{
		char tmp[64], im[32], ust[96], alt[96], sm[640], oku_b[64];
		struct sdio_d sd;
		struct sistem si;
		int fd, n;
		const char *tdir = getenv("TMPDIR") && *getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";

		/* gunluk etiketi: /run/kk-gunluk, <= 32 bayt, tek satir */
		snprintf(tmp, sizeof(tmp), "%s/kkdene-XXXXXX", tdir);
		fd = mkstemp(tmp);
		DENE(fd >= 0, "gecici dosya");
		if (fd >= 0) {
			setenv("KK_GUNLUK", tmp, 1);
			DENE(write(fd, "22 (G126)\n", 10) == 10, "gunluk: yaz");
			gunluk_oku(im, sizeof(im));
			DENE(!strcmp(im, "22 (G126)"), "gunluk: '22 (G126)'");
			DENE(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0 &&
				     write(fd, "23 (G127)\nikinci satir\n", 23) == 23, "gunluk: yaz 2");
			gunluk_oku(im, sizeof(im));
			DENE(!strcmp(im, "23 (G127)"), "gunluk: yalniz ilk satir");
			DENE(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0 &&
				     write(fd, "0123456789012345678901234567890123456789 uzun\n", 46) == 46, "gunluk: yaz 3");
			gunluk_oku(im, sizeof(im));
			DENE(strlen(im) == 31 && !strncmp(im, "0123456789012345678901234567890", 31), "gunluk: <= 31 karakter kirpilir");
			DENE(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0 &&
				     write(fd, "7\t \xc3\xa7 \x01 (G9)   \n", 16) == 16, "gunluk: yaz 4");
			gunluk_oku(im, sizeof(im));
			DENE(!strcmp(im, "7   (G9)"), "gunluk: yazdirilamayan bayt atilir, sondaki bosluk kirpilir");
			DENE(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0 && write(fd, "\n", 1) == 1, "gunluk: yaz 5");
			gunluk_oku(im, sizeof(im));
			DENE(!strcmp(im, "—"), "gunluk: bos satir '—'");
			close(fd);
			unlink(tmp);
			gunluk_oku(im, sizeof(im));
			DENE(!strcmp(im, "—"), "gunluk: dosya yok '—'");
			unsetenv("KK_GUNLUK");
		}

		/* sdio-durum ayristirma */
		DENE(sdio_ayrisitir("kip=2 dustu=0 sayi=0\n", &sd) && sd.var && sd.kip == 2 && sd.dustu == 0 && sd.sayi == 0,
		     "sdio: normal");
		DENE(sdio_ayrisitir("kip=0 dustu=1 sayi=1\n", &sd) && sd.var && sd.kip == 0 && sd.dustu == 1 && sd.sayi == 1,
		     "sdio: dustu sayi=1");
		DENE(sdio_ayrisitir("kip=0 dustu=1 sayi=2", &sd) && sd.dustu == 1 && sd.sayi == 2, "sdio: dustu sayi=2 (satir sonu yok)");
		DENE(sdio_ayrisitir("dustu=1\n", &sd) && sd.var && sd.kip == -1 && sd.sayi == 0, "sdio: yalniz dustu");
		DENE(sdio_ayrisitir("sayi=3 kip=0 dustu=1 yeni=5\n", &sd) && sd.dustu == 1 && sd.sayi == 3, "sdio: sira ve fazla alan");
		DENE(!sdio_ayrisitir("", &sd) && !sd.var, "sdio: bos = yok");
		DENE(!sdio_ayrisitir("kip=2 sayi=0\n", &sd) && !sd.var, "sdio: dustu yok = yok");
		DENE(!sdio_ayrisitir("kip=2 dustu=2 sayi=0\n", &sd) && !sd.var, "sdio: bozuk dustu=2");
		DENE(!sdio_ayrisitir("kip=2 dustu=x sayi=0\n", &sd) && !sd.var, "sdio: bozuk dustu=x");
		DENE(!sdio_ayrisitir("kip=2 dustu= sayi=0\n", &sd) && !sd.var, "sdio: bos dustu degeri");
		DENE(!sdio_ayrisitir("kip=0 dustu=1 sayi=-1\n", &sd) && !sd.var, "sdio: sayi eksi");
		DENE(!sdio_ayrisitir("kip=0 dustu=1 sayi=abc\n", &sd) && !sd.var, "sdio: sayi bozuk");
		DENE(!sdio_ayrisitir("xdustu=1\n", &sd) && !sd.var, "sdio: ad eslesmesi tam olmali");
		DENE(sdio_ayrisitir("kip=zz dustu=0 sayi=0\n", &sd) && sd.var && sd.kip == -1, "sdio: bozuk kip uyariyi bozmaz");
		/* dosya yoksa / okuma */
		setenv("KK_SDIO_DURUM", "/yok/sdio-durum", 1);
		sdio_oku(&sd);
		DENE(!sd.var && !sd.dustu, "sdio_oku: dosya yok = uyari yok");
		snprintf(tmp, sizeof(tmp), "%s/kkdene-XXXXXX", tdir);
		fd = mkstemp(tmp);
		if (fd >= 0) {
			setenv("KK_SDIO_DURUM", tmp, 1);
			DENE(write(fd, "kip=0 dustu=1 sayi=2\n", 21) == 21, "sdio: yaz");
			sdio_oku(&sd);
			DENE(sd.var && sd.dustu == 1 && sd.sayi == 2, "sdio_oku: dosyadan");
			close(fd);
			unlink(tmp);
		}
		unsetenv("KK_SDIO_DURUM");

		/* uyari metinleri */
		sdio_ayrisitir("kip=2 dustu=0 sayi=0\n", &sd);
		DENE(!sdio_uyari_metin(&sd, ust, sizeof(ust), alt, sizeof(alt)), "sdio uyari: dustu=0 yok");
		memset(&sd, 0, sizeof(sd));
		DENE(!sdio_uyari_metin(&sd, ust, sizeof(ust), alt, sizeof(alt)), "sdio uyari: dosya yok yok");
		sdio_ayrisitir("kip=0 dustu=1 sayi=1\n", &sd);
		DENE(sdio_uyari_metin(&sd, ust, sizeof(ust), alt, sizeof(alt)) && !strcmp(ust, "Wi-Fi yavaş kipte (SDIO güvenli kip)") &&
			     !strcmp(alt, "24 sa sonra yeniden denenecek."),
		     "sdio uyari: sayi=1 metni");
		sdio_ayrisitir("kip=0 dustu=1 sayi=2\n", &sd);
		DENE(sdio_uyari_metin(&sd, ust, sizeof(ust), alt, sizeof(alt)) && !strcmp(alt, "Kalıcı; elle düzeltme gerekir."),
		     "sdio uyari: sayi=2 metni");
		sdio_ayrisitir("kip=0 dustu=1 sayi=0\n", &sd);
		DENE(sdio_uyari_metin(&sd, ust, sizeof(ust), alt, sizeof(alt)) && !strcmp(alt, "24 sa sonra yeniden denenecek."),
		     "sdio uyari: sayi=0 + dustu=1 -> yeniden denenecek metni");
		/* Sistem metnine uyari girer / girmez */
		memset(&si, 0, sizeof(si));
		sdio_ayrisitir("kip=0 dustu=1 sayi=2\n", &si.sdio);
		sistem_metin(&si, sm, sizeof(sm));
		DENE(strstr(sm, "Uyarı: Wi-Fi yavaş kipte (SDIO güvenli kip) | Kalıcı; elle düzeltme gerekir."), "sistem metni: SDIO uyarisi");
		sdio_ayrisitir("kip=2 dustu=0 sayi=0\n", &si.sdio);
		sistem_metin(&si, sm, sizeof(sm));
		DENE(!strstr(sm, "Uyarı"), "sistem metni: dustu=0 uyari yok");

		/* konsol dallari (gercek tty yok: sahte KDSETMODE + normal dosya) */
		setenv("KK_FB_SINAMA", "1", 1);
		unsetenv("KK_TTY");
		DENE(konsol_mod(KD_GRAPHICS) == KONSOL_ATLA && g_tty < 0, "konsol: masa (KK_FB_SINAMA, tty yok) -> ioctl atlanir");
		setenv("KK_TTY", "/yok/tty0", 1);
		DENE(konsol_mod(KD_GRAPHICS) == KONSOL_ACILMADI && g_tty < 0, "konsol: aygit acilamadi -> log, devam");
		snprintf(tmp, sizeof(tmp), "%s/kkdene-XXXXXX", tdir);
		fd = mkstemp(tmp);
		if (fd >= 0) {
			close(fd);
			setenv("KK_TTY", tmp, 1);
			DENE(konsol_mod(KD_GRAPHICS) == KONSOL_IOCTL && g_tty < 0, "konsol: ENOTTY (normal dosya) -> KONSOL_IOCTL, fd tutulmaz");
			fd = open(tmp, O_RDONLY);
			n = fd >= 0 ? (int)read(fd, oku_b, sizeof(oku_b)) : -1;
			DENE(n == 6 && !memcmp(oku_b, "\033[?25l", 6), "konsol: grafik kipten once imlec kapatma kodu yazildi");
			if (fd >= 0)
				close(fd);
			DENE(konsol_mod(KD_TEXT) == KONSOL_IOCTL, "konsol: KD_TEXT ENOTTY -> KONSOL_IOCTL");
			fd = open(tmp, O_RDONLY);
			n = fd >= 0 ? (int)read(fd, oku_b, sizeof(oku_b)) : -1;
			DENE(n == 6 && !memcmp(oku_b, "\033[?25h", 6), "konsol: metin kipinde imlec acma kodu yazildi");
			if (fd >= 0)
				close(fd);
			g_kd_sahte = 1;
			g_kd_son = -1;
			DENE(konsol_mod(KD_GRAPHICS) == KONSOL_TAMAM && g_tty >= 0 && g_kd_son == KD_GRAPHICS, "konsol: KD_GRAPHICS tamam, fd tutulur");
			DENE(konsol_mod(KD_GRAPHICS) == KONSOL_TAMAM && g_tty >= 0, "konsol: ikinci grafik cagrisi fd'yi cogaltmaz");
			DENE(konsol_mod(KD_TEXT) == KONSOL_TAMAM && g_kd_son == KD_TEXT, "konsol: cikista KD_TEXT");
			if (g_tty >= 0)
				close(g_tty);
			g_tty = -1;
			g_kd_sahte = 0;
			unlink(tmp);
		}
		unsetenv("KK_TTY");
		unsetenv("KK_FB_SINAMA");
	}

	/* G127: Wi-Fi seviyesi, olcum yasi, hiz, bildirim onceligi, guc olayi */
	{
		struct wifi wf;
		struct hiz hz;
		struct bil_g bg;
		struct guc_olay go;
		struct sistem si2;
		char m[96], sm2[1200], tmp1[80], tmp2[80];
		const char *tdir = getenv("TMPDIR") && *getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
		int uy, fd, d1, d2;
		struct timespec ts[2];
		struct timespec simdi;

		/* seviye adi + cubuk + dBm (cubuk_sayisi esikleriyle ayni) */
		memset(&wf, 0, sizeof(wf));
		wf.bagli = 1; wf.dbm_var = 1; wf.yas_var = 1;
		wf.dbm = -52; wifi_seviye_yazi(&wf, m, sizeof(m));
		DENE(!strcmp(m, "İyi · 4/4 · −52 dBm"), "seviye: -52 iyi 4/4");
		wf.dbm = -55; wifi_seviye_yazi(&wf, m, sizeof(m));
		DENE(!strcmp(m, "İyi · 4/4 · −55 dBm"), "seviye: -55 sinir iyi");
		wf.dbm = -56; wifi_seviye_yazi(&wf, m, sizeof(m));
		DENE(!strcmp(m, "Orta · 3/4 · −56 dBm"), "seviye: -56 orta");
		wf.dbm = -65; wifi_seviye_yazi(&wf, m, sizeof(m));
		DENE(!strcmp(m, "Orta · 3/4 · −65 dBm"), "seviye: -65 sinir orta");
		wf.dbm = -66; wifi_seviye_yazi(&wf, m, sizeof(m));
		DENE(!strcmp(m, "Zayıf · 2/4 · −66 dBm"), "seviye: -66 zayif");
		wf.dbm = -75; wifi_seviye_yazi(&wf, m, sizeof(m));
		DENE(!strcmp(m, "Zayıf · 2/4 · −75 dBm"), "seviye: -75 sinir zayif");
		wf.dbm = -76; wifi_seviye_yazi(&wf, m, sizeof(m));
		DENE(!strcmp(m, "Çok zayıf · 1/4 · −76 dBm"), "seviye: -76 cok zayif");
		wf.dbm_var = 0; wifi_seviye_yazi(&wf, m, sizeof(m));
		DENE(!strcmp(m, "Bağlı · seviye bilinmiyor"), "seviye: bagli, dBm yok");
		wf.bagli = 0; wifi_seviye_yazi(&wf, m, sizeof(m));
		DENE(!strcmp(m, "Bağlı değil"), "seviye: bagli degil");
		DENE(!strcmp(wifi_seviye_adi(0), "—") && !strcmp(wifi_seviye_adi(7), "—"), "seviye adi: aralik disi");

		/* ornek yasi */
		wf.bagli = 1; wf.yas_var = 1;
		wf.yas_sn = 0; wifi_yas_yazi(&wf, m, sizeof(m)); DENE(!strcmp(m, "az önce"), "yas: 0 sn");
		wf.yas_sn = 59; wifi_yas_yazi(&wf, m, sizeof(m)); DENE(!strcmp(m, "az önce"), "yas: 59 sn");
		wf.yas_sn = 60; wifi_yas_yazi(&wf, m, sizeof(m)); DENE(!strcmp(m, "1 dk önce"), "yas: 60 sn = 1 dk");
		wf.yas_sn = 125; wifi_yas_yazi(&wf, m, sizeof(m)); DENE(!strcmp(m, "2 dk önce"), "yas: 125 sn = 2 dk");
		wf.yas_var = 0; wifi_yas_yazi(&wf, m, sizeof(m)); DENE(!strcmp(m, "ölçüm yok"), "yas: ornek yok");
		wf.yas_var = 1; wf.bagli = 0; wifi_yas_yazi(&wf, m, sizeof(m)); DENE(!strcmp(m, "ölçüm yok"), "yas: bagli degil");

		/* b3-sinyal bayatligi (180 sn) ve yas, sahte dosyalarla */
		snprintf(tmp1, sizeof(tmp1), "%s/kkdene-XXXXXX", tdir);
		fd = mkstemp(tmp1);
		DENE(fd >= 0, "g127: gecici dosya");
		if (fd >= 0) {
			DENE(write(fd, "-52\n", 4) == 4, "sinyal: yaz");
			close(fd);
			setenv("KK_SINYAL", tmp1, 1);
			setenv("KK_WIRELESS", "/yok/wireless", 1);
			snprintf(tmp2, sizeof(tmp2), "%s/kkdene-XXXXXX", tdir);
			fd = mkstemp(tmp2);
			if (fd >= 0) {
				DENE(write(fd, "up\n", 3) == 3, "operstate: yaz");
				close(fd);
				setenv("KK_OPERSTATE", tmp2, 1);
				clock_gettime(CLOCK_REALTIME, &simdi);
				ts[0].tv_nsec = ts[1].tv_nsec = 0;
				ts[0].tv_sec = ts[1].tv_sec = simdi.tv_sec - 30;
				utimensat(AT_FDCWD, tmp1, ts, 0);
				wifi_oku(&wf);
				DENE(wf.bagli && wf.dbm_var && wf.dbm == -52 && wf.yas_var && wf.yas_sn >= 29 && wf.yas_sn <= 32, "bayat: 30 sn taze");
				ts[0].tv_sec = ts[1].tv_sec = simdi.tv_sec - 100;
				utimensat(AT_FDCWD, tmp1, ts, 0);
				wifi_oku(&wf);
				wifi_yas_yazi(&wf, m, sizeof(m));
				DENE(wf.dbm_var && wf.yas_sn >= 99 && wf.yas_sn <= 102 && !strcmp(m, "1 dk önce"), "bayat: 100 sn = 1 dk önce");
				ts[0].tv_sec = ts[1].tv_sec = simdi.tv_sec - 179;
				utimensat(AT_FDCWD, tmp1, ts, 0);
				wifi_oku(&wf);
				DENE(wf.dbm_var && wf.yas_var, "bayat: 179 sn hala gecerli");
				ts[0].tv_sec = ts[1].tv_sec = simdi.tv_sec - 182;
				utimensat(AT_FDCWD, tmp1, ts, 0);
				wifi_oku(&wf);
				wifi_yas_yazi(&wf, m, sizeof(m));
				DENE(wf.bagli && !wf.dbm_var && !wf.yas_var && !strcmp(m, "ölçüm yok"), "bayat: 182 sn = ölçüm yok");
				wifi_seviye_yazi(&wf, m, sizeof(m));
				DENE(!strcmp(m, "Bağlı · seviye bilinmiyor"), "bayat: seviye bilinmiyor");
				/* wlan0 kapaliysa dBm okunmaz */
				fd = open(tmp2, O_WRONLY | O_TRUNC);
				DENE(fd >= 0 && write(fd, "down\n", 5) == 5, "operstate: down");
				if (fd >= 0)
					close(fd);
				ts[0].tv_sec = ts[1].tv_sec = simdi.tv_sec - 5;
				utimensat(AT_FDCWD, tmp1, ts, 0);
				wifi_oku(&wf);
				DENE(!wf.bagli && !wf.dbm_var && !wf.yas_var, "wifi_oku: down = bagli degil, olcum yok");
				unlink(tmp2);
			}
			unlink(tmp1);
			unsetenv("KK_SINYAL");
			unsetenv("KK_WIRELESS");
			unsetenv("KK_OPERSTATE");
		}

		/* hiz hesabi */
		hiz_yazi(0, m, sizeof(m)); DENE(!strcmp(m, "0 KB/s"), "hiz yazi: 0");
		hiz_yazi(340000, m, sizeof(m)); DENE(!strcmp(m, "340 KB/s"), "hiz yazi: 340 KB/s");
		hiz_yazi(999999, m, sizeof(m)); DENE(!strcmp(m, "999 KB/s"), "hiz yazi: 999 KB/s");
		hiz_yazi(1000000, m, sizeof(m)); DENE(!strcmp(m, "1,0 MB/s"), "hiz yazi: 1,0 MB/s");
		hiz_yazi(12345678, m, sizeof(m)); DENE(!strcmp(m, "12,3 MB/s"), "hiz yazi: 12,3 MB/s");
		memset(&hz, 0, sizeof(hz));
		hiz_ornek(&hz, 1, 1000000ull, 500000ull, 10000);
		DENE(hz.var && !hz.gor, "hiz: ilk ornek = taban, satir yok");
		hiz_ornek(&hz, 1, 1500000ull, 600000ull, 10500);
		DENE(!hz.gor && hz.ms == 10000, "hiz: < 1 sn arayla ornek yok sayilir");
		hiz_ornek(&hz, 1, 5000000ull, 900000ull, 14000);
		hiz_satir(&hz, m, sizeof(m));
		DENE(hz.gor && hz.rx_bps == 1000000ull && hz.tx_bps == 100000ull && !strcmp(m, "Alım 1,0 MB/s · Gönderim 100 KB/s"),
		     "hiz: normal (4 sn)");
		hiz_ornek(&hz, 1, 5000000ull, 900000ull, 18000);
		hiz_satir(&hz, m, sizeof(m));
		DENE(!hz.gor && !m[0], "hiz: sayaclar durmus -> satir gizli");
		hiz_ornek(&hz, 1, 6000000ull, 900000ull, 22000);
		hiz_satir(&hz, m, sizeof(m));
		DENE(hz.gor && hz.rx_bps == 250000ull && hz.tx_bps == 0 && !strcmp(m, "Alım 250 KB/s · Gönderim 0 KB/s"),
		     "hiz: yalniz alim ilerledi");
		hiz_ornek(&hz, 1, 4294967000ull, 900000ull, 26000);
		hiz_ornek(&hz, 1, 100ull, 5ull, 30000);
		hiz_satir(&hz, m, sizeof(m));
		DENE(!hz.gor && !m[0] && hz.var, "hiz: sayac geri gitti (32 bit tasma) -> gizli, hata degil");
		hiz_ornek(&hz, 1, 4000100ull, 405ull, 34000);
		DENE(hz.gor && hz.rx_bps == 1000000ull && hz.tx_bps == 100ull, "hiz: tasmadan sonra taban yenilendi, hesap surer");
		hiz_ornek(&hz, 1, 9000100ull, 9000405ull, 34000 + HIZ_MAKS_MS + 1);
		DENE(!hz.gor, "hiz: 30 sn'den eski taban -> gizli");
		hiz_ornek(&hz, 0, 0, 0, 90000);
		DENE(!hz.var && !hz.gor, "hiz: wlan0 yok -> durum sifirlandi");
		hiz_ornek(&hz, 1, 100ull, 100ull, 91000);
		hiz_ornek(&hz, 1, 100ull, 100ull, 95000);
		DENE(!hz.gor, "hiz: wlan0 donunce taban, sonra durmus = gizli");
		hiz_ornek(&hz, 1, 4000100ull, 100ull, 99000);
		DENE(hz.gor && hz.rx_bps == 1000000ull, "hiz: yeniden basladi");
		/* sayac dosyalari (KK_WLAN_RX/TX) */
		memset(&hz, 0, sizeof(hz));
		memset(&wf, 0, sizeof(wf));
		wf.bagli = 1;
		snprintf(tmp1, sizeof(tmp1), "%s/kkdene-XXXXXX", tdir);
		snprintf(tmp2, sizeof(tmp2), "%s/kkdene-XXXXXX", tdir);
		d1 = mkstemp(tmp1);
		d2 = mkstemp(tmp2);
		if (d1 >= 0 && d2 >= 0) {
			setenv("KK_WLAN_RX", tmp1, 1);
			setenv("KK_WLAN_TX", tmp2, 1);
			DENE(write(d1, "1000000\n", 8) == 8 && write(d2, "200000\n", 7) == 7, "sayac: yaz");
			hiz_guncelle(&wf, &hz, 1000);
			DENE(hz.var && hz.rx == 1000000ull && hz.tx == 200000ull, "hiz_guncelle: dosyadan okundu");
			setenv("KK_WLAN_RX", "/yok/rx_bytes", 1);
			hiz_guncelle(&wf, &hz, 6000);
			DENE(!hz.var, "hiz_guncelle: wlan0 sayaci yok -> sifirlandi");
			setenv("KK_WLAN_RX", tmp1, 1);
			wf.bagli = 0;
			hiz_guncelle(&wf, &hz, 9000);
			DENE(!hz.var, "hiz_guncelle: bagli degil -> okuma yok");
		}
		if (d1 >= 0) { close(d1); unlink(tmp1); }
		if (d2 >= 0) { close(d2); unlink(tmp2); }
		unsetenv("KK_WLAN_RX");
		unsetenv("KK_WLAN_TX");

		/* guc olayi */
		memset(&go, 0, sizeof(go));
		go.onceki = -1;
		guc_olay_isle(&go, 0, 100, 1000);
		DENE(!go.var && go.onceki == 0, "guc: ilk ornek olay degil");
		guc_olay_isle(&go, 1, 200, 2000);
		DENE(go.var && !go.pile && go.up == 200 && go.zt == 2000, "guc: pil -> harici");
		guc_olay_isle(&go, 2, 300, 3000);
		DENE(go.up == 200 && go.zt == 2000, "guc: harici -> sarj olay degil");
		guc_olay_isle(&go, 0, 400, 4000);
		DENE(go.var && go.pile && go.up == 400 && go.zt == 4000, "guc: sarj -> pil");
		guc_olay_isle(&go, 0, 500, 5000);
		DENE(go.up == 400, "guc: ayni durum olay degil");

		/* bildirim onceligi: her kural ayri */
		memset(&bg, 0, sizeof(bg));
		bg.up = 5000; bg.guc = &go;
		go.var = 0;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_YOK && !m[0], "bildirim: hicbiri yok");
		memset(&bg, 0, sizeof(bg)); bg.wifi_yok = 1;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_WIFI && uy && !strcmp(m, "Wi-Fi bağlı değil"), "bildirim: wifi yok");
		memset(&bg, 0, sizeof(bg)); bg.sdio_dustu = 1;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_SDIO && uy && !strcmp(m, "Wi-Fi yavaş kipte (SDIO)"), "bildirim: sdio");
		memset(&bg, 0, sizeof(bg)); bg.pil_var = 1; bg.yuzde = 20; bg.gsn = 0;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_PIL && uy && !strcmp(m, "Pil düşük · %20"), "bildirim: pil %20 pilde");
		bg.yuzde = 21;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_YOK, "bildirim: pil %21 yok");
		bg.yuzde = 5; bg.gsn = 1;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_YOK, "bildirim: pil dusuk ama harici guc = yok");
		bg.gsn = 2;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_YOK, "bildirim: pil dusuk ama sarjda = yok");
		bg.gsn = 0; bg.pil_var = 0;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_YOK, "bildirim: pil verisi yok = yok");
		memset(&bg, 0, sizeof(bg)); bg.soc_var = 1; bg.soc_c = 55;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_SICAK && uy && !strcmp(m, "İşlemci sıcak · 55 °C"), "bildirim: 55 C");
		bg.soc_c = 54;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_YOK, "bildirim: 54 C yok");
		bg.soc_var = 0; bg.soc_c = 80;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_YOK, "bildirim: sicaklik verisi yok = yok");
		memset(&bg, 0, sizeof(bg)); snprintf(bg.usb_ad, sizeof(bg.usb_ad), "Windows PE");
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_USB && !uy && !strcmp(m, "USB önyükleme: Windows PE"), "bildirim: usb");
		memset(&bg, 0, sizeof(bg)); bg.guc = &go; bg.up = 400 + 599;
		go.var = 1; go.pile = 1; go.up = 400; go.zt = (time_t)1797723000;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_GUC && !uy && !strcmp(m, "02:30 · Pile geçti"), "bildirim: guc olayi 599 sn");
		bg.up = 400 + 600;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_YOK, "bildirim: guc olayi 600 sn sonra düşer");
		bg.up = 399;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_YOK, "bildirim: olaydan once = yok");
		bg.up = 450; go.pile = 0;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_GUC && !strcmp(m, "02:30 · Harici güce geçti"), "bildirim: harici guce gecti");
		bg.guc = NULL;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_YOK, "bildirim: guc yok");

		/* hepsi birlikte: ustteki kazanir, kalkinca sonraki gelir */
		memset(&bg, 0, sizeof(bg));
		bg.wifi_yok = 1; bg.sdio_dustu = 1; bg.pil_var = 1; bg.yuzde = 10; bg.gsn = 0; bg.soc_var = 1; bg.soc_c = 60;
		snprintf(bg.usb_ad, sizeof(bg.usb_ad), "Windows PE");
		bg.guc = &go; bg.up = 450; go.var = 1;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_WIFI, "oncelik: 1 wifi");
		bg.wifi_yok = 0;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_SDIO, "oncelik: 2 sdio");
		bg.sdio_dustu = 0;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_PIL, "oncelik: 3 pil");
		bg.pil_var = 0;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_SICAK, "oncelik: 4 sicak");
		bg.soc_var = 0;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_USB && !uy, "oncelik: 5 usb (bilgi)");
		bg.usb_ad[0] = 0;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_GUC && !uy, "oncelik: 6 guc");
		bg.up = 400 + 700;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_YOK, "oncelik: hepsi gitti");
		/* uyari/bilgi ayrimi: 1-4 kehribar, 5-6 normal */
		DENE(bildirim_hedef(BIL_WIFI) == 1 && bildirim_hedef(BIL_SDIO) == 4 && bildirim_hedef(BIL_SICAK) == 4 &&
			     bildirim_hedef(BIL_PIL) == 2 && bildirim_hedef(BIL_GUC) == 2 && bildirim_hedef(BIL_USB) == 3 &&
			     bildirim_hedef(BIL_YOK) == 0,
		     "bildirim hedef sayfalari");

		/* sistem metni: Wi-Fi satirlari */
		memset(&si2, 0, sizeof(si2));
		snprintf(si2.wifi_sev, sizeof(si2.wifi_sev), "İyi · 4/4 · −52 dBm");
		snprintf(si2.wifi_yas, sizeof(si2.wifi_yas), "1 dk önce");
		snprintf(si2.wifi_hiz, sizeof(si2.wifi_hiz), "Alım 1,2 MB/s · Gönderim 340 KB/s");
		sistem_metin(&si2, sm2, sizeof(sm2));
		DENE(strstr(sm2, "Wi-Fi seviyesi: İyi · 4/4 · −52 dBm") && strstr(sm2, "Wi-Fi ölçümü: 1 dk önce") &&
			     strstr(sm2, "Wi-Fi hızı: Alım 1,2 MB/s · Gönderim 340 KB/s"),
		     "sistem metni: Wi-Fi satirlari");
		si2.wifi_hiz[0] = 0; si2.wifi_yas[0] = 0; si2.wifi_sev[0] = 0;
		sistem_metin(&si2, sm2, sizeof(sm2));
		DENE(strstr(sm2, "Wi-Fi seviyesi: —") && strstr(sm2, "Wi-Fi ölçümü: ölçüm yok") && !strstr(sm2, "Wi-Fi hızı"),
		     "sistem metni: hiz yoksa satir yok");
		DENE(!strcmp(KABUK_SURUM, "G131-8"), "surum G131-8");
	}

	/* G131: Makro karti, /etc/kk-makro.conf ayristirma, HID guvenlik kapisi, dokunmatik yuzey */
	{
		struct makro_dugme ml[MAKRO_MAX];
		const char *av[5];
		char dir[] = "/tmp/kk-kabuk-mk.XXXXXX", cf[128], af[128], buf[16];
		FILE *f;
		int mn;

		/* makro_dizi_gecerli */
		DENE(makro_dizi_gecerli("tus win+l") == 1, "makro: tus win+l");
		DENE(makro_dizi_gecerli("tus ctrl+alt+t; bekle 300; yaz htop; tus enter") == 1, "makro: 4 adim");
		DENE(makro_dizi_gecerli("medya ses+") == 1, "makro: medya ses+");
		DENE(makro_dizi_gecerli("fare 10 -20 sol-tik") == 1, "makro: fare");
		DENE(makro_dizi_gecerli("tus alt+sysrq+b") == 0, "makro: sysrq yasak");
		DENE(makro_dizi_gecerli("tus Alt+PrintScreen+S") == 0, "makro: printscreen yasak");
		DENE(makro_dizi_gecerli("tus 0x46") == 0, "makro: 0x46 yasak");
		DENE(makro_dizi_gecerli("bilinmeyen abc") == 0, "makro: bilinmeyen komut red");
		DENE(makro_dizi_gecerli("bekle 9999") == 0, "makro: bekle > 5000 red");
		DENE(makro_dizi_gecerli("bekle 0") == 0, "makro: bekle 0 red");
		DENE(makro_dizi_gecerli("tus") == 0, "makro: argumansiz tus red");
		DENE(makro_dizi_gecerli("") == 0, "makro: bos red");

		/* usb_argv_kur tur=3 -> hid (asla --vm-sinama yok) */
		DENE(usb_argv_kur(av, 3, "", 0) == 2 && !strcmp(av[1], "hid") && av[2] == NULL, "usb argv: hid (vm bayragi yok)");

		/* pad_kisa_tik_mi */
		DENE(pad_kisa_tik_mi(0, 80) == 1 && pad_kisa_tik_mi(17, 349) == 1, "pad: kisa dokunus tik");
		DENE(pad_kisa_tik_mi(18, 80) == 0 && pad_kisa_tik_mi(5, 350) == 0, "pad: uzun/hareketli dokunus tik degil");

		/* conf dosyasi (2/3 sutun, yorum, gecersiz satir, >12 kesme) + anahtar dosyasi */
		if (mkdtemp(dir)) {
			snprintf(cf, sizeof(cf), "%s/makro.conf", dir);
			snprintf(af, sizeof(af), "%s/gonderim-acik", dir);
			f = fopen(cf, "w");
			if (f) {
				fprintf(f,
					"# yorum\n\n"
					"Kilitle | tus win+l\n"
					"Terminal | simge | tus ctrl+alt+t; bekle 200; yaz htop\n"
					"Yasak | tus alt+sysrq+b\n"
					"Bozuk | komutyok x\n"
					"D5 | medya ses+\nD6 | medya ses-\nD7 | medya sessiz\nD8 | medya oynat\n"
					"D9 | tus enter\nD10 | tus esc\nD11 | tus tab\nD12 | fare 0 0 sol-tik\n"
					"D13_fazla | tus a\n");
				fclose(f);
			}
			mn = makro_yukle_dosya(cf, ml, MAKRO_MAX);
			DENE(mn == 12, "makro conf: en cok 12 dugme");
			DENE(!strcmp(ml[0].ad, "Kilitle") && !strcmp(ml[0].dizi, "tus win+l") && ml[0].gecerli == 1, "makro conf: 2 sutun");
			DENE(!strcmp(ml[1].ad, "Terminal") && strstr(ml[1].dizi, "yaz htop") && ml[1].gecerli == 1, "makro conf: 3 sutun");
			DENE(!strcmp(ml[2].ad, "Yasak") && ml[2].gecerli == 0, "makro conf: sysrq devre disi");
			DENE(!strcmp(ml[3].ad, "Bozuk") && ml[3].gecerli == 0, "makro conf: bilinmeyen devre disi");
			DENE(!strcmp(ml[11].ad, "D12") && ml[11].gecerli == 1, "makro conf: 12. dugme D12");

			/* anahtar varsayilan kapali, acilinca 1, kapaninca silinir */
			setenv("KK_HID_ANAHTAR", af, 1);
			DENE(g_hid_gonderim == 0, "hid: varsayilan kapali");
			DENE(hid_gonderim_ayarla(1) == 0 && g_hid_gonderim == 1, "hid: ac");
			DENE(oku(af, buf, sizeof(buf)) > 0 && buf[0] == '1', "hid: anahtar 1 yazildi");
			DENE(hid_gonderim_ayarla(0) == 0 && g_hid_gonderim == 0, "hid: kapat");
			DENE(oku(af, buf, sizeof(buf)) < 0, "hid: anahtar kaldirildi");
			unsetenv("KK_HID_ANAHTAR");
			unlink(cf); unlink(af); rmdir(dir);
		} else {
			DENE(0, "makro gecici dizin");
		}
	}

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
	f_k120 = lv_tiny_ttf_create_data(kalin_ttf, kalin_ttf_len, 120);
	if (!f_26 || !f_28 || !f_30 || !f_32 || !f_34 || !f_46 || !f_k26 || !f_k30 || !f_k40 || !f_k46 || !f_k64 || !f_k120)
		return 1;
	if (dene_modu)
		return dene();
	lv_display_set_theme(g_disp, lv_theme_default_init(g_disp, lv_palette_main(LV_PALETTE_BLUE),
							    lv_palette_main(LV_PALETTE_RED), true, f_46));

	g_indev = lv_indev_create();
	lv_indev_set_type(g_indev, LV_INDEV_TYPE_POINTER);
	lv_indev_set_read_cb(g_indev, indev_read_cb);
	lv_indev_add_event_cb(g_indev, sw_cb, LV_EVENT_PRESSED, NULL);
	lv_indev_add_event_cb(g_indev, sw_cb, LV_EVENT_RELEASED, NULL);
	lv_timer_set_period(lv_indev_get_read_timer(g_indev), 60000);

	g_ti = tema_oku();
	g_par_kalici = par_dosya_oku();
	kilit_yukle();
	makro_yukle();
	hid_anahtar_yaz(0);	/* acilista her zaman kapali (guvenlik) */
	arayuz_kur();
	makro_ui();
	tema_uygula();
	g_pasif = drm_askida() || parlak_oku() == 0;
	if (g_pasif)
		lv_display_enable_invalidation(g_disp, false);
	girdi_tara();
	g_tik_t = lv_timer_create(tik_cb, TIK_AKTIF_MS, NULL);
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

	hid_anahtar_yaz(0);
	uyanik_sil();
	if (konsol)
		konsol_mod(KD_TEXT);
	if (g_tty >= 0)
		close(g_tty);
	return 0;
}
