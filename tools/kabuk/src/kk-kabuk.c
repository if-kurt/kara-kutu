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
#define KABUK_SURUM "G183-32"
#define TIK_DIS_MS 250		/* G158-A1: Win+K birakinca <= 250 ms'de kabuga don */
enum { YON_DIKEY = 0, YON_YATAY_SOL = 1, YON_YATAY_SAG = 2, YON_OTO = 3 };
static int g_yon;		/* 0=dikey, 1=yatay_sol (kablo solda), 2=yatay_sag (kablo sagda) */
static int g_yon_oto;		/* G166-A: 1=otomatik dondurme acik, 0=kilitli */
static int g_accel_var;		/* G166-A: iomcu-accel sh=111111 hazir mi */
static int g_accel_acik;	/* G166-A: su an sh6_ac etkin mi */
static unsigned g_accel_son_say;
static uint32_t g_accel_son_deneme_ms;
static int g_accel_bekle_log;
static int g_oto_aday = -1, g_oto_say;
static lv_timer_t *g_accel_t;

/* G166-A: mikro-g ivmeolcer ekseninden hedef ekran yonu (esik 0.65g, capraz <0.45g, duz |z|>0.85g koru) */
static int accel_hedef_yon(int x, int y, int z)
{
	int ax = x < 0 ? -x : x;
	int ay = y < 0 ? -y : y;
	int az = z < 0 ? -z : z;

	if (az > 850000)
		return -1;
	if (y > 650000 && ax < 450000)
		return YON_DIKEY;
	if (x < -650000 && ay < 450000)
		return YON_YATAY_SOL;
	if (x > 650000 && ay < 450000)
		return YON_YATAY_SAG;
	return -1;
}
static int g_goruntu_modu;	/* G165-C2: 1=maskeli ekran goruntusu modu; sysfs ile ornek veriyi ezme */

static const char *yon_ad(int y)
{
	if (y == YON_YATAY_SOL) return "yatay_sol";
	if (y == YON_YATAY_SAG) return "yatay_sag";
	return "dikey";
}

static int yon_coz_str(const char *s)
{
	if (s && !strncmp(s, "yatay_sol", 9)) return YON_YATAY_SOL;
	if (s && !strncmp(s, "yatay_sag", 9)) return YON_YATAY_SAG;
	return YON_DIKEY;
}

static void yon_dokun_donustur(int yon, int fx, int fy, int fbw, int fbh, int *lx, int *ly)
{
	if (yon == YON_YATAY_SOL) {
		/* kablo solda (270° CW / 90° CCW): lx = (fbh-1)-fy, ly = fx */
		*lx = (fbh - 1) - fy;
		*ly = fx;
	} else if (yon == YON_YATAY_SAG) {
		/* kablo sagda (90° CW): lx = fy, ly = (fbw-1)-fx */
		*lx = fy;
		*ly = (fbw - 1) - fx;
	} else {
		*lx = fx;
		*ly = fy;
	}
}
#define KAP_VARSAYILAN 3291	/* mAh (FCC); sarj/kapasite_mah yoksa */
#define NOMINAL_MV 3850	/* kalan enerji = kalan_mah x ~3,85 V */
#define SAYFA_ARALIK_SN 4	/* sayfa acikken sensor/pil okumasi (<= 5 sn) */
#define PAR_KALICI_MS 5000	/* surukleme bittikten sonra tek yazma */
#define KIP_ONAY_MS 10000
#define TIK_AKTIF_MS 1000	/* isik varken zamanlayici */
#define TIK_PASIF_MS 500	/* G149 C: karanlikta uyanisi hizli yakala (<= 500 ms), i2c/fb taramasini seyrelt */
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
static volatile int g_dis_ekran;	/* G138 E3: kk-mice-e3 fb0'i devraldi, kabuk cizmez */

static int dis_ekran_aktif(void)
{
	char b[32];
	long pid = 0;
	const char *p;

	if (oku(yol("KK_MICE_EKRAN_DOSYA", "/run/kk-mice/ekran-aktif"), b, sizeof(b)) <= 0)
		return 0;
	for (p = b; *p >= '0' && *p <= '9'; p++) {
		pid = pid * 10 + (*p - '0');
		if (pid > 4194304L)
			return 0;
	}
	if (pid <= 1)
		return 0;
	return (kill((pid_t)pid, 0) == 0 || errno == EPERM) ? 1 : 0;
}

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
	int32_t w = lv_area_get_width(a), x, y;

	if (!g_pasif && !g_dis_ekran && g_fb.p && a->x2 >= 0 && a->y2 >= 0) {
		if (g_yon == YON_DIKEY) {
			if (a->x1 < (int32_t)g_fb.w && a->y1 < (int32_t)g_fb.h) {
				for (y = a->y1; y <= a->y2; y++) {
					size_t off = (size_t)(y + g_fb.yoff) * g_fb.satir + (size_t)(a->x1 + g_fb.xoff) * 4;
					memcpy(g_fb.p + off, px, (size_t)w * 4);
					px += (size_t)w * 4;
				}
			}
		} else {
			int32_t fbw = (int32_t)g_fb.w, fbh = (int32_t)g_fb.h;
			const uint32_t *src = (const uint32_t *)px;
			for (y = a->y1; y <= a->y2; y++) {
				for (x = a->x1; x <= a->x2; x++) {
					int32_t fx, fy;
					if (g_yon == YON_YATAY_SOL) {
						fx = y;
						fy = (fbh - 1) - x;
					} else {
						fx = (fbw - 1) - y;
						fy = x;
					}
					if ((uint32_t)fx < (uint32_t)fbw && (uint32_t)fy < (uint32_t)fbh) {
						size_t off = (size_t)(fy + (int32_t)g_fb.yoff) * g_fb.satir +
							     (size_t)(fx + (int32_t)g_fb.xoff) * 4;
						*(uint32_t *)(g_fb.p + off) = *src;
					}
					src++;
				}
			}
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
	int fbw = g_fb.w ? (int)g_fb.w : 1080, fbh = g_fb.h ? (int)g_fb.h : 2312;
	int fx = (int)(d->maxx > 0 ? (long)d->x * (fbw - 1) / d->maxx : d->x);
	int fy = (int)(d->maxy > 0 ? (long)d->y * (fbh - 1) / d->maxy : d->y);
	int lx = fx, ly = fy;

	if (fx < 0) fx = 0;
	if (fy < 0) fy = 0;
	if (fx > fbw - 1) fx = fbw - 1;
	if (fy > fbh - 1) fy = fbh - 1;
	yon_dokun_donustur(g_yon, fx, fy, fbw, fbh, &lx, &ly);
	if (lx < 0) lx = 0;
	if (ly < 0) ly = 0;
	if (lx > w - 1) lx = w - 1;
	if (ly > h - 1) ly = h - 1;
	o.x = (int16_t)lx;
	o.y = (int16_t)ly;
	o.bas = (uint8_t)d->bas;
	if (g_rs - g_rb < RING)
		g_ring[g_rs++ % RING] = o;
	g_son_girdi = mono_ms() | 1;
}

static void tik_cb(lv_timer_t *t);
static lv_timer_t *g_tik_t;

/* G151: uyanis gecisinde karanlikta/DPMS'te takili kalmis bayat yut/act/bas durumunu temizle */
static void girdi_uyanis_temizle(void)
{
	int i;

	for (i = 0; i < g_ng; i++) {
		if (g_g[i].fd >= 0) {
			g_g[i].bas = 0;
			g_g[i].act = 0;
			g_g[i].nact = 0;
			g_g[i].yut = 0;
			g_g[i].yut_bitir = 0;
		}
	}
	g_son.bas = 0;
	g_rb = g_rs = 0;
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
	if (once == 0 && d->nact > 0) {
		int bl = parlak_oku();

		d->yut = bl == 0 || g_dis_ekran;
		if (!d->yut && g_pasif && g_tik_t)
			tik_cb(NULL);	/* G151: guc tusuyla uyanis sonrasi tik_cb beklemeden pasiften cik */
	} else if (d->nact == 0) {
		d->yut_bitir = 1;
	}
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
					if (!d->yut && !g_dis_ekran)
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

/* G178-C / G179-D / G183-E7: Titresim motoru (PMIC BOOST_LDO31) sysfs darbe ve etkilesimli dokunma/NFC/pil geri bildirimi */
static int g_tit_dokun = 1;	/* 0=Kapali, 1=Hafif (18 ms, varsayilan), 2=Guclu (25 ms) */
static int64_t g_tit_son_dok_ms = 0;
static int g_nfc_son_tit_say = 0;
static lv_timer_t *g_tit_pil_t = NULL;
static int g_tit_pil_kalan = 0;
static lv_timer_t *g_tit_hata_t = NULL;
static lv_obj_t *g_tit_seg[3] = { NULL, NULL, NULL };
static lv_obj_t *g_tit_seg_et[3] = { NULL, NULL, NULL };
static int g_tit_bas_etkilesimli = 0;

static int titresim_darbe(int ms)
{
	const char *p = getenv("KK_TITRESIM");
	char b[24];
	int fd, n, r;

	if (!p || !*p)
		p = "/sys/kernel/kk_titresim/darbe";
	if (ms < 0 || ms > 500)
		return -1;
	if (ms > 0 && ms < 10)
		ms = 10;
	fd = open(p, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	n = snprintf(b, sizeof(b), "%d\n", ms);
	r = (int)write(fd, b, (size_t)n);
	close(fd);
	return (r == n) ? 0 : -1;
}

static void titresim_hata_cb(lv_timer_t *t)
{
	(void)t;
	titresim_darbe(12);
	g_tit_hata_t = NULL;
}

static void titresim_hata(void)
{
	if (!g_tit_dokun || g_goruntu_modu || parlak_oku() <= 0)
		return;
	titresim_darbe(12);
	if (g_tit_hata_t) {
		lv_timer_reset(g_tit_hata_t);
	} else {
		g_tit_hata_t = lv_timer_create(titresim_hata_cb, 70, NULL);
		if (g_tit_hata_t)
			lv_timer_set_repeat_count(g_tit_hata_t, 1);
	}
}

static int titresim_dokun_sure(int mod, int uzun)
{
	if (mod <= 0)
		return 0;
	if (uzun)
		return 30;
	return mod == 2 ? 25 : 18;
}

static void titresim_etkilesim(int uzun)
{
	struct timespec ts;
	int64_t now_ms;
	int ms;

	if (!g_tit_dokun || g_goruntu_modu || parlak_oku() <= 0)
		return;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	now_ms = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
	if (now_ms - g_tit_son_dok_ms < 60)
		return;
	ms = titresim_dokun_sure(g_tit_dokun, uzun);
	if (ms > 0) {
		g_tit_son_dok_ms = now_ms;
		titresim_darbe(ms);
	}
}

static void titresim_pil_cb(lv_timer_t *t)
{
	(void)t;
	if (g_tit_pil_kalan > 0) {
		titresim_darbe(50);
		g_tit_pil_kalan--;
	}
	if (g_tit_pil_kalan <= 0 && g_tit_pil_t) {
		lv_timer_delete(g_tit_pil_t);
		g_tit_pil_t = NULL;
	}
}

static void titresim_pil_uclu(void)
{
	if (g_goruntu_modu)
		return;
	titresim_darbe(50);
	g_tit_pil_kalan = 2;
	if (!g_tit_pil_t)
		g_tit_pil_t = lv_timer_create(titresim_pil_cb, 120, NULL);
}

static void titresim_dokun_yukle(void)
{
	char b[16];

	g_tit_dokun = 1;	/* G183-E7: varsayilan Hafif (18 ms) */
	if (oku("/var/lib/kk-kok/titresim-dokun", b, sizeof(b)) >= 0) {
		if (b[0] == '0')
			g_tit_dokun = 0;
		else if (b[0] == '2')
			g_tit_dokun = 2;
		else
			g_tit_dokun = 1;
	}
}

static int titresim_dokun_kaydet(int mod)
{
	FILE *f;

	if (mod < 0 || mod > 2)
		return -1;
	mkdir("/var/lib/kk-kok", 0755);
	f = fopen("/var/lib/kk-kok/titresim-dokun", "w");
	if (!f)
		return -1;
	fprintf(f, "%d\n", mod);
	fclose(f);
	return 0;
}

static void indev_read_cb(lv_indev_t *in, lv_indev_data_t *data)
{
	int i;

	if (g_pasif && !g_dis_ekran && g_tik_t && parlak_oku() > 0)
		tik_cb(NULL);	/* G151: guc tusuyla uyanis -> ilk dokunus gelmeden pasiften cik ve bayat yut'u temizle */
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
/* /run/kk-wifi/sdio-durum (tek satir): "kip=2 dustu=0 sayi=0 neden=-"; dustu=1 -> tek acilislik SDIO yavas kip */
struct sdio_d { int var, kip, dustu, sayi, tx_engel; char neden[40]; };
struct wifi { int bagli, dbm_var, dbm; int yas_var, yas_sn; struct sdio_d sdio; };	/* yas: dBm ornegi yasi (sn); yas_var=0 -> olcum yok */

/* G186-D1: LVGL dongu takilma (>100 ms) olcumu ve kaydi (/run/kk-kabuk/takilma.log) */
static uint32_t g_stall_say;
static uint32_t g_stall_maks_ms;
static char g_stall_son_ad[48];

static void kk_stall_kaydet(const char *isleyici, uint32_t ms)
{
	const char *lp;
	FILE *f;

	if (ms <= 100u)
		return;
	g_stall_say++;
	if (ms > g_stall_maks_ms) {
		g_stall_maks_ms = ms;
		snprintf(g_stall_son_ad, sizeof(g_stall_son_ad), "%s", isleyici ? isleyici : "dongu");
	}
	mkdir("/run/kk-kabuk", 0755);
	lp = getenv("KK_STALL_LOG");
	if (!lp || !lp[0]) lp = "/run/kk-kabuk/takilma.log";
	f = fopen(lp, "a");
	if (f) {
		fprintf(f, "ts=%ld isleyici=%s ms=%u maks_ms=%u say=%u\n",
			(long)time(NULL), isleyici ? isleyici : "dongu", ms, g_stall_maks_ms, g_stall_say);
		fclose(f);
	}
	f = fopen("/run/kk-kabuk/takilma-ozet.txt", "w");
	if (f) {
		fprintf(f, "say=%u\nmaks_ms=%u\nson_isleyici=%s\n", g_stall_say, g_stall_maks_ms, g_stall_son_ad);
		fclose(f);
	}
	fprintf(stderr, "kk-kabuk: TAKILMA isleyici=%s ms=%u maks=%u\n",
		isleyici ? isleyici : "dongu", ms, g_stall_maks_ms);
}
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
	if (alan_al(b, "neden", d->neden, sizeof(d->neden))) {
		if (!strcmp(d->neden, "-"))
			d->neden[0] = '\0';
	}
	d->var = 1;
	return 1;
}

static void sdio_oku(struct sdio_d *d)
{
	char b[160], tb[32];

	memset(d, 0, sizeof(*d));
	d->kip = -1;
	if (oku(yol("KK_SDIO_DURUM", "/run/kk-wifi/sdio-durum"), b, sizeof(b)) > 0)
		sdio_ayrisitir(b, d);
	if (oku(yol("KK_M3B_TX_ENGEL", "/sys/kernel/kk_m3b/tx_engel"), tb, sizeof(tb)) > 0) {
		long v = strtol(tb, NULL, 10);
		if (v > 0) d->tx_engel = (int)v;
	}
}

/* uyari metni: 1 = uyari var (ust + alt satir). G186-A3: tek acilislik + neden */
static int sdio_uyari_metin(const struct sdio_d *d, char *ust, size_t un, char *alt, size_t an)
{
	if (d->var && d->dustu) {
		snprintf(ust, un, "Wi-Fi yavaş kipte (SDIO güvenli kip)");
		if (d->neden[0])
			snprintf(alt, an, "Neden: %s · sonraki açılışta tam hız denenecek.", d->neden);
		else if (d->sayi >= 2)
			snprintf(alt, an, "Kalıcı; elle düzeltme gerekir.");
		else
			snprintf(alt, an, "Sonraki açılışta tam hız denenecek.");
		return 1;
	}
	if (d->tx_engel > 0) {
		snprintf(ust, un, "Wi-Fi: %d komut engellendi", d->tx_engel);
		snprintf(alt, an, "İzin listesi dışı komutlar düşürüldü (SDIO açık).");
		return 1;
	}
	return 0;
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

/* G174-A: sysfs dugumlerine dogrudan yazma (rename/.tmp sysfs'te calismaz) */
static int sysfs_yaz(const char *p, const char *icerik)
{
	size_t n = strlen(icerik);
	ssize_t w;
	int fd, err;

	fd = open(p, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	w = write(fd, icerik, n);
	err = errno;
	close(fd);
	if (w != (ssize_t)n) {
		errno = (w < 0) ? err : EIO;
		return -1;
	}
	return 0;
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
	char ad[USB_AD_MAX];	/* dosya adi (<ad>.img veya <ad>.iso) */
	char gor[USB_AD_MAX];	/* gorunen ad: <ad>.ad (<= 32 bayt) ya da dosya adi */
	long long boyut;
	int cdrom;		/* 1 = .iso (cdrom=1, 2048 B hizali), 0 = .img (512 B) */
};

struct teshis_d {
	int var;
	long ts;
	char sonuc[16];		/* IYI / DIKKAT / HATA */
	char cpu[96];
	int cpu_c;
	long ram_mb;
	char ram_test[16];
	int pil_var, pil_yuzde, pil_saglik, pil_dongu;
	char pil_durum[24];
	char disk[160];
	char gpu[120];
	char ekran[96];
};
static struct teshis_d g_teshis;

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

/* imaj adi: [A-Za-z0-9._-]+\.(img|iso), bastaki '.' ve ".." yok (arac ayni kurali uygular) */
static int usb_ad_gecerli(const char *s)
{
	size_t n = s ? strlen(s) : 0, i;

	if (n < 5 || n >= USB_AD_MAX || s[0] == '.' ||
	    (strcmp(s + n - 4, ".img") != 0 && strcmp(s + n - 4, ".iso") != 0))
		return 0;
	for (i = 0; i < n; i++) {
		char c = s[i];

		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
		      c == '-'))
			return 0;
	}
	return strstr(s, "..") == NULL;
}

static void teshis_satir_al(const char *b, const char *ad, char *o, size_t n)
{
	size_t l = strlen(ad);
	const char *p = b;

	o[0] = '\0';
	while (*p) {
		const char *e = strchr(p, '\n');
		size_t sl = e ? (size_t)(e - p) : strlen(p);
		if (sl > l && !strncmp(p, ad, l) && p[l] == '=') {
			size_t k = sl - l - 1;
			if (k >= n) k = n - 1;
			memcpy(o, p + l + 1, k);
			o[k] = '\0';
			return;
		}
		if (!e) break;
		p = e + 1;
	}
}

static void teshis_coz(const char *b, struct teshis_d *t)
{
	char v[160];

	memset(t, 0, sizeof(*t));
	t->cpu_c = -1;
	t->pil_yuzde = t->pil_saglik = t->pil_dongu = -1;
	if (!b || !*b)
		return;
	teshis_satir_al(b, "sonuc", t->sonuc, sizeof(t->sonuc));
	if (!t->sonuc[0])
		return;
	t->var = 1;
	teshis_satir_al(b, "ts", v, sizeof(v));
	if (v[0]) t->ts = strtol(v, NULL, 10);
	teshis_satir_al(b, "cpu", t->cpu, sizeof(t->cpu));
	teshis_satir_al(b, "cpu_c", v, sizeof(v));
	if (v[0]) t->cpu_c = (int)strtol(v, NULL, 10);
	teshis_satir_al(b, "ram_mb", v, sizeof(v));
	if (v[0]) t->ram_mb = strtol(v, NULL, 10);
	teshis_satir_al(b, "ram_test", t->ram_test, sizeof(t->ram_test));
	teshis_satir_al(b, "pil_var", v, sizeof(v));
	if (v[0]) t->pil_var = (int)strtol(v, NULL, 10);
	teshis_satir_al(b, "pil_yuzde", v, sizeof(v));
	if (v[0]) t->pil_yuzde = (int)strtol(v, NULL, 10);
	teshis_satir_al(b, "pil_saglik", v, sizeof(v));
	if (v[0]) t->pil_saglik = (int)strtol(v, NULL, 10);
	teshis_satir_al(b, "pil_dongu", v, sizeof(v));
	if (v[0]) t->pil_dongu = (int)strtol(v, NULL, 10);
	teshis_satir_al(b, "pil_durum", t->pil_durum, sizeof(t->pil_durum));
	teshis_satir_al(b, "disk", t->disk, sizeof(t->disk));
	teshis_satir_al(b, "gpu", t->gpu, sizeof(t->gpu));
	teshis_satir_al(b, "ekran", t->ekran, sizeof(t->ekran));
}

static void teshis_oku(struct teshis_d *t)
{
	char b[1200];

	if (oku(yol("KK_TESHIS_SON", "/run/kk-teshis/son"), b, sizeof(b)) > 0)
		teshis_coz(b, t);
	else
		memset(t, 0, sizeof(*t));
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
		int iso;
		long long hiza;

		if (!usb_ad_gecerli(e->d_name))
			continue;
		iso = strcmp(e->d_name + strlen(e->d_name) - 4, ".iso") == 0;
		hiza = iso ? 2048 : 512;
		usb_kopya(y, sizeof(y), d);
		strncat(y, "/", sizeof(y) - strlen(y) - 1);
		strncat(y, e->d_name, sizeof(y) - strlen(y) - 1);
		if (lstat(y, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || (st.st_size % hiza) != 0)
			continue;
		usb_kopya(t[n].ad, sizeof(t[n].ad), e->d_name);
		t[n].boyut = (long long)st.st_size;
		t[n].cdrom = iso;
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

/* ---------------------------------------------------------------- Makro ve HID mantigi (G131 + G164-C) */
#define MAKRO_MAX 24
#define MAKRO_SAYFA_BOY 12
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
	int medya;
	int simge_tip;
};

static struct makro_dugme g_mk[MAKRO_MAX];
static int g_mk_n;
static int g_mk_sayfa;		/* 0 = 1..12, 1 = 13..24 */
static int g_mk_sek;		/* yatayda 0 = Makrolar, 1 = Dokunmatik yuzey */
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
	m->medya = (strncasecmp(m->dizi, "medya", 5) == 0 && (m->dizi[5] == ' ' || m->dizi[5] == '\t')) ? 1 : 0;
	if (kucuk_var(m->ad, "kilit")) m->simge_tip = 1;
	else if (kucuk_var(m->ad, "masa")) m->simge_tip = 2;
	else if (kucuk_var(m->ad, "gorev") || kucuk_var(m->ad, "görev")) m->simge_tip = 3;
	else if (kucuk_var(m->ad, "alint") || kucuk_var(m->ad, "alınt") || kucuk_var(m->ad, "ekran")) m->simge_tip = 4;
	else if (kucuk_var(m->ad, "kopya")) m->simge_tip = 5;
	else if (kucuk_var(m->ad, "yapis") || kucuk_var(m->ad, "yapış")) m->simge_tip = 6;
	else if (kucuk_var(m->dizi, "ses-")) m->simge_tip = 7;
	else if (kucuk_var(m->dizi, "ses+")) m->simge_tip = 8;
	else if (kucuk_var(m->dizi, "sessiz")) m->simge_tip = 9;
	else if (kucuk_var(m->dizi, "onceki")) m->simge_tip = 10;
	else if (kucuk_var(m->dizi, "oynat")) m->simge_tip = 11;
	else if (kucuk_var(m->dizi, "sonraki")) m->simge_tip = 12;
	else m->simge_tip = 0;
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

static const char *const k_makro_varsayilan =
	"# Kara Kutu varsayilan 12 makro (G164-C)\n"
	"Kilitle | tus win+l\n"
	"Masaüstü | tus win+d\n"
	"Görev yöneticisi | tus ctrl+shift+esc\n"
	"Ekran alıntısı | tus win+shift+s\n"
	"Kopyala | tus ctrl+c\n"
	"Yapıştır | tus ctrl+v\n"
	"Ses − | medya ses-\n"
	"Ses + | medya ses+\n"
	"Sessiz | medya sessiz\n"
	"Önceki | medya onceki\n"
	"Oynat/Duraklat | medya oynat\n"
	"Sonraki | medya sonraki\n";

static void makro_tus_ipucu(const char *dizi, char *out, size_t omax)
{
	if (!dizi || !*dizi) { out[0] = '\0'; return; }
	if (!strncasecmp(dizi, "tus ", 4)) {
		const char *s = dizi + 4;
		size_t o = 0;
		int yeni = 1;
		while (*s && *s != ';' && o + 1 < omax) {
			char c = *s++;
			if (c == '+') { out[o++] = '+'; yeni = 1; }
			else {
				if (yeni && c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
				out[o++] = c;
				yeni = 0;
			}
		}
		out[o] = '\0';
	} else if (!strncasecmp(dizi, "medya ", 6)) {
		snprintf(out, omax, "Medya");
	} else {
		snprintf(out, omax, "%.32s", dizi);
	}
}

/* G164-C: Win+K UIBC klavye makrolari (/run/kk-mice/uibc-tus uzerinden) */
static int makro_tus_to_hid(const char *arg, uint8_t *mod_out, uint8_t *hid_out)
{
	char b[96];
	uint8_t mod = 0, hid = 0;

	if (!arg || !*arg) return -1;
	snprintf(b, sizeof(b), "%s", arg);
	char *p = b;
	while (*p) {
		char *q = strchr(p, '+');
		if (q) *q = '\0';
		if (!strcasecmp(p, "ctrl")) mod |= 0x01u;
		else if (!strcasecmp(p, "shift")) mod |= 0x02u;
		else if (!strcasecmp(p, "alt")) mod |= 0x04u;
		else if (!strcasecmp(p, "win") || !strcasecmp(p, "super") || !strcasecmp(p, "meta")) mod |= 0x08u;
		else if (strlen(p) == 1 && p[0] >= 'a' && p[0] <= 'z') hid = (uint8_t)(0x04u + (p[0] - 'a'));
		else if (strlen(p) == 1 && p[0] >= 'A' && p[0] <= 'Z') hid = (uint8_t)(0x04u + (p[0] - 'A'));
		else if (strlen(p) == 1 && p[0] >= '1' && p[0] <= '9') hid = (uint8_t)(0x1eu + (p[0] - '1'));
		else if (!strcmp(p, "0")) hid = 0x27u;
		else if (!strcasecmp(p, "enter")) hid = 0x28u;
		else if (!strcasecmp(p, "esc")) hid = 0x29u;
		else if (!strcasecmp(p, "backspace")) hid = 0x2au;
		else if (!strcasecmp(p, "tab")) hid = 0x2bu;
		else if (!strcasecmp(p, "space")) hid = 0x2cu;
		else if (!strcasecmp(p, "del") || !strcasecmp(p, "delete")) hid = 0x4cu;
		else if (p[0] == 'f' || p[0] == 'F') {
			int fn = atoi(p + 1);
			if (fn >= 1 && fn <= 12) hid = (uint8_t)(0x3au + fn - 1);
			else return -1;
		} else {
			return -1;
		}
		if (!q) break;
		p = q + 1;
	}
	if (!mod && !hid) return -1;
	*mod_out = mod;
	*hid_out = hid;
	return 0;
}

static int makro_medya_to_usage(const char *ad, uint16_t *usg_out)
{
	if (!ad || !usg_out) return -1;
	while (*ad == ' ' || *ad == '\t') ad++;
	if (!strcasecmp(ad, "ses+")) { *usg_out = 0x00e9u; return 0; }
	if (!strcasecmp(ad, "ses-")) { *usg_out = 0x00eau; return 0; }
	if (!strcasecmp(ad, "sessiz")) { *usg_out = 0x00e2u; return 0; }
	if (!strcasecmp(ad, "oynat")) { *usg_out = 0x00cdu; return 0; }
	if (!strcasecmp(ad, "sonraki")) { *usg_out = 0x00b5u; return 0; }
	if (!strcasecmp(ad, "onceki")) { *usg_out = 0x00b6u; return 0; }
	return -1;
}

static void wink_uibc_yetenek_oku(int *kbd_ok, int *mouse_ok, int *tcp_ok)
{
	char b[512];
	int k = 1, m = 1, t = 1;

	if (oku(yol("KK_MICE_UIBC_OZET", "/run/kk-mice/uibc-ozet.txt"), b, sizeof(b)) > 0) {
		const char *p;
		if ((p = strstr(b, "kbd=")) != NULL) k = atoi(p + 4);
		if ((p = strstr(b, "mouse_var=")) != NULL) m = atoi(p + 10);
		if ((p = strstr(b, "tcp_bagli=")) != NULL) t = atoi(p + 10);
	}
	if (kbd_ok) *kbd_ok = k;
	if (mouse_ok) *mouse_ok = m;
	if (tcp_ok) *tcp_ok = t;
}

static int makro_uibc_gonder(const char *dizi)
{
	char out[512];
	size_t olen = 0;
	const char *p = dizi;

	while (*p) {
		const char *q = strchr(p, ';');
		size_t n = q ? (size_t)(q - p) : strlen(p);
		char adim[96];
		while (n && (*p == ' ' || *p == '\t')) { p++; n--; }
		while (n && (p[n - 1] == ' ' || p[n - 1] == '\t')) n--;
		if (n > 0 && n < sizeof(adim)) {
			memcpy(adim, p, n);
			adim[n] = '\0';
			if (!strncasecmp(adim, "tus ", 4)) {
				uint8_t mod = 0, hid = 0;
				if (makro_tus_to_hid(adim + 4, &mod, &hid) != 0)
					return -1;
				int w = snprintf(out + olen, sizeof(out) - olen, "0x%02x 0x%02x\n", mod, hid);
				if (w > 0 && olen + (size_t)w < sizeof(out))
					olen += (size_t)w;
			} else if (!strncasecmp(adim, "medya ", 6)) {
				uint16_t usg = 0;
				if (makro_medya_to_usage(adim + 6, &usg) != 0)
					return -2;
				int w = snprintf(out + olen, sizeof(out) - olen, "medya 0x%04x\n", (unsigned)usg);
				if (w > 0 && olen + (size_t)w < sizeof(out))
					olen += (size_t)w;
			} else if (!strncasecmp(adim, "fare ", 5)) {
				int dx = 0, dy = 0, wh = 0, btn = 0;
				char dug[24] = "yok";
				sscanf(adim + 5, "%d %d %23s %d", &dx, &dy, dug, &wh);
				if (!strcmp(dug, "sol-tik")) btn = 1;
				else if (!strcmp(dug, "sag-tik")) btn = 2;
				else if (!strcmp(dug, "orta-tik")) btn = 4;
				int w = snprintf(out + olen, sizeof(out) - olen, "fare %d %d %d %d\n", dx, dy, btn, wh);
				if (w > 0 && olen + (size_t)w < sizeof(out))
					olen += (size_t)w;
			}
		}
		if (!q) break;
		p = q + 1;
	}
	if (!olen) return -1;
	const char *yp = yol("KK_MICE_UIBC_TUS", "/run/kk-mice/uibc-tus");
	return dosya_yaz(yp, out);
}

static void makro_yukle(void)
{
	const char *p = makro_conf_yol();
	struct stat st;

	if (stat(p, &st) != 0) {
		(void)dosya_yaz(p, k_makro_varsayilan);
	}
	g_mk_n = makro_yukle_dosya(p, g_mk, MAKRO_MAX);
	if (g_mk_n == 0) {
		/* dosya yazilamadiysa (salt okunur test) bellekte varsayilan 12 makroyu yukle */
		const char *q = k_makro_varsayilan;
		while (*q && g_mk_n < MAKRO_MAX) {
			const char *nl = strchr(q, '\n');
			char sat[160];
			size_t l = nl ? (size_t)(nl - q) : strlen(q);
			if (l >= sizeof(sat)) l = sizeof(sat) - 1;
			memcpy(sat, q, l); sat[l] = '\0';
			if (makro_satir_ayris(sat, &g_mk[g_mk_n]))
				g_mk_n++;
			if (!nl) break;
			q = nl + 1;
		}
	}
	if (g_mk_sayfa * MAKRO_SAYFA_BOY >= g_mk_n)
		g_mk_sayfa = 0;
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

static int makro_hedef_wink(void);

static int hid_fare_gonder(int dx, int dy, const char *dugme, int teker)
{
	char sx[16], sy[16], sw[16];
	const char *av[7];
	int n = 0;

	/* G186-D4: Win+K hedefinde Fare/Dokunmatik yuzey UIBC HIDC Mouse uzerinden calisir */
	if (makro_hedef_wink()) {
		int kbd_ok = 1, mouse_ok = 1, tcp_ok = 1;
		int btn = 0;
		char cmd[96];
		wink_uibc_yetenek_oku(&kbd_ok, &mouse_ok, &tcp_ok);
		if (!tcp_ok) {
			snprintf(g_hid_hata, sizeof(g_hid_hata), "Win+K UIBC bağlantısı kapalı");
			return -1;
		}
		if (!mouse_ok) {
			snprintf(g_hid_hata, sizeof(g_hid_hata), "Win+K kaynağı HIDC Fare desteklemiyor");
			return -1;
		}
		if (dugme && !strcmp(dugme, "sol-tik")) btn = 1;
		else if (dugme && !strcmp(dugme, "sag-tik")) btn = 2;
		else if (dugme && !strcmp(dugme, "orta-tik")) btn = 4;
		snprintf(cmd, sizeof(cmd), "fare %d %d %d %d\n", dx, dy, btn, teker);
		if (dosya_yaz(yol("KK_MICE_UIBC_TUS", "/run/kk-mice/uibc-tus"), cmd) == 0) {
			g_hid_hata[0] = '\0';
			return 0;
		}
		snprintf(g_hid_hata, sizeof(g_hid_hata), "Win+K fare iletilemedi");
		return -1;
	}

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

/* ---------------------------------------------------------------- ana ekran bildirim satiri (G127, G139 Ana Makine 1. oncelik) */
/* Oncelik (ustteki kazanir): 1 Ana Makine nabzi yok, 2 Wi-Fi yok, 3 SDIO guvenli kip, 4 pil dusuk, 5 sicak (uyarilar, kehribar);
 * 6 USB onyukleme acik, 7 son guc degisimi 10 dk (bilgi). Yalniz kabugun zaten okudugu degerler. */
enum { BIL_YOK, BIL_KESINTI, BIL_HOST, BIL_WIFI, BIL_SDIO, BIL_PIL, BIL_SICAK, BIL_USB, BIL_GUC };
#define BIL_GUC_SN 600		/* guc olayi 10 dk gorunur */
#define BIL_PIL_ESIK 20		/* yuzde <= 20 ve pilde */
#define BIL_SICAK_ESIK 55	/* SoC >= 55 C */
#define HOST_KESINTI_SN 180	/* >= 3 dk nabiz yoksa kesinti */

struct host_d {
	int var;
	int kesinti;
	long ts;
	long yas_sn;
	char yuk1[16], yuk5[16], cpu_c[16], srv[16], durum[16];
	unsigned ram_bos, ram_top, veri_yuzde;
};

static long long_coz_basit(const char *s)
{
	long v = 0;

	while (s && *s >= '0' && *s <= '9') {
		v = v * 10L + (*s - '0');
		s++;
	}
	return v;
}

static void host_coz(const char *metin, time_t simdi, struct host_d *t)
{
	const char *p = metin;

	memset(t, 0, sizeof(*t));
	if (!metin || !metin[0])
		return;
	while (*p) {
		const char *nl = strchr(p, '\n');
		size_t ll = nl ? (size_t)(nl - p) : strlen(p);
		char sat[96];

		if (ll > 0 && ll < sizeof(sat)) {
			char *eq;

			memcpy(sat, p, ll);
			sat[ll] = '\0';
			eq = strchr(sat, '=');
			if (eq) {
				*eq++ = '\0';
				if (!strcmp(sat, "ts")) { t->ts = long_coz_basit(eq); t->var = 1; }
				else if (!strcmp(sat, "yuk1")) snprintf(t->yuk1, sizeof(t->yuk1), "%.15s", eq);
				else if (!strcmp(sat, "yuk5")) snprintf(t->yuk5, sizeof(t->yuk5), "%.15s", eq);
				else if (!strcmp(sat, "cpu_c")) snprintf(t->cpu_c, sizeof(t->cpu_c), "%.15s", eq);
				else if (!strcmp(sat, "srv")) snprintf(t->srv, sizeof(t->srv), "%.15s", eq);
				else if (!strcmp(sat, "durum")) snprintf(t->durum, sizeof(t->durum), "%.15s", eq);
				else if (!strcmp(sat, "ram_bos_mb")) t->ram_bos = (unsigned)long_coz_basit(eq);
				else if (!strcmp(sat, "ram_top_mb")) t->ram_top = (unsigned)long_coz_basit(eq);
				else if (!strcmp(sat, "veri_yuzde")) t->veri_yuzde = (unsigned)long_coz_basit(eq);
			}
		}
		if (!nl) break;
		p = nl + 1;
	}
	if (t->var) {
		t->yas_sn = (simdi >= t->ts) ? (long)(simdi - t->ts) : 0;
		t->kesinti = (!strcmp(t->durum, "KESINTI") || t->yas_sn >= HOST_KESINTI_SN);
	}
}

static void host_oku(struct host_d *t, time_t simdi)
{
	char b[512];

	memset(t, 0, sizeof(*t));
	if (oku(yol("KK_HOST_SON", "/run/kk-host/son"), b, sizeof(b)) > 0)
		host_coz(b, simdi, t);
}

static void host_kesinti_son3(char *out, size_t n)
{
	char b[2048];
	const char *sat[64];
	int ns = 0, i;
	size_t off = 0;

	out[0] = '\0';
	if (oku(yol("KK_HOST_KESINTI", "/var/lib/kk-kok/host-kesinti"), b, sizeof(b)) <= 0) {
		snprintf(out, n, "Kesinti kaydı yok");
		return;
	}
	for (char *p = b; *p && ns < 64; ) {
		char *nl = strchr(p, '\n');
		if (nl) *nl = '\0';
		if (*p) sat[ns++] = p;
		if (!nl) break;
		p = nl + 1;
	}
	if (!ns) {
		snprintf(out, n, "Kesinti kaydı yok");
		return;
	}
	for (i = ns > 3 ? ns - 3 : 0; i < ns; i++)
		off += (size_t)snprintf(out + off, n - off, "%s%s", i > (ns > 3 ? ns - 3 : 0) ? "\n" : "", sat[i]);
}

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
	int host_kesinti;
	long host_yas_sn;
	int wifi_yok;
	int gecit_yok;	/* G180 B.5: ag gecidi yanit vermiyor / rota yok */
	int sdio_dustu;
	char sdio_neden[40];
	int tx_engel;
	int pil_var, yuzde, gsn;
	int soc_var, soc_c;
	char usb_ad[USB_AD_MAX + 4];	/* bos: onyukleme kapali */
	const struct guc_olay *guc;
	long up;
};

/* G180 B.5: /proc/net/route + /proc/net/arp salt-okuma ile wlan0 varsayilan ag gecidi kontrolu */
static int gecit_yok_coz(const char *route_metin, const char *arp_metin)
{
	const char *p = route_metin;
	unsigned int gw_hex = 0;
	int gw_var = 0;
	char gw_ip[24];

	if (!route_metin || !route_metin[0])
		return 1;
	while (*p) {
		char dev[32];
		unsigned int dst = 1, gw = 0, flg = 0;
		const char *nl = strchr(p, '\n');
		if (sscanf(p, "%31s %x %x %x", dev, &dst, &gw, &flg) == 4) {
			if (!strcmp(dev, "wlan0") && dst == 0 && (flg & 0x3u) == 0x3u && gw != 0) {
				gw_hex = gw;
				gw_var = 1;
				break;
			}
		}
		if (!nl) break;
		p = nl + 1;
	}
	if (!gw_var)
		return 1;
	if (!arp_metin || !arp_metin[0])
		return 0;	/* ARP tablosu bos/okunamadiysa tek basina kesinti sayma */
	snprintf(gw_ip, sizeof(gw_ip), "%u.%u.%u.%u",
		 gw_hex & 0xffu, (gw_hex >> 8) & 0xffu,
		 (gw_hex >> 16) & 0xffu, (gw_hex >> 24) & 0xffu);
	p = arp_metin;
	while (*p) {
		char ip[32], hw[16], fl[16], mac[32], mask[16], dev[32];
		const char *nl = strchr(p, '\n');
		if (sscanf(p, "%31s %15s %15s %31s %15s %31s", ip, hw, fl, mac, mask, dev) == 6) {
			if (!strcmp(ip, gw_ip) && !strcmp(dev, "wlan0")) {
				unsigned int af = (unsigned int)strtoul(fl, NULL, 16);
				return (af & 0x2u) ? 0 : 1;	/* ATF_COM (0x2) yoksa ulasilamiyor */
			}
		}
		if (!nl) break;
		p = nl + 1;
	}
	return 1;	/* wlan0 varsayilan ag gecidi ARP'ta yok */
}

static int gecit_yok_oku(void)
{
	char rb[2048], ab[2048], gb[16];

	if (oku(yol("KK_GECIT_YOK", "/run/kk-modem/gecit-yok"), gb, sizeof(gb)) > 0)
		return atoi(gb) != 0;
	if (oku("/proc/net/route", rb, sizeof(rb)) <= 0)
		return 0;
	ab[0] = 0;
	(void)oku("/proc/net/arp", ab, sizeof(ab));
	return gecit_yok_coz(rb, ab);
}

/* donus: BIL_*; metin ve uyari (1: kehribar) doldurulur */
static int bildirim_sec(const struct bil_g *g, char *o, size_t n, int *uyari)
{
	*uyari = 1;
	o[0] = 0;
	if (g->pil_var && g->gsn == 0 && (g->wifi_yok || g->gecit_yok)) {
		snprintf(o, n, "Elektrik kesildi: SIM'i tak, Modem modunu aç");
		return BIL_KESINTI;
	}
	if (g->host_kesinti) {
		long dk = g->host_yas_sn / 60;
		if (dk >= 1)
			snprintf(o, n, "Ana Makine nabzı yok · %ld dk", dk);
		else
			snprintf(o, n, "Ana Makine nabzı yok");
		return BIL_HOST;
	}
	if (g->wifi_yok) {
		snprintf(o, n, "Wi-Fi bağlı değil");
		return BIL_WIFI;
	}
	if (g->sdio_dustu) {
		if (g->sdio_neden[0])
			snprintf(o, n, "Wi-Fi yavaş kipte (%s)", g->sdio_neden);
		else
			snprintf(o, n, "Wi-Fi yavaş kipte (SDIO)");
		return BIL_SDIO;
	}
	if (g->tx_engel > 0) {
		snprintf(o, n, "Wi-Fi: %d komut engellendi", g->tx_engel);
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
	case BIL_KESINTI: return 13;
	case BIL_HOST: return 7;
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
	uint32_t kart[8], kart_bas[8], kenar;
	int kenar_w, chip_var;
	uint32_t chip[8], simge;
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
		.kart = { 0x161E29, 0x161E29, 0x161E29, 0x161E29, 0x161E29, 0x161E29, 0x161E29, 0x161E29 },
		.kart_bas = { 0x0F1620, 0x0F1620, 0x0F1620, 0x0F1620, 0x0F1620, 0x0F1620, 0x0F1620, 0x0F1620 }, .kenar = 0x233041,
		.kenar_w = 2, .chip_var = 1, .chip = { 0x22D3EE, 0x34D399, 0x94A3B8, 0xFBBF24, 0xA78BFA, 0xF472B6, 0x38BDF8, 0xFB923C }, .simge = 0x0B0F14,
		.baslik_k = 0xF1F5F9, .alt_k = 0x8B98A9, .sayfa_metin = 0xF1F5F9, .sayfa_alt = 0x8B98A9,
		.pill_bg = 0x233041, .pill_tx = 0x8B98A9,
		.vurgu = 0x34D399, .pasif = 0x2B3646, .soluk = 0x8B98A9,
		.panel = 0x161E29, .panel_kenar = 0x233041, .seg_kapali = 0x233041, .seg_acik_tx = 0x0B0F14,
		.serit_bg = 0x161E29, .toast_bg = 0x233041,
	},
	{	/* B: renkli */
		.zemin = 0x0D1F45,
		.kart = { 0x22D3EE, 0x2DD4BF, 0x93C5FD, 0xC4B5FD, 0xFDBA74, 0x86EFAC, 0x38BDF8, 0xFDE047 },
		.kart_bas = { 0x1BA9BE, 0x24AA99, 0x769ECA, 0xA394D9, 0xE59A54, 0x6CD392, 0x0284C7, 0xEAB308 }, .kenar = 0,
		.kenar_w = 0, .chip_var = 0, .chip = { 0, 0, 0, 0, 0, 0, 0, 0 }, .simge = 0x0B1B33,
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
static lv_obj_t *g_ust, *g_panel, *g_slider, *g_par_et, *g_par_yuzde, *g_wifi_et, *g_tut, *g_tema_et;
static lv_obj_t *g_seg[2], *g_seg_et[2];
static lv_obj_t *g_yon_et, *g_yseg[4], *g_yseg_et[4], *g_yseg2[4], *g_yseg2_et[4];
static lv_obj_t *g_yon_ay_bas;
static lv_obj_t *g_sayfalar[14], *g_sayfa_geri[14], *g_sayfa_bas[14];
static int g_sayfa_say;
static void yon_sec_cb(lv_event_t *e);
static void yon_boya(void);
static void yon_duzen_uygula(void);

/* G164-B: Yatay ana sayfa 4 durum kutusu */
static lv_obj_t *g_ana_dur[4], *g_ana_dur_ad[4], *g_ana_dur_v[4];

/* G164-D: Yatay iki bolmeli Ayarlar (0=Pil,1=Ekran,2=Wi-Fi,3=BT,4=Kablosuz ekran,5=KHA,6=AnaMakine,7=USB,8=Sistem) */
#define AYAR_BOLUM_N 9
static int g_ay_bolum = 0;
static lv_obj_t *g_ay_sol_kap, *g_ay_sat[AYAR_BOLUM_N], *g_ay_sat_ad[AYAR_BOLUM_N], *g_ay_sat_v[AYAR_BOLUM_N], *g_ay_sat_dot[AYAR_BOLUM_N];
static lv_obj_t *g_ay_dikey_kart[8];
static lv_obj_t *g_ay_ekran_kart, *g_ay_ekran_kap;
static lv_obj_t *g_pil_kart_ust[2], *g_pil_kart_alt;
static lv_obj_t *g_sis_kart_ana;
static lv_obj_t *g_usb_kart_lst, *g_usb_kart_sw, *g_usb_sw_not, *g_usb_kart_dur, *g_usb_kart_th;
static lv_obj_t *g_usb_kart_kip, *g_usb_kip_dur, *g_usb_kip_btn[2], *g_usb_kip_et[2];
static char g_usb_kip_metin[96] = "Ethernet (NCM)";
static lv_obj_t *g_wssh_k0, *g_wssh_k1;
static lv_obj_t *g_bt_k0, *g_bt_k1;
static void ayar_bolum_sec(int b);
static void ayar_bolum_ac(int b);
static void ayar_yatay_boya(void);
static void pil_sayfa_yenile(void);
static void sistem_sayfa_yenile(void);

/* G164-F3: Arka plan Win+K baloncugu (lv_layer_top) */
static lv_obj_t *g_wb_bal, *g_wb_menu, *g_wb_m_don, *g_wb_m_don_et, *g_wb_m_kes, *g_wb_m_kes_et;
static int g_wb_gorunur, g_wb_surukle, g_wb_uzun, g_wb_x0, g_wb_y0, g_wb_bx0, g_wb_by0;
static void wink_baloncuk_kur(void);
static void wink_baloncuk_boya(void);
static void wink_arkaplan_tik(void);
static struct kart g_kart[8];
static struct host_d g_host;
static lv_obj_t *g_pg_host, *g_tp_kart[2], *g_tp_durum, *g_tp_ozet, *g_tp_kes;
static lv_obj_t *g_tp_sysrq_ac, *g_tp_sysrq_ac_et, *g_tp_onay, *g_tp_tut, *g_tp_tut_et, *g_tp_bar, *g_tp_vaz, *g_tp_vaz_et;
static int g_tp_pin_ok, g_tp_tutuyor;
static uint32_t g_tp_pin_ms, g_tp_tut_ms;
static void host_sysrq_vazgec(void);
static void host_sysrq_pin_tamam(void);
static void host_ui(void);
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
#define NREG 1024
static lv_obj_t *g_rk[NREG], *g_rm[NREG], *g_ra[NREG];	/* tema kayitlari: kart, ana yazi, ikincil yazi */
static int g_nrk, g_nrm, g_nra;
static lv_obj_t *g_ay_pil_v, *g_ay_wifi_v, *g_ay_wifi_y, *g_ay_wifi_h;
static lv_obj_t *g_pg_yuzde, *g_pg_durum, *g_pg_kart[2];
static lv_obj_t *g_pg_sl[2][3], *g_pg_sv[2][3];
static lv_obj_t *g_kip_blok, *g_kseg[2], *g_kseg_ad[2], *g_kseg_alt[2], *g_kip_onay, *g_kip_onay_et, *g_kip_onay_alt;
static lv_obj_t *g_kip_ok, *g_kip_ok_et, *g_kip_vaz, *g_kip_vaz_et, *g_kip_not;
static lv_obj_t *g_fcp_kart, *g_fcp_bas, *g_fcp_sw, *g_fcp_sw_et, *g_fcp_durum, *g_fcp_canli;
static int g_kip_bek;		/* onay bekleyen kip (1/2), 0 yok */

/* G182-A + G186-C1/C2: Huawei FCP 9 V hizli sarj durumu (/sys/kernel/kk_fcp/) */
struct fcp_d {
	int var;
	int durum;		/* 0=kapali 5V, 1=hazirla, 2=9V aktif, 3=kilitli 5V */
	int istek;		/* 0/1 */
	int kilit;		/* 0/1 */
	int dcp, fcp, vbus_var;
	int vbus_mv, iin_ma, ichg_ma, ibat_ma, vbat_mv;
	int v_dinlenik_mv, r_mohm, ust_mv, deneme;
	int pil_mc, chip_mc, soc_mc;
	char etiket[24];	/* ADAPTOR_YOK | 5V | FCP_9V_HAZIR | 9V */
	char neden[32];
};
static struct fcp_d g_fcp;
static int g_fcp_sw_iceriden;

static int fcp_kv_int(const char *s, const char *k, int *out)
{
	size_t kl = strlen(k);
	const char *p = s;

	while ((p = strstr(p, k)) != NULL) {
		if ((p == s || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n') && p[kl] == '=') {
			char *end = NULL;
			long v = strtol(p + kl + 1, &end, 10);
			if (end && end != p + kl + 1) {
				*out = (int)v;
				return 1;
			}
		}
		p += kl;
	}
	return 0;
}

static int fcp_kv_str(const char *s, const char *k, char *out, size_t osz)
{
	size_t kl = strlen(k);
	const char *p = s;

	while ((p = strstr(p, k)) != NULL) {
		if ((p == s || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n') && p[kl] == '=') {
			const char *q = p + kl + 1;
			size_t n = 0;
			while (q[n] && q[n] != ' ' && q[n] != '\t' && q[n] != '\n' && q[n] != '\r' && n + 1 < osz)
				n++;
			memcpy(out, q, n);
			out[n] = '\0';
			return 1;
		}
		p += kl;
	}
	return 0;
}

static int fcp_durum_coz(const char *s, struct fcp_d *d)
{
	memset(d, 0, sizeof(*d));
	d->vbus_mv = -1;
	d->pil_mc = -999000;
	d->chip_mc = -999000;
	d->soc_mc = -999000;
	if (!s || !s[0])
		return 0;
	if (!fcp_kv_str(s, "etiket", d->etiket, sizeof(d->etiket)))
		return 0;
	d->var = 1;
	fcp_kv_int(s, "durum", &d->durum);
	fcp_kv_int(s, "istek", &d->istek);
	fcp_kv_int(s, "kilit", &d->kilit);
	fcp_kv_int(s, "dcp", &d->dcp);
	fcp_kv_int(s, "fcp", &d->fcp);
	fcp_kv_int(s, "vbus_var", &d->vbus_var);
	fcp_kv_int(s, "vbus_mv", &d->vbus_mv);
	fcp_kv_int(s, "iin_ma", &d->iin_ma);
	fcp_kv_int(s, "ichg_ma", &d->ichg_ma);
	fcp_kv_int(s, "ibat_ma", &d->ibat_ma);
	fcp_kv_int(s, "vbat_mv", &d->vbat_mv);
	fcp_kv_int(s, "v_dinlenik_mv", &d->v_dinlenik_mv);
	fcp_kv_int(s, "r_mohm", &d->r_mohm);
	fcp_kv_int(s, "ust_mv", &d->ust_mv);
	fcp_kv_int(s, "pil_mc", &d->pil_mc);
	fcp_kv_int(s, "chip_mc", &d->chip_mc);
	fcp_kv_int(s, "soc_mc", &d->soc_mc);
	fcp_kv_str(s, "neden", d->neden, sizeof(d->neden));
	return 1;
}

static void fcp_etiket_tr(const struct fcp_d *d, char *o, size_t osz)
{
	const char *ana = "Adaptör algılanmadı";

	if (!d->var) {
		snprintf(o, osz, "Hızlı şarj sürücüsü hazır değil");
		return;
	}
	if (!strcmp(d->etiket, "9V"))
		ana = "9 V'ta";
	else if (!strcmp(d->etiket, "FCP_9V_HAZIR"))
		ana = "FCP 9 V hazır";
	else if (!strcmp(d->etiket, "5V"))
		ana = "5 V";
	else
		ana = "Adaptör algılanmadı";

	if (d->kilit && d->neden[0] && strcmp(d->neden, "-"))
		snprintf(o, osz, "%s · kilitli (%s)", ana, d->neden);
	else if (d->istek && strcmp(d->etiket, "9V") && d->neden[0] &&
		 strcmp(d->neden, "-") && strcmp(d->neden, "5v-bekle") && strcmp(d->neden, "kapali-5v"))
		snprintf(o, osz, "%s · %s", ana, d->neden);
	else
		snprintf(o, osz, "%s", ana);
}

static int fcp_sysfs_yaz_yol(const char *y, const char *val)
{
	int fd = open(y, O_WRONLY | O_CLOEXEC);
	ssize_t n;

	if (fd < 0)
		return -1;
	n = write(fd, val, strlen(val));
	close(fd);
	return n == (ssize_t)strlen(val) ? 0 : -1;
}

static void fcp_oku_tazele(void)
{
	char b[512];
	const char *y = yol("KK_FCP_DURUM", "/sys/kernel/kk_fcp/durum");

	if (g_goruntu_modu)
		return;
	if (oku(y, b, sizeof(b)) > 0)
		fcp_durum_coz(b, &g_fcp);
	else
		memset(&g_fcp, 0, sizeof(g_fcp));
}

static void fcp_nabiz_besle(void)
{
	if (g_goruntu_modu || !g_fcp.var || !g_fcp.istek)
		return;
	(void)fcp_sysfs_yaz_yol(yol("KK_FCP_NABIZ", "/sys/kernel/kk_fcp/nabiz"), "1\n");
}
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

static int32_t panel_yuk(void) { return g_yon ? 540 : PANEL_H; }

static void panel_y_ayarla(int32_t y)
{
	int32_t ph = panel_yuk();
	if (y < -ph) y = -ph;
	if (y > 0) y = 0;
	g_panel_y = y;
	if (y > -ph) lv_obj_remove_flag(g_panel, LV_OBJ_FLAG_HIDDEN);
	lv_obj_set_y(g_panel, y);
}

static void anim_y_cb(void *o, int32_t v) { (void)o; panel_y_ayarla(v); }

static void anim_bitti(lv_anim_t *a)
{
	int32_t ph = panel_yuk();
	(void)a;
	if (g_panel_y <= -ph)
		lv_obj_add_flag(g_panel, LV_OBJ_FLAG_HIDDEN);
	g_surukle_acik = g_panel_y > -ph;
}

static void par_ui_esitle(int s, const lv_obj_t *kaynak);

static void panel_ac_kapa(int ac)
{
	lv_anim_t a;
	int b;
	int32_t ph = panel_yuk();

	if (ac && (b = parlak_oku()) > 0)
		par_ui_esitle(par_seviye_den_slider(b), NULL);
	lv_anim_init(&a);
	lv_anim_set_var(&a, g_panel);
	lv_anim_set_exec_cb(&a, anim_y_cb);
	lv_anim_set_values(&a, g_panel_y, ac ? 0 : -ph);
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
		int32_t ph = panel_yuk();

		if (g_surukle_bas <= -ph)
			panel_ac_kapa(fark > ph / 4);
		else
			panel_ac_kapa(!(fark < -ph / 5));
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
	if (i == 0)
		sayfa_ac(10);	/* Kablosuz ekran sayfasi (G144) */
	else if (i == 1)
		sayfa_ac(12);	/* G165-D: Flipper Araclar sayfasi */
	else if (i == 2)
		sayfa_ac(1);	/* Ayarlar sayfasi */
	else if (i == 3)
		sayfa_ac(3);	/* USB onyukleme sayfasi */
	else if (i == 4)
		sayfa_ac(5);	/* Makro sayfasi */
	else if (i == 5)
		sayfa_ac(7);	/* Ana Makine durum + Acil SysRq sayfasi */
	else if (i == 6)
		sayfa_ac(13);	/* G179-C: Modem modu sayfasi */
	else if (i == 7)
		sayfa_ac(14);	/* G181-B: Bilgisayarlar paneli */
	else
		toast_goster("Yakında");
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
	} else if (tur == 5) {	/* host: nabiz cizgisi */
		cizgi(ly, ox, oy, 16, 62, 34, 62, 8, c, 1);
		cizgi(ly, ox, oy, 34, 62, 48, 32, 8, c, 1);
		cizgi(ly, ox, oy, 48, 32, 64, 88, 8, c, 1);
		cizgi(ly, ox, oy, 64, 88, 78, 50, 8, c, 1);
		cizgi(ly, ox, oy, 78, 50, 88, 62, 8, c, 1);
		cizgi(ly, ox, oy, 88, 62, 104, 62, 8, c, 1);
	} else if (tur == 6) {	/* modem modu: baz istasyonu anteni + 4G dalgalari */
		daire(ly, ox, oy, 60, 36, 7, 0, c);
		yay(ly, ox, oy, 60, 36, 22, 320, 40, 7, c);
		yay(ly, ox, oy, 60, 36, 22, 140, 220, 7, c);
		yay(ly, ox, oy, 60, 36, 38, 320, 40, 7, c);
		yay(ly, ox, oy, 60, 36, 38, 140, 220, 7, c);
		cizgi(ly, ox, oy, 60, 48, 40, 98, 8, c, 1);
		cizgi(ly, ox, oy, 60, 48, 80, 98, 8, c, 1);
		cizgi(ly, ox, oy, 49, 80, 71, 80, 7, c, 1);
	} else if (tur == 7) {	/* bilgisayarlar: monitor + taban */
		cizgi(ly, ox, oy, 22, 28, 98, 28, 8, c, 1);
		cizgi(ly, ox, oy, 98, 28, 98, 76, 8, c, 1);
		cizgi(ly, ox, oy, 98, 76, 22, 76, 8, c, 1);
		cizgi(ly, ox, oy, 22, 76, 22, 28, 8, c, 1);
		cizgi(ly, ox, oy, 60, 76, 60, 94, 8, c, 1);
		cizgi(ly, ox, oy, 38, 94, 82, 94, 8, c, 1);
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
		k->pill = kutu(k->k, 164, 56, 0, 28);
		lv_obj_align(k->pill, LV_ALIGN_TOP_RIGHT, -96, 18);
		k->pill_et = etiket(k->pill, f_26, 0, "yakında");
		lv_obj_center(k->pill_et);
	}
}

/* ---------------------------------------------------------------- sayfalar: Ayarlar ve Pil (G123) */
static lv_obj_t *g_pg_ipucu, *g_ay_sys, *g_ay_wssh, *g_ay_bt;
static int g_gsn;	/* son guc sinifi: 0 pilde, 1 harici, 2 sarj oluyor */
static long g_son_sensor, g_son_pil;

static void sensor_yenile(int pil_de);
static void sayfa_yenile(void);

/* dokunus mu (jest/kaydirma degil)? ~8 dp (~24 px) alti + kisa sure = dokunma, ustu = kaydirma */
#define DOKUN_ESIK_PX 24
static int g_sw_x0, g_sw_y0, g_sw_aktif, g_sw_oldu, g_sw_kaydi;	/* sayfadan sagdan kaydirma + dokunma/kaydirma */
static uint32_t g_sw_t0;
static int g_pil_sag_bolme;

static int dokun_kaydir_karar(int dx, int dy, uint32_t sure_ms)
{
	if (dx < 0) dx = -dx;
	if (dy < 0) dy = -dy;
	return (dx <= DOKUN_ESIK_PX && dy <= DOKUN_ESIK_PX && sure_ms <= 600u) ? 1 : 0;
}

static int tap_ok(void)
{
	return !g_sw_oldu && !g_sw_kaydi;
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
	lv_obj_set_style_opa(o, LV_OPA_80, LV_STATE_PRESSED);
	lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, (void *)(intptr_t)ud);
	return o;
}

static void ana_goster(int g)
{
	lv_obj_t *o[11] = { g_baslik, g_tarih, g_serit, g_kart[0].k, g_kart[1].k, g_kart[2].k, g_kart[3].k, g_kart[4].k, g_kart[5].k, g_kart[6].k, g_kart[7].k };
	int i;

	for (i = 0; i < 11; i++) {
		if (g && !(g_yon && o[i] == g_serit))
			lv_obj_remove_flag(o[i], LV_OBJ_FLAG_HIDDEN);
		else
			lv_obj_add_flag(o[i], LV_OBJ_FLAG_HIDDEN);
	}
	for (i = 0; i < 4; i++) {
		if (!g_ana_dur[i]) continue;
		if (g && g_yon)
			lv_obj_remove_flag(g_ana_dur[i], LV_OBJ_FLAG_HIDDEN);
		else
			lv_obj_add_flag(g_ana_dur[i], LV_OBJ_FLAG_HIDDEN);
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

static void pil_fcp_konumla(void)
{
	int top_y, fcp_y, kip_h;

	if (!g_fcp_kart || !g_kip_blok)
		return;
	kip_h = g_kip_bek ? 620 : 370;
	lv_obj_set_height(g_kip_blok, kip_h);
	if (!g_yon) {
		if (lv_obj_has_flag(g_kip_blok, LV_OBJ_FLAG_HIDDEN))
			fcp_y = 1070;
		else
			fcp_y = 1070 + kip_h + 24;
		lv_obj_set_y(g_fcp_kart, fcp_y);
	} else {
		top_y = g_pil_sag_bolme ? 16 : 128;
		if (lv_obj_has_flag(g_kip_blok, LV_OBJ_FLAG_HIDDEN))
			fcp_y = top_y + 10;
		else
			fcp_y = top_y + 10 + kip_h + 24;
		lv_obj_set_y(g_fcp_kart, fcp_y);
	}
}

static void kip_vazgec(void)
{
	g_kip_bek = 0;
	if (g_kip_onay) {
		lv_obj_add_flag(g_kip_onay, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_y(g_kip_not, 260);
	}
	pil_fcp_konumla();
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
	lv_obj_set_y(g_kip_not, 532);
	pil_fcp_konumla();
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

static void fcp_sw_boya(void)
{
	if (!g_fcp_sw || !g_fcp_sw_et)
		return;
	if (g_fcp.var && g_fcp.istek) {
		lv_obj_set_style_bg_color(g_fcp_sw, lv_color_hex(0x22C55E), 0);
		lv_obj_set_style_text_color(g_fcp_sw_et, lv_color_hex(0x04130A), 0);
		yazi_if(g_fcp_sw_et, "Açık");
	} else {
		lv_obj_set_style_bg_color(g_fcp_sw, lv_color_hex(0x2A3647), 0);
		lv_obj_set_style_text_color(g_fcp_sw_et, lv_color_hex(0xE2E8F0), 0);
		yazi_if(g_fcp_sw_et, "Kapalı");
	}
}

static void fcp_sw_cb(lv_event_t *e)
{
	int ac;
	const char *y;
	char rb[16];

	(void)e;
	if (g_fcp_sw_iceriden)
		return;
	titresim_etkilesim(0);
	ac = (g_fcp.var && g_fcp.istek) ? 0 : 1;
	y = yol("KK_FCP_ISTEK", "/sys/kernel/kk_fcp/hizli_sarj");
	if (ac)
		(void)fcp_sysfs_yaz_yol(yol("KK_FCP_NABIZ", "/sys/kernel/kk_fcp/nabiz"), "1\n");
	if (fcp_sysfs_yaz_yol(y, ac ? "1\n" : "0\n") == 0 &&
	    oku(y, rb, sizeof(rb)) > 0 && (rb[0] == (ac ? '1' : '0'))) {
		g_fcp.istek = ac;
		/* G186-C1: acilislar arasi kalici ayar (/var/lib/kk-kok/hizli-sarj) */
		if (!g_goruntu_modu) {
			const char *kf = yol("KK_FCP_KALICI", "/var/lib/kk-kok/hizli-sarj");
			mkdir("/var/lib/kk-kok", 0755);
			(void)dosya_yaz(kf, ac ? "1\n" : "0\n");
		}
		fcp_sw_boya();
		toast_goster(ac ? "Hızlı şarj (9 V) açıldı (kalıcı)" : "Hızlı şarj kapatıldı (5 V)");
	} else {
		titresim_hata();
		toast_goster("Hızlı şarj ayarı yazılamadı");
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

/* ---------------------------------------------------------------- G141 Flipper Wi-Fi tarayici (salt okuma, BSSID yok) + kural 22a maske */
#define WTARA_MAX 8
struct wifi_ag {
	char ssid[40];		/* yazdirilabilir UTF-8 veya "<gizli>"; BSSID ASLA saklanmaz */
	int kanal;
	int bant;		/* 2 = 2,4 GHz, 5 = 5 GHz */
	int rssi;		/* dBm */
	char guv[12];		/* WPA3 / WPA2 / WPA / WEP / Acik */
};

static struct wifi_ag g_wt_ag[WTARA_MAX];
static int g_wt_n;
static lv_obj_t *g_pg_wtara, *g_wt_bilgi, *g_wt_bos;
static lv_obj_t *g_wt_kart[WTARA_MAX], *g_wt_ssid[WTARA_MAX], *g_wt_alt[WTARA_MAX], *g_wt_dbm[WTARA_MAX];

/* G156-F + G183-E6: Ekran klavyesi (hedef=0 Wi-Fi sifre, hedef=1 Modem AP parola degistir) */
static int g_wt_sec_idx = -1;
static int g_wt_klv_kip;		/* 0=abc, 1=ABC, 2=123 */
static int g_wt_klv_hedef;		/* 0=Wi-Fi, 1=Modem AP parolasi */
static char g_wt_sec_ssid[40];
static char g_wt_sec_guv[12];
static char g_wt_psk[68];
static size_t g_wt_psk_len;
static int modem_parola_kaydet(const char *par, size_t len);
static void modem_qr_guncelle(void);
static void modem_boya(void);
static lv_obj_t *g_wt_klv, *g_wt_klv_pk, *g_wt_klv_bas, *g_wt_klv_psk, *g_wt_klv_kip_et;
static lv_obj_t *g_wt_tus[30], *g_wt_tus_et[30];
static lv_obj_t *g_wt_ozel_btn[4], *g_wt_ozel_et[4];
static lv_obj_t *g_wt_bag_btn, *g_wt_bag_et;
static lv_obj_t *g_wt_ust_kart;
static lv_obj_t *g_wt_guv_btn, *g_wt_guv_et;
static int g_wt_guv_acik;

static void wtara_psk_maskele(size_t n, char *out, size_t max_out)
{
	size_t o = 0;

	if (!out || !max_out)
		return;
	if (n == 0) {
		snprintf(out, max_out, "Şifre (en az 8 karakter)");
		return;
	}
	for (size_t i = 0; i < n && i < 24 && o + 4 < max_out; i++) {
		out[o++] = (char)0xe2; out[o++] = (char)0x80; out[o++] = (char)0xa2; /* U+2022 bullet */
	}
	out[o] = '\0';
}

static int wtara_baglan_durum_oku(char *durum, size_t dn, char *mesaj, size_t mn)
{
	const char *f = yol("KK_WB_DURUM", "/run/kk-wifi/baglan-durum");
	char b[160];
	int fd = open(f, O_RDONLY | O_CLOEXEC);

	durum[0] = '\0'; mesaj[0] = '\0';
	if (fd < 0)
		return -1;
	ssize_t n = read(fd, b, sizeof(b) - 1);
	close(fd);
	if (n <= 0)
		return -1;
	b[n] = '\0';
	const char *d = strstr(b, "durum=");
	const char *m = strstr(b, "mesaj=");
	if (d) {
		d += 6;
		size_t l = strcspn(d, " \t\r\n");
		if (l >= dn) l = dn - 1;
		memcpy(durum, d, l); durum[l] = '\0';
	}
	if (m) {
		m += 6;
		size_t l = strcspn(m, " \t\r\n");
		if (l >= mn) l = mn - 1;
		memcpy(mesaj, m, l); mesaj[l] = '\0';
	}
	return 0;
}

static void wtara_klv_guncelle(void)
{
	static const char *const k0 = "qwertyuiopasdfghjklzxcvbnm.-_@";
	static const char *const k1 = "QWERTYUIOPASDFGHJKLZXCVBNM.-_@";
	static const char *const k2 = "1234567890!#$%&*+=/?:;()[]{}~^";
	const char *tab = g_wt_klv_kip == 1 ? k1 : (g_wt_klv_kip == 2 ? k2 : k0);
	char mb[96], tk[2] = { 0, 0 };

	if (!g_wt_klv)
		return;
	if (g_wt_klv_hedef == 1 && !g_goruntu_modu) {
		if (g_wt_psk_len == 0)
			snprintf(mb, sizeof(mb), "Yeni parola (8–63 ASCII karakter)");
		else
			snprintf(mb, sizeof(mb), "%s", g_wt_psk);
	} else {
		wtara_psk_maskele(g_wt_psk_len, mb, sizeof(mb));
	}
	yazi_if(g_wt_klv_psk, mb);
	if (g_wt_bag_et)
		yazi_if(g_wt_bag_et, g_wt_klv_hedef == 1 ? "Kaydet" : "Bağlan");
	for (int i = 0; i < 30; i++) {
		if (!g_wt_tus_et[i]) continue;
		tk[0] = tab[i];
		yazi_if(g_wt_tus_et[i], tk);
	}
	if (g_wt_klv_kip_et)
		yazi_if(g_wt_klv_kip_et, g_wt_klv_kip == 0 ? "ABC" : (g_wt_klv_kip == 1 ? "123" : "abc"));
}

static void wtara_klv_kapa(void)
{
	volatile char *vp = (volatile char *)g_wt_psk;
	for (size_t i = 0; i < sizeof(g_wt_psk); i++)
		vp[i] = 0;
	g_wt_psk_len = 0;
	g_wt_sec_idx = -1;
	g_wt_klv_hedef = 0;
	g_wt_sec_ssid[0] = '\0';
	if (g_wt_klv)
		lv_obj_add_flag(g_wt_klv, LV_OBJ_FLAG_HIDDEN);
}

static void wtara_baglan_baslat(const char *ssid, const char *psk, size_t psk_len)
{
	const char *arac = yol("KK_WB_ARAC", "/usr/local/sbin/kk-wifi-baglan");
	int pfd[2];

	if (access(arac, X_OK) != 0) {
		toast_goster("kk-wifi-baglan yok");
		return;
	}
	if (pipe(pfd) != 0)
		return;
	pid_t pid = fork();
	if (pid < 0) {
		close(pfd[0]); close(pfd[1]);
		return;
	}
	if (pid == 0) {
		/* Cift fork: kabuk beklemeden devam eder, zombi olusmaz */
		pid_t pid2 = fork();
		if (pid2 != 0)
			_exit(0);
		dup2(pfd[0], 0);
		int dn = open("/dev/null", O_RDWR);
		if (dn >= 0) { dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
		close(pfd[0]); close(pfd[1]);
		execl(arac, "kk-wifi-baglan", "baglan", ssid, (char *)NULL);
		_exit(127);
	}
	close(pfd[0]);
	if (psk_len > 0) {
		ssize_t w1 = write(pfd[1], psk, psk_len);
		(void)w1;
	}
	{ ssize_t w2 = write(pfd[1], "\n", 1); (void)w2; }
	close(pfd[1]);
	waitpid(pid, NULL, 0);
}

static void wtara_ag_cb(lv_event_t *e)
{
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	char bas[72];

	if (!tap_ok() || i < 0 || i >= g_wt_n)
		return;
	if (!strcmp(g_wt_ag[i].ssid, "<gizli>")) {
		toast_goster("Gizli ağ seçilemez");
		return;
	}
	wtara_klv_kapa();
	g_wt_sec_idx = i;
	g_wt_klv_kip = 0;
	snprintf(g_wt_sec_ssid, sizeof(g_wt_sec_ssid), "%s", g_wt_ag[i].ssid);
	snprintf(g_wt_sec_guv, sizeof(g_wt_sec_guv), "%s", g_wt_ag[i].guv);
	snprintf(bas, sizeof(bas), "%s (%s)", g_wt_sec_ssid, g_wt_sec_guv);
	yazi_if(g_wt_klv_bas, bas);
	wtara_klv_guncelle();
	if (g_pg_wtara)
		lv_obj_scroll_to_y(g_pg_wtara, 0, LV_ANIM_OFF);
	if (g_wt_klv)
		lv_obj_remove_flag(g_wt_klv, LV_OBJ_FLAG_HIDDEN);
}

static void wtara_tus_cb(lv_event_t *e)
{
	static const char *const k0 = "qwertyuiopasdfghjklzxcvbnm.-_@";
	static const char *const k1 = "QWERTYUIOPASDFGHJKLZXCVBNM.-_@";
	static const char *const k2 = "1234567890!#$%&*+=/?:;()[]{}~^";
	int i = (int)(intptr_t)lv_event_get_user_data(e);

	if (!tap_ok() || i < 0 || i >= 30 || g_wt_psk_len >= 63)
		return;
	const char *tab = g_wt_klv_kip == 1 ? k1 : (g_wt_klv_kip == 2 ? k2 : k0);
	g_wt_psk[g_wt_psk_len++] = tab[i];
	g_wt_psk[g_wt_psk_len] = '\0';
	wtara_klv_guncelle();
}

static void wtara_ozel_cb(lv_event_t *e)
{
	int ak = (int)(intptr_t)lv_event_get_user_data(e);

	if (!tap_ok())
		return;
	if (ak == 1) { /* kip degistir */
		g_wt_klv_kip = (g_wt_klv_kip + 1) % 3;
		wtara_klv_guncelle();
	} else if (ak == 2) { /* bosluk */
		if (g_wt_psk_len < 63) {
			g_wt_psk[g_wt_psk_len++] = ' ';
			g_wt_psk[g_wt_psk_len] = '\0';
			wtara_klv_guncelle();
		}
	} else if (ak == 3) { /* sil */
		if (g_wt_psk_len > 0) {
			g_wt_psk[--g_wt_psk_len] = '\0';
			wtara_klv_guncelle();
		}
	} else if (ak == 4) { /* iptal */
		wtara_klv_kapa();
	} else if (ak == 5) { /* baglan veya modem parola kaydet */
		if (g_wt_klv_hedef == 1) {
			char psk_k[68];
			size_t pl = g_wt_psk_len;
			if (pl < 8 || pl > 63) {
				titresim_hata();
				toast_goster("Parola 8–63 karakter olmalı");
				return;
			}
			memcpy(psk_k, g_wt_psk, pl);
			psk_k[pl] = '\0';
			wtara_klv_kapa();
			if (modem_parola_kaydet(psk_k, pl) == 0) {
				toast_goster("Parola kaydedildi (sonraki Router açılışında etkin)");
				modem_qr_guncelle();
				modem_boya();
			} else {
				titresim_hata();
				toast_goster("Parola kaydedilemedi (yalnız ASCII)");
			}
			volatile char *vp = (volatile char *)psk_k;
			for (size_t k = 0; k < sizeof(psk_k); k++) vp[k] = 0;
			return;
		}
		int acik_ag = !strcmp(g_wt_sec_guv, "Açık");
		if (!acik_ag && g_wt_psk_len < 8) {
			toast_goster("Şifre en az 8 karakter olmalı");
			return;
		}
		char ssid_k[40], psk_k[68];
		size_t pl = g_wt_psk_len;
		snprintf(ssid_k, sizeof(ssid_k), "%s", g_wt_sec_ssid);
		memcpy(psk_k, g_wt_psk, pl);
		psk_k[pl] = '\0';
		wtara_klv_kapa();
		wtara_baglan_baslat(ssid_k, psk_k, pl);
		volatile char *vp = (volatile char *)psk_k;
		for (size_t k = 0; k < sizeof(psk_k); k++) vp[k] = 0;
		toast_goster("Bağlanıyor… (60 sn güvenlik ağı)");
	}
}

static int wifi_freq_kanal(int mhz, int *bant)
{
	if (mhz >= 2412 && mhz <= 2472) {
		if (bant) *bant = 2;
		return (mhz - 2407) / 5;
	}
	if (mhz == 2484) {
		if (bant) *bant = 2;
		return 14;
	}
	if (mhz >= 5180 && mhz <= 5885) {
		if (bant) *bant = 5;
		return (mhz - 5000) / 5;
	}
	if (bant) *bant = 0;
	return 0;
}

static void wifi_guv_coz(const char *flags, char *out, size_t n)
{
	if (!flags) { snprintf(out, n, "Açık"); return; }
	if (strstr(flags, "SAE") || strstr(flags, "WPA3")) snprintf(out, n, "WPA3");
	else if (strstr(flags, "WPA2") || strstr(flags, "RSN")) snprintf(out, n, "WPA2");
	else if (strstr(flags, "WPA-")) snprintf(out, n, "WPA");
	else if (strstr(flags, "WEP")) snprintf(out, n, "WEP");
	else snprintf(out, n, "Açık");
}

static int wifi_ag_cmp(const void *a, const void *b)
{
	const struct wifi_ag *x = a, *y = b;
	if (x->rssi != y->rssi)
		return y->rssi - x->rssi;	/* guclu sinyal ustte */
	return strcasecmp(x->ssid, y->ssid);
}

/* wpa_cli scan_results ayristirici: 1. sutun (BSSID) derhal atilir, asla saklanmaz */
static int wifi_tara_coz(const char *metin, struct wifi_ag *l, int maks)
{
	struct wifi_ag tmp[64];
	int n = 0;
	const char *p = metin;

	if (!metin || maks <= 0)
		return 0;
	while (*p && n < 64) {
		const char *nl = strchr(p, '\n');
		size_t sl = nl ? (size_t)(nl - p) : strlen(p);
		char sat[256];
		if (sl >= sizeof(sat)) sl = sizeof(sat) - 1;
		memcpy(sat, p, sl);
		sat[sl] = '\0';
		p = nl ? nl + 1 : p + sl;
		if (sl < 10 || !strncmp(sat, "bssid", 5))
			continue;
		char *t1 = strchr(sat, '\t');
		if (!t1) continue;
		/* sutun 0 (BSSID) bilincli olarak yok sayilir */
		char *t2 = strchr(t1 + 1, '\t');
		if (!t2) continue;
		char *t3 = strchr(t2 + 1, '\t');
		if (!t3) continue;
		char *t4 = strchr(t3 + 1, '\t');
		*t2 = '\0'; *t3 = '\0';
		if (t4) *t4 = '\0';
		int mhz = (int)strtol(t1 + 1, NULL, 10);
		int rssi = (int)strtol(t2 + 1, NULL, 10);
		int bant = 0, kanal = wifi_freq_kanal(mhz, &bant);
		if (kanal <= 0 || rssi < -120 || rssi > 0)
			continue;
		const char *raw_ssid = t4 ? (t4 + 1) : "";
		char ssid[40];
		size_t k = 0;
		for (size_t i = 0; raw_ssid[i] && k + 1 < sizeof(ssid); i++) {
			unsigned char c = (unsigned char)raw_ssid[i];
			if (c >= 0x20 && c != 0x7f)
				ssid[k++] = (char)c;
		}
		while (k && ssid[k - 1] == ' ') k--;
		ssid[k] = '\0';
		if (!ssid[0])
			snprintf(ssid, sizeof(ssid), "<gizli>");
		/* ayni SSID + kanal yinelenmisse guclu RSSI'yi koru */
		int var = -1;
		for (int i = 0; i < n; i++) {
			if (!strcmp(tmp[i].ssid, ssid) && tmp[i].kanal == kanal) {
				var = i;
				break;
			}
		}
		if (var >= 0) {
			if (rssi > tmp[var].rssi)
				tmp[var].rssi = rssi;
			continue;
		}
		snprintf(tmp[n].ssid, sizeof(tmp[n].ssid), "%s", ssid);
		tmp[n].kanal = kanal;
		tmp[n].bant = bant;
		tmp[n].rssi = rssi;
		wifi_guv_coz(t3 + 1, tmp[n].guv, sizeof(tmp[n].guv));
		n++;
	}
	qsort(tmp, (size_t)n, sizeof(tmp[0]), wifi_ag_cmp);
	if (n > maks) n = maks;
	for (int i = 0; i < n; i++)
		l[i] = tmp[i];
	return n;
}

static uint32_t g_wt_tara_ms;	/* etkin tarama bitis bekleniyor (0 = bosta) */
static int g_wt_tara_wink_eng;	/* Win+K sirasinda etkin tarama engellendi */
static lv_obj_t *g_wt_yen_btn, *g_wt_yen_et;

static int wtara_wink_oturum_var(void)
{
	char b[128];

	if (access(yol("KK_MICE_EKRAN_DOSYA", "/run/kk-mice/ekran-aktif"), F_OK) == 0)
		return 1;
	if (oku(yol("KK_MICE_DURUM_DOSYA", "/run/kk-mice/durum"), b, sizeof(b)) > 0 &&
	    (strstr(b, "durum=akis") || strstr(b, "durum=baglandi")))
		return 1;
	return 0;
}

static void wifi_tara_tetikle(void)
{
	const char *dosya = getenv("KK_WIFI_TARA_DOSYA");

	if (dosya && *dosya)
		return;
	if (wtara_wink_oturum_var()) {
		g_wt_tara_wink_eng = 1;
		g_wt_tara_ms = 0;
		return;
	}
	g_wt_tara_wink_eng = 0;
	pid_t pid = fork();
	if (pid == 0) {
		const char *bin = yol("KK_WPA_CLI", "/usr/sbin/wpa_cli");
		const char *ctrl = yol("KK_WPA_CTRL", "/run/kk-wifi");
		if (access(bin, X_OK) != 0) bin = "/sbin/wpa_cli";
		int dn = open("/dev/null", O_RDWR);
		if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
		execl(bin, "wpa_cli", "-p", ctrl, "-i", "wlan0", "scan", (char *)NULL);
		_exit(127);
	}
	if (pid > 0) {
		/* G186-D1: LVGL dongusunu bloklama (400 ms usleep yok); arka planda tarama baslar */
		g_wt_tara_ms = mono_ms() | 1u;
	}
}

static int wifi_tara_oku(struct wifi_ag *l, int maks)
{
	const char *dosya = getenv("KK_WIFI_TARA_DOSYA");
	char buf[8192];

	if (dosya && *dosya) {
		int r = oku(dosya, buf, sizeof(buf));
		return r > 0 ? wifi_tara_coz(buf, l, maks) : 0;
	}
	/* G158-B: wpa_cli -p /run/kk-wifi -i wlan0 scan_results (yalniz yetkili kok soketi) */
	int pfd[2];
	if (pipe(pfd) != 0)
		return 0;
	pid_t pid = fork();
	if (pid < 0) {
		close(pfd[0]); close(pfd[1]);
		return 0;
	}
	if (pid == 0) {
		const char *bin = yol("KK_WPA_CLI", "/usr/sbin/wpa_cli");
		const char *ctrl = yol("KK_WPA_CTRL", "/run/kk-wifi");
		if (access(bin, X_OK) != 0) bin = "/sbin/wpa_cli";
		dup2(pfd[1], 1);
		int dn = open("/dev/null", O_RDWR);
		if (dn >= 0) { dup2(dn, 0); dup2(dn, 2); if (dn > 2) close(dn); }
		close(pfd[0]); close(pfd[1]);
		execl(bin, "wpa_cli", "-p", ctrl, "-i", "wlan0", "scan_results", (char *)NULL);
		_exit(127);
	}
	close(pfd[1]);
	size_t got = 0;
	struct pollfd pf = { .fd = pfd[0], .events = POLLIN };
	uint32_t bas = mono_ms();
	while (got + 1 < sizeof(buf) && mono_ms() - bas < 800u) {
		int pr = poll(&pf, 1, 200);
		if (pr <= 0) break;
		ssize_t r = read(pfd[0], buf + got, sizeof(buf) - 1 - got);
		if (r <= 0) break;
		got += (size_t)r;
	}
	close(pfd[0]);
	int st = 0;
	if (waitpid(pid, &st, WNOHANG) == 0) {
		usleep(50000);
		if (waitpid(pid, &st, WNOHANG) == 0) {
			kill(pid, SIGKILL);
			waitpid(pid, &st, 0);
		}
	}
	buf[got] = '\0';
	return got > 0 ? wifi_tara_coz(buf, l, maks) : 0;
}

static const char *maske_dosya(void) { return yol("KK_MASKE_DOSYA", "/run/kk-kabuk/maske"); }

static void maske_yaz(int tip)
{
	const char *p = maske_dosya();

	if (!tip) {
		unlink(p);
		return;
	}
	const char *sl = strrchr(p, '/');
	if (sl && sl > p) {
		char d[256];
		size_t dl = (size_t)(sl - p);
		if (dl < sizeof(d)) {
			memcpy(d, p, dl);
			d[dl] = '\0';
			mkdir(d, 0755);
		}
	}
	if (tip == 2) {
		/* Sayfa 9: Kablosuz hata ayiklama IP:port ve esli cihaz listesi (x=56, y=260, w=968, h=1560) */
		(void)dosya_yaz(p, "# kural 22a: Kablosuz hata ayiklama IP ve esli cihazlar\n56 260 968 1560\n");
	} else if (tip == 3) {
		/* Sayfa 10: Kablosuz ekran kaynak adi bolgesi (x=56, y=420, w=968, h=180) */
		(void)dosya_yaz(p, "# kural 22a: Kablosuz ekran kaynak adi\n56 420 968 180\n");
	} else if (tip == 4) {
		/* Sayfa 11: Bluetooth cevre cihaz adlari (Kural 22a; MAC zaten hic yok) */
		(void)dosya_yaz(p, "# kural 22a: Bluetooth cevre cihaz adlari\n56 510 968 1500\n");
	} else {
		/* Sayfa 8: 8 ag kartinin tam ekran koordinati (x=56, y=120+252=372, w=968, h=1548) */
		(void)dosya_yaz(p, "# kural 22a: Wi-Fi tarayici ag listesi\n56 372 968 1548\n");
	}
}

static void wtara_boya(void)
{
	const struct tema *t = &TM;

	if (!g_pg_wtara)
		return;
	lv_obj_set_style_bg_color(g_pg_wtara, lv_color_hex(t->zemin), 0);
	if (g_wt_yen_btn) {
		lv_obj_set_style_bg_color(g_wt_yen_btn, lv_color_hex(t->vurgu), 0);
		yazi_renk(g_wt_yen_et, t->seg_acik_tx);
	}
	if (g_wt_guv_btn) {
		lv_obj_set_style_bg_color(g_wt_guv_btn, lv_color_hex(g_wt_guv_acik ? t->vurgu : t->seg_kapali), 0);
		lv_obj_set_style_border_width(g_wt_guv_btn, g_wt_guv_acik ? 0 : 2, 0);
		lv_obj_set_style_border_color(g_wt_guv_btn, lv_color_hex(t->panel_kenar), 0);
		yazi_if(g_wt_guv_et, g_wt_guv_acik ? "Güvenilir ✓" : "Güvenilir Ağ");
		yazi_renk(g_wt_guv_et, g_wt_guv_acik ? t->seg_acik_tx : t->sayfa_metin);
	}
	for (int i = 0; i < WTARA_MAX; i++) {
		lv_obj_set_style_bg_color(g_wt_kart[i], lv_color_hex(t->panel), 0);
		lv_obj_set_style_border_width(g_wt_kart[i], 2, 0);
		lv_obj_set_style_border_color(g_wt_kart[i], lv_color_hex(t->panel_kenar), 0);
		if (i < g_wt_n) {
			uint32_t rc = g_wt_ag[i].rssi >= -60 ? t->vurgu :
				      (g_wt_ag[i].rssi >= -75 ? UYARI_RENK : t->sayfa_alt);
			yazi_renk(g_wt_dbm[i], rc);
		}
	}
	/* G164-A: Ekran klavyesi tuslari her iki tema ve yonde net okunur (asla siyah harf degil) */
	if (g_wt_klv) {
		lv_obj_set_style_bg_color(g_wt_klv, lv_color_hex(t->panel), 0);
		lv_obj_set_style_border_color(g_wt_klv, lv_color_hex(t->vurgu), 0);
		if (g_wt_klv_pk)
			lv_obj_set_style_bg_color(g_wt_klv_pk, lv_color_hex(t->zemin), 0);
		for (int i = 0; i < 30; i++) {
			if (g_wt_tus[i]) {
				lv_obj_set_style_bg_color(g_wt_tus[i], lv_color_hex(t->seg_kapali), 0);
				lv_obj_set_style_border_width(g_wt_tus[i], 1, 0);
				lv_obj_set_style_border_color(g_wt_tus[i], lv_color_hex(t->panel_kenar), 0);
			}
			if (g_wt_tus_et[i])
				yazi_renk(g_wt_tus_et[i], t->sayfa_metin);
		}
		for (int i = 0; i < 4; i++) {
			if (g_wt_ozel_btn[i])
				lv_obj_set_style_bg_color(g_wt_ozel_btn[i], lv_color_hex(t->seg_kapali), 0);
			if (g_wt_ozel_et[i])
				yazi_renk(g_wt_ozel_et[i], t->sayfa_metin);
		}
		if (g_wt_bag_btn)
			lv_obj_set_style_bg_color(g_wt_bag_btn, lv_color_hex(t->vurgu), 0);
		if (g_wt_bag_et)
			yazi_renk(g_wt_bag_et, t->seg_acik_tx);
	}
}

static void wtara_klv_duzen_uygula(void)
{
	if (!g_wt_klv)
		return;
	if (!g_yon) {
		/* Dikey: 1080x2312 */
		lv_obj_set_size(g_wt_klv, KART_W, 920);
		lv_obj_set_pos(g_wt_klv, KENAR, 420);
		lv_obj_set_width(g_wt_klv_bas, KART_W - 64);
		lv_obj_set_pos(g_wt_klv_bas, 32, 24);
		lv_obj_set_size(g_wt_klv_pk, KART_W - 64, 92);
		lv_obj_set_pos(g_wt_klv_pk, 32, 92);
		for (int i = 0; i < 30; i++) {
			int r = i / 10, c = i % 10;
			lv_obj_set_size(g_wt_tus[i], 86, 112);
			lv_obj_set_pos(g_wt_tus[i], 24 + c * 92, 212 + r * 124);
		}
		lv_obj_set_size(g_wt_ozel_btn[0], 180, 112); lv_obj_set_pos(g_wt_ozel_btn[0], 24, 592);
		lv_obj_set_size(g_wt_ozel_btn[1], 340, 112); lv_obj_set_pos(g_wt_ozel_btn[1], 216, 592);
		lv_obj_set_size(g_wt_ozel_btn[2], 372, 112); lv_obj_set_pos(g_wt_ozel_btn[2], 568, 592);
		lv_obj_set_size(g_wt_ozel_btn[3], 444, 120); lv_obj_set_pos(g_wt_ozel_btn[3], 24, 736);
		lv_obj_set_size(g_wt_bag_btn, 448, 120); lv_obj_set_pos(g_wt_bag_btn, 492, 736);
	} else {
		/* G164-E: Yatay tam genislik (x=56..2256, w=2200), ekranin alt %55'i (h=588, y=468..1056) */
		int kw = 2200;
		lv_obj_set_size(g_wt_klv, kw, 588);
		lv_obj_set_pos(g_wt_klv, KENAR, 468);
		lv_obj_set_width(g_wt_klv_bas, 780);
		lv_obj_set_pos(g_wt_klv_bas, 32, 26);
		lv_obj_set_size(g_wt_klv_pk, 1320, 72);
		lv_obj_set_pos(g_wt_klv_pk, 848, 16);
		for (int i = 0; i < 30; i++) {
			int r = i / 10, c = i % 10;
			lv_obj_set_size(g_wt_tus[i], 202, 86);
			lv_obj_set_pos(g_wt_tus[i], 32 + c * 214, 108 + r * 98);
		}
		/* Alt satir: ABC | Bosluk | Sil | Iptal | Baglan tek ferah satirda */
		lv_obj_set_size(g_wt_ozel_btn[0], 260, 96); lv_obj_set_pos(g_wt_ozel_btn[0], 32, 408);
		lv_obj_set_size(g_wt_ozel_btn[1], 660, 96); lv_obj_set_pos(g_wt_ozel_btn[1], 308, 408);
		lv_obj_set_size(g_wt_ozel_btn[2], 320, 96); lv_obj_set_pos(g_wt_ozel_btn[2], 984, 408);
		lv_obj_set_size(g_wt_ozel_btn[3], 380, 96); lv_obj_set_pos(g_wt_ozel_btn[3], 1320, 408);
		lv_obj_set_size(g_wt_bag_btn, 444, 96); lv_obj_set_pos(g_wt_bag_btn, 1720, 408);
	}
}

static int guvenilir_ag_hizli_kontrol(void)
{
	char b[512];
	/* G186-D1: popen('kk-arac ag-guvenilir') yerine 0 ms dosya okumasi */
	if (oku("/var/lib/kk-arac/guvenilir-aglar.conf", b, sizeof(b)) > 0 && b[0])
		return 1;
	if (oku("/var/lib/kk-arac/guvenilir-ag", b, sizeof(b)) > 0 && b[0])
		return 1;
	return 0;
}

static void wtara_guv_durum_oku(void)
{
	if (g_goruntu_modu) { g_wt_guv_acik = 1; return; }
	g_wt_guv_acik = guvenilir_ag_hizli_kontrol();
}

static void wtara_guv_btn_cb(lv_event_t *e)
{
	const char *bin = yol("KK_ARAC_BIN", "/usr/local/sbin/kk-arac");
	const char *alt_arg;
	pid_t pid;

	(void)e;
	if (!tap_ok() || g_goruntu_modu) return;
	alt_arg = g_wt_guv_acik ? "sil" : "ekle";
	g_wt_guv_acik = !g_wt_guv_acik;
	pid = fork();
	if (pid == 0) {
		int dn = open("/dev/null", O_RDWR);
		if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
		execl(bin, "kk-arac", "guvenilir-ag", alt_arg, (char *)NULL);
		_exit(127);
	}
	wtara_boya();
	toast_goster(g_wt_guv_acik ? "Mevcut ağ güvenilir olarak işaretlendi" : "Güvenilir ağ işareti kaldırıldı");
}

static void wtara_yenile(void)
{
	char b[128], alt[64], db[24], bdur[32], bmsj[64];

	g_wt_n = wifi_tara_oku(g_wt_ag, WTARA_MAX);
	wtara_guv_durum_oku();
	if (!g_pg_wtara)
		return;
	if (wtara_baglan_durum_oku(bdur, sizeof(bdur), bmsj, sizeof(bmsj)) == 0 &&
	    (!strcmp(bdur, "baglaniyor") || !strcmp(bdur, "geri_dondu") || !strcmp(bdur, "hata"))) {
		if (!strcmp(bdur, "baglaniyor"))
			snprintf(b, sizeof(b), "Bağlanıyor… (60 sn güvenlik ağı etkin) · %d ağ", g_wt_n);
		else if (!strcmp(bdur, "geri_dondu"))
			snprintf(b, sizeof(b), "Bağlanamadı — önceki ağa dönüldü · %d ağ", g_wt_n);
		else
			snprintf(b, sizeof(b), "Bağlantı hatası (%s) · %d ağ", bmsj, g_wt_n);
	} else if (g_wt_tara_ms) {
		snprintf(b, sizeof(b), "Ağlar taranıyor… · %d ağ", g_wt_n);
	} else if (g_wt_tara_wink_eng) {
		snprintf(b, sizeof(b), "Win+K açık: tarama kapalı · %d ağ", g_wt_n);
	} else {
		snprintf(b, sizeof(b), "Seç ve bağlan · BSSID gizli · %d ağ", g_wt_n);
	}
	yazi_if(g_wt_bilgi, b);
	for (int i = 0; i < WTARA_MAX; i++) {
		if (i < g_wt_n) {
			lv_obj_remove_flag(g_wt_kart[i], LV_OBJ_FLAG_HIDDEN);
			yazi_if(g_wt_ssid[i], g_wt_ag[i].ssid);
			snprintf(alt, sizeof(alt), "Kanal %d · %s · %s",
				 g_wt_ag[i].kanal, g_wt_ag[i].bant == 5 ? "5 GHz" : "2,4 GHz", g_wt_ag[i].guv);
			yazi_if(g_wt_alt[i], alt);
			snprintf(db, sizeof(db), "−%d dBm", -g_wt_ag[i].rssi);
			yazi_if(g_wt_dbm[i], db);
		} else {
			lv_obj_add_flag(g_wt_kart[i], LV_OBJ_FLAG_HIDDEN);
		}
	}
	if (g_wt_n)
		lv_obj_add_flag(g_wt_bos, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_remove_flag(g_wt_bos, LV_OBJ_FLAG_HIDDEN);
	wtara_boya();
}

static void wtara_yenile_btn_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok())
		return;
	wifi_tara_tetikle();
	wtara_yenile();
	toast_goster(g_wt_tara_wink_eng ? "Win+K oturumunda tarama kapalı" : "Ağlar taranıyor…");
}

static lv_obj_t *sayfa_kap(lv_obj_t *ata, int W, const char *baslik);

static void wtara_sayfa_kur(int W)
{
	lv_obj_t *k;

	g_pg_wtara = sayfa_kap(g_scr, W, "Wi-Fi tarayıcı");
	g_wt_ust_kart = k = mk_kart(g_pg_wtara, KENAR, 140, KART_W, 96);
	g_wt_bilgi = mk_et(k, f_28, 1, "Seç ve bağlan · BSSID gizli");
	lv_label_set_long_mode(g_wt_bilgi, LV_LABEL_LONG_DOT);
	lv_obj_set_width(g_wt_bilgi, KART_W - 440);
	lv_obj_align(g_wt_bilgi, LV_ALIGN_LEFT_MID, 28, 0);
	g_wt_guv_btn = mk_dugme(k, KART_W - 404, 12, 200, 72, wtara_guv_btn_cb, 0);
	g_wt_guv_et = etiket(g_wt_guv_btn, f_k26, 0, "Güvenilir Ağ");
	lv_obj_center(g_wt_guv_et);
	g_wt_yen_btn = mk_dugme(k, KART_W - 192, 12, 168, 72, wtara_yenile_btn_cb, 0);
	g_wt_yen_et = etiket(g_wt_yen_btn, f_k30, 0, "Yenile");
	lv_obj_center(g_wt_yen_et);

	for (int i = 0; i < WTARA_MAX; i++) {
		g_wt_kart[i] = kutu(g_pg_wtara, KART_W, 176, 0, 32);
		lv_obj_set_pos(g_wt_kart[i], KENAR, 252 + i * 196);
		lv_obj_add_flag(g_wt_kart[i], LV_OBJ_FLAG_CLICKABLE);
		lv_obj_add_event_cb(g_wt_kart[i], wtara_ag_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		g_wt_ssid[i] = mk_et(g_wt_kart[i], f_k40, 0, "");
		lv_label_set_long_mode(g_wt_ssid[i], LV_LABEL_LONG_DOT);
		lv_obj_set_width(g_wt_ssid[i], 640);
		lv_obj_set_pos(g_wt_ssid[i], 36, 28);
		g_wt_alt[i] = mk_et(g_wt_kart[i], f_30, 1, "");
		lv_obj_set_pos(g_wt_alt[i], 36, 98);
		g_wt_dbm[i] = etiket(g_wt_kart[i], f_k40, 0, "");
		lv_obj_align(g_wt_dbm[i], LV_ALIGN_RIGHT_MID, -36, 0);
		lv_obj_add_flag(g_wt_kart[i], LV_OBJ_FLAG_HIDDEN);
	}
	g_wt_bos = mk_et(g_pg_wtara, f_k40, 1, "Ağ bulunamadı (Yenile'ye basın)");
	lv_obj_align(g_wt_bos, LV_ALIGN_TOP_MID, 0, 560);

	/* G156-F + G164-A/E: Sifre ve maskeli ekran klavyesi ust katmanda (iki yonde tam genislik, okunur harfler) */
	g_wt_klv = kutu(lv_layer_top(), KART_W, 920, 0, 32);
	lv_obj_set_style_border_width(g_wt_klv, 3, 0);
	g_wt_klv_bas = mk_et(g_wt_klv, f_k30, 0, "");
	lv_label_set_long_mode(g_wt_klv_bas, LV_LABEL_LONG_DOT);
	g_wt_klv_pk = kutu(g_wt_klv, KART_W - 64, 92, 0, 20);
	g_wt_klv_psk = mk_et(g_wt_klv_pk, f_k30, 0, "Şifre (en az 8 karakter)");
	lv_obj_align(g_wt_klv_psk, LV_ALIGN_LEFT_MID, 24, 0);
	for (int i = 0; i < 30; i++) {
		g_wt_tus[i] = mk_dugme(g_wt_klv, 0, 0, 86, 112, wtara_tus_cb, i);
		g_wt_tus_et[i] = mk_et(g_wt_tus[i], f_k30, 0, "");
		lv_obj_center(g_wt_tus_et[i]);
	}
	{
		static const char *const ozel_ad[4] = { "ABC", "Boşluk", "Sil", "İptal" };
		for (int i = 0; i < 4; i++) {
			g_wt_ozel_btn[i] = mk_dugme(g_wt_klv, 0, 0, 180, 112, wtara_ozel_cb, i + 1);
			g_wt_ozel_et[i] = mk_et(g_wt_ozel_btn[i], i == 3 ? f_k30 : f_k30, 0, ozel_ad[i]);
			lv_obj_center(g_wt_ozel_et[i]);
		}
		g_wt_klv_kip_et = g_wt_ozel_et[0];
		g_wt_bag_btn = mk_dugme(g_wt_klv, 0, 0, 448, 120, wtara_ozel_cb, 5);
		g_wt_bag_et = etiket(g_wt_bag_btn, f_k30, 0x0b1016, "Bağlan");
		lv_obj_center(g_wt_bag_et);
	}
	wtara_klv_duzen_uygula();
	lv_obj_add_flag(g_wt_klv, LV_OBJ_FLAG_HIDDEN);
}

/* ---------------------------------------------------------------- Kablosuz hata ayiklama (Sayfa 9, G148) */
#define WSSH_MAX 6

struct wssh_durum {
	int acik;
	int dinliyor;
	int port;
	int anahtar_say;
	char ip[40];
};

struct wssh_anahtar {
	int idx;
	int korumali;
	char tip[20];
	char fp[32];
	char ad[48];
};

static struct wssh_durum g_wssh = { 1, 0, 2222, 0, "-" };
static struct wssh_anahtar g_wssh_a[WSSH_MAX];
static int g_wssh_n;
static int g_wssh_sil_onay = -1;
static uint32_t g_wssh_sil_ms;
static lv_obj_t *g_pg_wssh, *g_wssh_bas, *g_wssh_alt, *g_wssh_btn, *g_wssh_btn_et;
static lv_obj_t *g_wssh_adr_v, *g_wssh_liste_bas, *g_wssh_bos;
static lv_obj_t *g_wssh_kart[WSSH_MAX], *g_wssh_ad[WSSH_MAX], *g_wssh_fp[WSSH_MAX];
static lv_obj_t *g_wssh_sil[WSSH_MAX], *g_wssh_sil_et[WSSH_MAX];

static int wssh_komut(const char *ak, const char *arg, char *out, size_t max_out)
{
	const char *arac = yol("KK_WSSH_ARAC", "/usr/local/sbin/kk-wifi-ssh");
	int pfd[2];

	if (out && max_out)
		out[0] = '\0';
	if (access(arac, X_OK) != 0)
		return -1;
	if (pipe(pfd) != 0)
		return -1;
	pid_t pid = fork();
	if (pid < 0) {
		close(pfd[0]); close(pfd[1]);
		return -1;
	}
	if (pid == 0) {
		dup2(pfd[1], 1);
		int dn = open("/dev/null", O_RDWR);
		if (dn >= 0) { dup2(dn, 0); dup2(dn, 2); if (dn > 2) close(dn); }
		close(pfd[0]); close(pfd[1]);
		if (arg && arg[0])
			execl(arac, "kk-wifi-ssh", ak, arg, (char *)NULL);
		else
			execl(arac, "kk-wifi-ssh", ak, (char *)NULL);
		_exit(127);
	}
	close(pfd[1]);
	size_t got = 0;
	struct pollfd pf = { .fd = pfd[0], .events = POLLIN };
	uint32_t bas = mono_ms();
	while (out && got + 1 < max_out && mono_ms() - bas < 3000u) {
		int pr = poll(&pf, 1, 200);
		if (pr <= 0) break;
		ssize_t r = read(pfd[0], out + got, max_out - 1 - got);
		if (r <= 0) break;
		got += (size_t)r;
	}
	if (out && max_out)
		out[got] = '\0';
	close(pfd[0]);
	int st = 0;
	for (int k = 0; k < 30; k++) {
		if (waitpid(pid, &st, WNOHANG) != 0)
			return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
		usleep(50000);
	}
	kill(pid, SIGKILL);
	waitpid(pid, &st, 0);
	return -1;
}

static int wssh_durum_coz(const char *s, struct wssh_durum *d)
{
	int buldu = 0;
	const char *p = s;

	d->acik = 1;
	d->dinliyor = 0;
	d->port = 2222;
	d->anahtar_say = 0;
	snprintf(d->ip, sizeof(d->ip), "-");
	if (!s)
		return 0;
	while (*p) {
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
		if (!*p) break;
		const char *eq = strchr(p, '=');
		const char *sp = p;
		while (*sp && *sp != ' ' && *sp != '\t' && *sp != '\r' && *sp != '\n') sp++;
		if (eq && eq < sp) {
			size_t kl = (size_t)(eq - p);
			const char *v = eq + 1;
			size_t vl = (size_t)(sp - v);
			if (kl == 4 && !strncmp(p, "acik", 4)) {
				d->acik = (vl > 0 && v[0] == '0') ? 0 : 1;
				buldu = 1;
			} else if (kl == 8 && !strncmp(p, "dinliyor", 8)) {
				d->dinliyor = (vl > 0 && v[0] == '1') ? 1 : 0;
			} else if (kl == 4 && !strncmp(p, "port", 4)) {
				int pv = 0;
				for (size_t i = 0; i < vl && v[i] >= '0' && v[i] <= '9'; i++)
					pv = pv * 10 + (v[i] - '0');
				if (pv > 0 && pv < 65536) d->port = pv;
			} else if (kl == 11 && !strncmp(p, "anahtar_say", 11)) {
				int av = 0;
				for (size_t i = 0; i < vl && v[i] >= '0' && v[i] <= '9'; i++)
					av = av * 10 + (v[i] - '0');
				d->anahtar_say = av;
			} else if (kl == 2 && !strncmp(p, "ip", 2) && vl > 0 && vl < sizeof(d->ip)) {
				memcpy(d->ip, v, vl);
				d->ip[vl] = '\0';
				buldu = 1;
			}
		}
		p = sp;
	}
	return buldu;
}

static int wssh_anahtar_coz(const char *s, struct wssh_anahtar *l, int maks)
{
	int n = 0;
	const char *p = s;

	if (!s || maks <= 0)
		return 0;
	while (*p && n < maks) {
		const char *nl = strchr(p, '\n');
		size_t ll = nl ? (size_t)(nl - p) : strlen(p);
		char ln[160], tok[5][64];
		int nt = 0;

		if (ll >= sizeof(ln)) ll = sizeof(ln) - 1;
		memcpy(ln, p, ll);
		ln[ll] = '\0';
		const char *q = ln;
		while (*q && nt < 5) {
			while (*q == ' ' || *q == '\t' || *q == '\r') q++;
			if (!*q) break;
			size_t tl = 0;
			while (q[tl] && q[tl] != ' ' && q[tl] != '\t' && q[tl] != '\r' && tl + 1 < sizeof(tok[0]))
				tl++;
			memcpy(tok[nt], q, tl);
			tok[nt][tl] = '\0';
			nt++;
			q += tl;
		}
		if (nt >= 5 && tok[0][0] >= '1' && tok[0][0] <= '9') {
			int iv = 0;
			for (size_t i = 0; tok[0][i] >= '0' && tok[0][i] <= '9'; i++)
				iv = iv * 10 + (tok[0][i] - '0');
			l[n].idx = iv;
			l[n].korumali = (tok[1][0] == '1') ? 1 : 0;
			snprintf(l[n].tip, sizeof(l[n].tip), "%.19s", tok[2]);
			snprintf(l[n].fp, sizeof(l[n].fp), "%.31s", tok[3]);
			snprintf(l[n].ad, sizeof(l[n].ad), "%.47s", tok[4]);
			n++;
		}
		if (!nl) break;
		p = nl + 1;
	}
	return n;
}

static void wssh_boya(void)
{
	const struct tema *t = &TM;

	if (!g_pg_wssh)
		return;
	lv_obj_set_style_bg_color(g_pg_wssh, lv_color_hex(t->zemin), 0);
	if (g_wssh_btn) {
		lv_obj_set_style_bg_color(g_wssh_btn, lv_color_hex(g_wssh.acik ? t->vurgu : t->pasif), 0);
		yazi_renk(g_wssh_btn_et, g_wssh.acik ? 0x0b1016 : t->sayfa_metin);
	}
	for (int i = 0; i < WSSH_MAX; i++) {
		lv_obj_set_style_bg_color(g_wssh_kart[i], lv_color_hex(t->panel), 0);
		lv_obj_set_style_border_width(g_wssh_kart[i], 2, 0);
		lv_obj_set_style_border_color(g_wssh_kart[i], lv_color_hex(t->panel_kenar), 0);
		if (i < g_wssh_n) {
			uint32_t bg = g_wssh_a[i].korumali ? t->pasif :
				      (g_wssh_sil_onay == i ? UYARI_RENK : t->panel_kenar);
			lv_obj_set_style_bg_color(g_wssh_sil[i], lv_color_hex(bg), 0);
			yazi_renk(g_wssh_sil_et[i], (g_wssh_sil_onay == i) ? 0x0b1016 : t->sayfa_metin);
		}
	}
}

static void wssh_yenile(void)
{
	char b[1024], m[128];

	if (wssh_komut("durum", NULL, b, sizeof(b)) == 0)
		wssh_durum_coz(b, &g_wssh);
	if (wssh_komut("anahtar-liste", NULL, b, sizeof(b)) == 0)
		g_wssh_n = wssh_anahtar_coz(b, g_wssh_a, WSSH_MAX);
	else
		g_wssh_n = 0;
	if (g_wssh_sil_onay >= g_wssh_n)
		g_wssh_sil_onay = -1;

	if (g_ay_wssh) {
		if (g_wssh.acik)
			snprintf(m, sizeof(m), "Açık · %s:%d · %d cihaz", g_wssh.ip, g_wssh.port, g_wssh_n);
		else
			snprintf(m, sizeof(m), "Kapalı · Yalnız USB");
		yazi_if(g_ay_wssh, m);
	}
	if (!g_pg_wssh)
		return;
	yazi_if(g_wssh_bas, g_wssh.acik ? "Kablosuz hata ayıklama: Açık" : "Kablosuz hata ayıklama: Kapalı");
	if (g_wssh.acik)
		snprintf(m, sizeof(m), "Yerel ağda anahtarlı SSH etkin (%s:%d)", g_wssh.ip, g_wssh.port);
	else
		snprintf(m, sizeof(m), "Wi-Fi SSH kapalı · Yalnız USB (172.16.42.1:%d)", g_wssh.port);
	yazi_if(g_wssh_alt, m);
	yazi_if(g_wssh_btn_et, g_wssh.acik ? "Kapat" : "Aç");
	snprintf(m, sizeof(m), "%s:%d", g_wssh.acik ? g_wssh.ip : "172.16.42.1", g_wssh.port);
	yazi_if(g_wssh_adr_v, m);
	snprintf(m, sizeof(m), "Eşli cihazlar (%d)", g_wssh_n);
	yazi_if(g_wssh_liste_bas, m);

	for (int i = 0; i < WSSH_MAX; i++) {
		if (i < g_wssh_n) {
			lv_obj_remove_flag(g_wssh_kart[i], LV_OBJ_FLAG_HIDDEN);
			yazi_if(g_wssh_ad[i], g_wssh_a[i].ad);
			snprintf(m, sizeof(m), "%s · %s", g_wssh_a[i].tip, g_wssh_a[i].fp);
			yazi_if(g_wssh_fp[i], m);
			if (g_wssh_a[i].korumali)
				yazi_if(g_wssh_sil_et[i], "Korumalı");
			else
				yazi_if(g_wssh_sil_et[i], g_wssh_sil_onay == i ? "Onayla" : "Sil");
		} else {
			lv_obj_add_flag(g_wssh_kart[i], LV_OBJ_FLAG_HIDDEN);
		}
	}
	if (g_wssh_n)
		lv_obj_add_flag(g_wssh_bos, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_remove_flag(g_wssh_bos, LV_OBJ_FLAG_HIDDEN);
	wssh_boya();
}

static void wssh_degis_cb(lv_event_t *e)
{
	char b[128];

	(void)e;
	if (!tap_ok())
		return;
	g_wssh_sil_onay = -1;
	if (wssh_komut(g_wssh.acik ? "kapa" : "ac", NULL, b, sizeof(b)) == 0) {
		wssh_yenile();
		toast_goster(g_wssh.acik ? "Kablosuz hata ayıklama açıldı" : "Kablosuz hata ayıklama kapatıldı");
	} else {
		toast_goster("SSH ayarı güncellenemedi");
	}
}

static void wssh_sil_cb(lv_event_t *e)
{
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	char idx_s[16], b[128];

	if (!tap_ok() || i < 0 || i >= g_wssh_n)
		return;
	if (g_wssh_a[i].korumali) {
		toast_goster("Ana kurtarma cihazı silinemez");
		return;
	}
	if (g_wssh_sil_onay != i) {
		g_wssh_sil_onay = i;
		g_wssh_sil_ms = mono_ms();
		wssh_yenile();
		toast_goster("Silmek için tekrar dokun");
		return;
	}
	g_wssh_sil_onay = -1;
	snprintf(idx_s, sizeof(idx_s), "%d", g_wssh_a[i].idx);
	if (wssh_komut("anahtar-sil", idx_s, b, sizeof(b)) == 0) {
		wssh_yenile();
		toast_goster("Eşli cihaz silindi");
	} else {
		wssh_yenile();
		toast_goster("Cihaz silinemedi");
	}
}

static void wssh_sayfa_kur(int W)
{
	lv_obj_t *k, *l;

	g_pg_wssh = sayfa_kap(g_scr, W, "Kablosuz hata ayıklama");

	g_wssh_k0 = k = mk_kart(g_pg_wssh, KENAR, 140, KART_W, 220);
	g_wssh_bas = mk_et(k, f_k40, 0, "Kablosuz hata ayıklama");
	lv_obj_set_pos(g_wssh_bas, 36, 28);
	g_wssh_alt = mk_et(k, f_28, 1, "");
	lv_label_set_long_mode(g_wssh_alt, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(g_wssh_alt, KART_W - 280);
	lv_obj_set_pos(g_wssh_alt, 36, 94);
	g_wssh_btn = mk_dugme(k, KART_W - 220, 56, 184, 108, wssh_degis_cb, 0);
	g_wssh_btn_et = etiket(g_wssh_btn, f_k40, 0, "Kapat");
	lv_obj_center(g_wssh_btn_et);

	g_wssh_k1 = k = mk_kart(g_pg_wssh, KENAR, 380, KART_W, 130);
	l = mk_et(k, f_28, 1, "SSH adresi (anahtarlı, parola kapalı)");
	lv_obj_set_pos(l, 36, 20);
	g_wssh_adr_v = mk_et(k, f_k40, 0, "-:2222");
	lv_obj_set_pos(g_wssh_adr_v, 36, 64);

	g_wssh_liste_bas = mk_et(g_pg_wssh, f_k40, 0, "Eşli cihazlar");
	lv_obj_set_pos(g_wssh_liste_bas, KENAR, 540);

	for (int i = 0; i < WSSH_MAX; i++) {
		g_wssh_kart[i] = kutu(g_pg_wssh, KART_W, 152, 0, 32);
		lv_obj_set_pos(g_wssh_kart[i], KENAR, 610 + i * 172);
		g_wssh_ad[i] = mk_et(g_wssh_kart[i], f_k40, 0, "");
		lv_label_set_long_mode(g_wssh_ad[i], LV_LABEL_LONG_DOT);
		lv_obj_set_width(g_wssh_ad[i], 650);
		lv_obj_set_pos(g_wssh_ad[i], 36, 24);
		g_wssh_fp[i] = mk_et(g_wssh_kart[i], f_28, 1, "");
		lv_label_set_long_mode(g_wssh_fp[i], LV_LABEL_LONG_DOT);
		lv_obj_set_width(g_wssh_fp[i], 650);
		lv_obj_set_pos(g_wssh_fp[i], 36, 86);
		g_wssh_sil[i] = mk_dugme(g_wssh_kart[i], KART_W - 224, 30, 192, 92, wssh_sil_cb, i);
		g_wssh_sil_et[i] = etiket(g_wssh_sil[i], f_32, 0, "Sil");
		lv_obj_center(g_wssh_sil_et[i]);
		lv_obj_add_flag(g_wssh_kart[i], LV_OBJ_FLAG_HIDDEN);
	}
	g_wssh_bos = mk_et(g_pg_wssh, f_k40, 1, "Eşli cihaz yok");
	lv_obj_align(g_wssh_bos, LV_ALIGN_TOP_MID, 0, 720);
}

/* ---------------------------------------------------------------- Kablosuz ekran (Sayfa 10, G144/G149/G158/G159) */
struct wdisp_durum {
	int etkin;
	char durum[24];
	char kaynak[64];
	char olcek[16];
	char mod[16];
	char uibc[16];
	char akicilik[16];
	char yanpanel[16];
	int w, h;
	int fps_coz, fps_ciz, dusen;
	int yenile, kalan;
};

static struct wdisp_durum g_wdisp;
static int g_wdisp_biz_actik;
static lv_obj_t *g_pg_wdisp, *g_wd_bas, *g_wd_alt, *g_wd_btn, *g_wd_btn_et;
static lv_obj_t *g_wd_kaynak, *g_wd_coz, *g_wd_fps, *g_wd_pen;
static lv_obj_t *g_wd_kart[9];
static lv_obj_t *g_wd_olcek[3], *g_wd_olcek_et[3];
static lv_obj_t *g_wd_mod[3], *g_wd_mod_et[3];
static lv_obj_t *g_wd_uibc[3], *g_wd_uibc_et[3];
static lv_obj_t *g_wd_akic[2], *g_wd_akic_et[2];
static lv_obj_t *g_wd_yp[2], *g_wd_yp_et[2];

static int wdisp_komut2(const char *ak, const char *arg, char *out, size_t max_out)
{
	const char *arac = yol("KK_WDISP_ARAC", "/usr/local/sbin/kk-kablosuz-ekran");
	int pfd[2];

	if (out && max_out)
		out[0] = '\0';
	if (access(arac, X_OK) != 0)
		return -1;
	if (pipe(pfd) != 0)
		return -1;
	pid_t pid = fork();
	if (pid < 0) {
		close(pfd[0]); close(pfd[1]);
		return -1;
	}
	if (pid == 0) {
		dup2(pfd[1], 1);
		int dn = open("/dev/null", O_RDWR);
		if (dn >= 0) { dup2(dn, 0); dup2(dn, 2); if (dn > 2) close(dn); }
		close(pfd[0]); close(pfd[1]);
		if (arg)
			execl(arac, "kk-kablosuz-ekran", ak, arg, (char *)NULL);
		else
			execl(arac, "kk-kablosuz-ekran", ak, (char *)NULL);
		_exit(127);
	}
	close(pfd[1]);
	size_t got = 0;
	struct pollfd pf = { .fd = pfd[0], .events = POLLIN };
	uint32_t bas = mono_ms();
	while (out && got + 1 < max_out && mono_ms() - bas < 3500u) {
		int pr = poll(&pf, 1, 200);
		if (pr <= 0) break;
		ssize_t r = read(pfd[0], out + got, max_out - 1 - got);
		if (r <= 0) break;
		got += (size_t)r;
	}
	if (out && max_out)
		out[got] = '\0';
	close(pfd[0]);
	int st = 0;
	for (int k = 0; k < 40; k++) {
		if (waitpid(pid, &st, WNOHANG) != 0)
			return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
		usleep(50000);
	}
	kill(pid, SIGKILL);
	waitpid(pid, &st, 0);
	return -1;
}

static int wdisp_komut(const char *ak, char *out, size_t max_out)
{
	return wdisp_komut2(ak, NULL, out, max_out);
}

static int wdisp_u32(const char *v, size_t vl)
{
	int x = 0;
	for (size_t i = 0; i < vl && v[i] >= '0' && v[i] <= '9'; i++)
		x = x * 10 + (v[i] - '0');
	return x;
}

static int wdisp_durum_coz(const char *s, struct wdisp_durum *d)
{
	const char *p = s;
	int ok = 0;

	memset(d, 0, sizeof(*d));
	snprintf(d->durum, sizeof(d->durum), "kapali");
	snprintf(d->kaynak, sizeof(d->kaynak), "-");
	snprintf(d->olcek, sizeof(d->olcek), "uzat");
	snprintf(d->mod, sizeof(d->mod), "hepsi");
	snprintf(d->uibc, sizeof(d->uibc), "dokun");
	snprintf(d->akicilik, sizeof(d->akicilik), "akici");
	snprintf(d->yanpanel, sizeof(d->yanpanel), "acik");
	if (!s)
		return 0;
	while (*p) {
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
		if (!*p) break;
		const char *eq = strchr(p, '=');
		const char *sp = p;
		while (*sp && *sp != ' ' && *sp != '\t' && *sp != '\r' && *sp != '\n') sp++;
		if (eq && eq < sp) {
			size_t kl = (size_t)(eq - p);
			const char *v = eq + 1;
			size_t vl = (size_t)(sp - v);
			if (kl == 5 && !strncmp(p, "etkin", 5)) { d->etkin = (vl > 0 && v[0] == '1') ? 1 : 0; ok = 1; }
			else if (kl == 5 && !strncmp(p, "durum", 5) && vl < sizeof(d->durum)) { memcpy(d->durum, v, vl); d->durum[vl] = '\0'; ok = 1; }
			else if (kl == 6 && !strncmp(p, "kaynak", 6) && vl < sizeof(d->kaynak)) {
				memcpy(d->kaynak, v, vl); d->kaynak[vl] = '\0';
				for (size_t i = 0; i < vl; i++) if (d->kaynak[i] == '_') d->kaynak[i] = ' ';
			} else if (kl == 1 && p[0] == 'w') d->w = wdisp_u32(v, vl);
			else if (kl == 1 && p[0] == 'h') d->h = wdisp_u32(v, vl);
			else if (kl == 7 && !strncmp(p, "fps_coz", 7)) d->fps_coz = wdisp_u32(v, vl);
			else if (kl == 7 && !strncmp(p, "fps_ciz", 7)) d->fps_ciz = wdisp_u32(v, vl);
			else if (kl == 5 && !strncmp(p, "dusen", 5)) d->dusen = wdisp_u32(v, vl);
			else if (kl == 6 && !strncmp(p, "yenile", 6)) d->yenile = wdisp_u32(v, vl);
			else if (kl == 5 && !strncmp(p, "kalan", 5)) d->kalan = wdisp_u32(v, vl);
			else if (kl == 5 && !strncmp(p, "olcek", 5) && vl < sizeof(d->olcek)) { memcpy(d->olcek, v, vl); d->olcek[vl] = '\0'; }
			else if (kl == 3 && !strncmp(p, "mod", 3) && vl < sizeof(d->mod)) { memcpy(d->mod, v, vl); d->mod[vl] = '\0'; }
			else if (kl == 4 && !strncmp(p, "uibc", 4) && vl < sizeof(d->uibc)) { memcpy(d->uibc, v, vl); d->uibc[vl] = '\0'; }
			else if (kl == 8 && !strncmp(p, "akicilik", 8) && vl < sizeof(d->akicilik)) { memcpy(d->akicilik, v, vl); d->akicilik[vl] = '\0'; }
			else if (kl == 8 && !strncmp(p, "yanpanel", 8) && vl < sizeof(d->yanpanel)) { memcpy(d->yanpanel, v, vl); d->yanpanel[vl] = '\0'; }
		}
		p = sp;
	}
	return ok;
}

static void wdisp_boya(void)
{
	const struct tema *t = &TM;
	static const char *const o_ad[3] = { "sigdir", "doldur", "uzat" };
	static const char *const m_ad[3] = { "720p60", "1080p30", "1080p60" };
	static const char *const u_ad[3] = { "dokun", "fare", "kapali" };
	static const char *const a_ad[2] = { "hizli", "akici" };
	static const char *const y_ad[2] = { "acik", "kapali" };

	if (!g_pg_wdisp)
		return;
	lv_obj_set_style_bg_color(g_pg_wdisp, lv_color_hex(t->zemin), 0);
	if (g_wd_btn) {
		lv_obj_set_style_bg_color(g_wd_btn, lv_color_hex(g_wdisp.etkin ? UYARI_RENK : t->vurgu), 0);
		yazi_renk(g_wd_btn_et, 0x0b1016);
	}
	for (int i = 0; i < 3; i++) {
		if (!g_wd_olcek[i]) continue;
		int sec = !strcmp(g_wdisp.olcek[0] ? g_wdisp.olcek : "uzat", o_ad[i]);
		lv_obj_set_style_bg_color(g_wd_olcek[i], lv_color_hex(sec ? t->vurgu : t->seg_kapali), 0);
		yazi_renk(g_wd_olcek_et[i], sec ? t->seg_acik_tx : t->sayfa_metin);
	}
	for (int i = 0; i < 3; i++) {
		if (!g_wd_mod[i]) continue;
		int sec = !strcmp(g_wdisp.mod[0] ? g_wdisp.mod : "720p60", m_ad[i]);
		lv_obj_set_style_bg_color(g_wd_mod[i], lv_color_hex(sec ? t->vurgu : t->seg_kapali), 0);
		yazi_renk(g_wd_mod_et[i], sec ? t->seg_acik_tx : t->sayfa_metin);
	}
	for (int i = 0; i < 3; i++) {
		if (!g_wd_uibc[i]) continue;
		int sec = !strcmp(g_wdisp.uibc[0] ? g_wdisp.uibc : "dokun", u_ad[i]);
		lv_obj_set_style_bg_color(g_wd_uibc[i], lv_color_hex(sec ? t->vurgu : t->seg_kapali), 0);
		yazi_renk(g_wd_uibc_et[i], sec ? t->seg_acik_tx : t->sayfa_metin);
	}
	for (int i = 0; i < 2; i++) {
		if (!g_wd_akic[i]) continue;
		int sec = !strcmp(g_wdisp.akicilik[0] ? g_wdisp.akicilik : "akici", a_ad[i]);
		lv_obj_set_style_bg_color(g_wd_akic[i], lv_color_hex(sec ? t->vurgu : t->seg_kapali), 0);
		yazi_renk(g_wd_akic_et[i], sec ? t->seg_acik_tx : t->sayfa_metin);
	}
	for (int i = 0; i < 2; i++) {
		if (!g_wd_yp[i]) continue;
		int sec = !strcmp(g_wdisp.yanpanel[0] ? g_wdisp.yanpanel : "acik", y_ad[i]);
		lv_obj_set_style_bg_color(g_wd_yp[i], lv_color_hex(sec ? t->vurgu : t->seg_kapali), 0);
		yazi_renk(g_wd_yp_et[i], sec ? t->seg_acik_tx : t->sayfa_metin);
	}
}

static void wdisp_kart_guncelle(void)
{
	char b[96];

	if (!g_kart[0].alt)
		return;
	if (!g_wdisp.etkin) {
		yazi_if(g_kart[0].alt, "Kapalı");
	} else if (!strcmp(g_wdisp.durum, "akis") || !strcmp(g_wdisp.durum, "arkaplan")) {
		if (g_wdisp.kaynak[0] && strcmp(g_wdisp.kaynak, "-") != 0)
			snprintf(b, sizeof(b), "Bağlı: %.48s", g_wdisp.kaynak);
		else
			snprintf(b, sizeof(b), "Bağlı");
		yazi_if(g_kart[0].alt, b);
	} else {
		yazi_if(g_kart[0].alt, "Dinliyor");
	}
}

static void wdisp_yenile(void)
{
	char b[512], m[128];

	if (wdisp_komut("durum", b, sizeof(b)) == 0)
		wdisp_durum_coz(b, &g_wdisp);
	wdisp_kart_guncelle();
	if (!g_pg_wdisp)
		return;
	if (!g_wdisp.etkin) {
		yazi_if(g_wd_bas, "Kablosuz ekran: Kapalı");
		yazi_if(g_wd_alt, "Başlat'a basınca P2P dinleme (dinle=1) ve E3 açılır.");
		yazi_if(g_wd_btn_et, "Başlat");
	} else if (!strcmp(g_wdisp.durum, "akis") || !strcmp(g_wdisp.durum, "arkaplan")) {
		yazi_if(g_wd_bas, !strcmp(g_wdisp.durum, "arkaplan") ? "Arka planda bağlı" : "Akış etkin");
		yazi_if(g_wd_alt, "Görüntü E3'te; yayın bitince ekran kabuğa döner.");
		yazi_if(g_wd_btn_et, "Durdur");
	} else if (!strcmp(g_wdisp.durum, "baglandi")) {
		yazi_if(g_wd_bas, "Kaynak bağlandı");
		yazi_if(g_wd_alt, "RTSP el sıkışması kuruluyor…");
		yazi_if(g_wd_btn_et, "Durdur");
	} else {
		yazi_if(g_wd_bas, "Dinleniyor · Win+K → Kara Kutu");
		yazi_if(g_wd_alt, "Kart açıkken dinleme penceresi 10 dk'da bir yenilenir.");
		yazi_if(g_wd_btn_et, "Durdur");
	}
	yazi_if(g_wd_kaynak, (g_wdisp.kaynak[0] && strcmp(g_wdisp.kaynak, "-") != 0) ? g_wdisp.kaynak : "Bekleniyor…");
	if (g_wdisp.w > 0 && g_wdisp.h > 0)
		snprintf(m, sizeof(m), "%d × %d (%s)", g_wdisp.w, g_wdisp.h, g_wdisp.mod[0] ? g_wdisp.mod : "720p60");
	else if (!strcmp(g_wdisp.mod, "1080p60"))
		snprintf(m, sizeof(m), "1920 × 1080p60 (hedef)");
	else
		snprintf(m, sizeof(m), "%s (hedef)", !strcmp(g_wdisp.mod, "1080p30") ? "1920 × 1080p30" : "1280 × 720p60");
	yazi_if(g_wd_coz, m);
	if (g_wdisp.fps_coz > 0 || g_wdisp.fps_ciz > 0)
		snprintf(m, sizeof(m), "%d çizilen / %d çözülen fps", g_wdisp.fps_ciz, g_wdisp.fps_coz);
	else
		snprintf(m, sizeof(m), "—");
	yazi_if(g_wd_fps, m);
	if (g_wdisp.etkin)
		snprintf(m, sizeof(m), "Pencere #%d · Kalan %02d:%02d (oto yenileme)",
			 g_wdisp.yenile ? g_wdisp.yenile : 1, g_wdisp.kalan / 60, g_wdisp.kalan % 60);
	else
		snprintf(m, sizeof(m), "Kapalı (dinle=0)");
	yazi_if(g_wd_pen, m);
	wdisp_boya();
}

static void wdisp_durdur_simdi(void)
{
	char b[128];

	if (!g_wdisp_biz_actik && !g_wdisp.etkin)
		return;
	g_wdisp_biz_actik = 0;
	(void)wdisp_komut("durdur", b, sizeof(b));
	wdisp_yenile();
}

static void wdisp_baslat_simdi(void)
{
	char b[128];

	if (wdisp_komut("baslat", b, sizeof(b)) == 0) {
		g_wdisp_biz_actik = 1;
		wdisp_yenile();
	} else {
		toast_goster("Kablosuz ekran başlatılamadı");
	}
}

static void wdisp_btn_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok())
		return;
	if (g_wdisp.etkin) {
		wdisp_durdur_simdi();
		toast_goster("Kablosuz ekran durduruldu (dinle=0)");
	} else {
		wdisp_baslat_simdi();
		toast_goster("Kablosuz ekran dinlemeye başladı");
	}
}

static void wdisp_olcek_cb(lv_event_t *e)
{
	static const char *const ad[3] = { "sigdir", "doldur", "uzat" };
	static const char *const tr[3] = { "Sığdır", "Doldur", "Uzat" };
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	char b[64];

	if (!tap_ok() || i < 0 || i >= 3)
		return;
	if (wdisp_komut2("olcek", ad[i], b, sizeof(b)) == 0) {
		snprintf(g_wdisp.olcek, sizeof(g_wdisp.olcek), "%s", ad[i]);
		wdisp_boya();
		snprintf(b, sizeof(b), "Ölçek: %s", tr[i]);
		toast_goster(b);
	}
}

static void wdisp_uibc_cb(lv_event_t *e)
{
	static const char *const ad[3] = { "dokun", "fare", "kapali" };
	static const char *const tr[3] = { "Dokunmatik (HIDC)", "Fare (HIDC)", "Kapalı" };
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	char b[64];

	if (!tap_ok() || i < 0 || i >= 3)
		return;
	if (wdisp_komut2("uibc", ad[i], b, sizeof(b)) == 0) {
		snprintf(g_wdisp.uibc, sizeof(g_wdisp.uibc), "%s", ad[i]);
		wdisp_boya();
		snprintf(b, sizeof(b), "Dokunma (UIBC): %s", tr[i]);
		toast_goster(b);
	}
}

static void wdisp_akic_cb(lv_event_t *e)
{
	static const char *const ad[2] = { "hizli", "akici" };
	static const char *const tr[2] = { "Hızlı", "Akıcı (tamponlu)" };
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	char b[64];

	if (!tap_ok() || i < 0 || i >= 2)
		return;
	if (wdisp_komut2("akicilik", ad[i], b, sizeof(b)) == 0) {
		snprintf(g_wdisp.akicilik, sizeof(g_wdisp.akicilik), "%s", ad[i]);
		wdisp_boya();
		snprintf(b, sizeof(b), "Akıcılık: %s", tr[i]);
		toast_goster(b);
	}
}

static void wdisp_yp_cb(lv_event_t *e)
{
	static const char *const ad[2] = { "acik", "kapali" };
	static const char *const tr[2] = { "Açık", "Kapalı" };
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	char b[64];

	if (!tap_ok() || i < 0 || i >= 2)
		return;
	if (wdisp_komut2("yanpanel", ad[i], b, sizeof(b)) == 0) {
		snprintf(g_wdisp.yanpanel, sizeof(g_wdisp.yanpanel), "%s", ad[i]);
		wdisp_boya();
		snprintf(b, sizeof(b), "Yan paneller: %s", tr[i]);
		toast_goster(b);
	}
}

static void wdisp_mod_cb(lv_event_t *e)
{
	static const char *const ad[3] = { "720p60", "1080p30", "1080p60" };
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	char b[64];

	if (!tap_ok() || i < 0 || i >= 3)
		return;
	if (wdisp_komut2("mod", ad[i], b, sizeof(b)) == 0) {
		snprintf(g_wdisp.mod, sizeof(g_wdisp.mod), "%s", ad[i]);
		wdisp_yenile();
		snprintf(b, sizeof(b), "Kip: %s", ad[i]);
		toast_goster(b);
	}
}

static void wdisp_sayfa_kur(int W)
{
	static const char *const o_tr[3] = { "Sığdır", "Doldur", "Uzat" };
	static const char *const m_tr[3] = { "720p60", "1080p30", "1080p60" };
	static const char *const u_tr[3] = { "Dokunmatik", "Fare", "Kapalı" };
	static const char *const a_tr[2] = { "Hızlı", "Akıcı" };
	static const char *const y_tr[2] = { "Açık", "Kapalı" };
	lv_obj_t *k, *l;

	g_pg_wdisp = sayfa_kap(g_scr, W, "Kablosuz ekran");

	g_wd_kart[0] = k = mk_kart(g_pg_wdisp, KENAR, 140, KART_W, 240);
	g_wd_bas = mk_et(k, f_k40, 0, "Kablosuz ekran");
	lv_label_set_long_mode(g_wd_bas, LV_LABEL_LONG_DOT);
	lv_obj_set_width(g_wd_bas, KART_W - 260);
	lv_obj_set_pos(g_wd_bas, 36, 28);
	g_wd_alt = mk_et(k, f_28, 1, "");
	lv_label_set_long_mode(g_wd_alt, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(g_wd_alt, KART_W - 280);
	lv_obj_set_pos(g_wd_alt, 36, 94);
	g_wd_btn = mk_dugme(k, KART_W - 220, 66, 184, 108, wdisp_btn_cb, 0);
	g_wd_btn_et = etiket(g_wd_btn, f_k40, 0, "Başlat");
	lv_obj_center(g_wd_btn_et);

	g_wd_kart[1] = k = mk_kart(g_pg_wdisp, KENAR, 404, KART_W, 136);
	l = mk_et(k, f_28, 1, "Kaynak");
	lv_obj_set_pos(l, 36, 18);
	g_wd_kaynak = mk_et(k, f_k40, 0, "Bekleniyor…");
	lv_label_set_long_mode(g_wd_kaynak, LV_LABEL_LONG_DOT);
	lv_obj_set_width(g_wd_kaynak, KART_W - 72);
	lv_obj_set_pos(g_wd_kaynak, 36, 62);

	g_wd_kart[2] = k = mk_kart(g_pg_wdisp, KENAR, 560, KART_W, 136);
	l = mk_et(k, f_28, 1, "Çözünürlük ve kare hızı");
	lv_obj_set_pos(l, 36, 18);
	g_wd_coz = mk_et(k, f_k30, 0, "1280 × 720p60 (hedef)");
	lv_obj_set_pos(g_wd_coz, 36, 62);
	g_wd_fps = mk_et(k, f_30, 1, "—");
	lv_obj_align(g_wd_fps, LV_ALIGN_RIGHT_MID, -36, 14);

	g_wd_kart[3] = k = mk_kart(g_pg_wdisp, KENAR, 716, KART_W, 136);
	l = mk_et(k, f_28, 1, "Dinleme penceresi");
	lv_obj_set_pos(l, 36, 18);
	g_wd_pen = mk_et(k, f_32, 0, "Kapalı (dinle=0)");
	lv_label_set_long_mode(g_wd_pen, LV_LABEL_LONG_DOT);
	lv_obj_set_width(g_wd_pen, KART_W - 72);
	lv_obj_set_pos(g_wd_pen, 36, 66);

	/* G158-A4: Goruntu olcegi (Sigdir / Doldur / Uzat) */
	g_wd_kart[4] = k = mk_kart(g_pg_wdisp, KENAR, 876, KART_W, 200);
	l = mk_et(k, f_28, 1, "Görüntü ölçeği");
	lv_obj_set_pos(l, 36, 22);
	for (int i = 0; i < 3; i++) {
		g_wd_olcek[i] = mk_dugme(k, 36 + i * 304, 78, 288, 92, wdisp_olcek_cb, i);
		g_wd_olcek_et[i] = etiket(g_wd_olcek[i], f_k30, 0, o_tr[i]);
		lv_obj_center(g_wd_olcek_et[i]);
	}

	/* G162-B: Dokunma (UIBC: Dokunmatik / Fare / Kapali) */
	g_wd_kart[5] = k = mk_kart(g_pg_wdisp, KENAR, 1100, KART_W, 190);
	l = mk_et(k, f_28, 1, "Dokunma (UIBC)");
	lv_obj_set_pos(l, 36, 20);
	for (int i = 0; i < 3; i++) {
		g_wd_uibc[i] = mk_dugme(k, 36 + i * 304, 72, 288, 88, wdisp_uibc_cb, i);
		g_wd_uibc_et[i] = etiket(g_wd_uibc[i], f_k30, 0, u_tr[i]);
		lv_obj_center(g_wd_uibc_et[i]);
	}

	/* G159-B3: Akicilik (Hizli / Akici) */
	g_wd_kart[6] = k = mk_kart(g_pg_wdisp, KENAR, 1310, KART_W, 190);
	l = mk_et(k, f_28, 1, "Akıcılık");
	lv_obj_set_pos(l, 36, 20);
	for (int i = 0; i < 2; i++) {
		g_wd_akic[i] = mk_dugme(k, 36 + i * 456, 72, 440, 88, wdisp_akic_cb, i);
		g_wd_akic_et[i] = etiket(g_wd_akic[i], f_k30, 0, a_tr[i]);
		lv_obj_center(g_wd_akic_et[i]);
	}

	/* G159-D: Yan paneller (Sigdir kipinde) */
	g_wd_kart[7] = k = mk_kart(g_pg_wdisp, KENAR, 1520, KART_W, 190);
	l = mk_et(k, f_28, 1, "Yan paneller (Sığdır kipinde)");
	lv_obj_set_pos(l, 36, 20);
	for (int i = 0; i < 2; i++) {
		g_wd_yp[i] = mk_dugme(k, 36 + i * 456, 72, 440, 88, wdisp_yp_cb, i);
		g_wd_yp_et[i] = etiket(g_wd_yp[i], f_k30, 0, y_tr[i]);
		lv_obj_center(g_wd_yp_et[i]);
	}

	/* G149/G163-D: Akis kipi (720p60 / 1080p30 / 1080p60) */
	g_wd_kart[8] = k = mk_kart(g_pg_wdisp, KENAR, 1730, KART_W, 190);
	l = mk_et(k, f_28, 1, "Akış kipi");
	lv_obj_set_pos(l, 36, 20);
	for (int i = 0; i < 3; i++) {
		g_wd_mod[i] = mk_dugme(k, 36 + i * 304, 72, 288, 88, wdisp_mod_cb, i);
		g_wd_mod_et[i] = etiket(g_wd_mod[i], f_k30, 0, m_tr[i]);
		lv_obj_center(g_wd_mod_et[i]);
	}
}

/* ---------------------------------------------------------------- Bluetooth (Sayfa 11 + Hizli Panel, G160-B) */
#define BT_CIHAZ_MAX 10

struct bt_durum {
	int etkin;
	int hci0;
	int rfkill;
	int cihaz_say;
	char cihaz[BT_CIHAZ_MAX][64];
};

static struct bt_durum g_bt;
static pid_t g_bt_pid = -1;
static int g_bt_islem_tip;	/* 0=yok, 1=ac, 2=kapat, 3=tara */
static uint32_t g_bt_islem_ms;
static lv_obj_t *g_bt_btn, *g_bt_btn_et;
static lv_obj_t *g_pg_bt, *g_bt_bas, *g_bt_alt, *g_bt_ac_btn, *g_bt_ac_et;
static lv_obj_t *g_bt_tara_btn, *g_bt_tara_et, *g_bt_bos;
static lv_obj_t *g_bt_kart[BT_CIHAZ_MAX], *g_bt_kart_et[BT_CIHAZ_MAX];

static int bt_hex_mi(char c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

/* Kural 22: herhangi bir XX:XX:XX:XX:XX:XX veya XX-XX-XX-XX-XX-XX MAC deseni ekrana ve belleğe girmez */
static int bt_ad_temizle(const char *in, char *out, size_t max_out)
{
	size_t i = 0, o = 0;
	if (!in || !out || max_out < 2)
		return 0;
	while (in[i] == ' ' || in[i] == '\t') i++;
	while (in[i] && in[i] != '\n' && in[i] != '\r' && o + 1 < max_out) {
		/* 17 karakterlik MAC deseni tespit edilirse atla */
		if (bt_hex_mi(in[i]) && bt_hex_mi(in[i + 1]) &&
		    (in[i + 2] == ':' || in[i + 2] == '-') &&
		    bt_hex_mi(in[i + 3]) && bt_hex_mi(in[i + 4]) &&
		    in[i + 5] == in[i + 2] &&
		    bt_hex_mi(in[i + 6]) && bt_hex_mi(in[i + 7]) &&
		    in[i + 8] == in[i + 2] &&
		    bt_hex_mi(in[i + 9]) && bt_hex_mi(in[i + 10]) &&
		    in[i + 11] == in[i + 2] &&
		    bt_hex_mi(in[i + 12]) && bt_hex_mi(in[i + 13]) &&
		    in[i + 14] == in[i + 2] &&
		    bt_hex_mi(in[i + 15]) && bt_hex_mi(in[i + 16])) {
			i += 17;
			continue;
		}
		unsigned char c = (unsigned char)in[i++];
		if (c < 0x20u || c == 0x7fu)
			continue;
		out[o++] = (char)c;
	}
	while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == '\t' || out[o - 1] == '-' || out[o - 1] == ':'))
		o--;
	out[o] = '\0';
	return o > 0 ? 1 : 0;
}

static void bt_durum_coz(const char *metin, struct bt_durum *d)
{
	char v[32];

	if (!d) return;
	if (alan_al(metin, "etkin", v, sizeof(v)))
		d->etkin = (v[0] == '1');
	if (alan_al(metin, "hci0", v, sizeof(v)))
		d->hci0 = (v[0] == '1');
	if (alan_al(metin, "rfkill_engel", v, sizeof(v)))
		d->rfkill = (v[0] == '1');
}

static void bt_liste_coz(const char *metin, struct bt_durum *d)
{
	const char *p = metin;

	if (!d) return;
	d->cihaz_say = 0;
	if (!p) return;
	while (*p && d->cihaz_say < BT_CIHAZ_MAX) {
		const char *nl = strchr(p, '\n');
		size_t ln = nl ? (size_t)(nl - p) : strlen(p);
		if (ln > 3 && !strncmp(p, "AD|", 3)) {
			char ham[96], temiz[64];
			size_t cp = ln - 3;
			if (cp >= sizeof(ham)) cp = sizeof(ham) - 1;
			memcpy(ham, p + 3, cp);
			ham[cp] = '\0';
			if (bt_ad_temizle(ham, temiz, sizeof(temiz))) {
				int var = 0;
				for (int j = 0; j < d->cihaz_say; j++)
					if (!strcmp(d->cihaz[j], temiz)) { var = 1; break; }
				if (!var) {
					snprintf(d->cihaz[d->cihaz_say], sizeof(d->cihaz[0]), "%s", temiz);
					d->cihaz_say++;
				}
			}
		}
		if (!nl) break;
		p = nl + 1;
	}
}

static void bt_boya(void)
{
	const struct tema *t = &TM;
	int aktif = g_bt.etkin || g_bt.hci0;

	if (g_bt_btn) {
		lv_obj_set_style_bg_color(g_bt_btn, lv_color_hex(aktif ? t->vurgu : t->seg_kapali), 0);
		yazi_renk(g_bt_btn_et, aktif ? t->seg_acik_tx : t->sayfa_metin);
	}
	if (!g_pg_bt)
		return;
	lv_obj_set_style_bg_color(g_pg_bt, lv_color_hex(t->zemin), 0);
	if (g_bt_ac_btn) {
		lv_obj_set_style_bg_color(g_bt_ac_btn, lv_color_hex(aktif ? UYARI_RENK : t->vurgu), 0);
		yazi_renk(g_bt_ac_et, 0x0b1016);
	}
	if (g_bt_tara_btn) {
		int tara_izin = aktif && g_bt_islem_tip == 0;
		lv_obj_set_style_bg_color(g_bt_tara_btn, lv_color_hex(tara_izin ? t->vurgu : t->seg_kapali), 0);
		yazi_renk(g_bt_tara_et, tara_izin ? t->seg_acik_tx : t->sayfa_alt);
	}
}

static void bt_ui_guncelle(void)
{
	int aktif = g_bt.etkin || g_bt.hci0;
	char m[96];

	if (g_bt_btn_et) {
		if (g_bt_islem_tip == 1)
			yazi_if(g_bt_btn_et, "Bluetooth: açılıyor…");
		else if (g_bt_islem_tip == 2)
			yazi_if(g_bt_btn_et, "Bluetooth: kapanıyor…");
		else
			yazi_if(g_bt_btn_et, aktif ? "Bluetooth: Açık" : "Bluetooth: Kapalı");
	}
	if (g_ay_bt) {
		if (g_bt_islem_tip == 1)
			yazi_if(g_ay_bt, "Açılıyor…");
		else if (g_bt_islem_tip == 2)
			yazi_if(g_ay_bt, "Kapanıyor…");
		else if (aktif && g_bt.cihaz_say > 0) {
			snprintf(m, sizeof(m), "Açık · %d cihaz", g_bt.cihaz_say);
			yazi_if(g_ay_bt, m);
		} else {
			yazi_if(g_ay_bt, aktif ? "Açık" : "Kapalı");
		}
	}
	if (!g_pg_bt) {
		bt_boya();
		return;
	}
	if (g_bt_islem_tip == 1)
		yazi_if(g_bt_bas, "Bluetooth açılıyor…");
	else if (g_bt_islem_tip == 2)
		yazi_if(g_bt_bas, "Bluetooth kapanıyor…");
	else
		yazi_if(g_bt_bas, aktif ? "Bluetooth: Açık" : "Bluetooth: Kapalı");
	yazi_if(g_bt_alt, aktif ? "Yalnız tarama etkin · eşleştirme sonraki aşama"
				: "Varsayılan kapalı · açık bırakılırsa açılışta korunur");
	yazi_if(g_bt_ac_et, aktif ? "Kapat" : "Aç");
	yazi_if(g_bt_tara_et, g_bt_islem_tip == 3 ? "Taranıyor…" : "Tara");
	for (int i = 0; i < BT_CIHAZ_MAX; i++) {
		if (!g_bt_kart[i]) continue;
		if (aktif && i < g_bt.cihaz_say) {
			yazi_if(g_bt_kart_et[i], g_bt.cihaz[i]);
			lv_obj_remove_flag(g_bt_kart[i], LV_OBJ_FLAG_HIDDEN);
		} else {
			lv_obj_add_flag(g_bt_kart[i], LV_OBJ_FLAG_HIDDEN);
		}
	}
	if (g_bt_bos) {
		if (!aktif) {
			yazi_if(g_bt_bos, "Taramak için Bluetooth'u açın");
			lv_obj_remove_flag(g_bt_bos, LV_OBJ_FLAG_HIDDEN);
		} else if (g_bt.cihaz_say == 0) {
			yazi_if(g_bt_bos, g_bt_islem_tip == 3 ? "Çevre taranıyor…" : "Çevrede cihaz bulunamadı");
			lv_obj_remove_flag(g_bt_bos, LV_OBJ_FLAG_HIDDEN);
		} else {
			lv_obj_add_flag(g_bt_bos, LV_OBJ_FLAG_HIDDEN);
		}
	}
	bt_boya();
}

static void bt_yenile(void)
{
	char b[512];

	/* G186-D1: LVGL dongusunde senkron bt_komut_sync (2,4 sn blok) yerine 0 ms sysfs/dosya okumasi */
	g_bt.hci0 = (access("/sys/class/bluetooth/hci0", F_OK) == 0) ? 1 : 0;
	if (oku("/run/kk-bt/durum", b, sizeof(b)) > 0)
		bt_durum_coz(b, &g_bt);
	else
		g_bt.etkin = g_bt.hci0;
	if (g_bt.etkin || g_bt.hci0) {
		char l[1024];
		if (oku("/run/kk-bt/liste", l, sizeof(l)) > 0)
			bt_liste_coz(l, &g_bt);
	} else {
		g_bt.cihaz_say = 0;
	}
	bt_ui_guncelle();
}

static void bt_islem_baslat(int tip, const char *ak, const char *arg)
{
	const char *arac = yol("KK_BT_ARAC", "/usr/local/sbin/kk-bt-yonet");

	if (g_bt_pid > 0) {
		toast_goster("Bluetooth işlemi sürüyor");
		return;
	}
	if (access(arac, X_OK) != 0) {
		toast_goster("Bluetooth aracı yok");
		return;
	}
	pid_t pid = fork();
	if (pid < 0)
		return;
	if (pid == 0) {
		int dn = open("/dev/null", O_RDWR);
		if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
		if (arg)
			execl(arac, "kk-bt-yonet", ak, arg, (char *)NULL);
		else
			execl(arac, "kk-bt-yonet", ak, (char *)NULL);
		_exit(127);
	}
	g_bt_pid = pid;
	g_bt_islem_tip = tip;
	g_bt_islem_ms = mono_ms();
	bt_ui_guncelle();
}

static void bt_toplama(void)
{
	int st = 0;
	if (g_bt_pid <= 0)
		return;
	if (waitpid(g_bt_pid, &st, WNOHANG) > 0) {
		int tip = g_bt_islem_tip;
		int ok = (WIFEXITED(st) && WEXITSTATUS(st) == 0);
		g_bt_pid = -1;
		g_bt_islem_tip = 0;
		bt_yenile();
		if (tip == 1)
			toast_goster(ok ? "Bluetooth açıldı" : "Bluetooth açılamadı");
		else if (tip == 2)
			toast_goster(ok ? "Bluetooth kapatıldı" : "Bluetooth kapatılamadı");
		else if (tip == 3)
			toast_goster(ok ? "Bluetooth taraması bitti" : "Tarama tamamlanamadı");
		return;
	}
	if (mono_ms() - g_bt_islem_ms > 20000u) {
		kill(g_bt_pid, SIGTERM);
		waitpid(g_bt_pid, &st, WNOHANG);
		g_bt_pid = -1;
		g_bt_islem_tip = 0;
		bt_yenile();
		toast_goster("Bluetooth zaman aşımı");
	}
}

static void bt_degistir_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok())
		return;
	if (g_bt.etkin || g_bt.hci0)
		bt_islem_baslat(2, "kapat", NULL);
	else
		bt_islem_baslat(1, "ac", NULL);
}

static void bt_tara_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok())
		return;
	if (!g_bt.etkin && !g_bt.hci0) {
		toast_goster("Önce Bluetooth'u açın");
		return;
	}
	bt_islem_baslat(3, "tara", "6");
}

static void bt_sayfa_kur(int W)
{
	lv_obj_t *k, *l;

	g_pg_bt = sayfa_kap(g_scr, W, "Bluetooth");

	g_bt_k0 = k = mk_kart(g_pg_bt, KENAR, 140, KART_W, 220);
	g_bt_bas = mk_et(k, f_k40, 0, "Bluetooth: Kapalı");
	lv_obj_set_pos(g_bt_bas, 36, 28);
	g_bt_alt = mk_et(k, f_28, 1, "Varsayılan kapalı · açık bırakılırsa açılışta korunur");
	lv_label_set_long_mode(g_bt_alt, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(g_bt_alt, KART_W - 280);
	lv_obj_set_pos(g_bt_alt, 36, 94);
	g_bt_ac_btn = mk_dugme(k, KART_W - 220, 62, 188, 96, bt_degistir_cb, 0);
	g_bt_ac_et = etiket(g_bt_ac_btn, f_k30, 0x0b1016, "Aç");
	lv_obj_center(g_bt_ac_et);

	g_bt_k1 = k = mk_kart(g_pg_bt, KENAR, 380, KART_W, 120);
	l = mk_et(k, f_k40, 0, "Çevredeki cihazlar");
	lv_obj_align(l, LV_ALIGN_LEFT_MID, 36, 0);
	g_bt_tara_btn = mk_dugme(k, KART_W - 220, 18, 188, 84, bt_tara_cb, 0);
	g_bt_tara_et = etiket(g_bt_tara_btn, f_k30, 0, "Tara");
	lv_obj_center(g_bt_tara_et);

	for (int i = 0; i < BT_CIHAZ_MAX; i++) {
		g_bt_kart[i] = mk_kart(g_pg_bt, KENAR, 520 + i * 116, KART_W, 100);
		g_bt_kart_et[i] = mk_et(g_bt_kart[i], f_k30, 0, "");
		lv_label_set_long_mode(g_bt_kart_et[i], LV_LABEL_LONG_DOT);
		lv_obj_set_width(g_bt_kart_et[i], KART_W - 72);
		lv_obj_align(g_bt_kart_et[i], LV_ALIGN_LEFT_MID, 36, 0);
		lv_obj_add_flag(g_bt_kart[i], LV_OBJ_FLAG_HIDDEN);
	}
	g_bt_bos = mk_et(g_pg_bt, f_32, 1, "Taramak için Bluetooth'u açın");
	lv_obj_set_pos(g_bt_bos, KENAR + 16, 544);
}

/* ---------------------------------------------------------------- G177-B: Araclar v3 (sayfa 12) */
#define ARAC_KUTU_N	5	/* 0=HID Betik, 1=Cevre Tarama, 2=Ag Araclari, 3=USB Host, 4=NFC */
#define ARAC_HID_MAX	8
#define ARAC_SAT_MAX	12
#define ARAC_ROZET_MAX	4
#define ARAC_MOD_BTN_N	6

struct ar_sat_veri {
	char bas[72];		/* ana ad / dosya / makine / paket */
	char alt[96];		/* alt aciklama / IP / bant / detay */
	char ek_id[64];		/* secim kimligi: SSID / BLE kisa ID / cihaz IP */
	int sinyal;		/* 0=yok, 1..4 kademe sinyal cubugu */
	int kilit;		/* 0=yok, 1=sifreli kilit simgesi */
	int rozet_n;		/* port veya uyari rozeti sayisi */
	char rozet[ARAC_ROZET_MAX][28];
	int rozet_ok[ARAC_ROZET_MAX];	/* 1=acik(yesil), 2=uyari/port_kapali(sari), 0=ulasim_yok(kirmizi), 4=agda_yok(gri) */
};

struct nfc_son_bilgi {
	int gecerli;
	char tip[16];
	char tek[24];
	char aile[48];
	char uid_hex[32];	/* Ekranda yalniz g_nfc_uid_goster && !g_goruntu_modu iken gosterilir */
	int uid_len;
	char atqa[12];
	char sak[8];
	int bellek_b;
	char kilit[48];
	int imza_var;
	char ats[40];
	char ndef_tip[24];
	char ndef_metin[96];
	char ozet_ek[96];
	int banka_veya_ulasim;
};

static lv_obj_t *g_pg_arac;
static lv_obj_t *g_ar_ana_kap;
static lv_obj_t *g_ar_kutu[ARAC_KUTU_N], *g_ar_kutu_chip[ARAC_KUTU_N], *g_ar_kutu_sym[ARAC_KUTU_N];
static lv_obj_t *g_ar_kutu_ad[ARAC_KUTU_N], *g_ar_kutu_dur[ARAC_KUTU_N];

static lv_obj_t *g_ar_det_kap, *g_ar_sol_kap, *g_ar_son_kap;
static lv_obj_t *g_ar_bilgi_btn, *g_ar_bilgi_btn_et, *g_ar_bilgi_kap, *g_ar_bilgi_bas, *g_ar_bilgi_met, *g_ar_bilgi_kapa, *g_ar_bilgi_kapa_et;
static lv_obj_t *g_ar_mod_kap, *g_ar_mod_bas, *g_ar_mod_scroll, *g_ar_mod_met, *g_ar_mod_buyuk, *g_ar_mod_kapa, *g_ar_mod_kapa_et;
static lv_obj_t *g_ar_mod_btn[ARAC_MOD_BTN_N], *g_ar_mod_btn_et[ARAC_MOD_BTN_N];
/* G183 E.4/E.5 + G186 D.1/D.3: Arka plan non-blocking Ag / Wi-Fi / Bluetooth taramasi */
static pid_t g_ag_pid = -1;
static int g_ag_fd = -1;
static int g_ag_tip;		/* 0=yok, 1=ag-cihazlar, 2=ag-kontrol, 3=ag-internet, 4=ble-tara, 5=wifi-kesif, 6=ag-hiz */
static uint32_t g_ag_bas_ms;
static struct ar_sat_veri g_ar_ble_adli[ARAC_SAT_MAX];
static int g_ar_ble_adli_n;
static struct ar_sat_veri g_ar_ble_adsiz[ARAC_SAT_MAX];
static int g_ar_ble_adsiz_n;
static int g_ar_ble_adsiz_acik;
static int g_ar_wf_top_n, g_ar_wf_bos24 = 6, g_ar_wf_bos5 = 36, g_ar_wf_uyari;
static char g_ar_wf_bagli[192] = "Bağlı Wi-Fi bilgisi yok";
static char g_ar_wf_kan24[96] = "1:0, 6:0, 11:0";
static lv_timer_t *g_ag_t;
static char g_ag_buf[4096];
static size_t g_ag_blen;
static lv_obj_t *g_ar_durum_et, *g_ar_ipucu_et;
static lv_obj_t *g_ar_sw_kap, *g_ar_sw_ad, *g_ar_sw_alt, *g_ar_sw_btn, *g_ar_sw_btn_et;
static lv_obj_t *g_ar_seg_kap, *g_ar_seg_btn[2], *g_ar_seg_et[2];
static lv_obj_t *g_ar_ana_btn, *g_ar_ana_btn_et;
static lv_obj_t *g_ar_ik_btn[2], *g_ar_ik_et[2];
static lv_obj_t *g_ar_oniz_kart, *g_ar_oniz_et;
static lv_obj_t *g_ar_nfc_son_kart, *g_ar_nfc_son_bas, *g_ar_nfc_son_alt;
static lv_obj_t *g_ar_bos_kart, *g_ar_bos_sym, *g_ar_bos_bas, *g_ar_bos_alt;
static lv_obj_t *g_ar_sat[ARAC_SAT_MAX], *g_ar_sat_bas[ARAC_SAT_MAX], *g_ar_sat_alt[ARAC_SAT_MAX];
static lv_obj_t *g_ar_sat_bar[ARAC_SAT_MAX], *g_ar_sat_kilit[ARAC_SAT_MAX];
static lv_obj_t *g_ar_sat_roz[ARAC_SAT_MAX][ARAC_ROZET_MAX], *g_ar_sat_roz_et[ARAC_SAT_MAX][ARAC_ROZET_MAX];

static int g_ar_gorunum;	/* 0=Ana sayfa (5 kutucuk), 1=Arac detay sayfasi */
static int g_ar_sek;		/* 0=HID, 1=Cevre Tarama, 2=Ag, 3=USB Host, 4=NFC */
static int g_ar_cevre_alt;	/* 0=Wi-Fi, 1=Bluetooth */
static int g_ar_bilgi_acik;	/* ⓘ teknik bilgi penceresi */
static int g_ar_mod;		/* 0=kapali, 1=Wi-Fi kanal/ayrinti, 2=Bulucu, 3=Ag cihaz detay, 4=NFC islemler, 5=NFC ham dokum */
static char g_ar_mod_bas_y[80];
static char g_ar_mod_met_y[2048];
static char g_ar_mod_buyuk_y[64];
static char g_ar_bul_hedef[64];	/* Wi-Fi SSID veya BLE kisa ID */
static char g_ar_bul_ad[64];
static int g_ar_bul_tur;	/* 0=Wi-Fi, 1=BLE */
static int g_ar_bul_ad_idx;
static lv_timer_t *g_ar_bul_t;
static char g_ar_wifi_ayrinti[1024];
static char g_ar_ag_sec_ip[32];
static char g_ar_ag_sec_ad[48];
static int g_ar_ag_guvenilir = 1;
static int g_ar_ag_gorunum;	/* 0=cihazlar, 1=kayitli makineler, 2=internet/hiz */
static int g_ar_hid_oniz;	/* HID betik onizleme acik/kapali */
static int g_ar_hid_n, g_ar_hid_sec;
static char g_ar_hid_ad[ARAC_HID_MAX][68], g_ar_hid_acik[ARAC_HID_MAX][96];
static char g_ar_oniz_met[1536];
static char g_ar_durum_yazi[160];
static struct ar_sat_veri g_ar_sat_v[ARAC_SAT_MAX];
static int g_ar_sat_n;
static int g_ar_bos_var;
static char g_ar_bos_y1[96], g_ar_bos_y2[128];

/* G168+G177: NFC durumu, 2 dk bosta kapanma ve zengin okuma karti */
static int g_ar_nfc_acik;
static int g_ar_nfc_n, g_ar_nfc_sec;
static char g_ar_nfc_ad[ARAC_HID_MAX][40], g_ar_nfc_ozet[ARAC_HID_MAX][96];
static char g_ar_nfc_bilgi[128] = "Kapalı · Besleme kesik";
static char g_ar_nfc_kapanis[96] = "Kapalı";
static char g_ar_nfc_son_y1[96] = "Kart bekleniyor";
static char g_ar_nfc_son_y2[180] = "Okumak için NFC gücünü açın.";
static struct nfc_son_bilgi g_nfc_son;
static int g_nfc_uid_goster;	/* 0=gizli (varsayilan), 1=ekranda goster (goruntu modunda ASLA!) */
static int g_nfc_sablon;	/* 0=Baglanti, 1=Metin, 2=Wi-Fi, 3=Kara Kutu Paneli, 4=Son Okunan Icerik */
static uint32_t g_nfc_son_etk_ms;
static pid_t g_nfc_pid = -1;
static int g_nfc_fd = -1;
static int g_nfc_kip;		/* 0=bosta, 1=oku, 2=yaz, 3=taklit, 4=surekli oku */
static char g_nfc_buf[4096];
static size_t g_nfc_blen;
static lv_timer_t *g_nfc_t;

static int ar_dbm_kademe(int dbm)
{
	if (dbm >= -55) return 4;
	if (dbm >= -67) return 3;
	if (dbm >= -78) return 2;
	return 1;
}

static void nfc_kart_metin_guncelle(char *bas, size_t bsz, char *alt, size_t asz)
{
	const struct nfc_son_bilgi *e = &g_nfc_son;
	if (!e->gecerli) return;
	char uid_str[48];
	if (g_nfc_uid_goster && !g_goruntu_modu && e->uid_hex[0])
		snprintf(uid_str, sizeof(uid_str), "UID (%d B): %s", e->uid_len, e->uid_hex);
	else
		snprintf(uid_str, sizeof(uid_str), "UID (%d B): ••••", e->uid_len ? e->uid_len : 7);
	snprintf(bas, bsz, "%s%s%s",
		 e->aile[0] ? e->aile : e->tip,
		 e->bellek_b > 0 ? " · " : "",
		 e->bellek_b > 0 ? (e->ndef_tip[0] && strcmp(e->ndef_tip, "bos") ? e->ndef_tip : "okundu") : "");
	if (e->bellek_b > 0) {
		char mb[32];
		snprintf(mb, sizeof(mb), "%d bayt", e->bellek_b);
		snprintf(bas, bsz, "%s · %s", e->aile[0] ? e->aile : e->tip, mb);
	} else {
		snprintf(bas, bsz, "%s", e->aile[0] ? e->aile : e->tip);
	}
	snprintf(alt, asz, "%s · ATQA %s SAK %s · %s%s%s",
		 e->tek[0] ? e->tek : "NFC",
		 e->atqa[0] ? e->atqa : "-", e->sak[0] ? e->sak : "-",
		 uid_str,
		 (e->ndef_metin[0] && strcmp(e->ndef_metin, "(NDEF yok)")) ? " · " : "",
		 (e->ndef_metin[0] && strcmp(e->ndef_metin, "(NDEF yok)")) ? e->ndef_metin : "");
}

/* Ham kk-nfc ciktisini Kural 22a uyumlu zengin v3 sonuc kartina cevirir (UID varsayilan gizli) */
static void nfc_sonuc_bicimle(const char *ham, char *bas, size_t bsz, char *alt, size_t asz)
{
	snprintf(bas, bsz, "NFC hazır");
	snprintf(alt, asz, "Okumak için Etiket Oku'ya dokun.");
	if (!ham || !*ham) return;
	/* Son OKU_TAMAM satirini bul (surekli oku kipinde en guncel kart) */
	const char *p = NULL, *cur = ham;
	while ((cur = strstr(cur, "OKU_TAMAM|")) != NULL) { p = cur; cur += 10; }
	if (p) {
		char sat[512];
		size_t ll = strcspn(p + 10, "\r\n");
		if (ll >= sizeof(sat)) ll = sizeof(sat) - 1;
		memcpy(sat, p + 10, ll);
		sat[ll] = 0;
		char *f[16];
		int fn = 0;
		char *q = sat;
		while (fn < 16) {
			f[fn++] = q;
			char *bar = strchr(q, '|');
			if (!bar) break;
			*bar = 0;
			q = bar + 1;
		}
		memset(&g_nfc_son, 0, sizeof(g_nfc_son));
		g_nfc_son.gecerli = 1;
		if (fn > 0) snprintf(g_nfc_son.tip, sizeof(g_nfc_son.tip), "%s", f[0]);
		if (fn > 1) snprintf(g_nfc_son.tek, sizeof(g_nfc_son.tek), "%s", f[1]);
		if (fn > 2) {
			snprintf(g_nfc_son.uid_hex, sizeof(g_nfc_son.uid_hex), "%s", f[2]);
			g_nfc_son.uid_len = (int)strlen(f[2]) / 2;
		}
		if (fn > 3) snprintf(g_nfc_son.atqa, sizeof(g_nfc_son.atqa), "%s", f[3]);
		if (fn > 4) snprintf(g_nfc_son.sak, sizeof(g_nfc_son.sak), "%s", f[4]);
		if (fn > 5) snprintf(g_nfc_son.ndef_tip, sizeof(g_nfc_son.ndef_tip), "%s", f[5]);
		if (fn > 6) snprintf(g_nfc_son.ndef_metin, sizeof(g_nfc_son.ndef_metin), "%s", f[6]);
		if (fn > 7) snprintf(g_nfc_son.aile, sizeof(g_nfc_son.aile), "%s", f[7]);
		else {
			const char *tip_tr = !strcmp(g_nfc_son.tip, "T4T") ? "Tip 4" :
					     (!strcmp(g_nfc_son.tip, "T2T") ? "Tip 2" :
					      (!strcmp(g_nfc_son.tip, "T3T") ? "Tip 3" : g_nfc_son.tip));
			snprintf(g_nfc_son.aile, sizeof(g_nfc_son.aile), "%s", tip_tr);
		}
		if (fn > 8) g_nfc_son.bellek_b = (int)strtol(f[8], NULL, 10);
		if (fn > 9) snprintf(g_nfc_son.kilit, sizeof(g_nfc_son.kilit), "%s", f[9]);
		if (fn > 10) g_nfc_son.imza_var = (int)strtol(f[10], NULL, 10);
		if (fn > 11) snprintf(g_nfc_son.ats, sizeof(g_nfc_son.ats), "%s", f[11]);
		if (fn > 12) snprintf(g_nfc_son.ozet_ek, sizeof(g_nfc_son.ozet_ek), "%s", f[12]);
		if (fn > 13) g_nfc_son.banka_veya_ulasim = (int)strtol(f[13], NULL, 10);
		nfc_kart_metin_guncelle(bas, bsz, alt, asz);
		return;
	}
	if (strstr(ham, "YAZ_TAMAM|")) {
		snprintf(bas, bsz, "Etiket yazıldı");
		snprintf(alt, asz, "Geri okuma doğrulandı.");
		return;
	}
	if (strstr(ham, "YAZ_HATA|")) {
		const char *e = strstr(ham, "YAZ_HATA|") + 9;
		snprintf(bas, bsz, "Yazma engellendi / başarısız");
		snprintf(alt, asz, "%.140s", e);
		return;
	}
	if (strstr(ham, "TAKLIT_")) {
		snprintf(bas, bsz, "Kart taklidi tamamlandı");
		snprintf(alt, asz, "Yalnız kayıtlı kendi etiketin kullanıldı.");
		return;
	}
	if (strstr(ham, "ZAMAN_ASIMI") || strstr(ham, "OKU_BOS") || strstr(ham, "etiket bulunamadi")) {
		snprintf(bas, bsz, "Kart algılanmadı");
		snprintf(alt, asz, "Kartı arkaya, halkanın ortasına düz yaslayıp tekrar dene.");
		return;
	}
	if (strstr(ham, "HATA")) {
		snprintf(bas, bsz, "İşlem tamamlanamadı");
		snprintf(alt, asz, "NFC bağlantısını kontrol edip tekrar dene.");
		return;
	}
	size_t l = strcspn(ham, "\r\n");
	if (l >= bsz) l = bsz - 1;
	memcpy(bas, ham, l);
	bas[l] = 0;
	const char *nl = strchr(ham, '\n');
	if (nl && nl[1]) {
		size_t l2 = strcspn(nl + 1, "\r\n");
		if (l2 >= asz) l2 = asz - 1;
		memcpy(alt, nl + 1, l2);
		alt[l2] = 0;
	} else {
		alt[0] = 0;
	}
}

static int nfc_komut_calistir(const char *arg, char *cikti, size_t n)
{
	char cmd[256];
	FILE *f;
	size_t off = 0;

	if (cikti && n) cikti[0] = 0;
	if (g_goruntu_modu) return 0;
	snprintf(cmd, sizeof(cmd), "%s %s 2>/dev/null",
		 yol("KK_NFC_BIN", "/usr/local/sbin/kk-nfc"), arg ? arg : "");
	f = popen(cmd, "r");
	if (!f) return -1;
	while (cikti && off + 1 < n) {
		size_t r = fread(cikti + off, 1, n - 1 - off, f);
		if (r == 0) break;
		off += r;
	}
	if (cikti && n) cikti[off] = 0;
	return pclose(f);
}

static void nfc_durum_coz(const char *s, int *acik_out, char *bilgi_out, size_t bsz)
{
	*acik_out = 0;
	snprintf(bilgi_out, bsz, "Kapalı · Besleme kesik");
	if (!s || strncmp(s, "NFC_DURUM|", 10) != 0)
		return;
	if (strncmp(s + 10, "ACIK|", 5) == 0) {
		*acik_out = 1;
		snprintf(bilgi_out, bsz, "Açık · NXP PN553 (DLOAD=0 · HISEE kapalı)");
	}
}

static int nfc_liste_coz(const char *s, char ad[][40], char acik[][96], int max_n)
{
	int n = 0;
	if (!s) return 0;
	const char *p = s;
	while (*p && n < max_n) {
		const char *nl = strchr(p, '\n');
		size_t ll = nl ? (size_t)(nl - p) : strlen(p);
		if (ll > 7 && ll < 240 && strncmp(p, "ETIKET|", 7) == 0) {
			char sat[256];
			memcpy(sat, p + 7, ll - 7);
			sat[ll - 7] = 0;
			char *a = sat, *b = strchr(a, '|');
			char *c = b ? strchr(b + 1, '|') : NULL;
			char *d = c ? strchr(c + 1, '|') : NULL;
			char *e = d ? strchr(d + 1, '|') : NULL;
			if (b && c && d && e) {
				*b = *c = *d = *e = 0;
				snprintf(ad[n], 40, "%.32s", a);
				snprintf(acik[n], 96, "%s · %s", b + 1, e + 1);
				n++;
			}
		}
		if (!nl) break;
		p = nl + 1;
	}
	return n;
}

static void arac_nfc_yukle(void)
{
	char raw[2048];
	if (g_goruntu_modu) {
		snprintf(g_ar_nfc_bilgi, sizeof(g_ar_nfc_bilgi),
			 g_ar_nfc_acik ? "Açık · NXP PN553 (DLOAD=0 · HISEE kapalı)" : "Kapalı · Besleme kesik");
		g_ar_nfc_n = 2;
		snprintf(g_ar_nfc_ad[0], sizeof(g_ar_nfc_ad[0]), "kara-kutu-test");
		snprintf(g_ar_nfc_ozet[0], sizeof(g_ar_nfc_ozet[0]), "Tip 4 · Kara Kutu Test Etiketi");
		snprintf(g_ar_nfc_ad[1], sizeof(g_ar_nfc_ad[1]), "kara-kutu-uri");
		snprintf(g_ar_nfc_ozet[1], sizeof(g_ar_nfc_ozet[1]), "Tip 2 · Örnek Bağlantı");
		return;
	}
	if (nfc_komut_calistir("durum", raw, sizeof(raw)) >= 0)
		nfc_durum_coz(raw, &g_ar_nfc_acik, g_ar_nfc_bilgi, sizeof(g_ar_nfc_bilgi));
	if (nfc_komut_calistir("liste", raw, sizeof(raw)) >= 0)
		g_ar_nfc_n = nfc_liste_coz(raw, g_ar_nfc_ad, g_ar_nfc_ozet, ARAC_HID_MAX);
	else
		g_ar_nfc_n = 0;
	if (g_ar_nfc_sec >= g_ar_nfc_n) g_ar_nfc_sec = 0;
}

static void nfc_islem_durdur(void)
{
	if (g_nfc_pid > 0) {
		kill(g_nfc_pid, SIGTERM);
		for (int i = 0; i < 10; i++) {
			int st = 0;
			if (waitpid(g_nfc_pid, &st, WNOHANG) != 0) break;
			usleep(30000);
		}
		kill(g_nfc_pid, SIGKILL);
		waitpid(g_nfc_pid, NULL, 0);
		g_nfc_pid = -1;
	}
	if (g_nfc_fd >= 0) { close(g_nfc_fd); g_nfc_fd = -1; }
	if (g_nfc_t) { lv_timer_delete(g_nfc_t); g_nfc_t = NULL; }
	g_nfc_kip = 0;
}

static void arac_boya(void);
static void arac_sekme_yenile(int aksiyon);
static void arac_bulucu_durdur(void);

static void nfc_kapat_neden(const char *neden)
{
	char raw[256];
	nfc_islem_durdur();
	g_nfc_uid_goster = 0;
	if (!g_ar_nfc_acik)
		return;
	if (!g_goruntu_modu)
		nfc_komut_calistir("kapat", raw, sizeof(raw));
	g_ar_nfc_acik = 0;
	snprintf(g_ar_nfc_bilgi, sizeof(g_ar_nfc_bilgi), "Kapalı · Besleme kesik");
	snprintf(g_ar_nfc_kapanis, sizeof(g_ar_nfc_kapanis), "NFC kapatıldı (%s)", neden ? neden : "elle");
	snprintf(g_ar_nfc_son_y1, sizeof(g_ar_nfc_son_y1), "NFC kapatıldı (%s)", neden ? neden : "elle");
	snprintf(g_ar_nfc_son_y2, sizeof(g_ar_nfc_son_y2), "Başlamak için NFC Güç anahtarını aç.");
	fprintf(stderr, "kk-kabuk: NFC kapatildi (%s)\n", neden ? neden : "elle");
	if (g_sayfa == 12 && g_ar_gorunum == 1 && g_ar_sek == 4) {
		if (g_ar_mod == 4 || g_ar_mod == 5) g_ar_mod = 0;
		arac_sekme_yenile(0);
	}
}

static void arac_tik(void)
{
	if (g_ar_nfc_acik && g_nfc_kip == 0 && !g_goruntu_modu) {
		if (g_nfc_son_etk_ms && mono_ms() - g_nfc_son_etk_ms >= 120000u) {
			nfc_kapat_neden("2 dk boşta");
			toast_goster("NFC kapatıldı (2 dk boşta)");
		}
	}
}

static void nfc_islem_tik_cb(lv_timer_t *tm)
{
	(void)tm;
	if (g_nfc_fd >= 0) {
		while (g_nfc_blen + 1 < sizeof(g_nfc_buf)) {
			ssize_t r = read(g_nfc_fd, g_nfc_buf + g_nfc_blen, sizeof(g_nfc_buf) - 1 - g_nfc_blen);
			if (r > 0) {
				g_nfc_blen += (size_t)r;
				g_nfc_buf[g_nfc_blen] = 0;
			} else {
				break;
			}
		}
		if (g_nfc_blen > 0 && g_ar_sek == 4) {
			int n_oku = 0;
			const char *q = g_nfc_buf;
			while ((q = strstr(q, "OKU_TAMAM|")) != NULL) { n_oku++; q += 10; }
			if (n_oku > g_nfc_son_tit_say) {
				g_nfc_son_tit_say = n_oku;
				titresim_darbe(45);
			}
			nfc_sonuc_bicimle(g_nfc_buf, g_ar_nfc_son_y1, sizeof(g_ar_nfc_son_y1),
					  g_ar_nfc_son_y2, sizeof(g_ar_nfc_son_y2));
			arac_boya();
		}
	}
	if (g_nfc_pid > 0) {
		int st = 0;
		pid_t w = waitpid(g_nfc_pid, &st, WNOHANG);
		if (w == g_nfc_pid) {
			g_nfc_pid = -1;
			if (g_nfc_fd >= 0) {
				while (g_nfc_blen + 1 < sizeof(g_nfc_buf)) {
					ssize_t r = read(g_nfc_fd, g_nfc_buf + g_nfc_blen, sizeof(g_nfc_buf) - 1 - g_nfc_blen);
					if (r <= 0) break;
					g_nfc_blen += (size_t)r;
					g_nfc_buf[g_nfc_blen] = 0;
				}
				close(g_nfc_fd);
				g_nfc_fd = -1;
			}
			if (g_nfc_t) { lv_timer_delete(g_nfc_t); g_nfc_t = NULL; }
			g_nfc_kip = 0;
			g_nfc_son_etk_ms = mono_ms();
			{
				int n_oku = 0;
				const char *q = g_nfc_buf;
				while ((q = strstr(q, "OKU_TAMAM|")) != NULL) { n_oku++; q += 10; }
				if (n_oku > g_nfc_son_tit_say) {
					g_nfc_son_tit_say = n_oku;
					titresim_darbe(45);
				}
			}
			arac_nfc_yukle();
			nfc_sonuc_bicimle(g_nfc_blen ? g_nfc_buf : "NFC işlemi tamamlandı.",
					  g_ar_nfc_son_y1, sizeof(g_ar_nfc_son_y1),
					  g_ar_nfc_son_y2, sizeof(g_ar_nfc_son_y2));
			if (g_ar_sek == 4) {
				arac_sekme_yenile(0);
			}
		}
	}
}

static void nfc_islem_baslat(int kip, const char *const av[], const char *b1, const char *b2)
{
	int pfd[2];
	nfc_islem_durdur();
	if (pipe(pfd) != 0) return;
	pid_t pid = fork();
	if (pid < 0) { close(pfd[0]); close(pfd[1]); return; }
	if (pid == 0) {
		dup2(pfd[1], 1);
		int dn = open("/dev/null", O_RDWR);
		if (dn >= 0) { dup2(dn, 0); dup2(dn, 2); if (dn > 2) close(dn); }
		close(pfd[0]); close(pfd[1]);
		execv(av[0], (char *const *)av);
		_exit(127);
	}
	close(pfd[1]);
	int fl = fcntl(pfd[0], F_GETFL, 0);
	if (fl >= 0) fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);
	g_nfc_pid = pid;
	g_nfc_fd = pfd[0];
	g_nfc_kip = kip;
	g_nfc_son_etk_ms = mono_ms();
	g_nfc_blen = 0;
	g_nfc_son_tit_say = 0;
	g_nfc_buf[0] = 0;
	snprintf(g_ar_nfc_son_y1, sizeof(g_ar_nfc_son_y1), "%s", b1);
	snprintf(g_ar_nfc_son_y2, sizeof(g_ar_nfc_son_y2), "%s", b2);
	g_nfc_t = lv_timer_create(nfc_islem_tik_cb, 250, NULL);
	arac_boya();
}

static int arac_komut_calistir(const char *arg, char *cikti, size_t n)
{
	char cmd[256];
	FILE *f;
	size_t off = 0;

	if (cikti && n) cikti[0] = 0;
	if (g_goruntu_modu) return 0;
	snprintf(cmd, sizeof(cmd), "%s %s 2>/dev/null",
		 yol("KK_ARAC_BIN", "/usr/local/sbin/kk-arac"), arg ? arg : "");
	f = popen(cmd, "r");
	if (!f) return -1;
	while (cikti && off + 1 < n) {
		size_t r = fread(cikti + off, 1, n - 1 - off, f);
		if (r == 0) break;
		off += r;
	}
	if (cikti && n) cikti[off] = 0;
	return pclose(f);
}

static int arac_wink_aktif(void)
{
	return g_wdisp.etkin && (!strcmp(g_wdisp.durum, "akis") || !strcmp(g_wdisp.durum, "arkaplan"));
}

static void arac_hid_liste_yukle(void)
{
	char buf[2048];
	g_ar_hid_n = 0;
	if (g_goruntu_modu) {
		g_ar_hid_n = 3;
		snprintf(g_ar_hid_ad[0], sizeof(g_ar_hid_ad[0]), "01-not-defteri.txt");
		snprintf(g_ar_hid_acik[0], sizeof(g_ar_hid_acik[0]), "Not Defteri aç ve metin yaz");
		snprintf(g_ar_hid_ad[1], sizeof(g_ar_hid_ad[1]), "02-sistem-bilgi.txt");
		snprintf(g_ar_hid_acik[1], sizeof(g_ar_hid_acik[1]), "Sistem Bilgisi penceresini aç");
		snprintf(g_ar_hid_ad[2], sizeof(g_ar_hid_ad[2]), "03-ekran-alintisi.txt");
		snprintf(g_ar_hid_acik[2], sizeof(g_ar_hid_acik[2]), "Ekran alıntısı aracını aç");
		return;
	}
	if (arac_komut_calistir("hid-liste", buf, sizeof(buf)) < 0)
		return;
	char *p = buf;
	while (*p && g_ar_hid_n < ARAC_HID_MAX) {
		char *nl = strchr(p, '\n');
		if (nl) *nl = 0;
		if (strncmp(p, "HID|", 4) == 0) {
			char *s1 = p + 4;
			char *s2 = strchr(s1, '|');
			if (s2) {
				*s2 = 0;
				snprintf(g_ar_hid_ad[g_ar_hid_n], sizeof(g_ar_hid_ad[0]), "%.64s", s1);
				snprintf(g_ar_hid_acik[g_ar_hid_n], sizeof(g_ar_hid_acik[0]), "%.90s", s2 + 1);
				g_ar_hid_n++;
			}
		}
		if (!nl) break;
		p = nl + 1;
	}
	if (g_ar_hid_sec >= g_ar_hid_n) g_ar_hid_sec = 0;
}

static void arac_sat_temizle(void)
{
	g_ar_sat_n = 0;
	g_ar_bos_var = 0;
	memset(g_ar_sat_v, 0, sizeof(g_ar_sat_v));
}

static void arac_maske_guncelle(void)
{
	if (g_sayfa != 12) return;
	if (g_ar_gorunum == 1 && g_ar_sek == 1)
		maske_yaz(g_ar_cevre_alt == 0 ? 1 : 4);
	else
		maske_yaz(0);
}

/* 5 kutucuk icin vektor simgeler (72x72) */
static void arac_simge_cizim(lv_event_t *e)
{
	lv_obj_t *o = lv_event_get_target_obj(e);
	lv_layer_t *ly = lv_event_get_layer(e);
	int tur = (int)(intptr_t)lv_event_get_user_data(e);
	uint32_t c = TM.simge;
	lv_area_t a;
	int32_t ox, oy;

	lv_obj_get_coords(o, &a);
	ox = a.x1; oy = a.y1;
	if (tur == 0) {		/* HID Betik: klavye/komut */
		cizgi(ly, ox, oy, 10, 18, 62, 18, 5, c, 1);
		cizgi(ly, ox, oy, 10, 54, 62, 54, 5, c, 1);
		cizgi(ly, ox, oy, 10, 18, 10, 54, 5, c, 1);
		cizgi(ly, ox, oy, 62, 18, 62, 54, 5, c, 1);
		cizgi(ly, ox, oy, 20, 30, 29, 36, 5, c, 1);
		cizgi(ly, ox, oy, 29, 36, 20, 42, 5, c, 1);
		cizgi(ly, ox, oy, 36, 42, 52, 42, 5, c, 1);
	} else if (tur == 1) {	/* Cevre Tarama: radar/dalgalar */
		daire(ly, ox, oy, 36, 54, 5, 0, c);
		yay(ly, ox, oy, 36, 54, 15, 225, 315, 5, c);
		yay(ly, ox, oy, 36, 54, 28, 225, 315, 5, c);
		yay(ly, ox, oy, 36, 54, 41, 225, 315, 5, c);
	} else if (tur == 2) {	/* Ag Araclari: dugumler */
		cizgi(ly, ox, oy, 36, 20, 18, 50, 5, c, 1);
		cizgi(ly, ox, oy, 36, 20, 54, 50, 5, c, 1);
		cizgi(ly, ox, oy, 18, 50, 54, 50, 5, c, 1);
		daire(ly, ox, oy, 36, 18, 8, 0, c);
		daire(ly, ox, oy, 18, 52, 8, 0, c);
		daire(ly, ox, oy, 54, 52, 8, 0, c);
	} else if (tur == 3) {	/* USB Host: bellek */
		cizgi(ly, ox, oy, 22, 30, 50, 30, 5, c, 1);
		cizgi(ly, ox, oy, 22, 30, 22, 60, 5, c, 1);
		cizgi(ly, ox, oy, 50, 30, 50, 60, 5, c, 1);
		cizgi(ly, ox, oy, 22, 60, 50, 60, 5, c, 1);
		cizgi(ly, ox, oy, 28, 12, 44, 12, 5, c, 1);
		cizgi(ly, ox, oy, 28, 12, 28, 30, 5, c, 1);
		cizgi(ly, ox, oy, 44, 12, 44, 30, 5, c, 1);
		daire(ly, ox, oy, 36, 46, 5, 0, c);
	} else {		/* NFC: kart + dalga */
		cizgi(ly, ox, oy, 10, 22, 42, 22, 5, c, 1);
		cizgi(ly, ox, oy, 10, 52, 42, 52, 5, c, 1);
		cizgi(ly, ox, oy, 10, 22, 10, 52, 5, c, 1);
		cizgi(ly, ox, oy, 42, 22, 42, 52, 5, c, 1);
		yay(ly, ox, oy, 44, 37, 11, 310, 50, 5, c);
		yay(ly, ox, oy, 44, 37, 21, 310, 50, 5, c);
	}
}

/* 4 kademe sinyal cubugu cizimi (48x34) */
static void arac_sinyal_cizim(lv_event_t *e)
{
	lv_obj_t *o = lv_event_get_target_obj(e);
	lv_layer_t *ly = lv_event_get_layer(e);
	int idx = (int)(intptr_t)lv_event_get_user_data(e);
	int kademe = (idx >= 0 && idx < ARAC_SAT_MAX) ? g_ar_sat_v[idx].sinyal : 0;
	lv_area_t a;
	lv_draw_rect_dsc_t d;

	if (kademe <= 0) return;
	lv_obj_get_coords(o, &a);
	lv_draw_rect_dsc_init(&d);
	d.radius = 2;
	d.bg_opa = LV_OPA_COVER;
	for (int b = 0; b < 4; b++) {
		int h = 8 + b * 7;
		lv_area_t r;
		r.x1 = a.x1 + b * 11;
		r.x2 = r.x1 + 7;
		r.y2 = a.y2 - 2;
		r.y1 = r.y2 - h;
		d.bg_color = lv_color_hex((b < kademe) ? TM.sayfa_metin : TM.pasif);
		lv_draw_rect(ly, &d, &r);
	}
}

/* Kilit simgesi cizimi (28x32) */
static void arac_kilit_cizim(lv_event_t *e)
{
	lv_obj_t *o = lv_event_get_target_obj(e);
	lv_layer_t *ly = lv_event_get_layer(e);
	int idx = (int)(intptr_t)lv_event_get_user_data(e);
	lv_area_t a;
	lv_draw_rect_dsc_t d;

	if (idx < 0 || idx >= ARAC_SAT_MAX || !g_ar_sat_v[idx].kilit) return;
	lv_obj_get_coords(o, &a);
	yay(ly, a.x1, a.y1, 14, 13, 7, 180, 360, 3, TM.sayfa_alt);
	lv_draw_rect_dsc_init(&d);
	d.radius = 4;
	d.bg_opa = LV_OPA_COVER;
	d.bg_color = lv_color_hex(TM.sayfa_alt);
	lv_area_t r = { a.x1 + 4, a.y1 + 14, a.x1 + 24, a.y1 + 29 };
	lv_draw_rect(ly, &d, &r);
}

/* Bos durum USB simgesi (72x72) */
static void arac_bos_simge_cizim(lv_event_t *e)
{
	lv_obj_t *o = lv_event_get_target_obj(e);
	lv_layer_t *ly = lv_event_get_layer(e);
	uint32_t c = TM.sayfa_alt;
	lv_area_t a;

	lv_obj_get_coords(o, &a);
	cizgi(ly, a.x1, a.y1, 22, 30, 50, 30, 5, c, 1);
	cizgi(ly, a.x1, a.y1, 22, 30, 22, 60, 5, c, 1);
	cizgi(ly, a.x1, a.y1, 50, 30, 50, 60, 5, c, 1);
	cizgi(ly, a.x1, a.y1, 22, 60, 50, 60, 5, c, 1);
	cizgi(ly, a.x1, a.y1, 28, 12, 44, 12, 5, c, 1);
	cizgi(ly, a.x1, a.y1, 28, 12, 28, 30, 5, c, 1);
	cizgi(ly, a.x1, a.y1, 44, 12, 44, 30, 5, c, 1);
	daire(ly, a.x1, a.y1, 36, 46, 5, 0, c);
}

static void arac_sayfa_baslik_guncelle(void)
{
	static const char *const adlar[ARAC_KUTU_N] = {
		"HID Betik", "Çevre Tarama", "Ağ Araçları", "USB Host", "NFC"
	};
	const char *bas = g_ar_gorunum ? adlar[g_ar_sek] : "Araçlar";
	for (int i = 0; i < g_sayfa_say; i++) {
		if (g_sayfalar[i] == g_pg_arac && g_sayfa_bas[i]) {
			yazi_if(g_sayfa_bas[i], bas);
			break;
		}
	}
}

static void arac_bilgi_metin_hazirla(char *o, size_t n)
{
	if (g_ar_sek == 0) {
		snprintf(o, n,
			 "Betik dizini: /etc/kk-hid/*.txt\n"
			 "Gönderim kapısı: /run/kk-hid/gonderim-acik\n"
			 "Hedef: %s\n"
			 "Sürüm: kk-kabuk " KABUK_SURUM,
			 arac_wink_aktif() ? "Win+K (UIBC)" : "USB HID");
	} else if (g_ar_sek == 1) {
		snprintf(o, n,
			 "Wi-Fi: salt dinleme (saldırı/deauth yok)\n"
			 "Kanal doluluğu (2,4 ve 5 GHz) + kanal önerisi\n"
			 "Bluetooth: BR/EDR + BLE dinleme, geçmiş tutulmaz\n"
			 "Kendi MAC'imiz gösterilmez; diğerleri maskeli\n"
			 "Sürüm: kk-kabuk " KABUK_SURUM);
	} else if (g_ar_sek == 2) {
		snprintf(o, n,
			 "Etkin tarama yalnız güvenilir ağda çalışır\n"
			 "Güvenilir ağ ayarı: Ayarlar > Wi-Fi > Güvenilir Ağ\n"
			 "WoL MAC adresi yalnız yerelde tutulur (maskeli)\n"
			 "Ham paket yakalama: kk-arac ag-yakala (CLI)\n"
			 "Sürüm: kk-kabuk " KABUK_SURUM);
	} else if (g_ar_sek == 3) {
		snprintf(o, n,
			 "USB bellek: yalnız salt okunur (-o ro) bağlanır ve hemen ayrılır\n"
			 "Seri konsol: 115200 8N1 (USB-TTL)\n"
			 "Araç: /usr/local/sbin/kk-arac\n"
			 "Sürüm: kk-kabuk " KABUK_SURUM);
	} else {
		snprintf(o, n,
			 "Yonga: NXP PN553 (I2C4 0x28)\n"
			 "Güç: sayfa açıkken açık; çıkınca veya 2 dk boşta kapanır\n"
			 "Sabit sınırlar: DLOAD=0, HISEE/eSE kapalı\n"
			 "Ulaşım/banka kartına yazma ve anahtar kırma kapalı\n"
			 "Sürüm: kk-kabuk " KABUK_SURUM);
	}
}

/* Ag satirindaki 4 ayri durumu veya port listesini rozetlere cevir */
static void ar_ag_durum_rozet(struct ar_sat_veri *sv, const char *durum, const char *detay)
{
	sv->rozet_n = 0;
	if (!durum || !*durum) durum = "ULASILAMIYOR";
	if (!strcmp(durum, "ACIK")) {
		if (detay && *detay) {
			char tmp[96];
			snprintf(tmp, sizeof(tmp), "%s", detay);
			char *p = tmp;
			while (*p && sv->rozet_n < ARAC_ROZET_MAX) {
				while (*p == ' ' || *p == ',') p++;
				if (!*p) break;
				char *q = p;
				while (*q && *q != ',' && *q != ' ') q++;
				if (*q) *q++ = 0;
				snprintf(sv->rozet[sv->rozet_n], sizeof(sv->rozet[0]), "✓ %.12s", p);
				sv->rozet_ok[sv->rozet_n] = 1;
				sv->rozet_n++;
				p = q;
			}
		}
		if (sv->rozet_n == 0) {
			snprintf(sv->rozet[0], sizeof(sv->rozet[0]), "✓ Açık");
			sv->rozet_ok[0] = 1;
			sv->rozet_n = 1;
		}
	} else if (!strcmp(durum, "PORT_KAPALI")) {
		snprintf(sv->rozet[0], sizeof(sv->rozet[0]), "• Port kapalı");
		sv->rozet_ok[0] = 2;
		sv->rozet_n = 1;
	} else if (!strcmp(durum, "AGDA_YOK")) {
		snprintf(sv->rozet[0], sizeof(sv->rozet[0]), "○ Ağda yok");
		sv->rozet_ok[0] = 4;
		sv->rozet_n = 1;
	} else {
		snprintf(sv->rozet[0], sizeof(sv->rozet[0]), "✗ Ulaşılamıyor");
		sv->rozet_ok[0] = 0;
		sv->rozet_n = 1;
	}
}

/* Geriye donuk uyumluluk (birim testleri) */
static void ar_port_rozet_coz(struct ar_sat_veri *sv, const char *pstr)
{
	if (!pstr || !*pstr || strstr(pstr, "kapali") || strstr(pstr, "erisilemez") || strstr(pstr, "yok")) {
		ar_ag_durum_rozet(sv, "ULASILAMIYOR", pstr);
		return;
	}
	ar_ag_durum_rozet(sv, "ACIK", pstr);
}

static void arac_bulucu_durdur(void)
{
	if (g_ar_bul_t) {
		lv_timer_delete(g_ar_bul_t);
		g_ar_bul_t = NULL;
	}
}

static void arac_bulucu_tik_cb(lv_timer_t *tm)
{
	(void)tm;
	if (g_ar_mod != 2 || !g_ar_bul_hedef[0]) {
		arac_bulucu_durdur();
		return;
	}
	if (g_goruntu_modu) {
		snprintf(g_ar_mod_buyuk_y, sizeof(g_ar_mod_buyuk_y), g_ar_bul_tur == 0 ? "−52 dBm  ████" : "−58 dBm  ███░");
		arac_boya();
		return;
	}
	char cmd[128], raw[512] = "";
	if (g_ar_bul_tur == 0)
		snprintf(cmd, sizeof(cmd), "wifi-bul '%s'", g_ar_bul_hedef);
	else
		snprintf(cmd, sizeof(cmd), "ble-bul %s", g_ar_bul_hedef);
	arac_komut_calistir(cmd, raw, sizeof(raw));
	int rssi = -127;
	char ek[96] = "";
	if (g_ar_bul_tur == 0 && strncmp(raw, "WIFI_BUL|", 9) == 0) {
		char *a = raw + 9, *b = strchr(a, '|');
		char *c = b ? strchr(b + 1, '|') : NULL;
		char *d = c ? strchr(c + 1, '|') : NULL;
		if (b && c && d) {
			*b = *c = *d = 0;
			if (strcmp(b + 1, "--") != 0) rssi = (int)strtol(b + 1, NULL, 10);
			snprintf(ek, sizeof(ek), "%s · Kanal %s", c + 1, d + 1);
		}
	} else if (g_ar_bul_tur == 1 && strncmp(raw, "BLE_BUL|", 8) == 0) {
		char *a = raw + 8, *b = strchr(a, '|');
		char *c = b ? strchr(b + 1, '|') : NULL;
		char *d = c ? strchr(c + 1, '|') : NULL;
		if (b && c && d) {
			*b = *c = *d = 0;
			rssi = (int)strtol(c + 1, NULL, 10);
			d[strcspn(d, "\r\n")] = 0;
			snprintf(ek, sizeof(ek), "%s · %s", d + 1, g_ar_bul_hedef);
		}
	}
	if (rssi > -120) {
		int k = ar_dbm_kademe(rssi);
		static const char *const bar[5] = { "░░░░", "█░░░", "██░░", "███░", "████" };
		snprintf(g_ar_mod_buyuk_y, sizeof(g_ar_mod_buyuk_y), "−%d dBm  %s", -rssi, bar[k]);
		snprintf(g_ar_mod_met_y, sizeof(g_ar_mod_met_y),
			 "Hedef: %s\n%s\nCihazı hareket ettirerek en güçlü noktayı bul (1 sn yenileme).",
			 g_ar_bul_ad[0] ? g_ar_bul_ad : g_ar_bul_hedef, ek);
	} else {
		snprintf(g_ar_mod_buyuk_y, sizeof(g_ar_mod_buyuk_y), "Sinyal yok  ░░░░");
		snprintf(g_ar_mod_met_y, sizeof(g_ar_mod_met_y),
			 "Hedef: %s\nYaklaşınca sinyal otomatik güncellenir.",
			 g_ar_bul_ad[0] ? g_ar_bul_ad : g_ar_bul_hedef);
	}
	arac_boya();
}

static void arac_bulucu_ac(int tur, const char *hedef, const char *ad)
{
	arac_bulucu_durdur();
	g_ar_bul_tur = tur;
	snprintf(g_ar_bul_hedef, sizeof(g_ar_bul_hedef), "%.60s", hedef ? hedef : "");
	snprintf(g_ar_bul_ad, sizeof(g_ar_bul_ad), "%.60s", ad ? ad : "");
	g_ar_mod = 2;
	snprintf(g_ar_mod_bas_y, sizeof(g_ar_mod_bas_y), "%s", tur == 0 ? "Sinyal Bulucu (Wi-Fi)" : "Cihaz Bulucu (Bluetooth)");
	snprintf(g_ar_mod_buyuk_y, sizeof(g_ar_mod_buyuk_y), tur == 0 ? "−52 dBm  ████" : "−58 dBm  ███░");
	snprintf(g_ar_mod_met_y, sizeof(g_ar_mod_met_y),
		 "Hedef: %s\nCanlı sinyal ölçülüyor… (1 sn yenileme)",
		 g_ar_bul_ad[0] ? g_ar_bul_ad : g_ar_bul_hedef);
	if (!g_goruntu_modu) {
		arac_bulucu_tik_cb(NULL);
		g_ar_bul_t = lv_timer_create(arac_bulucu_tik_cb, 1000, NULL);
	}
	arac_boya();
}

static void arac_ag_detay_ac(const char *ip, const char *ad)
{
	char cmd[128], raw[1024] = "";
	snprintf(g_ar_ag_sec_ip, sizeof(g_ar_ag_sec_ip), "%.30s", ip ? ip : "");
	snprintf(g_ar_ag_sec_ad, sizeof(g_ar_ag_sec_ad), "%.44s", ad ? ad : "");
	g_ar_mod = 3;
	snprintf(g_ar_mod_bas_y, sizeof(g_ar_mod_bas_y), "%s", g_ar_ag_sec_ad[0] ? g_ar_ag_sec_ad : g_ar_ag_sec_ip);
	g_ar_mod_buyuk_y[0] = 0;

	if (g_goruntu_modu) {
		snprintf(g_ar_mod_met_y, sizeof(g_ar_mod_met_y),
			 "Adres: %s\n"
			 "Ping: 3/3 paket · ortalama 2,4 ms · %%0 kayıp\n"
			 "Portlar:\n"
			 "  ✓ 22 (SSH)   ✓ 445 (SMB)   ✓ 3389 (RDP)\n"
			 "  ✗ 80   ✗ 443   ✗ 2222   ✗ 5900   ✗ 8080\n"
			 "Uyandırma (WoL): hazır (MAC maskeli)",
			 g_ar_ag_sec_ip);
		arac_boya();
		return;
	}
	snprintf(cmd, sizeof(cmd), "ag-cihaz-detay %s", g_ar_ag_sec_ip);
	arac_komut_calistir(cmd, raw, sizeof(raw));
	char ping_y[128] = "Ping yanıtı alınamadı", port_y[384] = "";
	char *p = raw;
	while (*p) {
		char *nl = strchr(p, '\n'); if (nl) *nl = 0;
		if (strncmp(p, "DETAY_PING|", 11) == 0) {
			char *a = strchr(p + 11, '|');
			if (a) snprintf(ping_y, sizeof(ping_y), "%s", a + 1);
		} else if (strncmp(p, "DETAY_PORT|", 11) == 0) {
			char *pt = p + 11, *st = strchr(pt, '|');
			if (st) {
				*st++ = 0;
				char b[36];
				snprintf(b, sizeof(b), "%s %s  ", !strcmp(st, "ACIK") ? "✓" : "✗", pt);
				strncat(port_y, b, sizeof(port_y) - strlen(port_y) - 1);
			}
		} else if (strncmp(p, "AG_KISITLI|", 11) == 0) {
			snprintf(ping_y, sizeof(ping_y), "%s", p + 11);
		}
		if (!nl) break;
		p = nl + 1;
	}
	snprintf(g_ar_mod_met_y, sizeof(g_ar_mod_met_y),
		 "Adres: %s\nPing: %s\nPortlar:\n%s\n\nUyandır (WoL) yalnız yereldeki MAC'i kullanır.",
		 g_ar_ag_sec_ip, ping_y, port_y[0] ? port_y : "(taranmadı)");
	arac_boya();
}

static void arac_nfc_islemler_ac(void)
{
	static const char *const sab_ad[5] = { "Bağlantı", "Metin", "Wi-Fi", "Kara Kutu Paneli", "Son Okunan İçerik" };
	const struct nfc_son_bilgi *e = &g_nfc_son;
	g_ar_mod = 4;
	g_ar_mod_buyuk_y[0] = 0;
	snprintf(g_ar_mod_bas_y, sizeof(g_ar_mod_bas_y), "NFC İşlemler & Yaz");
	if (e->gecerli) {
		char uid_s[48];
		if (g_nfc_uid_goster && !g_goruntu_modu && e->uid_hex[0])
			snprintf(uid_s, sizeof(uid_s), "%s (%d B)", e->uid_hex, e->uid_len);
		else
			snprintf(uid_s, sizeof(uid_s), "•••• (%d B · gizli)", e->uid_len ? e->uid_len : 7);
		snprintf(g_ar_mod_met_y, sizeof(g_ar_mod_met_y),
			 "Kart: %s (%s / %s)\n"
			 "ATQA %s · SAK %s · UID: %s\n"
			 "Bellek: %d B · Kilit: %s · İmza: %s\n"
			 "NDEF (%s): %s%s%s\n"
			 "Yazma şablonu: %s%s",
			 e->aile, e->tek, e->tip,
			 e->atqa[0] ? e->atqa : "-", e->sak[0] ? e->sak : "-", uid_s,
			 e->bellek_b, e->kilit[0] ? e->kilit : "-", e->imza_var ? "Var" : "Yok",
			 e->ndef_tip[0] ? e->ndef_tip : "bos", e->ndef_metin[0] ? e->ndef_metin : "-",
			 e->ozet_ek[0] ? "\nEk: " : "", e->ozet_ek,
			 sab_ad[g_nfc_sablon % 5],
			 e->banka_veya_ulasim ? " (Ulaşım/banka kartına yazma kapalı)" : "");
	} else {
		snprintf(g_ar_mod_met_y, sizeof(g_ar_mod_met_y),
			 "Henüz kart okunmadı.\n"
			 "Yazma şablonu: %s\n"
			 "Şablonu değiştirip Boş Etikete Yaz'a dokunabilirsin.",
			 sab_ad[g_nfc_sablon % 5]);
	}
	arac_boya();
}

static void arac_nfc_dokum_ac(void)
{
	g_ar_mod = 5;
	g_ar_mod_buyuk_y[0] = 0;
	snprintf(g_ar_mod_bas_y, sizeof(g_ar_mod_bas_y), "NFC Ham Döküm & Ayrıntı");
	if (g_goruntu_modu) {
		snprintf(g_ar_mod_met_y, sizeof(g_ar_mod_met_y),
			 "Aile: NTAG215\nTeknoloji: NFC-A (T2T)\nATQA: 0044  SAK: 00  UID: 7 bayt (••••)\n"
			 "Bellek: 504 bayt  Kilit: Açık  İmza: Var (32 B)\n"
			 "00: 04 XX XX XX  01: XX XX XX XX\n"
			 "02: XX 48 00 00  03: E1 10 3E 00\n"
			 "04: 03 18 D1 01  05: 14 55 04 6B");
		arac_boya();
		return;
	}
	FILE *f = fopen("/run/kk-nfc/son-dokum.txt", "r");
	if (f) {
		size_t n = fread(g_ar_mod_met_y, 1, sizeof(g_ar_mod_met_y) - 1, f);
		g_ar_mod_met_y[n] = 0;
		fclose(f);
	} else {
		snprintf(g_ar_mod_met_y, sizeof(g_ar_mod_met_y), "Henüz kayıtlı ham döküm yok.\nÖnce bir etiket oku.");
	}
	arac_boya();
}

static void arac_ag_durdur(int iptal_mesaj)
{
	if (g_ag_t) {
		lv_timer_delete(g_ag_t);
		g_ag_t = NULL;
	}
	if (g_ag_fd >= 0) {
		close(g_ag_fd);
		g_ag_fd = -1;
	}
	if (g_ag_pid > 0) {
		int st = 0;
		kill(g_ag_pid, SIGTERM);
		/* G186-D1: LVGL dongusunu bloklama (usleep/blocking waitpid yok) */
		(void)waitpid(g_ag_pid, &st, WNOHANG);
		g_ag_pid = -1;
	}
	if (g_ag_tip != 0) {
		g_ag_tip = 0;
		g_ag_blen = 0;
		g_ag_buf[0] = 0;
		if (iptal_mesaj) {
			snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi),
				 "Tarama iptal edildi (%d sonuç)", g_ar_sat_n);
			arac_boya();
		}
	}
}

static void arac_ble_liste_kur(void)
{
	arac_sat_temizle();
	for (int i = 0; i < g_ar_ble_adli_n && g_ar_sat_n < ARAC_SAT_MAX; i++)
		g_ar_sat_v[g_ar_sat_n++] = g_ar_ble_adli[i];
	if (g_ar_ble_adsiz_n > 0 && g_ar_sat_n < ARAC_SAT_MAX) {
		struct ar_sat_veri *gr = &g_ar_sat_v[g_ar_sat_n++];
		snprintf(gr->bas, sizeof(gr->bas), "%d adsız cihaz", g_ar_ble_adsiz_n);
		snprintf(gr->alt, sizeof(gr->alt), "%s",
			 g_ar_ble_adsiz_acik ? "Adsız BLE cihazlarını gizlemek için dokun"
					     : "Adsız BLE cihazlarını göstermek için dokun");
		snprintf(gr->ek_id, sizeof(gr->ek_id), "__ADSIZ_GRUP__");
		snprintf(gr->rozet[0], sizeof(gr->rozet[0]), "%s", g_ar_ble_adsiz_acik ? "▾ Gizle" : "▸ Göster");
		gr->rozet_ok[0] = 4;
		gr->rozet_n = 1;
		if (g_ar_ble_adsiz_acik) {
			for (int i = 0; i < g_ar_ble_adsiz_n && g_ar_sat_n < ARAC_SAT_MAX; i++)
				g_ar_sat_v[g_ar_sat_n++] = g_ar_ble_adsiz[i];
		}
	}
	if (g_ar_sat_n > 0)
		g_ar_bos_var = 0;
}

static void arac_ag_satir_isle(char *sat)
{
	if (!sat || !*sat)
		return;
	if (strncmp(sat, "WIFI_BAGLI|", 11) == 0) {
		char *a = sat + 11, *b = strchr(a, '|');
		char *c = b ? strchr(b + 1, '|') : NULL;
		char *d = c ? strchr(c + 1, '|') : NULL;
		char *e = d ? strchr(d + 1, '|') : NULL;
		if (b && c && d && e) {
			*b = *c = *d = *e = 0;
			snprintf(g_ar_wf_bagli, sizeof(g_ar_wf_bagli),
				 "Bağlı: Kanal %s (%s) · %s · %s dBm · %s", a, b + 1, c + 1, d + 1, e + 1);
		}
		return;
	}
	if (strncmp(sat, "WIFI_OZET|", 10) == 0) {
		sscanf(sat + 10, "%d|%d|%d|%d", &g_ar_wf_top_n, &g_ar_wf_bos24, &g_ar_wf_bos5, &g_ar_wf_uyari);
		return;
	}
	if (strncmp(sat, "WIFI_KANAL24|", 13) == 0) {
		snprintf(g_ar_wf_kan24, sizeof(g_ar_wf_kan24), "%.88s", sat + 13);
		return;
	}
	if (strncmp(sat, "WIFI|", 5) == 0 && g_ar_sat_n < ARAC_SAT_MAX) {
		char *f[7]; int fn = 0; char *q = sat + 5;
		while (fn < 7) {
			f[fn++] = q;
			char *bar = strchr(q, '|');
			if (!bar) break;
			*bar = 0; q = bar + 1;
		}
		if (fn >= 5) {
			int dbm = (int)strtol(f[3], NULL, 10);
			struct ar_sat_veri *sv = &g_ar_sat_v[g_ar_sat_n++];
			snprintf(sv->bas, sizeof(sv->bas), "%s", f[0]);
			snprintf(sv->ek_id, sizeof(sv->ek_id), "%s", f[0]);
			snprintf(sv->alt, sizeof(sv->alt), "Kanal %s · %s · %s", f[1], f[2], f[4]);
			sv->sinyal = ar_dbm_kademe(dbm);
			sv->kilit = (strstr(f[4], "WPA") || strstr(f[4], "WEP") || strstr(f[4], "RSN")) ? 1 : 0;
			if (fn >= 6 && f[5][0]) {
				snprintf(sv->rozet[0], sizeof(sv->rozet[0]), "⚠ %.20s", f[5]);
				sv->rozet_ok[0] = strstr(f[5], "Farkli") ? 0 : 2;
				sv->rozet_n = 1;
			}
			g_ar_bos_var = 0;
		}
		return;
	}
	if (strncmp(sat, "BLE|", 4) == 0) {
		char *f[7]; int fn = 0; char *q = sat + 4;
		while (fn < 7) {
			f[fn++] = q;
			char *bar = strchr(q, '|');
			if (!bar) break;
			*bar = 0; q = bar + 1;
		}
		if (fn >= 2) {
			int dbm = (int)strtol(f[1], NULL, 10);
			int adsiz = (fn >= 6 && strcmp(f[5], "ADSIZ") == 0);
			struct ar_sat_veri sv;
			memset(&sv, 0, sizeof(sv));
			snprintf(sv.bas, sizeof(sv.bas), "%s", f[0]);
			if (fn >= 5) {
				snprintf(sv.alt, sizeof(sv.alt), "%s · %s · ID %s",
					 f[2], strcmp(f[3], "-") ? f[3] : "Genel", f[4]);
				snprintf(sv.ek_id, sizeof(sv.ek_id), "%s", f[4]);
			}
			sv.sinyal = (dbm < 0 && dbm > -120) ? ar_dbm_kademe(dbm) : 1;
			if (adsiz) {
				if (g_ar_ble_adsiz_n < ARAC_SAT_MAX)
					g_ar_ble_adsiz[g_ar_ble_adsiz_n++] = sv;
			} else {
				if (g_ar_ble_adli_n < ARAC_SAT_MAX)
					g_ar_ble_adli[g_ar_ble_adli_n++] = sv;
			}
			arac_ble_liste_kur();
		}
		return;
	}
	if (g_ar_sat_n >= ARAC_SAT_MAX)
		return;
	if (strncmp(sat, "CIHAZ|", 6) == 0) {
		char *f[5]; int fn = 0; char *q = sat + 6;
		while (fn < 5) {
			f[fn++] = q;
			char *bar = strchr(q, '|');
			if (!bar) break;
			*bar = 0; q = bar + 1;
		}
		if (fn >= 4) {
			struct ar_sat_veri *sv = &g_ar_sat_v[g_ar_sat_n++];
			snprintf(sv->bas, sizeof(sv->bas), "%s", f[0]);
			snprintf(sv->alt, sizeof(sv->alt), "%s · %s · %s", f[1], f[2], f[3]);
			snprintf(sv->ek_id, sizeof(sv->ek_id), "%s", f[1]);
			snprintf(sv->rozet[0], sizeof(sv->rozet[0]), "Detay ›");
			sv->rozet_ok[0] = 1;
			sv->rozet_n = 1;
			g_ar_bos_var = 0;
		}
	} else if (strncmp(sat, "AG|", 3) == 0) {
		char *f[5]; int fn = 0; char *q = sat + 3;
		while (fn < 5) {
			f[fn++] = q;
			char *bar = strchr(q, '|');
			if (!bar) break;
			*bar = 0; q = bar + 1;
		}
		if (fn >= 4) {
			struct ar_sat_veri *sv = &g_ar_sat_v[g_ar_sat_n++];
			snprintf(sv->bas, sizeof(sv->bas), "%s", f[0]);
			snprintf(sv->alt, sizeof(sv->alt), "%s%s%s", f[1],
				 (strcmp(f[2], "ACIK") && f[3][0]) ? " · " : "",
				 (strcmp(f[2], "ACIK") && f[3][0]) ? f[3] : "");
			snprintf(sv->ek_id, sizeof(sv->ek_id), "%s", f[1]);
			ar_ag_durum_rozet(sv, f[2], f[3]);
			g_ar_bos_var = 0;
		}
	} else if (strncmp(sat, "INET|", 5) == 0) {
		char *f[4]; int fn = 0; char *q = sat + 5;
		while (fn < 4) {
			f[fn++] = q;
			char *bar = strchr(q, '|');
			if (!bar) break;
			*bar = 0; q = bar + 1;
		}
		static const char *const in_ad[3] = { "Ağ Geçidi", "DNS Çözümleme", "Dış İnternet" };
		for (int k = 0; k < 3 && k < fn && g_ar_sat_n < ARAC_SAT_MAX; k++) {
			f[k][strcspn(f[k], "\r\n")] = 0;
			int ok = strstr(f[k], "=1(") != NULL;
			struct ar_sat_veri *sv = &g_ar_sat_v[g_ar_sat_n++];
			snprintf(sv->bas, sizeof(sv->bas), "%s", in_ad[k]);
			snprintf(sv->alt, sizeof(sv->alt), "%s", f[k]);
			snprintf(sv->rozet[0], sizeof(sv->rozet[0]), ok ? "✓ Açık" : "✗ Yok");
			sv->rozet_ok[0] = ok ? 1 : 0;
			sv->rozet_n = 1;
			g_ar_bos_var = 0;
		}
	} else if (strncmp(sat, "HIZ_SONUC|", 10) == 0 || strncmp(sat, "HIZ_HATA|", 9) == 0) {
		const char *msg = strchr(sat, '|');
		struct ar_sat_veri *sv = &g_ar_sat_v[g_ar_sat_n++];
		snprintf(sv->bas, sizeof(sv->bas), "Ana Makine Bağlantı / Hız");
		snprintf(sv->alt, sizeof(sv->alt), "%s", msg ? msg + 1 : sat);
		int ok = strncmp(sat, "HIZ_SONUC|", 10) == 0 && !strstr(sat, "bağlı değil");
		snprintf(sv->rozet[0], sizeof(sv->rozet[0]), ok ? "✓ Hazır" : "○ Yok");
		sv->rozet_ok[0] = ok ? 1 : 4;
		sv->rozet_n = 1;
		g_ar_bos_var = 0;
	}
}

static void arac_ag_baslat(int tip, const char *arg, const char *bas_durum);

static void arac_ag_tik_cb(lv_timer_t *tm)
{
	int degisti = 0, bitti = 0;
	(void)tm;
	if (g_ag_tip == 0) {
		arac_ag_durdur(0);
		return;
	}
	if (g_ag_fd >= 0) {
		char tmp[512];
		for (;;) {
			ssize_t r = read(g_ag_fd, tmp, sizeof(tmp));
			if (r > 0) {
				size_t k = (size_t)r;
				if (g_ag_blen + k >= sizeof(g_ag_buf) - 1)
					k = sizeof(g_ag_buf) - 1 - g_ag_blen;
				if (k > 0) {
					memcpy(g_ag_buf + g_ag_blen, tmp, k);
					g_ag_blen += k;
					g_ag_buf[g_ag_blen] = 0;
				}
			} else if (r == 0) {
				bitti = 1;
				break;
			} else {
				if (errno != EAGAIN && errno != EINTR) bitti = 1;
				break;
			}
		}
		char *nl;
		while ((nl = strchr(g_ag_buf, '\n')) != NULL) {
			*nl = 0;
			size_t ll = (size_t)(nl - g_ag_buf);
			if (ll > 0 && g_ag_buf[ll - 1] == '\r') g_ag_buf[ll - 1] = 0;
			arac_ag_satir_isle(g_ag_buf);
			degisti = 1;
			size_t kalan = g_ag_blen - (ll + 1);
			if (kalan > 0) memmove(g_ag_buf, nl + 1, kalan);
			g_ag_blen = kalan;
			g_ag_buf[g_ag_blen] = 0;
		}
	}
	if (g_ag_pid > 0) {
		int st = 0;
		if (waitpid(g_ag_pid, &st, WNOHANG) > 0) {
			g_ag_pid = -1;
			bitti = 1;
		}
	}
	uint32_t gec_sn = (mono_ms() - g_ag_bas_ms) / 1000u;
	if (gec_sn >= 25u) bitti = 1;

	if (bitti) {
		if (g_ag_blen > 0) {
			arac_ag_satir_isle(g_ag_buf);
			g_ag_blen = 0;
			g_ag_buf[0] = 0;
		}
		int tip = g_ag_tip;
		arac_ag_durdur(0);
		if (tip == 1) {
			snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi),
				 g_ar_sat_n ? "Güvenilir ağ · %d cihaz · dokununca ayrıntı" : "Ağda başka cihaz bulunamadı",
				 g_ar_sat_n);
			if (!g_ar_sat_n) {
				g_ar_bos_var = 1;
				snprintf(g_ar_bos_y1, sizeof(g_ar_bos_y1), "Ağda cihaz bulunamadı");
				snprintf(g_ar_bos_y2, sizeof(g_ar_bos_y2), "Wi-Fi bağlantısını kontrol edip tekrar dene.");
			}
		} else if (tip == 2) {
			snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi),
				 "%d makine kontrol edildi · ayrıntı için dokun", g_ar_sat_n);
		} else if (tip == 3) {
			/* G186-D1: ag-hiz senkron popen yerine arka plan zinciri (tip=6) */
			arac_ag_baslat(6, "ag-hiz", "Ana makine bağlantısı ölçülüyor…");
			return;
		} else if (tip == 6) {
			snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "İnternet ve ana makine erişim kontrolü tamamlandı");
		} else if (tip == 4) {
			arac_ble_liste_kur();
			if (g_ar_ble_adli_n + g_ar_ble_adsiz_n > 0) {
				snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi),
					 "%d adlı · %d adsız Bluetooth cihazı",
					 g_ar_ble_adli_n, g_ar_ble_adsiz_n);
			} else {
				snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "Bluetooth cihazı bulunamadı");
				g_ar_bos_var = 1;
				snprintf(g_ar_bos_y1, sizeof(g_ar_bos_y1), "Yakında Bluetooth cihazı yok");
				snprintf(g_ar_bos_y2, sizeof(g_ar_bos_y2), "Bluetooth otomatik açıldı; çevrede görünür cihaz yok.");
			}
		} else if (tip == 5) {
			snprintf(g_ar_wifi_ayrinti, sizeof(g_ar_wifi_ayrinti),
				 "%s\n\n2,4 GHz kanal doluluğu: %s\n"
				 "En boş 2,4 GHz: Kanal %d · 5 GHz: Kanal %d\n"
				 "Kanal önerisi: 2,4 GHz için Kanal %d.",
				 g_ar_wf_bagli, g_ar_wf_kan24, g_ar_wf_bos24, g_ar_wf_bos5, g_ar_wf_bos24);
			if (g_ar_sat_n > 0) {
				if (g_ar_wf_uyari > 0)
					snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi),
						 "%d ağ · en boş kanal %d · %d uyarı",
						 g_ar_wf_top_n ? g_ar_wf_top_n : g_ar_sat_n, g_ar_wf_bos24, g_ar_wf_uyari);
				else
					snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi),
						 "%d ağ · en boş kanal %d (2,4 GHz)",
						 g_ar_wf_top_n ? g_ar_wf_top_n : g_ar_sat_n, g_ar_wf_bos24);
			} else {
				snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "Ağ bulunamadı");
				g_ar_bos_var = 1;
				snprintf(g_ar_bos_y1, sizeof(g_ar_bos_y1), "Henüz Wi-Fi ağı listelenmedi");
				snprintf(g_ar_bos_y2, sizeof(g_ar_bos_y2), "Çevredeki ağları görmek için Wi-Fi Tara'ya dokun.");
			}
		}
		arac_boya();
		return;
	}
	/* Canli ilerleme metni (arayuz donmaz) */
	{
		const char *ad = (g_ag_tip == 1) ? "Ağ taranıyor" :
				 (g_ag_tip == 2) ? "Makineler yoklanıyor" :
				 (g_ag_tip == 3) ? "İnternet test ediliyor" :
				 (g_ag_tip == 5) ? "Wi-Fi taranıyor" :
				 (g_ag_tip == 6) ? "Ana makine ölçülüyor" : "Bluetooth taranıyor";
		int top_bul = (g_ag_tip == 4) ? (g_ar_ble_adli_n + g_ar_ble_adsiz_n) : g_ar_sat_n;
		snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "%s… %d bulundu (%u sn)", ad, top_bul, gec_sn);
		if (degisti || (gec_sn > 0))
			arac_boya();
	}
}

static void arac_ag_baslat(int tip, const char *arg, const char *bas_durum)
{
	int pfd[2];
	const char *bin = yol("KK_ARAC_BIN", "/usr/local/sbin/kk-arac");

	arac_ag_durdur(0);
	if (tip != 6) {	/* tip=6 ag-internet satirlarinin altina ekler */
		arac_sat_temizle();
		g_ar_bos_var = 0;
	}
	if (tip == 4) {
		g_ar_ble_adli_n = 0;
		g_ar_ble_adsiz_n = 0;
		g_ar_ble_adsiz_acik = 0;
	} else if (tip == 5) {
		g_ar_wf_top_n = 0; g_ar_wf_bos24 = 6; g_ar_wf_bos5 = 36; g_ar_wf_uyari = 0;
		snprintf(g_ar_wf_bagli, sizeof(g_ar_wf_bagli), "Bağlı Wi-Fi bilgisi yok");
		snprintf(g_ar_wf_kan24, sizeof(g_ar_wf_kan24), "1:0, 6:0, 11:0");
	}
	if (pipe(pfd) != 0)
		return;
	pid_t pid = fork();
	if (pid < 0) { close(pfd[0]); close(pfd[1]); return; }
	if (pid == 0) {
		dup2(pfd[1], 1);
		int dn = open("/dev/null", O_RDWR);
		if (dn >= 0) { dup2(dn, 0); dup2(dn, 2); if (dn > 2) close(dn); }
		close(pfd[0]); close(pfd[1]);
		if (tip == 5 && arg && strchr(arg, ' '))
			execl(bin, "kk-arac", "wifi-kesif", "--pasif", (char *)NULL);
		else
			execl(bin, "kk-arac", arg, (char *)NULL);
		_exit(127);
	}
	close(pfd[1]);
	int fl = fcntl(pfd[0], F_GETFL, 0);
	if (fl >= 0) fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);
	g_ag_pid = pid;
	g_ag_fd = pfd[0];
	g_ag_tip = tip;
	g_ag_bas_ms = mono_ms();
	g_ag_blen = 0;
	g_ag_buf[0] = 0;
	snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "%s", bas_durum);
	g_ag_t = lv_timer_create(arac_ag_tik_cb, 150, NULL);
	arac_boya();
}

static void arac_sekme_yenile(int aksiyon)
{
	char raw[2560];
	arac_sat_temizle();

	if (g_ar_gorunum == 0) {
		arac_hid_liste_yukle();
		arac_nfc_yukle();
		arac_boya();
		return;
	}

	if (g_ar_sek == 0) {		/* HID Betik */
		arac_hid_liste_yukle();
		snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "%s · %d betik hazır",
			 g_hid_gonderim ? "Gönderim açık" : "Gönderim kapalı", g_ar_hid_n);
		for (int i = 0; i < g_ar_hid_n && i < ARAC_SAT_MAX; i++) {
			snprintf(g_ar_sat_v[i].bas, sizeof(g_ar_sat_v[0].bas), "%s", g_ar_hid_ad[i]);
			snprintf(g_ar_sat_v[i].alt, sizeof(g_ar_sat_v[0].alt), "%s", g_ar_hid_acik[i]);
			g_ar_sat_n++;
		}
		if (g_ar_hid_n > 0 && g_ar_hid_sec < g_ar_hid_n) {
			if (g_goruntu_modu) {
				snprintf(g_ar_oniz_met, sizeof(g_ar_oniz_met),
					 "REM Not Defteri aç ve metin yaz\nGUI r\nDELAY 500\nSTRING notepad\nENTER");
			} else {
				char cmd[128];
				snprintf(cmd, sizeof(cmd), "hid-oku %s", g_ar_hid_ad[g_ar_hid_sec]);
				if (arac_komut_calistir(cmd, raw, sizeof(raw)) >= 0 && raw[0])
					snprintf(g_ar_oniz_met, sizeof(g_ar_oniz_met), "%s", raw);
				else
					snprintf(g_ar_oniz_met, sizeof(g_ar_oniz_met), "Betik içeriği okunamadı.");
			}
		} else {
			g_ar_bos_var = 1;
			snprintf(g_ar_bos_y1, sizeof(g_ar_bos_y1), "Kayıtlı betik yok");
			snprintf(g_ar_bos_y2, sizeof(g_ar_bos_y2), "Betik ekledikten sonra Yenile'ye dokun.");
			snprintf(g_ar_oniz_met, sizeof(g_ar_oniz_met), "Betik yok.");
		}
	} else if (g_ar_sek == 1) {	/* Cevre Tarama v3 (Wi-Fi | Bluetooth) */
		if (g_ar_cevre_alt == 0) {
			if (g_goruntu_modu) {
				static const char *const w_ad[4] = { "Ev-Agi-5G", "Ev-Agi-2G", "Komsu-Ag", "Misafir-Acik" };
				static const char *const w_al[4] = { "Kanal 36 · 5 GHz · WPA2", "Kanal 1 · 2,4 GHz · WPA2", "Kanal 11 · 2,4 GHz · WEP", "Kanal 1 · 2,4 GHz · Açık" };
				static const int w_db[4] = { -49, -61, -72, -81 };
				static const int w_kl[4] = { 1, 1, 1, 0 };
				static const char *const w_uy[4] = { "", "", "Eski şifreleme", "Açık ağ" };
				for (int i = 0; i < 4; i++) {
					struct ar_sat_veri *sv = &g_ar_sat_v[g_ar_sat_n++];
					snprintf(sv->bas, sizeof(sv->bas), "%s", w_ad[i]);
					snprintf(sv->alt, sizeof(sv->alt), "%s", w_al[i]);
					snprintf(sv->ek_id, sizeof(sv->ek_id), "%s", w_ad[i]);
					sv->sinyal = ar_dbm_kademe(w_db[i]);
					sv->kilit = w_kl[i];
					if (w_uy[i][0]) {
						snprintf(sv->rozet[0], sizeof(sv->rozet[0]), "⚠ %s", w_uy[i]);
						sv->rozet_ok[0] = 2;
						sv->rozet_n = 1;
					}
				}
				snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "4 ağ · en boş kanal 6 · 2 uyarı");
				snprintf(g_ar_wifi_ayrinti, sizeof(g_ar_wifi_ayrinti),
					 "Bağlı ağ: Kanal 36 (5 GHz) · 80 MHz · −49 dBm · 433 Mbit/s\n\n"
					 "2,4 GHz kanal doluluğu:\n"
					 "  Kanal 1: 2 ağ   ·   Kanal 6: 0 ağ (en boş)   ·   Kanal 11: 1 ağ\n"
					 "5 GHz en boş öneri: Kanal 36\n\n"
					 "Kanal önerisi: 2,4 GHz için Kanal 6'yı seç.");
			} else {
				/* G186-D1: Wi-Fi kesif arka plan borusundan (LVGL donmaz) */
				arac_ag_baslat(5, aksiyon ? "wifi-kesif" : "wifi-kesif --pasif",
					       aksiyon ? "Wi-Fi ağları taranıyor…" : "Wi-Fi listesi okunuyor…");
				return;
			}
		} else {		/* Bluetooth (BLE) v3 */
			if (g_goruntu_modu) {
				static const char *const b_ad[3] = { "Kulaklık Pro", "Akıllı Saat", "Apple Cihaz" };
				static const char *const b_al[3] = { "Kulaklık · Sony · ••••A1", "Saat · Samsung · ••••B2", "Telefon/Saat · Apple · ••••C3" };
				static const char *const b_id[3] = { "A1B2", "C3D4", "E5F6" };
				static const int b_db[3] = { -54, -68, -81 };
				for (int i = 0; i < 3; i++) {
					struct ar_sat_veri *sv = &g_ar_sat_v[g_ar_sat_n++];
					snprintf(sv->bas, sizeof(sv->bas), "%s", b_ad[i]);
					snprintf(sv->alt, sizeof(sv->alt), "%s", b_al[i]);
					snprintf(sv->ek_id, sizeof(sv->ek_id), "%s", b_id[i]);
					sv->sinyal = ar_dbm_kademe(b_db[i]);
				}
				snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "3 Bluetooth cihazı · bulmak için dokun");
			} else if (!aksiyon) {
				snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "Bluetooth taramaya hazır (kapalıysa otomatik açar)");
				g_ar_bos_var = 1;
				snprintf(g_ar_bos_y1, sizeof(g_ar_bos_y1), "Çevredeki Bluetooth cihazlarını tara");
				snprintf(g_ar_bos_y2, sizeof(g_ar_bos_y2), "Adlı cihazlar üstte, adsız BLE cihazları kapalı grupta listelenir.");
			} else {
				arac_ag_baslat(4, "ble-tara", "Bluetooth açılıyor ve taranıyor…");
				return;
			}
		}
	} else if (g_ar_sek == 2) {	/* Ag Araclari v3 */
		if (g_goruntu_modu) {
			g_ar_ag_guvenilir = 1;
			if (g_ar_ag_gorunum == 1) {
				static const char *const h_ad[4] = { "Kara Kutu", "Makine-A", "Makine-B", "Makine-C" };
				static const char *const h_ip[4] = { "127.0.0.1", "198.51.100.12", "198.51.100.10", "198.51.100.20" };
				static const char *const h_du[4] = { "ACIK", "ACIK", "PORT_KAPALI", "AGDA_YOK" };
				static const char *const h_pt[4] = { "2222", "22, 8600", "", "" };
				for (int i = 0; i < 4; i++) {
					struct ar_sat_veri *sv = &g_ar_sat_v[g_ar_sat_n++];
					snprintf(sv->bas, sizeof(sv->bas), "%s", h_ad[i]);
					snprintf(sv->alt, sizeof(sv->alt), "%s", h_ip[i]);
					snprintf(sv->ek_id, sizeof(sv->ek_id), "%s", h_ip[i]);
					ar_ag_durum_rozet(sv, h_du[i], h_pt[i]);
				}
				snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "Güvenilir ağ · 4 kayıtlı makine kontrol edildi");
			} else {
				static const char *const c_ad[4] = { "Makine-A", "Makine-B", "Makine-C", "Modem" };
				static const char *const c_al[4] = { "198.51.100.10 · Dizüstü · şimdi", "198.51.100.12 · Masaüstü · şimdi", "198.51.100.20 · Dizüstü · 2 dk", "198.51.100.1 · Modem · şimdi" };
				static const char *const c_ip[4] = { "198.51.100.10", "198.51.100.12", "198.51.100.20", "198.51.100.1" };
				for (int i = 0; i < 4; i++) {
					struct ar_sat_veri *sv = &g_ar_sat_v[g_ar_sat_n++];
					snprintf(sv->bas, sizeof(sv->bas), "%s", c_ad[i]);
					snprintf(sv->alt, sizeof(sv->alt), "%s", c_al[i]);
					snprintf(sv->ek_id, sizeof(sv->ek_id), "%s", c_ip[i]);
					snprintf(sv->rozet[0], sizeof(sv->rozet[0]), "Detay ›");
					sv->rozet_ok[0] = 1;
					sv->rozet_n = 1;
				}
				snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "Güvenilir ağ · 4 cihaz · ayrıntı için dokun");
			}
		} else {
			/* G186-D1: 0 ms yerel guvenilir-ag kontrolu (senkron popen yok!) */
			g_ar_ag_guvenilir = guvenilir_ag_hizli_kontrol();
			if (!g_ar_ag_guvenilir && (aksiyon == 0 || aksiyon == 1)) {
				snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "Güvenilir ağ dışı");
				g_ar_bos_var = 1;
				snprintf(g_ar_bos_y1, sizeof(g_ar_bos_y1), "Etkin ağ taraması bu ağda kapalı");
				snprintf(g_ar_bos_y2, sizeof(g_ar_bos_y2),
					 "Kendi ağındaysan Ayarlar > Wi-Fi > Güvenilir Ağ'ı aç.");
			} else if (aksiyon == 0 || aksiyon == 1) {	/* Agdaki cihazlar */
				g_ar_ag_gorunum = 0;
				if (aksiyon == 0) {
					snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi),
						 "Güvenilir ağ · taramaya hazır");
					g_ar_bos_var = 1;
					snprintf(g_ar_bos_y1, sizeof(g_ar_bos_y1), "Ağdaki cihazları keşfet");
					snprintf(g_ar_bos_y2, sizeof(g_ar_bos_y2),
						 "Cihazları görmek için Ağdaki Cihazlar'a dokun.");
				} else {
					arac_ag_baslat(1, "ag-cihazlar", "Ağ taranıyor… (0 bulundu)");
					return;
				}
			} else if (aksiyon == 2) {	/* Kayitli makineler (4 ayri durum, arka plan) */
				g_ar_ag_gorunum = 1;
				arac_ag_baslat(2, "ag-kontrol", "Makineler yoklanıyor… (0 bulundu)");
				return;
			} else {			/* Internet & Hiz testi (arka plan) */
				g_ar_ag_gorunum = 2;
				arac_ag_baslat(3, "ag-internet", "İnternet test ediliyor…");
				return;
			}
		}
	} else if (g_ar_sek == 3) {	/* USB Host */
		if (g_goruntu_modu || aksiyon == 0) {
			snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "Takılı USB aygıtı yok");
			g_ar_bos_var = 1;
			snprintf(g_ar_bos_y1, sizeof(g_ar_bos_y1), "OTG kablosuyla bir USB bellek tak");
			snprintf(g_ar_bos_y2, sizeof(g_ar_bos_y2), "Bellek salt okunur açılır; USB-TTL için Seri Konsol'a dokun.");
		} else if (aksiyon == 1) {
			arac_komut_calistir("usb-depolama", raw, sizeof(raw));
			char *p = raw;
			while (*p && g_ar_sat_n < ARAC_SAT_MAX) {
				char *nl = strchr(p, '\n'); if (nl) *nl = 0;
				if (*p && !strstr(p, "bulunamadi") && !strstr(p, "takili degil")) {
					struct ar_sat_veri *sv = &g_ar_sat_v[g_ar_sat_n++];
					snprintf(sv->bas, sizeof(sv->bas), "%.68s", p);
				}
				if (!nl) break;
				p = nl + 1;
			}
			if (g_ar_sat_n > 0) {
				snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "USB bellek okundu · %d öğe", g_ar_sat_n);
			} else {
				snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "Takılı USB bellek yok");
				g_ar_bos_var = 1;
				snprintf(g_ar_bos_y1, sizeof(g_ar_bos_y1), "OTG kablosuyla bir USB bellek tak");
				snprintf(g_ar_bos_y2, sizeof(g_ar_bos_y2), "Bellek takılıyken USB Bellek Oku'ya dokun.");
			}
		} else {
			arac_komut_calistir("usb-seri", raw, sizeof(raw));
			char *p = raw;
			while (*p && g_ar_sat_n < ARAC_SAT_MAX) {
				char *nl = strchr(p, '\n'); if (nl) *nl = 0;
				if (*p && !strstr(p, "bulunamadi") && !strstr(p, "yok")) {
					struct ar_sat_veri *sv = &g_ar_sat_v[g_ar_sat_n++];
					snprintf(sv->bas, sizeof(sv->bas), "%.68s", p);
				}
				if (!nl) break;
				p = nl + 1;
			}
			if (g_ar_sat_n > 0) {
				snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "Seri konsol okundu · %d satır", g_ar_sat_n);
			} else {
				snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "USB-seri aygıtı bulunamadı");
				g_ar_bos_var = 1;
				snprintf(g_ar_bos_y1, sizeof(g_ar_bos_y1), "OTG kablosuyla bir USB-seri aygıt tak");
				snprintf(g_ar_bos_y2, sizeof(g_ar_bos_y2), "Bağlandıktan sonra Seri Konsol'a dokun.");
			}
		}
	} else if (g_ar_sek == 4) {	/* NFC v3 */
		arac_nfc_yukle();
		if (g_nfc_kip == 4)
			snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "Sürekli okuma etkin · kartları sırayla yaklaştır");
		else if (g_nfc_kip != 0)
			snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "NFC işlemi çalışıyor…");
		else if (g_ar_nfc_acik && g_nfc_son.gecerli) {
			const char *nt = !strcmp(g_nfc_son.ndef_tip, "uri") ? "bağlantı içeriyor" :
					 (!strcmp(g_nfc_son.ndef_tip, "metin") ? "metin içeriyor" :
					  (!strcmp(g_nfc_son.ndef_tip, "wifi") ? "Wi-Fi bilgisi içeriyor" :
					   (!strcmp(g_nfc_son.ndef_tip, "vcard") ? "kartvizit içeriyor" : "boş")));
			if (g_nfc_son.bellek_b > 0)
				snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "%s · %d bayt · %s",
					 g_nfc_son.aile, g_nfc_son.bellek_b, nt);
			else
				snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "%s · %s · %d kayıtlı etiket",
					 g_nfc_son.aile, g_nfc_son.tek, g_ar_nfc_n);
		} else if (g_ar_nfc_acik)
			snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "NFC açık (2 dk boşta kapanır) · %d kayıtlı etiket", g_ar_nfc_n);
		else
			snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "%s", g_ar_nfc_kapanis);
		if (!g_ar_nfc_acik && g_nfc_kip == 0) {
			snprintf(g_ar_nfc_son_y1, sizeof(g_ar_nfc_son_y1), "%s", g_ar_nfc_kapanis);
			snprintf(g_ar_nfc_son_y2, sizeof(g_ar_nfc_son_y2), "Başlamak için NFC Güç anahtarını aç.");
		} else if (g_ar_nfc_acik && g_nfc_kip == 0 && !g_nfc_son.gecerli) {
			snprintf(g_ar_nfc_son_y1, sizeof(g_ar_nfc_son_y1), "Okumaya hazır");
			snprintf(g_ar_nfc_son_y2, sizeof(g_ar_nfc_son_y2), "Kartı arkaya yaslayıp Etiket Oku'ya dokun.");
		} else if (g_ar_nfc_acik && g_nfc_son.gecerli) {
			nfc_kart_metin_guncelle(g_ar_nfc_son_y1, sizeof(g_ar_nfc_son_y1),
						g_ar_nfc_son_y2, sizeof(g_ar_nfc_son_y2));
		}
		for (int i = 0; i < g_ar_nfc_n && i < ARAC_SAT_MAX; i++) {
			snprintf(g_ar_sat_v[i].bas, sizeof(g_ar_sat_v[0].bas), "%s", g_ar_nfc_ad[i]);
			snprintf(g_ar_sat_v[i].alt, sizeof(g_ar_sat_v[0].alt), "%s", g_ar_nfc_ozet[i]);
			g_ar_sat_n++;
		}
	}
	arac_boya();
}

static void arac_duzen_uygula(void)
{
	int LW, LH, i;
	if (!g_pg_arac) return;
	LW = g_yon ? 2312 : 1080;
	LH = g_yon ? 1080 : 2312;

	/* Ust sag ⓘ dugmesi */
	lv_obj_set_pos(g_ar_bilgi_btn, LW - KENAR - 76, 20);
	if (g_ar_gorunum == 1) lv_obj_remove_flag(g_ar_bilgi_btn, LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(g_ar_bilgi_btn, LV_OBJ_FLAG_HIDDEN);

	/* ⓘ bilgi penceresi */
	int bkw = g_yon ? 960 : (KART_W - 24);
	int bkh = 460;
	lv_obj_set_size(g_ar_bilgi_kap, bkw, bkh);
	lv_obj_set_pos(g_ar_bilgi_kap, (LW - bkw) / 2, g_yon ? 170 : 320);
	lv_obj_set_width(g_ar_bilgi_met, bkw - 64);
	lv_obj_align(g_ar_bilgi_kapa, LV_ALIGN_BOTTOM_RIGHT, -28, -24);

	/* G177-B: Ayrinti / Bulucu / Islemler modal penceresi */
	if (g_ar_mod_kap) {
		int mw = g_yon ? 1280 : (KART_W - 12);
		int mh = g_yon ? 760 : 1060;
		lv_obj_set_size(g_ar_mod_kap, mw, mh);
		lv_obj_set_pos(g_ar_mod_kap, (LW - mw) / 2, g_yon ? 140 : 280);
		lv_obj_set_width(g_ar_mod_bas, mw - 220);
		lv_obj_set_pos(g_ar_mod_bas, 32, 26);
		lv_obj_set_pos(g_ar_mod_kapa, mw - 188, 18);
		int my = 96;
		if (g_ar_mod == 2 && g_ar_mod_buyuk_y[0]) {
			lv_obj_remove_flag(g_ar_mod_buyuk, LV_OBJ_FLAG_HIDDEN);
			lv_obj_set_pos(g_ar_mod_buyuk, 32, my);
			lv_obj_set_width(g_ar_mod_buyuk, mw - 64);
			my += 112;
		} else {
			lv_obj_add_flag(g_ar_mod_buyuk, LV_OBJ_FLAG_HIDDEN);
		}
		int bn = 0;
		for (i = 0; i < ARAC_MOD_BTN_N; i++)
			if (!lv_obj_has_flag(g_ar_mod_btn[i], LV_OBJ_FLAG_HIDDEN)) bn++;
		int by0 = mh - 28;
		if (bn > 0) {
			int cols = (bn <= 2) ? bn : (g_yon ? 3 : 2);
			int rows = (bn + cols - 1) / cols;
			int gap = 16;
			int bw = (mw - 64 - (cols - 1) * gap) / cols;
			int bh = 74;
			by0 = mh - 28 - rows * bh - (rows - 1) * gap;
			int bi = 0;
			for (i = 0; i < ARAC_MOD_BTN_N; i++) {
				if (!lv_obj_has_flag(g_ar_mod_btn[i], LV_OBJ_FLAG_HIDDEN)) {
					int r = bi / cols, c = bi % cols;
					lv_obj_set_size(g_ar_mod_btn[i], bw, bh);
					lv_obj_set_pos(g_ar_mod_btn[i], 32 + c * (bw + gap), by0 + r * (bh + gap));
					bi++;
				}
			}
		}
		int sh_m = by0 - my - 20;
		if (sh_m < 120) sh_m = 120;
		lv_obj_set_pos(g_ar_mod_scroll, 32, my);
		lv_obj_set_size(g_ar_mod_scroll, mw - 64, sh_m);
		lv_obj_set_pos(g_ar_mod_met, 0, 0);
		lv_obj_set_width(g_ar_mod_met, mw - 76);
	}

	if (g_ar_gorunum == 0) {
		/* Ana sayfa: 5 buyuk kutucuk (dikey 2 sutun, yatay 3 sutun) */
		lv_obj_remove_flag(g_ar_ana_kap, LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(g_ar_det_kap, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_pos(g_ar_ana_kap, KENAR, 136);
		lv_obj_set_size(g_ar_ana_kap, LW - 2 * KENAR, LH - UST_H - 160);
		int cols = g_yon ? 3 : 2;
		int gap = 24;
		int aw = LW - 2 * KENAR;
		int cw = (aw - (cols - 1) * gap) / cols;
		int ch = g_yon ? 330 : 340;
		for (i = 0; i < ARAC_KUTU_N; i++) {
			int r = i / cols, c = i % cols;
			lv_obj_set_size(g_ar_kutu[i], cw, ch);
			lv_obj_set_pos(g_ar_kutu[i], c * (cw + gap), r * (ch + gap));
			lv_obj_set_pos(g_ar_kutu_chip[i], 32, 32);
			lv_obj_set_pos(g_ar_kutu_ad[i], 32, 152);
			lv_obj_set_width(g_ar_kutu_ad[i], cw - 64);
			lv_obj_set_pos(g_ar_kutu_dur[i], 32, 218);
			lv_obj_set_width(g_ar_kutu_dur[i], cw - 64);
		}
		return;
	}

	/* Detay sayfasi: yatayda iki sutun (sol=durum+dugmeler, sag=sonuclar), dikeyde ust/alt */
	lv_obj_add_flag(g_ar_ana_kap, LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(g_ar_det_kap, LV_OBJ_FLAG_HIDDEN);
	int dy = 132, dw = LW - 2 * KENAR, dh = LH - UST_H - dy - 24;
	lv_obj_set_pos(g_ar_det_kap, KENAR, dy);
	lv_obj_set_size(g_ar_det_kap, dw, dh);

	int sol_w = g_yon ? 780 : dw;
	int sag_x = g_yon ? (sol_w + 32) : 0;
	int sag_w = g_yon ? (dw - sag_x) : dw;

	lv_obj_set_pos(g_ar_sol_kap, 0, 0);
	lv_obj_set_width(g_ar_sol_kap, sol_w);

	int y = 0;
	lv_obj_set_pos(g_ar_durum_et, 4, y);
	lv_obj_set_width(g_ar_durum_et, sol_w - 8);
	y += 50;

	if (g_ar_sek == 0 || g_ar_sek == 4) {
		lv_obj_remove_flag(g_ar_sw_kap, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_pos(g_ar_sw_kap, 0, y);
		lv_obj_set_size(g_ar_sw_kap, sol_w, 88);
		lv_obj_set_width(g_ar_sw_alt, sol_w - 370);
		lv_obj_align(g_ar_sw_btn, LV_ALIGN_RIGHT_MID, -20, 0);
		y += 104;
	} else {
		lv_obj_add_flag(g_ar_sw_kap, LV_OBJ_FLAG_HIDDEN);
	}

	if (g_ar_sek == 1) {
		lv_obj_remove_flag(g_ar_seg_kap, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_pos(g_ar_seg_kap, 0, y);
		lv_obj_set_size(g_ar_seg_kap, sol_w, 80);
		int sw2 = (sol_w - 20) / 2;
		lv_obj_set_size(g_ar_seg_btn[0], sw2, 64);
		lv_obj_set_pos(g_ar_seg_btn[0], 8, 8);
		lv_obj_set_size(g_ar_seg_btn[1], sw2, 64);
		lv_obj_set_pos(g_ar_seg_btn[1], 12 + sw2, 8);
		y += 96;
	} else {
		lv_obj_add_flag(g_ar_seg_kap, LV_OBJ_FLAG_HIDDEN);
	}

	if (g_ar_sek == 4) {
		lv_obj_remove_flag(g_ar_ipucu_et, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_pos(g_ar_ipucu_et, 4, y);
		lv_obj_set_width(g_ar_ipucu_et, sol_w - 8);
		y += 46;
	} else {
		lv_obj_add_flag(g_ar_ipucu_et, LV_OBJ_FLAG_HIDDEN);
	}

	/* TEK buyuk ana dugme (tam genislik) */
	lv_obj_set_pos(g_ar_ana_btn, 0, y);
	lv_obj_set_size(g_ar_ana_btn, sol_w, 94);
	y += 110;

	/* Ikincil dugmeler (kucuk ve cerceveli) */
	int ik_n = 0;
	for (i = 0; i < 2; i++)
		if (!lv_obj_has_flag(g_ar_ik_btn[i], LV_OBJ_FLAG_HIDDEN)) ik_n++;
	if (ik_n > 0) {
		int ibw = (sol_w - (ik_n - 1) * 16) / ik_n;
		int ix = 0;
		for (i = 0; i < 2; i++) {
			if (!lv_obj_has_flag(g_ar_ik_btn[i], LV_OBJ_FLAG_HIDDEN)) {
				lv_obj_set_size(g_ar_ik_btn[i], ibw, 72);
				lv_obj_set_pos(g_ar_ik_btn[i], ix * (ibw + 16), y);
				ix++;
			}
		}
		y += 88;
	}

	/* HID onizleme acilir/kapanir karti */
	if (g_ar_sek == 0 && g_ar_hid_oniz) {
		lv_obj_remove_flag(g_ar_oniz_kart, LV_OBJ_FLAG_HIDDEN);
		int oh = g_yon ? 220 : 210;
		lv_obj_set_pos(g_ar_oniz_kart, 0, y);
		lv_obj_set_size(g_ar_oniz_kart, sol_w, oh);
		lv_obj_set_width(g_ar_oniz_et, sol_w - 44);
		y += oh + 16;
	} else {
		lv_obj_add_flag(g_ar_oniz_kart, LV_OBJ_FLAG_HIDDEN);
	}

	lv_obj_set_height(g_ar_sol_kap, g_yon ? dh : y);

	/* Sonuc listesi konteyneri */
	int sy0 = g_yon ? 0 : (y + 8);
	int sh = g_yon ? dh : (dh - sy0);
	if (sh < 280) sh = 280;
	lv_obj_set_pos(g_ar_son_kap, sag_x, sy0);
	lv_obj_set_size(g_ar_son_kap, sag_w, sh);

	int ry = 0;
	/* NFC sonuc karti */
	if (g_ar_sek == 4) {
		lv_obj_remove_flag(g_ar_nfc_son_kart, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_pos(g_ar_nfc_son_kart, 0, ry);
		lv_obj_set_size(g_ar_nfc_son_kart, sag_w, 134);
		lv_obj_set_width(g_ar_nfc_son_bas, sag_w - 56);
		lv_obj_set_width(g_ar_nfc_son_alt, sag_w - 56);
		ry += 150;
	} else {
		lv_obj_add_flag(g_ar_nfc_son_kart, LV_OBJ_FLAG_HIDDEN);
	}

	/* Bos durum karti */
	if (g_ar_bos_var) {
		lv_obj_remove_flag(g_ar_bos_kart, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_pos(g_ar_bos_kart, 0, ry);
		lv_obj_set_size(g_ar_bos_kart, sag_w, 270);
		lv_obj_set_pos(g_ar_bos_sym, (sag_w - 72) / 2, 34);
		lv_obj_set_width(g_ar_bos_bas, sag_w - 64);
		lv_obj_set_pos(g_ar_bos_bas, 32, 128);
		lv_obj_set_width(g_ar_bos_alt, sag_w - 64);
		lv_obj_set_pos(g_ar_bos_alt, 32, 182);
		for (i = 0; i < ARAC_SAT_MAX; i++)
			lv_obj_add_flag(g_ar_sat[i], LV_OBJ_FLAG_HIDDEN);
		return;
	}
	lv_obj_add_flag(g_ar_bos_kart, LV_OBJ_FLAG_HIDDEN);

	/* Satir kartlari */
	for (i = 0; i < ARAC_SAT_MAX; i++) {
		if (i < g_ar_sat_n) {
			struct ar_sat_veri *sv = &g_ar_sat_v[i];
			int rh = (sv->alt[0] || sv->rozet_n) ? 104 : 82;
			lv_obj_remove_flag(g_ar_sat[i], LV_OBJ_FLAG_HIDDEN);
			lv_obj_set_pos(g_ar_sat[i], 0, ry);
			lv_obj_set_size(g_ar_sat[i], sag_w, rh);

			int rx = sag_w - 24;
			if (sv->kilit) {
				rx -= 32;
				lv_obj_remove_flag(g_ar_sat_kilit[i], LV_OBJ_FLAG_HIDDEN);
				lv_obj_set_pos(g_ar_sat_kilit[i], rx, (rh - 32) / 2);
				rx -= 14;
			} else {
				lv_obj_add_flag(g_ar_sat_kilit[i], LV_OBJ_FLAG_HIDDEN);
			}
			if (sv->sinyal > 0) {
				rx -= 48;
				lv_obj_remove_flag(g_ar_sat_bar[i], LV_OBJ_FLAG_HIDDEN);
				lv_obj_set_pos(g_ar_sat_bar[i], rx, (rh - 34) / 2);
				rx -= 18;
			} else {
				lv_obj_add_flag(g_ar_sat_bar[i], LV_OBJ_FLAG_HIDDEN);
			}
			for (int r = 0; r < ARAC_ROZET_MAX; r++) {
				if (r < sv->rozet_n) {
					int ridx = sv->rozet_n - 1 - r;
					int rw2 = (int)strlen(sv->rozet[ridx]) * 14 + 34;
					if (rw2 < 110) rw2 = 110;
					if (rw2 > 260) rw2 = 260;
					rx -= rw2;
					lv_obj_remove_flag(g_ar_sat_roz[i][ridx], LV_OBJ_FLAG_HIDDEN);
					lv_obj_set_size(g_ar_sat_roz[i][ridx], rw2, 46);
					lv_obj_set_pos(g_ar_sat_roz[i][ridx], rx, (rh - 46) / 2);
					rx -= 10;
				} else {
					lv_obj_add_flag(g_ar_sat_roz[i][r], LV_OBJ_FLAG_HIDDEN);
				}
			}
			int tw = rx - 28 - 12;
			if (tw < 180) tw = 180;
			lv_obj_set_width(g_ar_sat_bas[i], tw);
			lv_obj_set_pos(g_ar_sat_bas[i], 28, sv->alt[0] ? 16 : 22);

			if (sv->alt[0]) {
				lv_obj_remove_flag(g_ar_sat_alt[i], LV_OBJ_FLAG_HIDDEN);
				lv_obj_set_width(g_ar_sat_alt[i], tw);
				lv_obj_set_pos(g_ar_sat_alt[i], 28, 56);
			} else {
				lv_obj_add_flag(g_ar_sat_alt[i], LV_OBJ_FLAG_HIDDEN);
			}
			ry += rh + 14;
		} else {
			lv_obj_add_flag(g_ar_sat[i], LV_OBJ_FLAG_HIDDEN);
		}
	}
}

static void arac_boya(void)
{
	const struct tema *t = &TM;
	int i;

	if (!g_pg_arac) return;
	lv_obj_set_style_bg_color(g_pg_arac, lv_color_hex(t->zemin), 0);
	arac_sayfa_baslik_guncelle();

	/* ⓘ bilgi dugmesi & penceresi */
	lv_obj_set_style_bg_color(g_ar_bilgi_btn, lv_color_hex(t->panel), 0);
	lv_obj_set_style_border_width(g_ar_bilgi_btn, 2, 0);
	lv_obj_set_style_border_color(g_ar_bilgi_btn, lv_color_hex(t->panel_kenar), 0);
	yazi_renk(g_ar_bilgi_btn_et, t->sayfa_metin);

	if (g_ar_gorunum == 1 && g_ar_bilgi_acik) {
		char bm[512];
		arac_bilgi_metin_hazirla(bm, sizeof(bm));
		yazi_if(g_ar_bilgi_met, bm);
		lv_obj_set_style_bg_color(g_ar_bilgi_kap, lv_color_hex(t->panel), 0);
		lv_obj_set_style_border_width(g_ar_bilgi_kap, 3, 0);
		lv_obj_set_style_border_color(g_ar_bilgi_kap, lv_color_hex(0x64748B), 0);
		yazi_renk(g_ar_bilgi_bas, t->sayfa_metin);
		yazi_renk(g_ar_bilgi_met, t->sayfa_alt);
		lv_obj_set_style_bg_color(g_ar_bilgi_kapa, lv_color_hex(t->seg_kapali), 0);
		lv_obj_set_style_border_width(g_ar_bilgi_kapa, 2, 0);
		lv_obj_set_style_border_color(g_ar_bilgi_kapa, lv_color_hex(t->panel_kenar), 0);
		yazi_renk(g_ar_bilgi_kapa_et, t->sayfa_metin);
		lv_obj_remove_flag(g_ar_bilgi_kap, LV_OBJ_FLAG_HIDDEN);
		lv_obj_move_foreground(g_ar_bilgi_kap);
	} else {
		lv_obj_add_flag(g_ar_bilgi_kap, LV_OBJ_FLAG_HIDDEN);
	}

	/* G177-B: Ayrinti / Bulucu / Islemler modal penceresi */
	if (g_ar_gorunum == 1 && g_ar_mod != 0 && g_ar_mod_kap) {
		const char *mb_y[ARAC_MOD_BTN_N] = { NULL, NULL, NULL, NULL, NULL, NULL };
		int mb_v[ARAC_MOD_BTN_N] = { 0 };
		if (g_ar_mod == 2 && g_ar_bul_tur == 1) {
			mb_y[0] = "Ad Ver";
		} else if (g_ar_mod == 3) {
			mb_y[0] = "Uyandır (WoL)"; mb_v[0] = 1;
			mb_y[1] = "Tekrar Yokla";
		} else if (g_ar_mod == 4) {
			static const char *const sab_kisa[5] = { "Bağlantı", "Metin", "Wi-Fi", "Panel", "Son İçerik" };
			static char sbl[48];
			snprintf(sbl, sizeof(sbl), "Şablon: %s", sab_kisa[g_nfc_sablon % 5]);
			mb_y[0] = g_nfc_uid_goster ? "UID Gizle" : "UID Göster";
			mb_y[1] = "Ham Döküm";
			mb_y[2] = "Adla Kaydet";
			mb_y[3] = sbl;
			mb_y[4] = "Boş Etikete Yaz"; mb_v[4] = 1;
			mb_y[5] = "Taklit / Karşılaştır";
		} else if (g_ar_mod == 5) {
			mb_y[0] = "İşlemlere Dön";
		}
		lv_obj_set_style_bg_color(g_ar_mod_kap, lv_color_hex(t->panel), 0);
		lv_obj_set_style_border_width(g_ar_mod_kap, 3, 0);
		lv_obj_set_style_border_color(g_ar_mod_kap, lv_color_hex(t->vurgu), 0);
		yazi_if(g_ar_mod_bas, g_ar_mod_bas_y);
		yazi_renk(g_ar_mod_bas, t->sayfa_metin);
		yazi_if(g_ar_mod_buyuk, g_ar_mod_buyuk_y);
		yazi_renk(g_ar_mod_buyuk, t->vurgu);
		yazi_if(g_ar_mod_met, g_ar_mod_met_y);
		yazi_renk(g_ar_mod_met, t->sayfa_alt);
		lv_obj_set_style_bg_color(g_ar_mod_kapa, lv_color_hex(t->seg_kapali), 0);
		lv_obj_set_style_border_width(g_ar_mod_kapa, 2, 0);
		lv_obj_set_style_border_color(g_ar_mod_kapa, lv_color_hex(t->panel_kenar), 0);
		yazi_renk(g_ar_mod_kapa_et, t->sayfa_metin);
		for (i = 0; i < ARAC_MOD_BTN_N; i++) {
			if (mb_y[i]) {
				lv_obj_remove_flag(g_ar_mod_btn[i], LV_OBJ_FLAG_HIDDEN);
				yazi_if(g_ar_mod_btn_et[i], mb_y[i]);
				lv_obj_set_style_bg_color(g_ar_mod_btn[i], lv_color_hex(mb_v[i] ? t->vurgu : t->seg_kapali), 0);
				lv_obj_set_style_border_width(g_ar_mod_btn[i], mb_v[i] ? 0 : 2, 0);
				lv_obj_set_style_border_color(g_ar_mod_btn[i], lv_color_hex(t->panel_kenar), 0);
				yazi_renk(g_ar_mod_btn_et[i], mb_v[i] ? t->seg_acik_tx : t->sayfa_metin);
			} else {
				lv_obj_add_flag(g_ar_mod_btn[i], LV_OBJ_FLAG_HIDDEN);
			}
		}
		lv_obj_remove_flag(g_ar_mod_kap, LV_OBJ_FLAG_HIDDEN);
		lv_obj_move_foreground(g_ar_mod_kap);
	} else if (g_ar_mod_kap) {
		lv_obj_add_flag(g_ar_mod_kap, LV_OBJ_FLAG_HIDDEN);
	}

	/* Ana sayfa 5 kutucuk */
	{
		char kdur[ARAC_KUTU_N][64];
		snprintf(kdur[0], sizeof(kdur[0]), "HID · %s", g_hid_gonderim ? "Gönderim açık" : "Gönderim kapalı");
		snprintf(kdur[1], sizeof(kdur[1]), "Wi-Fi · Kanal · Bluetooth");
		snprintf(kdur[2], sizeof(kdur[2]), "Cihazlar · Port · WoL · Hız");
		snprintf(kdur[3], sizeof(kdur[3]), "Bellek · Seri konsol");
		snprintf(kdur[4], sizeof(kdur[4]), "NFC · %s", g_ar_nfc_acik ? "Açık" : "Kapalı");
		for (i = 0; i < ARAC_KUTU_N; i++) {
			uint32_t chip_c = t->chip_var ? t->chip[i] : t->kart[i % 8];
			lv_obj_set_style_bg_color(g_ar_kutu[i], lv_color_hex(t->panel), 0);
			lv_obj_set_style_border_width(g_ar_kutu[i], 2, 0);
			lv_obj_set_style_border_color(g_ar_kutu[i], lv_color_hex(t->panel_kenar), 0);
			lv_obj_set_style_bg_color(g_ar_kutu_chip[i], lv_color_hex(chip_c), 0);
			yazi_renk(g_ar_kutu_ad[i], t->sayfa_metin);
			yazi_if(g_ar_kutu_dur[i], kdur[i]);
			yazi_renk(g_ar_kutu_dur[i], t->sayfa_alt);
			lv_obj_invalidate(g_ar_kutu_sym[i]);
		}
	}

	/* Detay sayfasi renk ve metinleri */
	yazi_if(g_ar_durum_et, g_ar_durum_yazi[0] ? g_ar_durum_yazi : "Hazır");
	yazi_renk(g_ar_durum_et, t->sayfa_metin);
	yazi_renk(g_ar_ipucu_et, t->sayfa_alt);

	/* Anahtar karti (HID Gonderim veya NFC Guc) — yesil YALNIZ acik durumda */
	lv_obj_set_style_bg_color(g_ar_sw_kap, lv_color_hex(t->panel), 0);
	lv_obj_set_style_border_width(g_ar_sw_kap, 2, 0);
	lv_obj_set_style_border_color(g_ar_sw_kap, lv_color_hex(t->panel_kenar), 0);
	yazi_renk(g_ar_sw_ad, t->sayfa_metin);
	yazi_renk(g_ar_sw_alt, t->sayfa_alt);
	if (g_ar_sek == 0) {
		yazi_if(g_ar_sw_ad, "Gönderim");
		yazi_if(g_ar_sw_alt, arac_wink_aktif() ? "Win+K" : "USB");
		lv_obj_set_style_bg_color(g_ar_sw_btn, lv_color_hex(g_hid_gonderim ? t->vurgu : t->seg_kapali), 0);
		yazi_if(g_ar_sw_btn_et, g_hid_gonderim ? "AÇIK" : "KAPALI");
		yazi_renk(g_ar_sw_btn_et, g_hid_gonderim ? t->seg_acik_tx : t->sayfa_metin);
	} else if (g_ar_sek == 4) {
		yazi_if(g_ar_sw_ad, "NFC Güç");
		yazi_if(g_ar_sw_alt, g_ar_nfc_acik ? "Açık" : "Kapalı");
		lv_obj_set_style_bg_color(g_ar_sw_btn, lv_color_hex(g_ar_nfc_acik ? t->vurgu : t->seg_kapali), 0);
		yazi_if(g_ar_sw_btn_et, g_ar_nfc_acik ? "AÇIK" : "KAPALI");
		yazi_renk(g_ar_sw_btn_et, g_ar_nfc_acik ? t->seg_acik_tx : t->sayfa_metin);
	}

	/* Cevre Tarama 2 parcali secici (Wi-Fi | Bluetooth — notr secim, yesil DEGIL) */
	lv_obj_set_style_bg_color(g_ar_seg_kap, lv_color_hex(t->panel), 0);
	lv_obj_set_style_border_width(g_ar_seg_kap, 2, 0);
	lv_obj_set_style_border_color(g_ar_seg_kap, lv_color_hex(t->panel_kenar), 0);
	for (i = 0; i < 2; i++) {
		int sec = (i == g_ar_cevre_alt);
		lv_obj_set_style_bg_color(g_ar_seg_btn[i], lv_color_hex(sec ? t->seg_kapali : t->panel), 0);
		lv_obj_set_style_border_width(g_ar_seg_btn[i], sec ? 2 : 0, 0);
		lv_obj_set_style_border_color(g_ar_seg_btn[i], lv_color_hex(0x64748B), 0);
		yazi_renk(g_ar_seg_et[i], sec ? t->sayfa_metin : t->sayfa_alt);
	}

	/* TEK buyuk ana dugme (yesil) + kucuk cerceveli ikincil dugmeler */
	{
		const char *ana_y = "Çalıştır";
		const char *ik_y[2] = { NULL, NULL };
		int kilitli = 0;

		int iptal_mod = 0;
		if (g_ar_sek == 0) {
			ana_y = "Betiği Çalıştır";
			ik_y[0] = "Yenile";
			ik_y[1] = g_ar_hid_oniz ? "Önizleme ▴" : "Önizleme ▾";
			kilitli = !g_hid_gonderim || g_ar_hid_n == 0;
		} else if (g_ar_sek == 1) {
			if (g_ar_cevre_alt == 1 && g_ag_tip == 4) {
				ana_y = "Taramayı İptal Et";
				iptal_mod = 1;
			} else {
				ana_y = g_ar_cevre_alt == 0 ? "Wi-Fi Tara" : "Bluetooth Tara";
			}
			if (g_ar_cevre_alt == 0) {
				ik_y[0] = "Kanal & Ayrıntı";
				ik_y[1] = "Sinyal Bulucu";
			} else {
				ik_y[0] = "Cihaz Bulucu";
				ik_y[1] = "Ad Ver";
			}
		} else if (g_ar_sek == 2) {
			if (g_ag_tip >= 1 && g_ag_tip <= 3) {
				ana_y = "Taramayı İptal Et";
				iptal_mod = 1;
			} else {
				ana_y = "Ağdaki Cihazları Tara";
				kilitli = !g_ar_ag_guvenilir;
			}
			ik_y[0] = "Kayıtlı Makineler";
			ik_y[1] = "İnternet & Hız";
		} else if (g_ar_sek == 3) {
			ana_y = "USB Bellek Oku";
			ik_y[0] = "Seri Konsol";
		} else if (g_ar_sek == 4) {
			ana_y = (g_nfc_kip == 1) ? "Durdur" : "Etiket Oku";
			ik_y[0] = (g_nfc_kip == 4) ? "Durdur" : "Sürekli Oku";
			ik_y[1] = "İşlemler / Yaz";
			kilitli = !g_ar_nfc_acik;
		}

		yazi_if(g_ar_ana_btn_et, ana_y);
		lv_obj_set_style_bg_color(g_ar_ana_btn,
			lv_color_hex(iptal_mod ? 0xC0392B : (kilitli ? t->seg_kapali : t->vurgu)), 0);
		lv_obj_set_style_border_width(g_ar_ana_btn, 0, 0);
		yazi_renk(g_ar_ana_btn_et,
			iptal_mod ? 0xFFFFFF : (kilitli ? t->sayfa_alt : t->seg_acik_tx));

		for (i = 0; i < 2; i++) {
			if (ik_y[i]) {
				int ik_kil = (g_ar_sek == 4 && !g_ar_nfc_acik);
				lv_obj_remove_flag(g_ar_ik_btn[i], LV_OBJ_FLAG_HIDDEN);
				yazi_if(g_ar_ik_et[i], ik_y[i]);
				lv_obj_set_style_bg_color(g_ar_ik_btn[i], lv_color_hex(t->panel), 0);
				lv_obj_set_style_border_width(g_ar_ik_btn[i], 2, 0);
				lv_obj_set_style_border_color(g_ar_ik_btn[i], lv_color_hex(t->panel_kenar), 0);
				yazi_renk(g_ar_ik_et[i], ik_kil ? t->sayfa_alt : t->sayfa_metin);
			} else {
				lv_obj_add_flag(g_ar_ik_btn[i], LV_OBJ_FLAG_HIDDEN);
			}
		}
	}

	/* HID onizleme karti */
	lv_obj_set_style_bg_color(g_ar_oniz_kart, lv_color_hex(t->panel), 0);
	lv_obj_set_style_border_width(g_ar_oniz_kart, 2, 0);
	lv_obj_set_style_border_color(g_ar_oniz_kart, lv_color_hex(t->panel_kenar), 0);
	yazi_if(g_ar_oniz_et, g_ar_oniz_met[0] ? g_ar_oniz_met : "—");
	yazi_renk(g_ar_oniz_et, t->sayfa_alt);

	/* NFC sonuc karti */
	lv_obj_set_style_bg_color(g_ar_nfc_son_kart, lv_color_hex(t->panel), 0);
	lv_obj_set_style_border_width(g_ar_nfc_son_kart, 2, 0);
	lv_obj_set_style_border_color(g_ar_nfc_son_kart, lv_color_hex(t->panel_kenar), 0);
	yazi_if(g_ar_nfc_son_bas, g_ar_nfc_son_y1);
	yazi_if(g_ar_nfc_son_alt, g_ar_nfc_son_y2);
	yazi_renk(g_ar_nfc_son_bas, t->sayfa_metin);
	yazi_renk(g_ar_nfc_son_alt, t->sayfa_alt);

	/* Bos durum karti */
	lv_obj_set_style_bg_color(g_ar_bos_kart, lv_color_hex(t->panel), 0);
	lv_obj_set_style_border_width(g_ar_bos_kart, 2, 0);
	lv_obj_set_style_border_color(g_ar_bos_kart, lv_color_hex(t->panel_kenar), 0);
	yazi_if(g_ar_bos_bas, g_ar_bos_y1);
	yazi_if(g_ar_bos_alt, g_ar_bos_y2);
	yazi_renk(g_ar_bos_bas, t->sayfa_metin);
	yazi_renk(g_ar_bos_alt, t->sayfa_alt);
	lv_obj_invalidate(g_ar_bos_sym);

	/* Sonuc satir kartlari — secili liste ogesi dolgu DEGIL, ince yesil kenarlik */
	for (i = 0; i < g_ar_sat_n && i < ARAC_SAT_MAX; i++) {
		struct ar_sat_veri *sv = &g_ar_sat_v[i];
		int sec = (g_ar_sek == 0 && i == g_ar_hid_sec) || (g_ar_sek == 4 && i == g_ar_nfc_sec);
		lv_obj_set_style_bg_color(g_ar_sat[i], lv_color_hex(t->panel), 0);
		lv_obj_set_style_border_width(g_ar_sat[i], sec ? 3 : 2, 0);
		lv_obj_set_style_border_color(g_ar_sat[i], lv_color_hex(sec ? t->vurgu : t->panel_kenar), 0);
		yazi_if(g_ar_sat_bas[i], sv->bas);
		yazi_renk(g_ar_sat_bas[i], t->sayfa_metin);
		yazi_if(g_ar_sat_alt[i], sv->alt);
		yazi_renk(g_ar_sat_alt[i], t->sayfa_alt);
		lv_obj_invalidate(g_ar_sat_bar[i]);
		lv_obj_invalidate(g_ar_sat_kilit[i]);
		for (int r = 0; r < sv->rozet_n && r < ARAC_ROZET_MAX; r++) {
			uint32_t rc = (sv->rozet_ok[r] == 1) ? t->vurgu :
				      (sv->rozet_ok[r] == 2 ? 0xF59E0B :
				      (sv->rozet_ok[r] == 4 ? t->sayfa_alt : 0xF87171));
			yazi_if(g_ar_sat_roz_et[i][r], sv->rozet[r]);
			lv_obj_set_style_bg_color(g_ar_sat_roz[i][r], lv_color_hex(t->zemin), 0);
			lv_obj_set_style_border_width(g_ar_sat_roz[i][r], 2, 0);
			lv_obj_set_style_border_color(g_ar_sat_roz[i][r], lv_color_hex(rc), 0);
			yazi_renk(g_ar_sat_roz_et[i][r], sv->rozet_ok[r] == 1 ? t->sayfa_metin : rc);
		}
	}
	arac_duzen_uygula();
}

static void arac_kutu_cb(lv_event_t *e)
{
	int s = (int)(intptr_t)lv_event_get_user_data(e);
	if (!tap_ok() || s < 0 || s >= ARAC_KUTU_N) return;
	arac_ag_durdur(0);
	arac_bulucu_durdur();
	g_ar_mod = 0;
	g_ar_sek = s;
	g_ar_gorunum = 1;
	g_ar_bilgi_acik = 0;
	arac_maske_guncelle();
	arac_sekme_yenile(0);
}

static void arac_bilgi_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok()) return;
	g_ar_bilgi_acik = !g_ar_bilgi_acik;
	arac_boya();
}

static void arac_mod_kapa_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok()) return;
	arac_bulucu_durdur();
	g_ar_mod = 0;
	arac_boya();
}

static void arac_mod_btn_cb(lv_event_t *e)
{
	int idx = (int)(intptr_t)lv_event_get_user_data(e);
	char raw[512] = "";
	if (!tap_ok()) return;

	if (g_ar_mod == 2 && g_ar_bul_tur == 1 && idx == 0) {
		/* BLE cihaza ad ver (onceden tanimli sade etiket dongusu) */
		static const char *const adlar[6] = { "Kulaklık", "Saat", "Hoparlör", "Klavye", "Takipçi", "Cihazım" };
		const char *yad = adlar[g_ar_bul_ad_idx++ % 6];
		char cmd[128];
		snprintf(cmd, sizeof(cmd), "ble-ad-ver %s %s", g_ar_bul_hedef, yad);
		arac_komut_calistir(cmd, raw, sizeof(raw));
		snprintf(g_ar_bul_ad, sizeof(g_ar_bul_ad), "%s", yad);
		toast_goster("Bluetooth cihaz adı kaydedildi");
		arac_bulucu_tik_cb(NULL);
		return;
	}
	if (g_ar_mod == 3) {
		if (idx == 0) {
			char cmd[96];
			snprintf(cmd, sizeof(cmd), "ag-wol %s", g_ar_ag_sec_ip);
			arac_komut_calistir(cmd, raw, sizeof(raw));
			const char *msj = strchr(raw, '|');
			toast_goster(msj ? msj + 1 : "Uyandırma paketi gönderildi");
		} else if (idx == 1) {
			arac_ag_detay_ac(g_ar_ag_sec_ip, g_ar_ag_sec_ad);
		}
		return;
	}
	if (g_ar_mod == 5 && idx == 0) {
		arac_nfc_islemler_ac();
		return;
	}
	if (g_ar_mod == 4) {
		const char *nbin = yol("KK_NFC_BIN", "/usr/local/sbin/kk-nfc");
		g_nfc_son_etk_ms = mono_ms();
		if (idx == 0) {		/* UID Goster / Gizle */
			g_nfc_uid_goster = !g_nfc_uid_goster;
			nfc_kart_metin_guncelle(g_ar_nfc_son_y1, sizeof(g_ar_nfc_son_y1),
						g_ar_nfc_son_y2, sizeof(g_ar_nfc_son_y2));
			arac_nfc_islemler_ac();
		} else if (idx == 1) {	/* Ham Dokum */
			arac_nfc_dokum_ac();
		} else if (idx == 2) {	/* Adla Kaydet */
			char cmd[128], ad[40];
			snprintf(ad, sizeof(ad), "etiket-%d", g_ar_nfc_n + 1);
			snprintf(cmd, sizeof(cmd), "olustur %s metin Kara-Kutu-Kayit", ad);
			nfc_komut_calistir(cmd, raw, sizeof(raw));
			arac_nfc_yukle();
			toast_goster("Etiket kaydedildi");
			arac_nfc_islemler_ac();
		} else if (idx == 3) {	/* Sablon degistir */
			g_nfc_sablon = (g_nfc_sablon + 1) % 5;
			arac_nfc_islemler_ac();
		} else if (idx == 4) {	/* Bos Etikete Yaz */
			if (!g_ar_nfc_acik) { toast_goster("Önce NFC gücünü açın"); return; }
			if (g_nfc_son.gecerli && g_nfc_son.banka_veya_ulasim) {
				toast_goster("Ulaşım/banka kartına yazma kapalı");
				return;
			}
			g_ar_mod = 0;
			int sb = g_nfc_sablon % 5;
			if (sb == 0) {
				const char *av[] = { nbin, "yaz", "uri", "https://github.com/if-kurt/kara-kutu", "10", NULL };
				nfc_islem_baslat(2, av, "Bağlantı yazılıyor (10 sn)…", "Boş etiketi arkaya yasla (ulaşım/banka kapalı).");
			} else if (sb == 1) {
				const char *av[] = { nbin, "yaz", "metin", "Kara Kutu NFC Etiketi", "10", NULL };
				nfc_islem_baslat(2, av, "Metin yazılıyor (10 sn)…", "Boş etiketi arkaya yasla.");
			} else if (sb == 2) {
				/* Kendi agi: SSID wpa_cli'den alinir, sifre gunluge ASLA yazilmaz */
				char ssid[40] = "KaraKutu-WiFi", psk[68] = "";
				char wbuf[128];
				FILE *wf = fopen("/etc/wpa_supplicant/wpa_supplicant-wlan0.conf", "r");
				if (wf) {
					char ln[160];
					while (fgets(ln, sizeof(ln), wf)) {
						char *q = strstr(ln, "ssid=\"");
						if (q) { sscanf(q + 6, "%39[^\"]", ssid); }
						q = strstr(ln, "psk=\"");
						if (q) { sscanf(q + 5, "%63[^\"]", psk); }
					}
					fclose(wf);
				}
				snprintf(wbuf, sizeof(wbuf), "%s|WPA2|%s", ssid, psk);
				const char *av[] = { nbin, "yaz", "wifi", wbuf, "10", NULL };
				nfc_islem_baslat(2, av, "Wi-Fi etiketi yazılıyor (10 sn)…", "Boş etiketi arkaya yasla (şifre günlüğe yazılmaz).");
				memset(wbuf, 0, sizeof(wbuf));
				memset(psk, 0, sizeof(psk));
			} else if (sb == 3) {
				const char *av[] = { nbin, "yaz", "panel", "panel", "10", NULL };
				nfc_islem_baslat(2, av, "Panel bağlantısı yazılıyor (10 sn)…", "Boş etiketi arkaya yasla.");
			} else {
				const char *av[] = { nbin, "yaz", "dosya", "son-okunan", "10", NULL };
				nfc_islem_baslat(2, av, "İçerik boş etikete yazılıyor (10 sn)…", "Yalnız içerik yazılır (UID değil).");
			}
		} else if (idx == 5) {	/* Taklit veya Kayitliyla Karsilastir */
			if (!g_ar_nfc_acik) { toast_goster("Önce NFC gücünü açın"); return; }
			if (g_ar_nfc_n <= 0) { toast_goster("Önce kayıtlı etiket gerekli"); return; }
			const char *ad = g_ar_nfc_ad[g_ar_nfc_sec];
			if (g_nfc_son.gecerli) {
				char cmd[128];
				snprintf(cmd, sizeof(cmd), "karsilastir son-okunan %s", ad);
				nfc_komut_calistir(cmd, raw, sizeof(raw));
				const char *msj = strchr(raw, '|');
				toast_goster(msj ? msj + 1 : "Karşılaştırıldı");
			}
			g_ar_mod = 0;
			const char *av[] = { nbin, "taklit", ad, "30", NULL };
			char b2[128];
			snprintf(b2, sizeof(b2), "Etiket: %s · Okuyucuyu yaklaştır (30 sn)…", ad);
			nfc_islem_baslat(3, av, "Kart taklidi (NDEF) aktif", b2);
		}
	}
}

static void arac_seg_cb(lv_event_t *e)
{
	int s = (int)(intptr_t)lv_event_get_user_data(e);
	if (!tap_ok() || (s != 0 && s != 1) || s == g_ar_cevre_alt) return;
	arac_ag_durdur(0);
	arac_bulucu_durdur();
	g_ar_mod = 0;
	g_ar_cevre_alt = s;
	arac_maske_guncelle();
	arac_sekme_yenile(0);
}

static void arac_sat_cb(lv_event_t *e)
{
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	if (!tap_ok() || i < 0 || i >= g_ar_sat_n) return;
	if (g_ar_sek == 0 && i < g_ar_hid_n) {
		g_ar_hid_sec = i;
		arac_sekme_yenile(0);
	} else if (g_ar_sek == 1) {
		if (!strcmp(g_ar_sat_v[i].ek_id, "__ADSIZ_GRUP__")) {
			g_ar_ble_adsiz_acik = !g_ar_ble_adsiz_acik;
			arac_ble_liste_kur();
			arac_boya();
		} else if (g_ar_sat_v[i].ek_id[0]) {
			arac_bulucu_ac(g_ar_cevre_alt, g_ar_sat_v[i].ek_id, g_ar_sat_v[i].bas);
		}
	} else if (g_ar_sek == 2) {
		if (g_ar_sat_v[i].ek_id[0] && strcmp(g_ar_sat_v[i].ek_id, "127.0.0.1") != 0)
			arac_ag_detay_ac(g_ar_sat_v[i].ek_id, g_ar_sat_v[i].bas);
	} else if (g_ar_sek == 4 && i < g_ar_nfc_n) {
		g_ar_nfc_sec = i;
		g_nfc_son_etk_ms = mono_ms();
		arac_boya();
	}
}

static void arac_sw_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok()) return;
	if (g_ar_sek == 4) {
		char raw[256];
		nfc_islem_durdur();
		if (!g_ar_nfc_acik) {
			nfc_komut_calistir("ac", raw, sizeof(raw));
			arac_nfc_yukle();
			g_nfc_son_etk_ms = mono_ms();
			g_nfc_uid_goster = 0;
			toast_goster(g_ar_nfc_acik ? "NFC açıldı (2 dk boşta kapanır)" : "NFC açılamadı");
			snprintf(g_ar_nfc_son_y1, sizeof(g_ar_nfc_son_y1), "%s", g_ar_nfc_acik ? "Okumaya hazır" : "NFC açılamadı");
			snprintf(g_ar_nfc_son_y2, sizeof(g_ar_nfc_son_y2), "%s",
				 g_ar_nfc_acik ? "Kartı arkaya yaslayıp Etiket Oku'ya dokun." : "Tekrar deneyin.");
			arac_sekme_yenile(0);
		} else {
			nfc_kapat_neden("elle");
			toast_goster("NFC kapatıldı (elle)");
		}
		return;
	}
	if (!g_hid_gonderim) {
		if (hid_anahtar_yaz(1) != 0) {
			toast_goster("Gönderim anahtarı açılamadı");
			return;
		}
		g_hid_gonderim = 1;
	} else {
		g_hid_gonderim = 0;
		hid_anahtar_yaz(0);
	}
	arac_sekme_yenile(0);
}

static void arac_aksiyon_yap(int idx)
{
	char raw[512];
	if (g_ar_sek == 0) {		/* HID Betik (dokunulmadi) */
		if (idx == 0) {
			if (!g_hid_gonderim) { toast_goster("Önce Gönderim anahtarını açın"); return; }
			if (g_ar_hid_n <= 0 || g_ar_hid_sec >= g_ar_hid_n) return;
			char cmd[128];
			snprintf(cmd, sizeof(cmd), "hid-calistir %s %s",
				 g_ar_hid_ad[g_ar_hid_sec], arac_wink_aktif() ? "uibc" : "usb");
			arac_komut_calistir(cmd, raw, sizeof(raw));
			toast_goster(raw[0] ? raw : "Betik çalıştırıldı");
			snprintf(g_ar_durum_yazi, sizeof(g_ar_durum_yazi), "Son işlem: %s", g_ar_hid_ad[g_ar_hid_sec]);
			arac_boya();
		} else if (idx == 1) {
			arac_sekme_yenile(0);
		} else if (idx == 2) {
			g_ar_hid_oniz = !g_ar_hid_oniz;
			arac_boya();
		}
	} else if (g_ar_sek == 1) {	/* Cevre Tarama v3 */
		if (idx == 0) {
			if (g_ar_cevre_alt == 1 && g_ag_tip == 4) {
				arac_ag_durdur(1);
				return;
			}
			arac_sekme_yenile(1);
		} else if (g_ar_cevre_alt == 0 && idx == 1) {
			g_ar_mod = 1;
			g_ar_mod_buyuk_y[0] = 0;
			snprintf(g_ar_mod_bas_y, sizeof(g_ar_mod_bas_y), "Wi-Fi Kanal & Bağlantı Ayrıntısı");
			snprintf(g_ar_mod_met_y, sizeof(g_ar_mod_met_y), "%s",
				 g_ar_wifi_ayrinti[0] ? g_ar_wifi_ayrinti : "Önce Wi-Fi Tara'ya dokun.");
			arac_boya();
		} else if (g_ar_cevre_alt == 0 && idx == 2) {
			if (g_ar_sat_n > 0 && g_ar_sat_v[0].ek_id[0])
				arac_bulucu_ac(0, g_ar_sat_v[0].ek_id, g_ar_sat_v[0].bas);
			else
				toast_goster("Önce bir Wi-Fi ağı tara");
		} else if (g_ar_cevre_alt == 1 && idx == 1) {
			if (g_ar_sat_n > 0 && g_ar_sat_v[0].ek_id[0])
				arac_bulucu_ac(1, g_ar_sat_v[0].ek_id, g_ar_sat_v[0].bas);
			else
				toast_goster("Önce Bluetooth Tara'ya dokun");
		} else if (g_ar_cevre_alt == 1 && idx == 2) {
			if (g_ar_sat_n > 0 && g_ar_sat_v[0].ek_id[0]) {
				arac_bulucu_ac(1, g_ar_sat_v[0].ek_id, g_ar_sat_v[0].bas);
			} else {
				toast_goster("Ad vermek için önce Bluetooth Tara'ya dokun");
			}
		}
	} else if (g_ar_sek == 2) {	/* Ag Araclari v3 */
		if (idx == 0 && g_ag_tip >= 1 && g_ag_tip <= 3) {
			arac_ag_durdur(1);
			return;
		}
		if (idx == 0 && !g_ar_ag_guvenilir) {
			toast_goster("Ayarlar > Wi-Fi > Güvenilir Ağ'ı aç");
			return;
		}
		arac_sekme_yenile(idx + 1);
	} else if (g_ar_sek == 3) {	/* USB Host (dokunulmadi) */
		arac_sekme_yenile(idx + 1);
	} else if (g_ar_sek == 4) {	/* NFC v3 */
		const char *nbin = yol("KK_NFC_BIN", "/usr/local/sbin/kk-nfc");
		if (!g_ar_nfc_acik) { toast_goster("Önce NFC gücünü açın"); return; }
		g_nfc_son_etk_ms = mono_ms();
		if (idx == 0) {
			if (g_nfc_kip == 1) {
				nfc_islem_durdur();
				snprintf(g_ar_nfc_son_y1, sizeof(g_ar_nfc_son_y1), "Okuma durduruldu");
				snprintf(g_ar_nfc_son_y2, sizeof(g_ar_nfc_son_y2), "NFC açık · yeniden okumak için dokun.");
				arac_sekme_yenile(0);
				return;
			}
			const char *av[] = { nbin, "oku", "10", "--kaydet", "son-okunan", NULL };
			nfc_islem_baslat(1, av, "Kart bekleniyor (10 sn)…", "Kartı arkaya, halkanın ortasına düz yasla.");
		} else if (idx == 1) {
			if (g_nfc_kip == 4) {
				nfc_islem_durdur();
				snprintf(g_ar_nfc_son_y1, sizeof(g_ar_nfc_son_y1), "Sürekli okuma durduruldu");
				snprintf(g_ar_nfc_son_y2, sizeof(g_ar_nfc_son_y2), "NFC açık · yeni işlem için dokun.");
				arac_sekme_yenile(0);
				return;
			}
			const char *av[] = { nbin, "oku-surekli", "60", "--kaydet", "son-okunan", NULL };
			nfc_islem_baslat(4, av, "Sürekli okuma etkin (60 sn)…", "Birden fazla kartı sırayla yaklaştırabilirsin.");
		} else if (idx == 2) {
			arac_nfc_islemler_ac();
		}
	}
}

static void arac_ana_btn_cb(lv_event_t *e) { (void)e; if (tap_ok()) arac_aksiyon_yap(0); }
static void arac_ik_btn_cb(lv_event_t *e)
{
	int idx = (int)(intptr_t)lv_event_get_user_data(e);
	if (tap_ok()) arac_aksiyon_yap(idx + 1);
}

static void arac_sayfa_kur(int W)
{
	static const char *const kad[ARAC_KUTU_N] = {
		"HID Betik", "Çevre Tarama", "Ağ Araçları", "USB Host", "NFC"
	};
	int i, r;

	g_pg_arac = sayfa_kap(g_scr, W, "Araçlar");

	/* Sag ust ⓘ bilgi dugmesi */
	g_ar_bilgi_btn = kutu(g_pg_arac, 72, 72, 0, 36);
	lv_obj_add_flag(g_ar_bilgi_btn, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(g_ar_bilgi_btn, arac_bilgi_cb, LV_EVENT_CLICKED, NULL);
	g_ar_bilgi_btn_et = etiket(g_ar_bilgi_btn, f_k30, 0, "i");
	lv_obj_center(g_ar_bilgi_btn_et);

	/* Ana sayfa (5 kutucuk) */
	g_ar_ana_kap = kutu(g_pg_arac, KART_W, 1400, 0, 0);
	lv_obj_set_style_bg_opa(g_ar_ana_kap, LV_OPA_TRANSP, 0);
	for (i = 0; i < ARAC_KUTU_N; i++) {
		g_ar_kutu[i] = kutu(g_ar_ana_kap, 460, 330, 0, 32);
		lv_obj_add_flag(g_ar_kutu[i], LV_OBJ_FLAG_CLICKABLE);
		lv_obj_add_event_cb(g_ar_kutu[i], arac_kutu_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		g_ar_kutu_chip[i] = kutu(g_ar_kutu[i], 96, 96, 0, 26);
		lv_obj_remove_flag(g_ar_kutu_chip[i], LV_OBJ_FLAG_CLICKABLE);
		g_ar_kutu_sym[i] = kutu(g_ar_kutu_chip[i], 72, 72, 0, 0);
		lv_obj_set_style_bg_opa(g_ar_kutu_sym[i], LV_OPA_TRANSP, 0);
		lv_obj_center(g_ar_kutu_sym[i]);
		lv_obj_add_event_cb(g_ar_kutu_sym[i], arac_simge_cizim, LV_EVENT_DRAW_MAIN, (void *)(intptr_t)i);
		g_ar_kutu_ad[i] = etiket(g_ar_kutu[i], f_k40, 0, kad[i]);
		lv_label_set_long_mode(g_ar_kutu_ad[i], LV_LABEL_LONG_DOT);
		g_ar_kutu_dur[i] = etiket(g_ar_kutu[i], f_28, 0, "");
		lv_label_set_long_mode(g_ar_kutu_dur[i], LV_LABEL_LONG_DOT);
	}

	/* Arac detay sayfasi */
	g_ar_det_kap = kutu(g_pg_arac, KART_W, 1800, 0, 0);
	lv_obj_set_style_bg_opa(g_ar_det_kap, LV_OPA_TRANSP, 0);
	lv_obj_add_flag(g_ar_det_kap, LV_OBJ_FLAG_HIDDEN);

	g_ar_sol_kap = kutu(g_ar_det_kap, KART_W, 500, 0, 0);
	lv_obj_set_style_bg_opa(g_ar_sol_kap, LV_OPA_TRANSP, 0);

	g_ar_durum_et = etiket(g_ar_sol_kap, f_30, 0, "Hazır");
	lv_label_set_long_mode(g_ar_durum_et, LV_LABEL_LONG_DOT);

	g_ar_sw_kap = kutu(g_ar_sol_kap, KART_W, 88, 0, 26);
	g_ar_sw_ad = etiket(g_ar_sw_kap, f_k30, 0, "Gönderim");
	lv_obj_align(g_ar_sw_ad, LV_ALIGN_LEFT_MID, 28, 0);
	g_ar_sw_alt = etiket(g_ar_sw_kap, f_28, 0, "");
	lv_label_set_long_mode(g_ar_sw_alt, LV_LABEL_LONG_DOT);
	lv_obj_align(g_ar_sw_alt, LV_ALIGN_LEFT_MID, 220, 0);
	g_ar_sw_btn = kutu(g_ar_sw_kap, 168, 60, 0, 22);
	lv_obj_add_flag(g_ar_sw_btn, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_ar_sw_btn, arac_sw_cb, LV_EVENT_CLICKED, NULL);
	g_ar_sw_btn_et = etiket(g_ar_sw_btn, f_k26, 0, "KAPALI");
	lv_obj_center(g_ar_sw_btn_et);

	g_ar_seg_kap = kutu(g_ar_sol_kap, KART_W, 80, 0, 26);
	for (i = 0; i < 2; i++) {
		g_ar_seg_btn[i] = kutu(g_ar_seg_kap, 400, 64, 0, 20);
		lv_obj_add_flag(g_ar_seg_btn[i], LV_OBJ_FLAG_CLICKABLE);
		lv_obj_add_event_cb(g_ar_seg_btn[i], arac_seg_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		g_ar_seg_et[i] = etiket(g_ar_seg_btn[i], f_k30, 0, i == 0 ? "Wi-Fi" : "Bluetooth");
		lv_obj_center(g_ar_seg_et[i]);
	}

	g_ar_ipucu_et = etiket(g_ar_sol_kap, f_28, 0, "Kartı arkaya, halkanın ortasına düz yasla.");
	lv_label_set_long_mode(g_ar_ipucu_et, LV_LABEL_LONG_DOT);

	g_ar_ana_btn = kutu(g_ar_sol_kap, KART_W, 94, 0, 28);
	lv_obj_add_flag(g_ar_ana_btn, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_style_opa(g_ar_ana_btn, LV_OPA_80, LV_STATE_PRESSED);
	lv_obj_add_event_cb(g_ar_ana_btn, arac_ana_btn_cb, LV_EVENT_CLICKED, NULL);
	g_ar_ana_btn_et = etiket(g_ar_ana_btn, f_k30, 0, "");
	lv_obj_center(g_ar_ana_btn_et);

	for (i = 0; i < 2; i++) {
		g_ar_ik_btn[i] = kutu(g_ar_sol_kap, 320, 72, 0, 22);
		lv_obj_add_flag(g_ar_ik_btn[i], LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_style_opa(g_ar_ik_btn[i], LV_OPA_80, LV_STATE_PRESSED);
		lv_obj_add_event_cb(g_ar_ik_btn[i], arac_ik_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		g_ar_ik_et[i] = etiket(g_ar_ik_btn[i], f_28, 0, "");
		lv_obj_center(g_ar_ik_et[i]);
	}

	g_ar_oniz_kart = kutu(g_ar_sol_kap, KART_W, 210, 0, 24);
	lv_obj_add_flag(g_ar_oniz_kart, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_set_scroll_dir(g_ar_oniz_kart, LV_DIR_VER);
	g_ar_oniz_et = etiket(g_ar_oniz_kart, f_26, 0, "");
	lv_label_set_long_mode(g_ar_oniz_et, LV_LABEL_LONG_WRAP);
	lv_obj_set_pos(g_ar_oniz_et, 22, 18);

	/* Sonuc bolmesi */
	g_ar_son_kap = kutu(g_ar_det_kap, KART_W, 800, 0, 0);
	lv_obj_set_style_bg_opa(g_ar_son_kap, LV_OPA_TRANSP, 0);
	lv_obj_add_flag(g_ar_son_kap, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(g_ar_son_kap, LV_DIR_VER);

	g_ar_nfc_son_kart = kutu(g_ar_son_kap, KART_W, 134, 0, 28);
	lv_obj_add_flag(g_ar_nfc_son_kart, LV_OBJ_FLAG_HIDDEN);
	g_ar_nfc_son_bas = etiket(g_ar_nfc_son_kart, f_k40, 0, "NFC kapalı");
	lv_label_set_long_mode(g_ar_nfc_son_bas, LV_LABEL_LONG_DOT);
	lv_obj_set_pos(g_ar_nfc_son_bas, 28, 22);
	g_ar_nfc_son_alt = etiket(g_ar_nfc_son_kart, f_28, 0, "");
	lv_label_set_long_mode(g_ar_nfc_son_alt, LV_LABEL_LONG_DOT);
	lv_obj_set_pos(g_ar_nfc_son_alt, 28, 76);

	g_ar_bos_kart = kutu(g_ar_son_kap, KART_W, 270, 0, 28);
	lv_obj_add_flag(g_ar_bos_kart, LV_OBJ_FLAG_HIDDEN);
	g_ar_bos_sym = kutu(g_ar_bos_kart, 72, 72, 0, 0);
	lv_obj_set_style_bg_opa(g_ar_bos_sym, LV_OPA_TRANSP, 0);
	lv_obj_add_event_cb(g_ar_bos_sym, arac_bos_simge_cizim, LV_EVENT_DRAW_MAIN, NULL);
	g_ar_bos_bas = etiket(g_ar_bos_kart, f_k30, 0, "");
	lv_obj_set_style_text_align(g_ar_bos_bas, LV_TEXT_ALIGN_CENTER, 0);
	g_ar_bos_alt = etiket(g_ar_bos_kart, f_28, 0, "");
	lv_label_set_long_mode(g_ar_bos_alt, LV_LABEL_LONG_WRAP);
	lv_obj_set_style_text_align(g_ar_bos_alt, LV_TEXT_ALIGN_CENTER, 0);

	for (i = 0; i < ARAC_SAT_MAX; i++) {
		g_ar_sat[i] = kutu(g_ar_son_kap, KART_W, 100, 0, 24);
		lv_obj_add_flag(g_ar_sat[i], LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_event_cb(g_ar_sat[i], arac_sat_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		g_ar_sat_bas[i] = etiket(g_ar_sat[i], f_k30, 0, "");
		lv_label_set_long_mode(g_ar_sat_bas[i], LV_LABEL_LONG_DOT);
		g_ar_sat_alt[i] = etiket(g_ar_sat[i], f_26, 0, "");
		lv_label_set_long_mode(g_ar_sat_alt[i], LV_LABEL_LONG_DOT);
		g_ar_sat_bar[i] = kutu(g_ar_sat[i], 48, 34, 0, 0);
		lv_obj_set_style_bg_opa(g_ar_sat_bar[i], LV_OPA_TRANSP, 0);
		lv_obj_add_flag(g_ar_sat_bar[i], LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_event_cb(g_ar_sat_bar[i], arac_sinyal_cizim, LV_EVENT_DRAW_MAIN, (void *)(intptr_t)i);
		g_ar_sat_kilit[i] = kutu(g_ar_sat[i], 28, 32, 0, 0);
		lv_obj_set_style_bg_opa(g_ar_sat_kilit[i], LV_OPA_TRANSP, 0);
		lv_obj_add_flag(g_ar_sat_kilit[i], LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_event_cb(g_ar_sat_kilit[i], arac_kilit_cizim, LV_EVENT_DRAW_MAIN, (void *)(intptr_t)i);
		for (r = 0; r < ARAC_ROZET_MAX; r++) {
			g_ar_sat_roz[i][r] = kutu(g_ar_sat[i], 112, 46, 0, 16);
			lv_obj_add_flag(g_ar_sat_roz[i][r], LV_OBJ_FLAG_HIDDEN);
			g_ar_sat_roz_et[i][r] = etiket(g_ar_sat_roz[i][r], f_26, 0, "");
			lv_obj_center(g_ar_sat_roz_et[i][r]);
		}
	}

	/* ⓘ teknik bilgi penceresi (en ustte) */
	g_ar_bilgi_kap = kutu(g_pg_arac, 900, 420, 0, 32);
	lv_obj_add_flag(g_ar_bilgi_kap, LV_OBJ_FLAG_HIDDEN);
	g_ar_bilgi_bas = etiket(g_ar_bilgi_kap, f_k40, 0, "Teknik Bilgi");
	lv_obj_set_pos(g_ar_bilgi_bas, 32, 26);
	g_ar_bilgi_met = etiket(g_ar_bilgi_kap, f_28, 0, "");
	lv_label_set_long_mode(g_ar_bilgi_met, LV_LABEL_LONG_WRAP);
	lv_obj_set_pos(g_ar_bilgi_met, 32, 92);
	g_ar_bilgi_kapa = kutu(g_ar_bilgi_kap, 180, 68, 0, 22);
	lv_obj_add_flag(g_ar_bilgi_kapa, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_ar_bilgi_kapa, arac_bilgi_cb, LV_EVENT_CLICKED, NULL);
	g_ar_bilgi_kapa_et = etiket(g_ar_bilgi_kapa, f_k26, 0, "Kapat");
	lv_obj_center(g_ar_bilgi_kapa_et);

	/* G177-B: Ayrinti / Bulucu / Islemler modal penceresi */
	g_ar_mod_kap = kutu(g_pg_arac, 940, 900, 0, 32);
	lv_obj_add_flag(g_ar_mod_kap, LV_OBJ_FLAG_HIDDEN);
	g_ar_mod_bas = etiket(g_ar_mod_kap, f_k30, 0, "Ayrıntı");
	lv_label_set_long_mode(g_ar_mod_bas, LV_LABEL_LONG_DOT);
	g_ar_mod_kapa = kutu(g_ar_mod_kap, 156, 62, 0, 20);
	lv_obj_add_flag(g_ar_mod_kapa, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_ar_mod_kapa, arac_mod_kapa_cb, LV_EVENT_CLICKED, NULL);
	g_ar_mod_kapa_et = etiket(g_ar_mod_kapa, f_k26, 0, "Kapat");
	lv_obj_center(g_ar_mod_kapa_et);
	g_ar_mod_buyuk = etiket(g_ar_mod_kap, f_k64, 0, "");
	lv_obj_set_style_text_align(g_ar_mod_buyuk, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_flag(g_ar_mod_buyuk, LV_OBJ_FLAG_HIDDEN);
	g_ar_mod_scroll = kutu(g_ar_mod_kap, 876, 540, 0, 0);
	lv_obj_set_style_bg_opa(g_ar_mod_scroll, LV_OPA_TRANSP, 0);
	lv_obj_add_flag(g_ar_mod_scroll, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(g_ar_mod_scroll, LV_DIR_VER);
	g_ar_mod_met = etiket(g_ar_mod_scroll, f_28, 0, "");
	lv_label_set_long_mode(g_ar_mod_met, LV_LABEL_LONG_WRAP);
	lv_obj_set_style_text_line_space(g_ar_mod_met, 6, 0);
	for (i = 0; i < ARAC_MOD_BTN_N; i++) {
		g_ar_mod_btn[i] = kutu(g_ar_mod_kap, 280, 74, 0, 22);
		lv_obj_add_flag(g_ar_mod_btn[i], LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_event_cb(g_ar_mod_btn[i], arac_mod_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		g_ar_mod_btn_et[i] = etiket(g_ar_mod_btn[i], f_k26, 0, "");
		lv_obj_center(g_ar_mod_btn_et[i]);
	}
}

static void sayfa_baslik_goster(lv_obj_t *pg, int g)
{
	for (int i = 0; i < g_sayfa_say; i++) {
		if (g_sayfalar[i] == pg) {
			if (g_sayfa_geri[i]) {
				if (g) lv_obj_remove_flag(g_sayfa_geri[i], LV_OBJ_FLAG_HIDDEN);
				else lv_obj_add_flag(g_sayfa_geri[i], LV_OBJ_FLAG_HIDDEN);
			}
			if (g_sayfa_bas[i]) {
				if (g) lv_obj_remove_flag(g_sayfa_bas[i], LV_OBJ_FLAG_HIDDEN);
				else lv_obj_add_flag(g_sayfa_bas[i], LV_OBJ_FLAG_HIDDEN);
			}
			return;
		}
	}
}

static lv_obj_t *ayar_bolum_pg(int b)
{
	switch (b) {
	case 0: return g_pg_pil;
	case 1: return g_ay_ekran_kap;
	case 2: return g_pg_wtara;
	case 3: return g_pg_bt;
	case 4: return g_pg_wdisp;
	case 5: return g_pg_wssh;
	case 6: return g_pg_host;
	case 7: return g_pg_usb;
	case 8: return g_pg_sis;
	default: return g_pg_pil;
	}
}

static void alt_sayfa_yerlestir(lv_obj_t *pg, int sag_bolme);

/* ---------------------------------------------------------------- G179-C: Modem modu sayfasi (sayfa 13) */
struct modem_d {
	char durum[24];
	int sim;
	char rat[16];
	char bant[16];
	int rsrp;
	int sinr;
	int pa_mc;
	int soc_mc;
	int router;
	int istemci;
	int kanal;
	char bant_ap[8];
	uint64_t oturum_b;
	uint64_t toplam_b;
	uint64_t esik_b;
	int kota_uyari;
	int termal_uyari;
	char cokme_neden[64];
};

static struct modem_d g_md;
static lv_obj_t *g_pg_modem, *g_md_k_dur, *g_md_bas, *g_md_alt, *g_md_veri, *g_md_pa, *g_md_ipucu, *g_md_bar;
static lv_obj_t *g_md_ana_btn, *g_md_ana_et;
static lv_obj_t *g_md_rtr_btn, *g_md_rtr_et, *g_md_ag_btn, *g_md_ag_et, *g_md_esik_btn, *g_md_esik_et;
static lv_obj_t *g_md_qr_kap, *g_md_qr_bas, *g_md_qr_alt, *g_md_qr_obj, *g_md_qr_gos, *g_md_qr_gos_et, *g_md_qr_deg, *g_md_qr_deg_et, *g_md_qr_kapa, *g_md_qr_kapa_et;
static int g_md_qr_acik, g_md_qr_goster;
static int g_md_rtr_bekle;	/* G183-E6: 0=yok, 1=aciliyor, 2=kapatiliyor (bayat durum dosyasi dugmeyi geri cevirmez) */
static uint32_t g_md_rtr_ms;

static int modem_parola_kaydet(const char *par, size_t len)
{
	const char *yol_p = yol("KK_MODEM_PAROLA", "/etc/kk-modem/ap-parola");
	char tmp[256];
	int fd;
	size_t i;

	if (!par || len < 8 || len > 63)
		return -1;
	for (i = 0; i < len; i++) {
		unsigned char c = (unsigned char)par[i];
		if (c < 0x20u || c > 0x7eu)
			return -1;
	}
	if (!strcmp(yol_p, "/etc/kk-modem/ap-parola"))
		mkdir("/etc/kk-modem", 0700);
	snprintf(tmp, sizeof(tmp), "%s.tmp", yol_p);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return -1;
	if (fchmod(fd, 0600) != 0 || write(fd, par, len) != (ssize_t)len || write(fd, "\n", 1) != 1 || fsync(fd) != 0) {
		close(fd);
		unlink(tmp);
		return -1;
	}
	close(fd);
	if (rename(tmp, yol_p) != 0) {
		unlink(tmp);
		return -1;
	}
	return 0;
}

static void modem_bayt_yazi(uint64_t b, char *o, size_t n)
{
	if (b >= 1073741824ULL)
		snprintf(o, n, "%.2f GB", (double)b / 1073741824.0);
	else if (b >= 1048576ULL)
		snprintf(o, n, "%.1f MB", (double)b / 1048576.0);
	else
		snprintf(o, n, "%llu KB", (unsigned long long)(b / 1024ULL));
}

static int modem_rsrp_kademe(int rsrp)
{
	if (rsrp <= -900) return 0;
	if (rsrp >= -85) return 4;
	if (rsrp >= -98) return 3;
	if (rsrp >= -110) return 2;
	return 1;
}

static void modem_durum_oku(struct modem_d *m)
{
	char b[512], *p, *tok;

	memset(m, 0, sizeof(*m));
	snprintf(m->durum, sizeof(m->durum), "KAPALI");
	snprintf(m->rat, sizeof(m->rat), "-");
	snprintf(m->bant, sizeof(m->bant), "-");
	snprintf(m->bant_ap, sizeof(m->bant_ap), "-");
	m->rsrp = -999;
	m->sinr = -99;
	m->esik_b = 1073741824ULL;
	if (oku(yol("KK_MODEM_DURUM", "/run/kk-modem/durum"), b, sizeof(b)) < 0)
		return;
	p = b;
	while ((tok = strsep(&p, " \t\r\n")) != NULL) {
		if (!strncmp(tok, "durum=", 6)) snprintf(m->durum, sizeof(m->durum), "%.23s", tok + 6);
		else if (!strncmp(tok, "sim=", 4)) m->sim = atoi(tok + 4);
		else if (!strncmp(tok, "rat=", 4)) snprintf(m->rat, sizeof(m->rat), "%.15s", tok + 4);
		else if (!strncmp(tok, "bant=", 5)) snprintf(m->bant, sizeof(m->bant), "%.15s", tok + 5);
		else if (!strncmp(tok, "rsrp=", 5)) m->rsrp = atoi(tok + 5);
		else if (!strncmp(tok, "sinr=", 5)) m->sinr = atoi(tok + 5);
		else if (!strncmp(tok, "pa_mc=", 6)) m->pa_mc = atoi(tok + 6);
		else if (!strncmp(tok, "soc_mc=", 7)) m->soc_mc = atoi(tok + 7);
		else if (!strncmp(tok, "router=", 7)) m->router = atoi(tok + 7);
		else if (!strncmp(tok, "istemci=", 8)) m->istemci = atoi(tok + 8);
		else if (!strncmp(tok, "kanal=", 6)) m->kanal = atoi(tok + 6);
		else if (!strncmp(tok, "bant_ap=", 8)) snprintf(m->bant_ap, sizeof(m->bant_ap), "%.7s", tok + 8);
		else if (!strncmp(tok, "oturum_b=", 9)) m->oturum_b = strtoull(tok + 9, NULL, 10);
		else if (!strncmp(tok, "toplam_b=", 9)) m->toplam_b = strtoull(tok + 9, NULL, 10);
		else if (!strncmp(tok, "esik_b=", 7)) m->esik_b = strtoull(tok + 7, NULL, 10);
		else if (!strncmp(tok, "kota_uyari=", 11)) m->kota_uyari = atoi(tok + 11);
		else if (!strncmp(tok, "termal_uyari=", 13)) m->termal_uyari = atoi(tok + 13);
	}
	if (oku(yol("KK_MODEM_COKME_NEDEN", "/run/kk-modem/cokme-neden"), b, sizeof(b)) > 0) {
		char *nl = strpbrk(b, "\r\n");
		if (nl) *nl = 0;
		snprintf(m->cokme_neden, sizeof(m->cokme_neden), "%.63s", b);
	}
}

static void modem_bar_cizim(lv_event_t *e)
{
	lv_obj_t *o = lv_event_get_target_obj(e);
	lv_layer_t *ly = lv_event_get_layer(e);
	lv_area_t a;
	int k = modem_rsrp_kademe(g_md.rsrp), i;

	lv_obj_get_coords(o, &a);
	for (i = 0; i < 4; i++) {
		int h = 14 + i * 10;
		lv_draw_rect_dsc_t d;
		lv_area_t r;

		lv_draw_rect_dsc_init(&d);
		d.radius = 4;
		d.bg_opa = LV_OPA_COVER;
		d.bg_color = lv_color_hex(i < k ? TM.vurgu : TM.pasif);
		r.x1 = a.x1 + i * 16;
		r.x2 = r.x1 + 10;
		r.y2 = a.y2;
		r.y1 = r.y2 - h;
		lv_draw_rect(ly, &d, &r);
	}
}

static void modem_arka_komut(const char *arg)
{
	pid_t pid;

	if (g_goruntu_modu)
		return;
	pid = fork();
	if (pid == 0) {
		int fd = open("/dev/null", O_RDWR);
		if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
		execl("/usr/local/sbin/kk-modem-modu", "kk-modem-modu", arg, (char *)NULL);
		_exit(127);
	}
}

static void modem_boya(void);
static void modem_yenile(void);

static void modem_ana_cb(lv_event_t *e)
{
	int acik;

	(void)e;
	if (!tap_ok()) return;
	acik = !strcmp(g_md.durum, "BAGLI") || !strcmp(g_md.durum, "ROUTER_ACIK") || !strcmp(g_md.durum, "HAZIRLANIYOR");
	if (acik) {
		modem_arka_komut("kapat");
		snprintf(g_md.durum, sizeof(g_md.durum), "KAPALI");
		g_md.router = 0;
		toast_goster("Modem kapatılıyor");
	} else {
		modem_arka_komut("ac");
		snprintf(g_md.durum, sizeof(g_md.durum), "HAZIRLANIYOR");
		toast_goster("Modem hazırlanıyor (~1 dk)");
	}
	modem_boya();
}

static void modem_rtr_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok()) return;
	if (g_md_rtr_bekle != 0) {
		toast_goster(g_md_rtr_bekle == 1 ? "Router açılıyor, lütfen bekleyin" : "Router kapatılıyor, lütfen bekleyin");
		return;
	}
	if (!strcmp(g_md.durum, "HAZIRLANIYOR") || !strcmp(g_md.durum, "TERMAL_KESME")) {
		titresim_hata();
		toast_goster("Modem şu an hazır değil");
		return;
	}
	if (g_md.router) {
		g_md_rtr_bekle = 2;
		g_md_rtr_ms = mono_ms();
		modem_arka_komut("router-kapat");
		toast_goster("Router kapatılıyor…");
	} else {
		g_md_rtr_bekle = 1;
		g_md_rtr_ms = mono_ms();
		modem_arka_komut("router-ac");
		toast_goster(!strcmp(g_md.durum, "BAGLI")
			? "Yedek Wi-Fi (KaraKutu-Yedek) açılıyor…"
			: "Yerel AP (internetsiz) açılıyor…");
	}
	modem_boya();
}

static void modem_qr_guncelle(void)
{
	char payload[160], par[64], alt_y[220];

	if (!g_md_qr_obj)
		return;
	if (!g_md_qr_goster) {
		lv_obj_add_flag(g_md_qr_obj, LV_OBJ_FLAG_HIDDEN);
		yazi_if(g_md_qr_alt, "Ağ adı: KaraKutu-Yedek · WPA2-PSK (CCMP)\nParola gizli · Düz metin + QR için Göster'e dokun");
		yazi_if(g_md_qr_gos_et, "Göster");
		return;
	}
	par[0] = 0;
	if (g_goruntu_modu) {
		snprintf(par, sizeof(par), "ORNEK-MASKELI-PAROLA");
	} else if (oku(yol("KK_MODEM_PAROLA", "/etc/kk-modem/ap-parola"), par, sizeof(par)) < 0) {
		snprintf(par, sizeof(par), "HAZIRLANMADI");
	} else {
		char *nl = strpbrk(par, "\r\n");
		if (nl) *nl = 0;
	}
	snprintf(payload, sizeof(payload), "WIFI:T:WPA;S:KaraKutu-Yedek;P:%s;;", par);
	lv_qrcode_update(g_md_qr_obj, payload, (uint32_t)strlen(payload));
	lv_obj_remove_flag(g_md_qr_obj, LV_OBJ_FLAG_HIDDEN);
	snprintf(alt_y, sizeof(alt_y),
		 g_goruntu_modu
			? "Ağ adı: KaraKutu-Yedek · WPA2-PSK\nParola: %s (maskeli örnek)"
			: "Ağ adı: KaraKutu-Yedek · WPA2-PSK\nParola: %s",
		 par);
	yazi_if(g_md_qr_alt, alt_y);
	yazi_if(g_md_qr_gos_et, "Gizle");
	memset(par, 0, sizeof(par));
	memset(payload, 0, sizeof(payload));
}

static void modem_ag_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok()) return;
	g_md_qr_acik = 1;
	g_md_qr_goster = 0;
	modem_qr_guncelle();
	modem_boya();
}

static void modem_qr_gos_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok()) return;
	g_md_qr_goster = !g_md_qr_goster;
	modem_qr_guncelle();
}

static void modem_qr_deg_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok()) return;
	wtara_klv_kapa();
	g_wt_klv_hedef = 1;
	g_wt_klv_kip = 0;
	g_wt_psk_len = 0;
	yazi_if(g_wt_klv_bas, "KaraKutu-Yedek yeni parola (8–63)");
	wtara_klv_guncelle();
	wtara_boya();
	if (g_wt_klv) {
		lv_obj_remove_flag(g_wt_klv, LV_OBJ_FLAG_HIDDEN);
		lv_obj_move_foreground(g_wt_klv);
	}
}

static void modem_qr_kapa_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok()) return;
	g_md_qr_acik = 0;
	g_md_qr_goster = 0;
	modem_boya();
}

static void modem_esik_cb(lv_event_t *e)
{
	static const uint64_t esikler[5] = { 0ULL, 536870912ULL, 1073741824ULL, 2147483648ULL, 5368709120ULL };
	static const char *const adlar[5] = { "Kapalı (Sınırsız)", "500 MB", "1 GB", "2 GB", "5 GB" };
	int i, next = 0;
	char msg[64];

	(void)e;
	if (!tap_ok()) return;
	for (i = 0; i < 5; i++) {
		if (g_md.esik_b == esikler[i]) { next = (i + 1) % 5; break; }
	}
	g_md.esik_b = esikler[next];
	if (g_md.esik_b == 0) g_md.kota_uyari = 0;
	if (!g_goruntu_modu) {
		mkdir("/var/lib/kk-kok", 0755);
		FILE *f = fopen("/var/lib/kk-kok/modem-veri-esik", "w");
		if (f) { fprintf(f, "%llu\n", (unsigned long long)g_md.esik_b); fclose(f); }
	}
	snprintf(msg, sizeof(msg), "Veri eşiği: %s", adlar[next]);
	toast_goster(msg);
	modem_boya();
}

static void modem_boya(void)
{
	const struct tema *t = &TM;
	char bas[96], alt[128], veri[128], pa[96], ob[32], tb[32], eb[32], kart_alt[64];
	int acik;

	if (!g_pg_modem)
		return;
	acik = !strcmp(g_md.durum, "BAGLI") || !strcmp(g_md.durum, "ROUTER_ACIK") || !strcmp(g_md.durum, "HAZIRLANIYOR");

	if (!strcmp(g_md.durum, "SIM_YOK")) {
		snprintf(bas, sizeof(bas), "SIM takılı değil");
		snprintf(alt, sizeof(alt), "SIM kart algılanmadı · Yalnız yerel AP açabilirsin");
		snprintf(kart_alt, sizeof(kart_alt), "SIM yok");
	} else if (!strcmp(g_md.durum, "ONARILIYOR")) {
		snprintf(bas, sizeof(bas), "Kendini onarıyor…");
		snprintf(alt, sizeof(alt), "Modem açılışı başarısız · temiz yeniden başlatma yapılıyor");
		snprintf(kart_alt, sizeof(kart_alt), "Onarılıyor…");
	} else if (!strcmp(g_md.durum, "ONARIM_DURDU")) {
		snprintf(bas, sizeof(bas), "Modem onarımı durdu");
		snprintf(alt, sizeof(alt), "Saatte en çok 1 otomatik onarım · elle yeniden dene");
		snprintf(kart_alt, sizeof(kart_alt), "Onarım durdu");
	} else if (!strcmp(g_md.durum, "VERI_YOK")) {
		snprintf(bas, sizeof(bas), "4G veri doğrulanamadı");
		snprintf(alt, sizeof(alt), "rmnet0 üzerinden internet erişimi kurulamadı");
		snprintf(kart_alt, sizeof(kart_alt), "Veri yok");
	} else if (!strcmp(g_md.durum, "ZAMAN_ASIMI")) {
		snprintf(bas, sizeof(bas), "Zaman aşımı · Kapatıldı");
		snprintf(alt, sizeof(alt), "Modem süre içinde hazır olamadı ve güvenle kapatıldı");
		snprintf(kart_alt, sizeof(kart_alt), "Zaman aşımı");
	} else if (!strcmp(g_md.durum, "KAYIT_YOK")) {
		snprintf(bas, sizeof(bas), "Şebeke kaydı yok");
		snprintf(alt, sizeof(alt), "4G şebekesine kayıt kurulamadı · Tekrar deneyebilirsin");
		snprintf(kart_alt, sizeof(kart_alt), "Kayıt yok");
	} else if (!strcmp(g_md.durum, "COKME_DURDURDU")) {
		snprintf(bas, sizeof(bas), "Önceki açılış çöktü!");
		snprintf(alt, sizeof(alt), "Otomatik devam durduruldu (%s) · Elle açabilirsin",
			 g_md.cokme_neden[0] ? g_md.cokme_neden : "pstore/BFR");
		snprintf(kart_alt, sizeof(kart_alt), "Çökme koruması!");
	} else if (!strcmp(g_md.durum, "HAZIRLANIYOR")) {
		snprintf(bas, sizeof(bas), "Hazırlanıyor (~1 dk)");
		snprintf(alt, sizeof(alt), "Modem başlatılıyor, 4G şebeke aranıyor");
		snprintf(kart_alt, sizeof(kart_alt), "Hazırlanıyor…");
	} else if (!strcmp(g_md.durum, "ROUTER_ACIK")) {
		snprintf(bas, sizeof(bas), "Router açık (%d cihaz)", g_md.istemci);
		snprintf(alt, sizeof(alt), "4G %s · %d dBm · KaraKutu-Yedek (%s K%d)",
			 g_md.bant, g_md.rsrp, g_md.bant_ap, g_md.kanal);
		snprintf(kart_alt, sizeof(kart_alt), "Router açık · %d cihaz", g_md.istemci);
	} else if (!strcmp(g_md.durum, "ROUTER_YALNIZ")) {
		snprintf(bas, sizeof(bas), "AP açık · İnternetsiz (%d cihaz)", g_md.istemci);
		snprintf(alt, sizeof(alt), "Yerel Wi-Fi · KaraKutu-Yedek (%s K%d)",
			 g_md.bant_ap, g_md.kanal);
		snprintf(kart_alt, sizeof(kart_alt), "AP açık (internetsiz)");
	} else if (!strcmp(g_md.durum, "BAGLI")) {
		snprintf(bas, sizeof(bas), "Bağlı · 4G");
		snprintf(alt, sizeof(alt), "Bant %s · %d dBm · SINR %d dB",
			 g_md.bant, g_md.rsrp, g_md.sinr);
		snprintf(kart_alt, sizeof(kart_alt), "Bağlı · 4G (%d dBm)", g_md.rsrp);
	} else if (!strcmp(g_md.durum, "TERMAL_KESME")) {
		snprintf(bas, sizeof(bas), "Sıcaklık kesmesi!");
		snprintf(alt, sizeof(alt), "PA ≥ 65 °C veya SoC ≥ 80 °C · Radyo kapatıldı");
		snprintf(kart_alt, sizeof(kart_alt), "Termal kesme!");
	} else {
		snprintf(bas, sizeof(bas), "Kapalı");
		snprintf(alt, sizeof(alt), "Yedek 4G modem ve Wi-Fi erişim noktası kapalı");
		snprintf(kart_alt, sizeof(kart_alt), "Kapalı");
	}

	modem_bayt_yazi(g_md.oturum_b, ob, sizeof(ob));
	modem_bayt_yazi(g_md.toplam_b, tb, sizeof(tb));
	if (g_md.esik_b == 0) {
		snprintf(veri, sizeof(veri), "Veri: oturum %s · toplam %s (eşik kapalı)", ob, tb);
	} else {
		modem_bayt_yazi(g_md.esik_b, eb, sizeof(eb));
		snprintf(veri, sizeof(veri), "Veri: oturum %s · toplam %s (eşik %s)%s",
			 ob, tb, eb, g_md.kota_uyari ? " · EŞİK AŞILDI" : "");
	}
	if (g_md.pa_mc > 0)
		snprintf(pa, sizeof(pa), "PA sıcaklığı: %.1f °C%s",
			 g_md.pa_mc / 1000.0, g_md.termal_uyari ? " · SICAK UYARISI" : "");
	else
		snprintf(pa, sizeof(pa), "PA sıcaklığı: —");

	yazi_if(g_md_bas, bas);
	yazi_if(g_md_alt, alt);
	yazi_if(g_md_veri, veri);
	yazi_if(g_md_pa, pa);
	yazi_if(g_md_ana_et, acik ? "Modemi Kapat" : "Modemi Aç");
	yazi_if(g_md_rtr_et, g_md_rtr_bekle == 1 ? "Açılıyor…" :
			     (g_md_rtr_bekle == 2 ? "Kapatılıyor…" :
			     (g_md.router ? "Router Kapat" : "Router Aç")));
	if (g_md_esik_et) {
		if (g_md.esik_b == 0)
			yazi_if(g_md_esik_et, "Veri eşiği: Kapalı (Sınırsız) — değiştir");
		else {
			char et_b[80];
			snprintf(et_b, sizeof(et_b), "Veri eşiği: %s — değiştir (Sınırsız / 500 MB–5 GB)", eb);
			yazi_if(g_md_esik_et, et_b);
		}
	}
	if (g_kart[6].alt)
		yazi_if(g_kart[6].alt, kart_alt);
	if (g_kart[6].pill) {
		if (acik || g_md.router) {
			yazi_if(g_kart[6].pill_et, g_md.router ? (acik ? "Router" : "AP") : "4G");
			lv_obj_remove_flag(g_kart[6].pill, LV_OBJ_FLAG_HIDDEN);
		} else if (!strcmp(g_md.durum, "COKME_DURDURDU")) {
			yazi_if(g_kart[6].pill_et, "Uyarı");
			lv_obj_remove_flag(g_kart[6].pill, LV_OBJ_FLAG_HIDDEN);
		} else {
			lv_obj_add_flag(g_kart[6].pill, LV_OBJ_FLAG_HIDDEN);
		}
	}

	lv_obj_set_style_bg_color(g_md_k_dur, lv_color_hex(t->panel), 0);
	lv_obj_set_style_border_width(g_md_k_dur, 2, 0);
	lv_obj_set_style_border_color(g_md_k_dur, lv_color_hex(g_md.termal_uyari ? UYARI_RENK : t->panel_kenar), 0);
	yazi_renk(g_md_bas, g_md.termal_uyari ? UYARI_RENK : t->sayfa_metin);
	yazi_renk(g_md_alt, t->sayfa_alt);
	yazi_renk(g_md_veri, g_md.kota_uyari ? UYARI_RENK : t->sayfa_metin);
	yazi_renk(g_md_pa, g_md.termal_uyari ? UYARI_RENK : t->sayfa_alt);
	yazi_renk(g_md_ipucu, t->sayfa_alt);

	lv_obj_set_style_bg_color(g_md_ana_btn, lv_color_hex(acik ? 0xC0392B : t->vurgu), 0);
	yazi_renk(g_md_ana_et, acik ? 0xFFFFFF : t->seg_acik_tx);

	lv_obj_set_style_bg_color(g_md_rtr_btn, lv_color_hex((g_md.router && g_md_rtr_bekle == 0) ? t->vurgu : t->panel), 0);
	lv_obj_set_style_border_width(g_md_rtr_btn, 2, 0);
	lv_obj_set_style_border_color(g_md_rtr_btn, lv_color_hex((g_md.router || g_md_rtr_bekle != 0) ? t->vurgu : t->panel_kenar), 0);
	yazi_renk(g_md_rtr_et, (g_md.router && g_md_rtr_bekle == 0) ? t->seg_acik_tx : t->sayfa_metin);

	lv_obj_set_style_bg_color(g_md_ag_btn, lv_color_hex(t->panel), 0);
	lv_obj_set_style_border_width(g_md_ag_btn, 2, 0);
	lv_obj_set_style_border_color(g_md_ag_btn, lv_color_hex(t->panel_kenar), 0);
	yazi_renk(g_md_ag_et, t->sayfa_metin);

	lv_obj_set_style_bg_color(g_md_esik_btn, lv_color_hex(t->panel), 0);
	lv_obj_set_style_border_width(g_md_esik_btn, 2, 0);
	lv_obj_set_style_border_color(g_md_esik_btn, lv_color_hex(t->panel_kenar), 0);
	yazi_renk(g_md_esik_et, t->sayfa_metin);

	lv_obj_invalidate(g_md_bar);
	if (g_md_qr_kap) {
		lv_obj_set_style_bg_color(g_md_qr_kap, lv_color_hex(t->panel), 0);
		lv_obj_set_style_border_width(g_md_qr_kap, 3, 0);
		lv_obj_set_style_border_color(g_md_qr_kap, lv_color_hex(t->vurgu), 0);
		yazi_renk(g_md_qr_bas, t->sayfa_metin);
		yazi_renk(g_md_qr_alt, t->sayfa_alt);
		lv_obj_set_style_bg_color(g_md_qr_gos, lv_color_hex(t->vurgu), 0);
		yazi_renk(g_md_qr_gos_et, t->seg_acik_tx);
		if (g_md_qr_deg) {
			lv_obj_set_style_bg_color(g_md_qr_deg, lv_color_hex(t->seg_kapali), 0);
			lv_obj_set_style_border_width(g_md_qr_deg, 2, 0);
			lv_obj_set_style_border_color(g_md_qr_deg, lv_color_hex(t->panel_kenar), 0);
			yazi_renk(g_md_qr_deg_et, t->sayfa_metin);
		}
		lv_obj_set_style_bg_color(g_md_qr_kapa, lv_color_hex(t->seg_kapali), 0);
		yazi_renk(g_md_qr_kapa_et, t->sayfa_metin);
		if (g_md_qr_acik) lv_obj_remove_flag(g_md_qr_kap, LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(g_md_qr_kap, LV_OBJ_FLAG_HIDDEN);
	}
}

static void modem_yenile(void)
{
	if (!g_goruntu_modu) {
		modem_durum_oku(&g_md);
		if (g_md_rtr_bekle == 1 && g_md.router == 1)
			g_md_rtr_bekle = 0;
		else if (g_md_rtr_bekle == 2 && g_md.router == 0)
			g_md_rtr_bekle = 0;
		else if (g_md_rtr_bekle != 0 && mono_ms() - g_md_rtr_ms >= 18000u)
			g_md_rtr_bekle = 0;
	}
	modem_boya();
}

static void modem_sayfa_kur(int W)
{
	g_pg_modem = sayfa_kap(g_scr, W, "Modem modu");

	g_md_k_dur = kutu(g_pg_modem, KART_W, 340, 0, 36);
	lv_obj_set_pos(g_md_k_dur, KENAR, 148);
	g_md_bas = etiket(g_md_k_dur, f_k46, 0, "Kapalı");
	lv_obj_set_pos(g_md_bas, 36, 30);
	g_md_bar = kutu(g_md_k_dur, 68, 48, 0, 0);
	lv_obj_set_style_bg_opa(g_md_bar, LV_OPA_TRANSP, 0);
	lv_obj_align(g_md_bar, LV_ALIGN_TOP_RIGHT, -36, 32);
	lv_obj_add_event_cb(g_md_bar, modem_bar_cizim, LV_EVENT_DRAW_MAIN, NULL);
	g_md_alt = etiket(g_md_k_dur, f_32, 0, "");
	lv_label_set_long_mode(g_md_alt, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(g_md_alt, KART_W - 72);
	lv_obj_set_pos(g_md_alt, 36, 102);
	g_md_veri = etiket(g_md_k_dur, f_30, 0, "");
	lv_label_set_long_mode(g_md_veri, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(g_md_veri, KART_W - 72);
	lv_obj_set_pos(g_md_veri, 36, 194);
	g_md_pa = etiket(g_md_k_dur, f_30, 0, "");
	lv_obj_set_pos(g_md_pa, 36, 266);

	g_md_ipucu = etiket(g_pg_modem, f_28, 0, "SIM'i modem kapalıyken tak/çıkar.");
	lv_obj_set_pos(g_md_ipucu, KENAR + 12, 508);

	g_md_ana_btn = kutu(g_pg_modem, KART_W, 128, 0, 34);
	lv_obj_set_pos(g_md_ana_btn, KENAR, 566);
	lv_obj_add_flag(g_md_ana_btn, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_md_ana_btn, modem_ana_cb, LV_EVENT_CLICKED, NULL);
	g_md_ana_et = etiket(g_md_ana_btn, f_k40, 0, "Modemi Aç");
	lv_obj_center(g_md_ana_et);

	g_md_rtr_btn = kutu(g_pg_modem, 470, 108, 0, 28);
	lv_obj_set_pos(g_md_rtr_btn, KENAR, 720);
	lv_obj_add_flag(g_md_rtr_btn, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_md_rtr_btn, modem_rtr_cb, LV_EVENT_CLICKED, NULL);
	g_md_rtr_et = etiket(g_md_rtr_btn, f_k30, 0, "Router Aç");
	lv_obj_center(g_md_rtr_et);

	g_md_ag_btn = kutu(g_pg_modem, 470, 108, 0, 28);
	lv_obj_set_pos(g_md_ag_btn, KENAR + 498, 720);
	lv_obj_add_flag(g_md_ag_btn, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_md_ag_btn, modem_ag_cb, LV_EVENT_CLICKED, NULL);
	g_md_ag_et = etiket(g_md_ag_btn, f_k30, 0, "Ağ bilgisi");
	lv_obj_center(g_md_ag_et);

	g_md_esik_btn = kutu(g_pg_modem, KART_W, 92, 0, 26);
	lv_obj_set_pos(g_md_esik_btn, KENAR, 854);
	lv_obj_add_flag(g_md_esik_btn, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_md_esik_btn, modem_esik_cb, LV_EVENT_CLICKED, NULL);
	g_md_esik_et = etiket(g_md_esik_btn, f_k30, 0, "Veri eşiği değiştir (500 MB / 1 GB / 2 GB / 5 GB)");
	lv_obj_center(g_md_esik_et);

	/* Ag bilgisi QR + duz metin parola + parola degistir modal katmani */
	g_md_qr_kap = kutu(g_pg_modem, 880, 780, 0, 36);
	lv_obj_center(g_md_qr_kap);
	lv_obj_add_flag(g_md_qr_kap, LV_OBJ_FLAG_HIDDEN);
	g_md_qr_bas = etiket(g_md_qr_kap, f_k40, 0, "Ağ bilgisi (KaraKutu-Yedek)");
	lv_obj_set_pos(g_md_qr_bas, 36, 28);
	g_md_qr_alt = etiket(g_md_qr_kap, f_28, 0, "");
	lv_label_set_long_mode(g_md_qr_alt, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(g_md_qr_alt, 808);
	lv_obj_set_pos(g_md_qr_alt, 36, 92);
	g_md_qr_obj = lv_qrcode_create(g_md_qr_kap);
	lv_qrcode_set_size(g_md_qr_obj, 340);
	lv_qrcode_set_dark_color(g_md_qr_obj, lv_color_hex(0x0B0F14));
	lv_qrcode_set_light_color(g_md_qr_obj, lv_color_hex(0xFFFFFF));
	lv_obj_set_style_border_color(g_md_qr_obj, lv_color_hex(0xFFFFFF), 0);
	lv_obj_set_style_border_width(g_md_qr_obj, 12, 0);
	lv_obj_align(g_md_qr_obj, LV_ALIGN_TOP_MID, 0, 232);
	lv_obj_add_flag(g_md_qr_obj, LV_OBJ_FLAG_HIDDEN);
	g_md_qr_gos = kutu(g_md_qr_kap, 240, 92, 0, 26);
	lv_obj_set_pos(g_md_qr_gos, 36, 656);
	lv_obj_add_flag(g_md_qr_gos, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_md_qr_gos, modem_qr_gos_cb, LV_EVENT_CLICKED, NULL);
	g_md_qr_gos_et = etiket(g_md_qr_gos, f_k26, 0, "Göster");
	lv_obj_center(g_md_qr_gos_et);
	g_md_qr_deg = kutu(g_md_qr_kap, 296, 92, 0, 26);
	lv_obj_set_pos(g_md_qr_deg, 292, 656);
	lv_obj_add_flag(g_md_qr_deg, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_md_qr_deg, modem_qr_deg_cb, LV_EVENT_CLICKED, NULL);
	g_md_qr_deg_et = etiket(g_md_qr_deg, f_k26, 0, "Parola değiştir");
	lv_obj_center(g_md_qr_deg_et);
	g_md_qr_kapa = kutu(g_md_qr_kap, 240, 92, 0, 26);
	lv_obj_set_pos(g_md_qr_kapa, 604, 656);
	lv_obj_add_flag(g_md_qr_kapa, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_md_qr_kapa, modem_qr_kapa_cb, LV_EVENT_CLICKED, NULL);
	g_md_qr_kapa_et = etiket(g_md_qr_kapa, f_k26, 0, "Kapat");
	lv_obj_center(g_md_qr_kapa_et);

	modem_durum_oku(&g_md);
}

/* ================================================================ G181-B: Bilgisayarlar Paneli (LAN :8600) */
#define PC_MAX 4
struct pc_bilgi {
	char ad[32];
	char host[48];
	char cpu_ad[48];
	char gpu_ad[48];
	char disk[64];
	char net_tip[24];
	char hata[64];
	int online;
	int latency_ms;
	long last_seen_ts;
	long uptime_s;
	int cpu_10, cpu_t10, ram_10;
	long ram_u, ram_t;
	int gpu_var, gpu_u10, gpu_t10;
	long gpu_mu, gpu_mt;
	int pil_var, pil_pct, pil_sarj;
	int net_d10, net_u10;
};

static struct pc_bilgi g_pc[PC_MAX];
static int g_pc_n, g_pc_det_idx = -1;
static lv_obj_t *g_pg_pc, *g_pc_k[PC_MAX], *g_pc_ad[PC_MAX], *g_pc_pill[PC_MAX], *g_pc_pill_et[PC_MAX];
static lv_obj_t *g_pc_metin[PC_MAX], *g_pc_alt[PC_MAX];
static lv_obj_t *g_pc_det_kap, *g_pc_det_bas, *g_pc_det_scroll, *g_pc_det_icerik, *g_pc_det_kapa, *g_pc_det_kapa_et;

static const char *pc_j_bul(const char *s, const char *end, const char *k)
{
	char pat[48];
	const char *p;
	snprintf(pat, sizeof(pat), "\"%s\"", k);
	p = strstr(s, pat);
	if (!p || (end && p >= end)) return NULL;
	p += strlen(pat);
	while (p < end && (*p == ' ' || *p == '\t' || *p == ':' || *p == '\r' || *p == '\n')) p++;
	return p;
}

static int pc_j_str(const char *s, const char *end, const char *k, char *out, size_t n)
{
	const char *p = pc_j_bul(s, end, k);
	size_t i = 0;
	if (!p || *p != '"') return 0;
	p++;
	while (p < end && *p && *p != '"' && i + 1 < n) {
		if (*p == '\\' && p + 1 < end) p++;
		out[i++] = *p++;
	}
	out[i] = 0;
	return 1;
}

static int pc_j_num10(const char *s, const char *end, const char *k, int *out10)
{
	const char *p = pc_j_bul(s, end, k);
	int neg = 0, t = 0, f = 0, any = 0;
	if (!p || !strncmp(p, "null", 4)) return 0;
	if (*p == '-') { neg = 1; p++; }
	while (p < end && *p >= '0' && *p <= '9') { t = t * 10 + (*p - '0'); p++; any = 1; }
	if (p < end && *p == '.') {
		p++;
		if (p < end && *p >= '0' && *p <= '9') { f = *p - '0'; any = 1; }
	}
	if (!any) return 0;
	*out10 = neg ? -(t * 10 + f) : (t * 10 + f);
	return 1;
}

static int pc_j_long(const char *s, const char *end, const char *k, long *out)
{
	const char *p = pc_j_bul(s, end, k);
	long v = 0;
	int neg = 0, any = 0;
	if (!p || !strncmp(p, "null", 4)) return 0;
	if (*p == '-') { neg = 1; p++; }
	while (p < end && *p >= '0' && *p <= '9') { v = v * 10L + (*p - '0'); p++; any = 1; }
	if (!any) return 0;
	*out = neg ? -v : v;
	return 1;
}

static int pc_j_bool(const char *s, const char *end, const char *k)
{
	const char *p = pc_j_bul(s, end, k);
	return (p && !strncmp(p, "true", 4)) ? 1 : 0;
}

static int pc_json_coz(const char *json, struct pc_bilgi *out, int maks)
{
	const char *p = strstr(json, "\"machines\"");
	int n = 0;
	if (!p) return 0;
	p = strchr(p, '[');
	if (!p) return 0;
	while (n < maks) {
		const char *ob = strchr(p, '{'), *oe;
		struct pc_bilgi *m;
		int v10 = 0;
		long vl = 0;
		if (!ob) break;
		oe = strchr(ob, '}');
		if (!oe) break;
		m = &out[n];
		memset(m, 0, sizeof(*m));
		if (!pc_j_str(ob, oe, "name", m->ad, sizeof(m->ad))) { p = oe + 1; continue; }
		m->online = pc_j_bool(ob, oe, "online");
		if (pc_j_long(ob, oe, "latency_ms", &vl)) m->latency_ms = (int)vl;
		(void)pc_j_long(ob, oe, "last_seen_ts", &m->last_seen_ts);
		if (!m->online) {
			pc_j_str(ob, oe, "error", m->hata, sizeof(m->hata));
		} else {
			pc_j_str(ob, oe, "host", m->host, sizeof(m->host));
			pc_j_str(ob, oe, "cpu_name", m->cpu_ad, sizeof(m->cpu_ad));
			pc_j_str(ob, oe, "gpu_name", m->gpu_ad, sizeof(m->gpu_ad));
			pc_j_str(ob, oe, "disk", m->disk, sizeof(m->disk));
			pc_j_str(ob, oe, "net_type", m->net_tip, sizeof(m->net_tip));
			m->cpu_10 = pc_j_num10(ob, oe, "cpu", &v10) ? v10 : -10;
			m->cpu_t10 = pc_j_num10(ob, oe, "cpu_temp", &v10) ? v10 : -10;
			m->ram_10 = pc_j_num10(ob, oe, "ram", &v10) ? v10 : -10;
			(void)pc_j_long(ob, oe, "ram_used_mb", &m->ram_u);
			(void)pc_j_long(ob, oe, "ram_total_mb", &m->ram_t);
			if (pc_j_num10(ob, oe, "gpu_temp", &v10)) { m->gpu_var = 1; m->gpu_t10 = v10; }
			if (pc_j_num10(ob, oe, "gpu_util", &v10)) { m->gpu_var = 1; m->gpu_u10 = v10; }
			(void)pc_j_long(ob, oe, "gpu_mem_used_mb", &m->gpu_mu);
			(void)pc_j_long(ob, oe, "gpu_mem_total_mb", &m->gpu_mt);
			if (pc_j_num10(ob, oe, "battery_pct", &v10)) {
				m->pil_var = 1;
				m->pil_pct = v10 / 10;
				m->pil_sarj = pc_j_bool(ob, oe, "battery_charging");
			}
			(void)pc_j_num10(ob, oe, "net_down_kbs", &m->net_d10);
			(void)pc_j_num10(ob, oe, "net_up_kbs", &m->net_u10);
			(void)pc_j_long(ob, oe, "uptime_s", &m->uptime_s);
		}
		n++;
		p = oe + 1;
	}
	return n;
}

static void pc_son_gorulme_yazi(long ts, long simdi, char *o, size_t n)
{
	long f;
	if (ts <= 0) { snprintf(o, n, "henüz görülmedi"); return; }
	f = simdi - ts;
	if (f < 0) f = 0;
	if (f < 60) snprintf(o, n, "%ld sn önce", f);
	else if (f < 3600) snprintf(o, n, "%ld dk önce", f / 60);
	else if (f < 86400) snprintf(o, n, "%ld sa önce", f / 3600);
	else snprintf(o, n, "%ld gün önce", f / 86400);
}

static void pc_aktif_dokun(void)
{
	FILE *f;
	if (g_goruntu_modu || g_pasif || g_dis_ekran)
		return;
	f = fopen("/run/kk-pc-aktif", "w");
	if (f) { fprintf(f, "%ld\n", (long)time(NULL)); fclose(f); }
}

static void pc_boya(void);

static void pc_kart_cb(lv_event_t *e)
{
	int idx = (int)(intptr_t)lv_event_get_user_data(e);
	if (!tap_ok() || idx < 0 || idx >= g_pc_n) return;
	g_pc_det_idx = idx;
	pc_boya();
}

static void pc_det_kapa_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok()) return;
	g_pc_det_idx = -1;
	pc_boya();
}

static void pc_boya(void)
{
	const struct tema *t = &TM;
	long simdi = g_goruntu_modu ? 1798470000L : (long)time(NULL);
	int i, acik_n = 0;
	char kalt[64];

	if (!g_pg_pc)
		return;
	lv_obj_set_style_bg_color(g_pg_pc, lv_color_hex(t->zemin), 0);

	for (i = 0; i < g_pc_n; i++)
		if (g_pc[i].online) acik_n++;

	if (g_pc_n == 0)
		snprintf(kalt, sizeof(kalt), "Yerel ağ bekleniyor");
	else if (acik_n > 0)
		snprintf(kalt, sizeof(kalt), "%d/%d çevrimiçi", acik_n, g_pc_n);
	else
		snprintf(kalt, sizeof(kalt), "%d makine · çevrimdışı", g_pc_n);
	if (g_kart[7].alt)
		yazi_if(g_kart[7].alt, kalt);
	if (g_kart[7].pill) {
		if (acik_n > 0) {
			char pb[16];
			snprintf(pb, sizeof(pb), "%d/%d", acik_n, g_pc_n);
			yazi_if(g_kart[7].pill_et, pb);
			lv_obj_set_style_bg_color(g_kart[7].pill, lv_color_hex(t->vurgu), 0);
			yazi_renk(g_kart[7].pill_et, t->seg_acik_tx);
			lv_obj_remove_flag(g_kart[7].pill, LV_OBJ_FLAG_HIDDEN);
		} else {
			lv_obj_add_flag(g_kart[7].pill, LV_OBJ_FLAG_HIDDEN);
		}
	}

	for (i = 0; i < PC_MAX; i++) {
		if (i >= g_pc_n) {
			lv_obj_add_flag(g_pc_k[i], LV_OBJ_FLAG_HIDDEN);
			continue;
		}
		const struct pc_bilgi *m = &g_pc[i];
		char met[220], alt[120], sg[40];

		lv_obj_remove_flag(g_pc_k[i], LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_style_bg_color(g_pc_k[i], lv_color_hex(t->panel), 0);
		lv_obj_set_style_border_width(g_pc_k[i], 2, 0);
		lv_obj_set_style_border_color(g_pc_k[i], lv_color_hex(m->online ? t->vurgu : t->panel_kenar), 0);
		yazi_if(g_pc_ad[i], m->ad);
		yazi_renk(g_pc_ad[i], t->sayfa_metin);

		lv_obj_set_style_bg_color(g_pc_pill[i], lv_color_hex(m->online ? t->vurgu : t->seg_kapali), 0);
		yazi_renk(g_pc_pill_et[i], m->online ? t->seg_acik_tx : t->sayfa_alt);
		yazi_if(g_pc_pill_et[i], m->online ? "Çevrimiçi" : "Çevrimdışı");

		if (m->online) {
			int len = snprintf(met, sizeof(met), "CPU %%%d,%d", m->cpu_10 >= 0 ? m->cpu_10 / 10 : 0, m->cpu_10 >= 0 ? m->cpu_10 % 10 : 0);
			if (m->cpu_t10 > 0)
				len += snprintf(met + len, sizeof(met) - (size_t)len, " · %d °C", m->cpu_t10 / 10);
			len += snprintf(met + len, sizeof(met) - (size_t)len, "\nRAM %%%d,%d (%.1f/%.0f GB)",
					m->ram_10 >= 0 ? m->ram_10 / 10 : 0, m->ram_10 >= 0 ? m->ram_10 % 10 : 0,
					m->ram_u / 1024.0, m->ram_t / 1024.0);
			if (m->gpu_var)
				len += snprintf(met + len, sizeof(met) - (size_t)len, "\nGPU %%%d · %d °C",
						m->gpu_u10 / 10, m->gpu_t10 / 10);
			if (m->pil_var)
				snprintf(met + len, sizeof(met) - (size_t)len, "\nPil %%%d%s",
					 m->pil_pct, m->pil_sarj ? " · Şarj" : "");
			snprintf(alt, sizeof(alt), "%s · Ayrıntı için dokun",
				 m->gpu_ad[0] ? m->gpu_ad : (m->cpu_ad[0] ? m->cpu_ad : "Yerel ağ"));
		} else {
			pc_son_gorulme_yazi(m->last_seen_ts, simdi, sg, sizeof(sg));
			snprintf(met, sizeof(met), "Çevrimdışı · son görülme %s", sg);
			snprintf(alt, sizeof(alt), "%s · Ayrıntı için dokun", m->hata[0] ? m->hata : "Ulaşılamıyor");
		}
		yazi_if(g_pc_metin[i], met);
		yazi_if(g_pc_alt[i], alt);
		yazi_renk(g_pc_metin[i], m->online ? t->sayfa_metin : t->sayfa_alt);
		yazi_renk(g_pc_alt[i], t->sayfa_alt);
	}

	if (g_pc_det_kap) {
		if (g_pc_det_idx >= 0 && g_pc_det_idx < g_pc_n) {
			const struct pc_bilgi *m = &g_pc[g_pc_det_idx];
			char d[512], sg[40], upb[48];
			lv_obj_set_style_bg_color(g_pc_det_kap, lv_color_hex(t->panel), 0);
			lv_obj_set_style_border_width(g_pc_det_kap, 3, 0);
			lv_obj_set_style_border_color(g_pc_det_kap, lv_color_hex(t->vurgu), 0);
			yazi_if(g_pc_det_bas, m->ad);
			yazi_renk(g_pc_det_bas, t->sayfa_metin);
			if (m->online) {
				uptime_yazi(m->uptime_s, upb, sizeof(upb));
				snprintf(d, sizeof(d),
					 "Durum: Çevrimiçi (%d ms)\n"
					 "İşlemci: %s (%%%d,%d · %d °C)\n"
					 "Bellek: %%%d,%d (%.1f / %.1f GB)\n"
					 "GPU: %s%s\n"
					 "Pil: %s\n"
					 "Disk: %s\n"
					 "Ağ (%s): ↓ %d,%d · ↑ %d,%d KB/s\n"
					 "Çalışma: %s",
					 m->latency_ms,
					 m->cpu_ad[0] ? m->cpu_ad : "—",
					 m->cpu_10 / 10, m->cpu_10 % 10, m->cpu_t10 / 10,
					 m->ram_10 / 10, m->ram_10 % 10, m->ram_u / 1024.0, m->ram_t / 1024.0,
					 m->gpu_var ? (m->gpu_ad[0] ? m->gpu_ad : "Var") : "Yok",
					 m->gpu_var ? " (aktif)" : "",
					 m->pil_var ? (m->pil_sarj ? "Şarj oluyor" : "Pilde") : "Yok (masaüstü)",
					 m->disk[0] ? m->disk : "—",
					 m->net_tip[0] ? m->net_tip : "LAN",
					 m->net_d10 / 10, m->net_d10 % 10, m->net_u10 / 10, m->net_u10 % 10,
					 upb);
				if (m->pil_var) {
					char ek[40];
					snprintf(ek, sizeof(ek), " · %%%d", m->pil_pct);
					strncat(d, ek, sizeof(d) - strlen(d) - 1);
				}
			} else {
				pc_son_gorulme_yazi(m->last_seen_ts, simdi, sg, sizeof(sg));
				snprintf(d, sizeof(d),
					 "Durum: Çevrimdışı\n"
					 "Son görülme: %s\n"
					 "Neden: %s\n\n"
					 "Not: Makine yerel ağda port 8600 (/metrics) üzerinden okunur.",
					 sg, m->hata[0] ? m->hata : "Ulaşılamıyor");
			}
			yazi_if(g_pc_det_icerik, d);
			yazi_renk(g_pc_det_icerik, t->sayfa_metin);
			lv_obj_set_style_bg_color(g_pc_det_kapa, lv_color_hex(t->seg_kapali), 0);
			yazi_renk(g_pc_det_kapa_et, t->sayfa_metin);
			lv_obj_remove_flag(g_pc_det_kap, LV_OBJ_FLAG_HIDDEN);
		} else {
			lv_obj_add_flag(g_pc_det_kap, LV_OBJ_FLAG_HIDDEN);
		}
	}
}

static void pc_yenile(void)
{
	char b[8192];
	if (g_goruntu_modu) {
		pc_boya();
		return;
	}
	pc_aktif_dokun();
	if (oku(yol("KK_PC_JSON", "/run/kk-pc-izle.json"), b, sizeof(b)) > 0) {
		int n = pc_json_coz(b, g_pc, PC_MAX);
		if (n > 0) g_pc_n = n;
	}
	pc_boya();
}

static void pc_sayfa_kur(int W)
{
	int i;
	g_pg_pc = sayfa_kap(g_scr, W, "Bilgisayarlar");
	for (i = 0; i < PC_MAX; i++) {
		g_pc_k[i] = kutu(g_pg_pc, KART_W, 340, 0, 34);
		lv_obj_set_pos(g_pc_k[i], KENAR, 140 + i * 368);
		lv_obj_add_flag(g_pc_k[i], LV_OBJ_FLAG_CLICKABLE);
		lv_obj_add_event_cb(g_pc_k[i], pc_kart_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

		g_pc_ad[i] = etiket(g_pc_k[i], f_k46, 0, "—");
		lv_obj_set_pos(g_pc_ad[i], 32, 24);

		g_pc_pill[i] = kutu(g_pc_k[i], 200, 52, 0, 26);
		lv_obj_align(g_pc_pill[i], LV_ALIGN_TOP_RIGHT, -28, 26);
		g_pc_pill_et[i] = etiket(g_pc_pill[i], f_k26, 0, "Çevrimdışı");
		lv_obj_center(g_pc_pill_et[i]);

		g_pc_metin[i] = etiket(g_pc_k[i], f_32, 0, "");
		lv_label_set_long_mode(g_pc_metin[i], LV_LABEL_LONG_WRAP);
		lv_obj_set_width(g_pc_metin[i], KART_W - 64);
		lv_obj_set_pos(g_pc_metin[i], 32, 96);

		g_pc_alt[i] = etiket(g_pc_k[i], f_26, 0, "");
		lv_label_set_long_mode(g_pc_alt[i], LV_LABEL_LONG_DOT);
		lv_obj_set_width(g_pc_alt[i], KART_W - 64);
		lv_obj_align(g_pc_alt[i], LV_ALIGN_BOTTOM_LEFT, 32, -22);
		lv_obj_add_flag(g_pc_k[i], LV_OBJ_FLAG_HIDDEN);
	}

	g_pc_det_kap = kutu(g_pg_pc, 920, 860, 0, 36);
	lv_obj_center(g_pc_det_kap);
	lv_obj_add_flag(g_pc_det_kap, LV_OBJ_FLAG_HIDDEN);
	g_pc_det_bas = etiket(g_pc_det_kap, f_k46, 0, "Makine");
	lv_obj_set_pos(g_pc_det_bas, 36, 28);
	g_pc_det_scroll = kutu(g_pc_det_kap, 848, 610, 0, 0);
	lv_obj_set_style_bg_opa(g_pc_det_scroll, LV_OPA_TRANSP, 0);
	lv_obj_set_pos(g_pc_det_scroll, 36, 104);
	lv_obj_add_flag(g_pc_det_scroll, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(g_pc_det_scroll, LV_DIR_VER);
	g_pc_det_icerik = etiket(g_pc_det_scroll, f_30, 0, "");
	lv_label_set_long_mode(g_pc_det_icerik, LV_LABEL_LONG_WRAP);
	lv_obj_set_style_text_line_space(g_pc_det_icerik, 10, 0);
	lv_obj_set_width(g_pc_det_icerik, 836);
	lv_obj_set_pos(g_pc_det_icerik, 0, 0);
	g_pc_det_kapa = kutu(g_pc_det_kap, 360, 96, 0, 28);
	lv_obj_align(g_pc_det_kapa, LV_ALIGN_BOTTOM_MID, 0, -28);
	lv_obj_add_flag(g_pc_det_kapa, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_pc_det_kapa, pc_det_kapa_cb, LV_EVENT_CLICKED, NULL);
	g_pc_det_kapa_et = etiket(g_pc_det_kapa, f_k30, 0, "Kapat");
	lv_obj_center(g_pc_det_kapa_et);
}

/* ---- sayfa gecisleri */
static void sayfa_ac(int s)
{
	if (s == g_sayfa && !(g_yon && s == 1))
		return;
	if (g_sayfa == 2 && s != 2)
		kip_vazgec();
	if (g_sayfa == 3 && s != 3)
		usb_onay_vazgec();
	if (g_sayfa == 7 && s != 7)
		host_sysrq_vazgec();
	if (g_sayfa == 8 && s != 8)
		wtara_klv_kapa();
	if (g_sayfa == 1 && s != 1) {
		wtara_klv_kapa();
		kip_vazgec();
		usb_onay_vazgec();
		host_sysrq_vazgec();
	}
	if (g_sayfa == 12 && s != 12) {
		arac_ag_durdur(0);
		arac_bulucu_durdur();
		g_ar_mod = 0;
		if (g_ar_nfc_acik && !g_goruntu_modu)
			nfc_kapat_neden("sayfadan çıkıldı");
	}
	if (g_sayfa == 13 && s != 13)
		wtara_klv_kapa();
	/* G158-A4: Sayfa 10'dan cikinca Win+K durdurulmaz; Baslat/Durdur durumu kalici hatirlanir */
	g_sayfa = s;
	sayfa_log(s);
	ana_goster(s == 0);
	{
		lv_obj_t *hepsi[14] = { g_pg_ayar, g_pg_pil, g_pg_usb, g_pg_sis, g_pg_makro, g_pg_pad,
					g_pg_host, g_pg_wtara, g_pg_wssh, g_pg_wdisp, g_pg_bt, g_pg_arac, g_pg_modem, g_pg_pc };
		int ids[14] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14 };
		for (int i = 0; i < 14; i++) {
			if (!hepsi[i]) continue;
			if (ids[i] == s) {
				alt_sayfa_yerlestir(hepsi[i], 0);
				lv_obj_remove_flag(hepsi[i], LV_OBJ_FLAG_HIDDEN);
			} else {
				lv_obj_add_flag(hepsi[i], LV_OBJ_FLAG_HIDDEN);
			}
		}
		if (g_ay_ekran_kap)
			lv_obj_add_flag(g_ay_ekran_kap, LV_OBJ_FLAG_HIDDEN);
	}
	if (s == 14) {
		g_pc_det_idx = -1;
		pc_yenile();
	}
	if (g_yon && s == 1) {
		ayar_bolum_sec(g_ay_bolum);
	}
	if (s != 9 && !(g_yon && s == 1 && g_ay_bolum == 5))
		g_wssh_sil_onay = -1;
	{
		int mt = 0;
		if (s == 8 || (g_yon && s == 1 && g_ay_bolum == 2) || (s == 12 && g_ar_gorunum == 1 && g_ar_sek == 1 && g_ar_cevre_alt == 0)) mt = 1;
		else if (s == 9 || (g_yon && s == 1 && g_ay_bolum == 5)) mt = 2;
		else if (s == 10 || (g_yon && s == 1 && g_ay_bolum == 4)) mt = 3;
		else if (s == 11 || (g_yon && s == 1 && g_ay_bolum == 3) || (s == 12 && g_ar_gorunum == 1 && g_ar_sek == 1 && g_ar_cevre_alt == 1)) mt = 4;
		maske_yaz(mt);
	}
	if (s && !g_goruntu_modu) {
		if (g_pasif)
			return;	/* karanlikta okuma yok; uyaninca tik_cb yeniler */
		g_son_sensor = g_son_pil = uptime_sn();
		sensor_yenile(1);
		if (s == 3 || s == 5 || s == 6 || (g_yon && s == 1))
			usb_oku_simdi();
		if (s == 1 || s == 9)
			wssh_yenile();
		if (s == 1 || s == 11)
			bt_yenile();
		if (s == 1 || s == 10 || s == 5 || s == 12)
			wdisp_yenile();
		if (s == 5) {
			makro_yukle();
			makro_ui();
		} else if (s == 6) {
			makro_ui();
		} else if (s == 7 || (g_yon && s == 1)) {
			host_oku(&g_host, time(NULL));
			host_ui();
		} else if (s == 12) {
			arac_sekme_yenile(0);
		} else if (s == 13) {
			modem_yenile();
		}
		if (s == 8 || (g_yon && s == 1 && g_ay_bolum == 2)) {
			wifi_tara_tetikle();
			wtara_yenile();
		}
		if (g_yon && s == 1 && g_ay_bolum == 0)
			pil_sayfa_yenile();
		if (g_yon && s == 1 && g_ay_bolum == 8)
			sistem_sayfa_yenile();
		lv_obj_invalidate(g_scr);
	} else if (s == 12) {
		arac_sekme_yenile(0);
	}
}

static void sayfa_geri(void)
{
	if (g_sayfa == 12 && g_ar_gorunum == 1) {
		if (g_ar_mod != 0) {
			arac_bulucu_durdur();
			g_ar_mod = 0;
			arac_boya();
			return;
		}
		arac_ag_durdur(0);
		arac_bulucu_durdur();
		if (g_ar_sek == 4 && g_ar_nfc_acik && !g_goruntu_modu)
			nfc_kapat_neden("sayfadan çıkıldı");
		g_ar_bilgi_acik = 0;
		g_ar_gorunum = 0;
		arac_maske_guncelle();
		arac_sekme_yenile(0);
		return;
	}
	if ((g_sayfa == 2 && g_pil_geri) || g_sayfa == 4 || g_sayfa == 8 || g_sayfa == 9 || g_sayfa == 11)
		sayfa_ac(1);
	else if (g_sayfa == 6)
		sayfa_ac(5);
	else
		sayfa_ac(0);
}

static void geri_cb(lv_event_t *e) { (void)e; if (tap_ok()) sayfa_geri(); }

/* LVGL jesti yerine kendi denetimimiz: basma ve birakma noktalari (indev olaylari) */
static int titresim_obj_etkilesimli(lv_obj_t *o)
{
	int i;

	if (!o || o == g_scr || o == g_panel || o == g_ust)
		return 0;
	if (g_klt_acik && lv_obj_get_width(o) >= 1000 && lv_obj_get_height(o) >= 1000)
		return 0;	/* tam ekran kilit yuzeyi: bos alan, dugme degil */
	for (i = 0; i < g_sayfa_say; i++)
		if (o == g_sayfalar[i])
			return 0;
	return lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE) ? 1 : 0;
}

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
		lv_obj_t *hedef = lv_indev_search_obj(lv_layer_top(), &p);
		if (!hedef || hedef == lv_layer_top())
			hedef = lv_indev_search_obj(g_scr, &p);
		g_tit_bas_etkilesimli = titresim_obj_etkilesimli(hedef);
		g_sw_x0 = p.x;
		g_sw_y0 = p.y;
		g_sw_t0 = mono_ms();
		g_sw_aktif = g_sayfa > 0 && g_sayfa != 6 && !g_klt_acik;
		g_sw_oldu = 0;
		g_sw_kaydi = 0;
		return;
	}
	if (c == LV_EVENT_PRESSING) {
		if (abs(p.x - g_sw_x0) > DOKUN_ESIK_PX || abs(p.y - g_sw_y0) > DOKUN_ESIK_PX)
			g_sw_kaydi = 1;
		return;
	}
	if (c == LV_EVENT_LONG_PRESSED) {
		if (g_tit_bas_etkilesimli && !lv_indev_get_scroll_obj(i) && !g_sw_oldu && !g_sw_kaydi &&
		    abs(p.x - g_sw_x0) <= DOKUN_ESIK_PX && abs(p.y - g_sw_y0) <= DOKUN_ESIK_PX)
			titresim_etkilesim(1);
		return;
	}
	if (c == LV_EVENT_CLICKED) {
		if (g_tit_bas_etkilesimli && !lv_indev_get_scroll_obj(i) && !g_sw_oldu && !g_sw_kaydi &&
		    abs(p.x - g_sw_x0) <= DOKUN_ESIK_PX && abs(p.y - g_sw_y0) <= DOKUN_ESIK_PX)
			titresim_etkilesim(0);
		g_tit_bas_etkilesimli = 0;
		return;
	}
	if (c == LV_EVENT_RELEASED) {
		if (abs(p.x - g_sw_x0) > DOKUN_ESIK_PX || abs(p.y - g_sw_y0) > DOKUN_ESIK_PX)
			g_sw_kaydi = 1;
	}
	if (c != LV_EVENT_RELEASED || !g_sw_aktif || g_slider_basili || mono_ms() - g_slider_son < 500)
		return;
	dx = p.x - g_sw_x0;
	dy = p.y - g_sw_y0;
	if (dx > 200 && abs(dy) * 2 < dx) {
		g_sw_aktif = 0;
		g_sw_oldu = 1;
		g_tit_bas_etkilesimli = 0;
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
	lv_obj_add_flag(pg, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_scroll_dir(pg, LV_DIR_VER);
	lv_obj_set_style_pad_bottom(pg, 80, 0);
	geri = mk_dugme(pg, 0, 4, 136, 112, geri_cb, 0);
	lv_obj_set_style_bg_opa(geri, LV_OPA_TRANSP, 0);
	l = mk_et(geri, f_k64, 0, "‹");
	lv_obj_align(l, LV_ALIGN_LEFT_MID, KENAR, -4);
	l = mk_et(pg, f_k46, 0, baslik);
	lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
	lv_obj_set_width(l, 780);
	lv_obj_set_pos(l, KENAR + 90, 30);
	if (g_sayfa_say < (int)(sizeof(g_sayfalar) / sizeof(g_sayfalar[0]))) {
		g_sayfalar[g_sayfa_say] = pg;
		g_sayfa_geri[g_sayfa_say] = geri;
		g_sayfa_bas[g_sayfa_say] = l;
		g_sayfa_say++;
	}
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
static lv_obj_t *g_ub_th_durum, *g_ub_th_ozet;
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
	if (g_ub_th_durum) {
		uint32_t rc = t->sayfa_alt;
		if (g_teshis.var) {
			if (!strcmp(g_teshis.sonuc, "IYI")) rc = t->vurgu;
			else if (!strcmp(g_teshis.sonuc, "DIKKAT")) rc = UYARI_RENK;
			else rc = USB_HATA_RENK;
		}
		yazi_renk(g_ub_th_durum, rc);
	}
	if (g_usb_kart_kip) {
		lv_obj_set_style_bg_color(g_usb_kart_kip, lv_color_hex(t->panel), 0);
		lv_obj_set_style_border_width(g_usb_kart_kip, 2, 0);
		lv_obj_set_style_border_color(g_usb_kart_kip, lv_color_hex(t->panel_kenar), 0);
		yazi_renk(g_usb_kip_dur, t->sayfa_alt);
		for (i = 0; i < 2; i++) {
			lv_obj_set_style_bg_color(g_usb_kip_btn[i], lv_color_hex(t->panel), 0);
			lv_obj_set_style_border_width(g_usb_kip_btn[i], 2, 0);
			lv_obj_set_style_border_color(g_usb_kip_btn[i], lv_color_hex(t->panel_kenar), 0);
			yazi_renk(g_usb_kip_et[i], t->sayfa_metin);
		}
	}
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
	char b[200], g[USB_AD_MAX + 4], bo[24], b2[40], th[640], pil[96];
	int i, acik = usb_acik(&g_ud), tur = usb_mesgul() ? g_ub_tur : 0;

	if (!g_pg_usb || !g_ub_var)
		return;
	for (i = 0; i < USB_IMAJ_MAX; i++) {
		if (i < g_ui_n) {
			lv_obj_remove_flag(g_ub_sat[i], LV_OBJ_FLAG_HIDDEN);
			yazi_if(g_ub_sat_ad[i], g_ui[i].gor);
			usb_boyut_yazi(g_ui[i].boyut, bo, sizeof(bo));
			snprintf(b2, sizeof(b2), "%s · %s", g_ui[i].cdrom ? "ISO" : "Disk", bo);
			yazi_if(g_ub_sat_bo[i], b2);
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

	teshis_oku(&g_teshis);
	if (g_ub_th_durum && g_ub_th_ozet) {
		if (g_teshis.var) {
			const char *sn = !strcmp(g_teshis.sonuc, "IYI") ? "Sonuç: İYİ" :
					 (!strcmp(g_teshis.sonuc, "DIKKAT") ? "Sonuç: DİKKAT" : "Sonuç: HATA");
			yazi_if(g_ub_th_durum, sn);
			if (g_teshis.pil_var)
				snprintf(pil, sizeof(pil), "Pil: %%%d (sağlık %%%d, döngü %d)",
					 g_teshis.pil_yuzde, g_teshis.pil_saglik, g_teshis.pil_dongu);
			else
				snprintf(pil, sizeof(pil), "Pil: yok / masaüstü");
			snprintf(th, sizeof(th),
				 "CPU: %s (%d °C)\nRAM: %ld MB (%s)  ·  Ekran: %s\n%s\nDisk: %s",
				 g_teshis.cpu, g_teshis.cpu_c, g_teshis.ram_mb, g_teshis.ram_test,
				 g_teshis.ekran, pil, g_teshis.disk);
			yazi_if(g_ub_th_ozet, th);
		} else {
			yazi_if(g_ub_th_durum, "Rapor bekleniyor");
			yazi_if(g_ub_th_ozet, "Laptop teşhis ISO'su açılınca donanım özeti burada görünür.");
		}
	}
	if (g_usb_kip_dur) {
		if (!g_goruntu_modu) {
			char r[128];
			if (arac_komut_calistir("usb-kip-durum", r, sizeof(r)) >= 0 && r[0]) {
				size_t ll = strcspn(r, "\r\n");
				r[ll] = 0;
				snprintf(g_usb_kip_metin, sizeof(g_usb_kip_metin), "%s", r);
			}
		} else {
			snprintf(g_usb_kip_metin, sizeof(g_usb_kip_metin), "Ethernet (NCM) · Ana Makine koruması etkin");
		}
		yazi_if(g_usb_kip_dur, g_usb_kip_metin);
	}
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
	if (g_yon && g_usb_kart_th)
		lv_obj_set_y(g_usb_kart_th, (g_sayfa == 1 ? 16 : 128) + 292);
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
	snprintf(b, sizeof(b), "%s salt okunur %s olarak bağlı bilgisayarda görünecek. %s", g_ui[g_ui_sec].gor,
		 g_ui[g_ui_sec].cdrom ? "CD-ROM (ISO)" : "disk",
		 g_ub_onay_yalniz ? "USB ağı 20 dk kapanır." : "USB ağı açık kalır.");
	lv_label_set_text(g_ub_onay_alt, b);
	lv_obj_add_flag(g_ub_dugme, LV_OBJ_FLAG_HIDDEN);
	lv_obj_remove_flag(g_ub_onay, LV_OBJ_FLAG_HIDDEN);
	if (g_yon && g_usb_kart_th)
		lv_obj_set_y(g_usb_kart_th, (g_sayfa == 1 ? 16 : 128) + 476);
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
	if (g_usb_kip_dur) {
		if (!g_goruntu_modu) {
			char r[128];
			if (arac_komut_calistir("usb-kip-durum", r, sizeof(r)) >= 0 && r[0]) {
				size_t ll = strcspn(r, "\r\n");
				r[ll] = 0;
				snprintf(g_usb_kip_metin, sizeof(g_usb_kip_metin), "%s", r);
			}
		} else {
			snprintf(g_usb_kip_metin, sizeof(g_usb_kip_metin), "Ethernet (NCM) · Ana Makine koruması etkin");
		}
		yazi_if(g_usb_kip_dur, g_usb_kip_metin);
	}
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

static void usb_kip_cb(lv_event_t *e)
{
	int m = (int)(intptr_t)lv_event_get_user_data(e);
	char raw[256];
	if (!tap_ok()) return;
	arac_komut_calistir(m == 0 ? "usb-kip ag" : "usb-kip hid", raw, sizeof(raw));
	toast_goster(raw[0] ? raw : (m == 0 ? "Ethernet (NCM)" : "HID + Seri (ACM) istendi"));
	usb_ui();
}

static void usb_sayfa_kur(int W)
{
	lv_obj_t *k, *l;
	int i;

	g_pg_usb = sayfa_kap(g_scr, W, "USB önyükleme");
	g_usb_kart_lst = k = mk_kart(g_pg_usb, KENAR, 140, KART_W, 508);	/* imaj listesi (en cok 4 satir) */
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

	g_usb_kart_sw = k = mk_kart(g_pg_usb, KENAR, 680, KART_W, 120);	/* Yalniz disk anahtari */
	lv_obj_add_flag(k, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(k, usb_sw_cb, LV_EVENT_CLICKED, NULL);
	l = mk_et(k, f_k40, 0, "Yalnız disk");
	lv_obj_align(l, LV_ALIGN_LEFT_MID, 40, 0);
	g_ub_sw = kutu(k, 130, 68, 0, 34);
	lv_obj_align(g_ub_sw, LV_ALIGN_RIGHT_MID, -40, 0);
	g_ub_sw_dugme = kutu(g_ub_sw, 56, 56, 0, 28);
	lv_obj_set_pos(g_ub_sw_dugme, 6, 6);
	g_usb_sw_not = l = mk_et(g_pg_usb, f_28, 1, "Bilgisayar diski görmezse işe yarar. USB ağı kapanır; 20 dk sonra kendiliğinden geri gelir.");
	lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(l, KART_W);
	lv_obj_set_pos(l, KENAR, 820);

	g_usb_kart_dur = k = mk_kart(g_pg_usb, KENAR, 930, KART_W, 150);	/* durum satiri */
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

	/* G140: Son laptop teshis raporu karti */
	g_usb_kart_th = k = mk_kart(g_pg_usb, KENAR, 1480, KART_W, 470);
	lv_obj_set_pos(mk_et(k, f_k30, 1, "Son laptop teşhis raporu"), 36, 22);
	g_ub_th_durum = etiket(k, f_k40, 0, "Rapor bekleniyor");
	lv_obj_set_pos(g_ub_th_durum, 36, 68);
	g_ub_th_ozet = mk_et(k, f_28, 0, "Laptop teşhis ISO'su açılınca donanım özeti burada görünür.");
	lv_label_set_long_mode(g_ub_th_ozet, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(g_ub_th_ozet, KART_W - 72);
	lv_obj_set_pos(g_ub_th_ozet, 36, 134);

	/* G176-B: USB Aygit Kipi (Taklit) — Araclar'dan Ayarlar > USB'ye tasindi (kapilar aynen) */
	g_usb_kart_kip = k = kutu(g_pg_usb, KART_W, 240, 0, 32);
	lv_obj_set_pos(k, KENAR, 1974);
	lv_obj_set_pos(mk_et(k, f_k30, 0, "USB Aygıt Kipi"), 36, 22);
	g_usb_kip_dur = etiket(k, f_28, 0, "Ethernet (NCM)");
	lv_label_set_long_mode(g_usb_kip_dur, LV_LABEL_LONG_DOT);
	lv_obj_set_width(g_usb_kip_dur, KART_W - 72);
	lv_obj_set_pos(g_usb_kip_dur, 36, 68);
	for (i = 0; i < 2; i++) {
		g_usb_kip_btn[i] = mk_dugme(k, 36 + i * ((KART_W - 88) / 2 + 16), 132, (KART_W - 88) / 2, 80, usb_kip_cb, i);
		g_usb_kip_et[i] = etiket(g_usb_kip_btn[i], f_28, 0, i == 0 ? "Ethernet (NCM)" : "HID + Seri (ACM)");
		lv_obj_center(g_usb_kip_et[i]);
	}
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

/* ---------------------------------------------------------------- Makro ve Dokunmatik yuzey sayfalari (G131 + G164-C) */
static lv_obj_t *g_mk_sw_kart, *g_mk_sw, *g_mk_sw_d, *g_mk_sw_alt, *g_mk_usb_d, *g_mk_usb_et, *g_mk_pad_d, *g_mk_pad_et;
static lv_obj_t *g_mk_durum, *g_mk_bos;
static lv_obj_t *g_mk_btn[MAKRO_SAYFA_BOY], *g_mk_btn_sym[MAKRO_SAYFA_BOY], *g_mk_btn_ad[MAKRO_SAYFA_BOY], *g_mk_btn_alt[MAKRO_SAYFA_BOY];
static lv_obj_t *g_mk_sek_btn[2], *g_mk_sek_et[2], *g_mk_hedef_et, *g_mk_sw_y, *g_mk_sw_yd, *g_mk_sw_y_et;
static lv_obj_t *g_mk_sayfa_bar, *g_mk_nokta[2];
static lv_obj_t *g_mk_pad_kap, *g_mk_pad_alan, *g_mk_pad_ipucu, *g_mk_pad_btn[4], *g_mk_pad_btn_et[4];
static lv_obj_t *g_pd_sw, *g_pd_sw_d, *g_pd_sw_alt, *g_pd_alan, *g_pd_ipucu;
static lv_obj_t *g_pd_btn[5], *g_pd_btn_et[5];
static int g_pd_bas, g_pd_x0, g_pd_y0, g_pd_yol, g_pd_dx, g_pd_dy;
static uint32_t g_pd_t0, g_pd_son_ms;

static int makro_hedef_wink(void)
{
	return (g_wdisp.etkin && (!strcmp(g_wdisp.durum, "akis") || !strcmp(g_wdisp.durum, "arkaplan"))) ? 1 : 0;
}

static void makro_simge_cizim(lv_event_t *e)
{
	lv_obj_t *o = lv_event_get_target_obj(e);
	lv_layer_t *ly = lv_event_get_layer(e);
	int slot = (int)(intptr_t)lv_event_get_user_data(e);
	int idx = g_mk_sayfa * MAKRO_SAYFA_BOY + slot;
	int tip = (idx >= 0 && idx < g_mk_n) ? g_mk[idx].simge_tip : 0;
	int wink = makro_hedef_wink();
	int aktif = (idx >= 0 && idx < g_mk_n && g_mk[idx].gecerli && g_hid_gonderim && !(wink && g_mk[idx].medya));
	uint32_t c = aktif ? TM.vurgu : TM.sayfa_alt;
	lv_area_t a;
	int32_t ox, oy;

	lv_obj_get_coords(o, &a);
	ox = a.x1;
	oy = a.y1;
	/* 64x64 kutu icinde sade vektor simge */
	switch (tip) {
	case 1: /* Kilitle */
		yay(ly, ox, oy, 32, 24, 12, 180, 360, 4, c);
		cizgi(ly, ox, oy, 16, 26, 48, 26, 4, c, 1);
		cizgi(ly, ox, oy, 16, 52, 48, 52, 4, c, 1);
		cizgi(ly, ox, oy, 16, 26, 16, 52, 4, c, 1);
		cizgi(ly, ox, oy, 48, 26, 48, 52, 4, c, 1);
		daire(ly, ox, oy, 32, 39, 4, 0, c);
		break;
	case 2: /* Masaustu */
		cizgi(ly, ox, oy, 10, 14, 54, 14, 4, c, 1);
		cizgi(ly, ox, oy, 10, 44, 54, 44, 4, c, 1);
		cizgi(ly, ox, oy, 10, 14, 10, 44, 4, c, 1);
		cizgi(ly, ox, oy, 54, 14, 54, 44, 4, c, 1);
		cizgi(ly, ox, oy, 22, 54, 42, 54, 4, c, 1);
		break;
	case 3: /* Gorev yoneticisi */
		cizgi(ly, ox, oy, 10, 46, 22, 30, 4, c, 1);
		cizgi(ly, ox, oy, 22, 30, 32, 38, 4, c, 1);
		cizgi(ly, ox, oy, 32, 38, 44, 18, 4, c, 1);
		cizgi(ly, ox, oy, 44, 18, 54, 34, 4, c, 1);
		break;
	case 4: /* Ekran alintisi */
		cizgi(ly, ox, oy, 12, 24, 12, 14, 4, c, 1);
		cizgi(ly, ox, oy, 12, 14, 24, 14, 4, c, 1);
		cizgi(ly, ox, oy, 40, 14, 52, 14, 4, c, 1);
		cizgi(ly, ox, oy, 52, 14, 52, 24, 4, c, 1);
		cizgi(ly, ox, oy, 12, 40, 12, 50, 4, c, 1);
		cizgi(ly, ox, oy, 12, 50, 24, 50, 4, c, 1);
		cizgi(ly, ox, oy, 40, 50, 52, 50, 4, c, 1);
		cizgi(ly, ox, oy, 52, 40, 52, 50, 4, c, 1);
		daire(ly, ox, oy, 32, 32, 7, 3, c);
		break;
	case 5: /* Kopyala */
		cizgi(ly, ox, oy, 20, 12, 48, 12, 4, c, 1);
		cizgi(ly, ox, oy, 48, 12, 48, 40, 4, c, 1);
		cizgi(ly, ox, oy, 14, 22, 40, 22, 4, c, 1);
		cizgi(ly, ox, oy, 14, 52, 40, 52, 4, c, 1);
		cizgi(ly, ox, oy, 14, 22, 14, 52, 4, c, 1);
		cizgi(ly, ox, oy, 40, 22, 40, 52, 4, c, 1);
		break;
	case 6: /* Yapistir */
		cizgi(ly, ox, oy, 24, 12, 40, 12, 5, c, 1);
		cizgi(ly, ox, oy, 14, 18, 50, 18, 4, c, 1);
		cizgi(ly, ox, oy, 14, 52, 50, 52, 4, c, 1);
		cizgi(ly, ox, oy, 14, 18, 14, 52, 4, c, 1);
		cizgi(ly, ox, oy, 50, 18, 50, 52, 4, c, 1);
		cizgi(ly, ox, oy, 24, 34, 40, 34, 3, c, 1);
		cizgi(ly, ox, oy, 24, 42, 36, 42, 3, c, 1);
		break;
	case 7: /* Ses - */
		cizgi(ly, ox, oy, 12, 26, 22, 26, 4, c, 1);
		cizgi(ly, ox, oy, 22, 26, 34, 16, 4, c, 1);
		cizgi(ly, ox, oy, 34, 16, 34, 48, 4, c, 1);
		cizgi(ly, ox, oy, 22, 38, 34, 48, 4, c, 1);
		cizgi(ly, ox, oy, 12, 38, 22, 38, 4, c, 1);
		cizgi(ly, ox, oy, 12, 26, 12, 38, 4, c, 1);
		cizgi(ly, ox, oy, 42, 32, 54, 32, 4, c, 1);
		break;
	case 8: /* Ses + */
		cizgi(ly, ox, oy, 12, 26, 22, 26, 4, c, 1);
		cizgi(ly, ox, oy, 22, 26, 34, 16, 4, c, 1);
		cizgi(ly, ox, oy, 34, 16, 34, 48, 4, c, 1);
		cizgi(ly, ox, oy, 22, 38, 34, 48, 4, c, 1);
		cizgi(ly, ox, oy, 12, 38, 22, 38, 4, c, 1);
		cizgi(ly, ox, oy, 12, 26, 12, 38, 4, c, 1);
		cizgi(ly, ox, oy, 42, 32, 54, 32, 4, c, 1);
		cizgi(ly, ox, oy, 48, 26, 48, 38, 4, c, 1);
		break;
	case 9: /* Sessiz */
		cizgi(ly, ox, oy, 12, 26, 22, 26, 4, c, 1);
		cizgi(ly, ox, oy, 22, 26, 34, 16, 4, c, 1);
		cizgi(ly, ox, oy, 34, 16, 34, 48, 4, c, 1);
		cizgi(ly, ox, oy, 22, 38, 34, 48, 4, c, 1);
		cizgi(ly, ox, oy, 12, 26, 12, 38, 4, c, 1);
		cizgi(ly, ox, oy, 42, 24, 54, 40, 4, c, 1);
		cizgi(ly, ox, oy, 54, 24, 42, 40, 4, c, 1);
		break;
	case 10: /* Onceki */
		cizgi(ly, ox, oy, 16, 18, 16, 46, 5, c, 1);
		cizgi(ly, ox, oy, 48, 18, 26, 32, 4, c, 1);
		cizgi(ly, ox, oy, 26, 32, 48, 46, 4, c, 1);
		cizgi(ly, ox, oy, 48, 18, 48, 46, 4, c, 1);
		break;
	case 11: /* Oynat/Duraklat */
		cizgi(ly, ox, oy, 14, 18, 34, 32, 4, c, 1);
		cizgi(ly, ox, oy, 34, 32, 14, 46, 4, c, 1);
		cizgi(ly, ox, oy, 14, 18, 14, 46, 4, c, 1);
		cizgi(ly, ox, oy, 42, 18, 42, 46, 5, c, 1);
		cizgi(ly, ox, oy, 52, 18, 52, 46, 5, c, 1);
		break;
	case 12: /* Sonraki */
		cizgi(ly, ox, oy, 48, 18, 48, 46, 5, c, 1);
		cizgi(ly, ox, oy, 16, 18, 38, 32, 4, c, 1);
		cizgi(ly, ox, oy, 38, 32, 16, 46, 4, c, 1);
		cizgi(ly, ox, oy, 16, 18, 16, 46, 4, c, 1);
		break;
	default: /* Genel makro */
		cizgi(ly, ox, oy, 14, 20, 50, 20, 4, c, 1);
		cizgi(ly, ox, oy, 14, 44, 50, 44, 4, c, 1);
		cizgi(ly, ox, oy, 14, 20, 14, 44, 4, c, 1);
		cizgi(ly, ox, oy, 50, 20, 50, 44, 4, c, 1);
		daire(ly, ox, oy, 32, 32, 5, 0, c);
		break;
	}
}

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
	int i, acik = g_hid_gonderim, hid_var = g_ud.hid, wink = makro_hedef_wink();

	if (!g_pg_makro || !g_pg_pad)
		return;
	lv_obj_set_style_bg_color(g_pg_makro, lv_color_hex(t->zemin), 0);
	lv_obj_set_style_bg_color(g_pg_pad, lv_color_hex(t->zemin), 0);
	lv_obj_set_style_bg_color(g_mk_sw, lv_color_hex(acik ? t->vurgu : t->pasif), 0);
	lv_obj_set_style_bg_color(g_mk_sw_d, lv_color_hex(acik ? t->seg_acik_tx : t->sayfa_metin), 0);
	lv_obj_set_x(g_mk_sw_d, acik ? 130 - 56 - 6 : 6);
	if (g_mk_sw_y) {
		lv_obj_set_style_bg_color(g_mk_sw_y, lv_color_hex(acik ? t->vurgu : t->pasif), 0);
		lv_obj_set_style_bg_color(g_mk_sw_yd, lv_color_hex(acik ? t->seg_acik_tx : t->sayfa_metin), 0);
		lv_obj_set_x(g_mk_sw_yd, acik ? 114 - 48 - 6 : 6);
	}
	if (g_mk_hedef_et)
		yazi_renk(g_mk_hedef_et, wink ? t->vurgu : t->sayfa_alt);
	for (i = 0; i < 2; i++) {
		if (!g_mk_sek_btn[i]) continue;
		int sec = (g_mk_sek == i);
		lv_obj_set_style_bg_color(g_mk_sek_btn[i], lv_color_hex(sec ? t->vurgu : t->seg_kapali), 0);
		yazi_renk(g_mk_sek_et[i], sec ? t->seg_acik_tx : t->sayfa_metin);
	}
	for (i = 0; i < 2; i++) {
		if (!g_mk_nokta[i]) continue;
		lv_obj_set_style_bg_color(g_mk_nokta[i], lv_color_hex(g_mk_sayfa == i ? t->vurgu : t->pasif), 0);
	}
	lv_obj_set_style_bg_color(g_pd_sw, lv_color_hex(acik ? t->vurgu : t->pasif), 0);
	lv_obj_set_style_bg_color(g_pd_sw_d, lv_color_hex(acik ? t->seg_acik_tx : t->sayfa_metin), 0);
	lv_obj_set_x(g_pd_sw_d, acik ? 130 - 56 - 6 : 6);
	lv_obj_set_style_bg_color(g_mk_usb_d, lv_color_hex(hid_var ? t->vurgu : t->seg_kapali), 0);
	yazi_renk(g_mk_usb_et, hid_var ? t->seg_acik_tx : t->sayfa_metin);
	lv_obj_set_style_bg_color(g_mk_pad_d, lv_color_hex(t->seg_kapali), 0);
	yazi_renk(g_mk_pad_et, t->sayfa_metin);
	yazi_renk(g_mk_durum, (g_hid_hata[0] || g_ub_hata[0]) ? USB_HATA_RENK : (acik ? t->vurgu : t->sayfa_alt));
	for (i = 0; i < MAKRO_SAYFA_BOY; i++) {
		int idx = g_mk_sayfa * MAKRO_SAYFA_BOY + i;
		int kbd_ok = 1, mouse_ok = 1, tcp_ok = 1;
		if (wink) wink_uibc_yetenek_oku(&kbd_ok, &mouse_ok, &tcp_ok);
		int sonuk_medya = (idx < g_mk_n && wink && g_mk[idx].medya && (!kbd_ok || !tcp_ok));
		int ok = idx < g_mk_n && g_mk[idx].gecerli && acik && !sonuk_medya;

		lv_obj_set_style_bg_color(g_mk_btn[i], lv_color_hex(ok ? t->panel : t->seg_kapali), 0);
		lv_obj_set_style_border_width(g_mk_btn[i], 2, 0);
		lv_obj_set_style_border_color(g_mk_btn[i], lv_color_hex(ok ? t->vurgu : t->panel_kenar), 0);
		lv_obj_set_style_opa(g_mk_btn[i], sonuk_medya ? LV_OPA_50 : LV_OPA_COVER, 0);
		yazi_renk(g_mk_btn_ad[i], ok ? t->sayfa_metin : t->sayfa_alt);
		yazi_renk(g_mk_btn_alt[i], t->sayfa_alt);
		if (g_mk_btn_sym[i])
			lv_obj_invalidate(g_mk_btn_sym[i]);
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
	if (g_mk_pad_alan) {
		lv_obj_set_style_bg_color(g_mk_pad_alan, lv_color_hex(t->panel), 0);
		lv_obj_set_style_border_width(g_mk_pad_alan, 3, 0);
		lv_obj_set_style_border_color(g_mk_pad_alan, lv_color_hex(acik ? t->vurgu : t->panel_kenar), 0);
		yazi_renk(g_mk_pad_ipucu, t->sayfa_alt);
		for (i = 0; i < 4; i++) {
			lv_obj_set_style_bg_color(g_mk_pad_btn[i], lv_color_hex(acik ? t->panel : t->seg_kapali), 0);
			lv_obj_set_style_border_width(g_mk_pad_btn[i], 2, 0);
			lv_obj_set_style_border_color(g_mk_pad_btn[i], lv_color_hex(acik ? t->vurgu : t->panel_kenar), 0);
			yazi_renk(g_mk_pad_btn_et[i], acik ? t->sayfa_metin : t->sayfa_alt);
		}
	}
	makro_kart_boya();
}

static void makro_ui(void)
{
	char b[160], alt[64], ip[48];
	int i, wink = makro_hedef_wink();
	int yatay_pad = (g_yon && g_mk_sek == 1);

	if (!g_pg_makro || !g_pg_pad)
		return;
	yazi_if(g_mk_sw_alt, g_hid_gonderim ? "Açık · tuşlar hedef cihaza gider" : "Kapalı · varsayılan güvenli durum");
	yazi_if(g_pd_sw_alt, g_hid_gonderim ? "Gönderim açık" : "Gönderim kapalı");
	yazi_if(g_pd_ipucu, g_hid_gonderim ? "Sürükle: imleç · Kısa dokun: sol tık" : "Önce yukarıdan gönderimi açın");
	if (g_mk_pad_ipucu)
		yazi_if(g_mk_pad_ipucu, g_hid_gonderim ? "Sürükle: imleç · Kısa dokun: sol tık" : "Önce sağ üstten gönderimi açın");
	if (g_mk_hedef_et) {
		if (wink) {
			if (g_wdisp.kaynak[0] && strcmp(g_wdisp.kaynak, "-") != 0)
				snprintf(b, sizeof(b), "Win+K: %.24s", g_wdisp.kaynak);
			else
				snprintf(b, sizeof(b), "Win+K (UIBC)");
		} else {
			snprintf(b, sizeof(b), "%s", g_ud.hid ? "USB HID (bağlı)" : "USB HID");
		}
		yazi_if(g_mk_hedef_et, b);
	}
	yazi_if(g_mk_usb_et, usb_mesgul() ? "USB HID…" : (g_ud.hid ? "USB HID: Açık" : "USB HID: Kapalı"));
	if (g_hid_hata[0])
		snprintf(b, sizeof(b), "Hata: %s", g_hid_hata);
	else if (g_ub_hata[0] && g_ub_tur == 3)
		snprintf(b, sizeof(b), "USB Hata: %s", g_ub_hata);
	else if (!g_hid_gonderim)
		snprintf(b, sizeof(b), "Gönderim kapalı · %d düğme yüklü", g_mk_n);
	else if (g_hid_son[0])
		snprintf(b, sizeof(b), "Son: %s", g_hid_son);
	else if (wink) {
		int kbd_ok = 1, mouse_ok = 1, tcp_ok = 1;
		wink_uibc_yetenek_oku(&kbd_ok, &mouse_ok, &tcp_ok);
		if (!tcp_ok)
			snprintf(b, sizeof(b), "Hedef Win+K · UIBC kapalı (Ayarlar > Kablosuz ekran)");
		else if (!mouse_ok && !kbd_ok)
			snprintf(b, sizeof(b), "Hedef Win+K · kaynak HIDC klavye/fare desteklemiyor");
		else if (!mouse_ok)
			snprintf(b, sizeof(b), "Hazır · Win+K (klavye+medya açık; fare desteklenmiyor)");
		else
			snprintf(b, sizeof(b), "Hazır · Hedef Win+K (klavye, medya ve fare etkin)");
	} else
		snprintf(b, sizeof(b), "Hazır · %s", g_ud.hid ? "USB HID bağlı" : "USB HID açılmalı");
	yazi_if(g_mk_durum, b);
	for (i = 0; i < MAKRO_SAYFA_BOY; i++) {
		int idx = g_mk_sayfa * MAKRO_SAYFA_BOY + i;
		if (!yatay_pad && idx < g_mk_n) {
			lv_obj_remove_flag(g_mk_btn[i], LV_OBJ_FLAG_HIDDEN);
			yazi_if(g_mk_btn_ad[i], g_mk[idx].ad);
			if (!g_mk[idx].gecerli)
				yazi_if(g_mk_btn_alt[i], "geçersiz");
			else {
				makro_tus_ipucu(g_mk[idx].dizi, ip, sizeof(ip));
				yazi_if(g_mk_btn_alt[i], ip);
			}
		} else {
			lv_obj_add_flag(g_mk_btn[i], LV_OBJ_FLAG_HIDDEN);
		}
	}
	if (g_mk_sayfa_bar) {
		if (!yatay_pad && g_mk_n > MAKRO_SAYFA_BOY)
			lv_obj_remove_flag(g_mk_sayfa_bar, LV_OBJ_FLAG_HIDDEN);
		else
			lv_obj_add_flag(g_mk_sayfa_bar, LV_OBJ_FLAG_HIDDEN);
	}
	if (g_mk_pad_kap) {
		if (yatay_pad) {
			lv_obj_remove_flag(g_mk_pad_kap, LV_OBJ_FLAG_HIDDEN);
			if (g_yon && g_mk_usb_d) lv_obj_add_flag(g_mk_usb_d, LV_OBJ_FLAG_HIDDEN);
		} else {
			lv_obj_add_flag(g_mk_pad_kap, LV_OBJ_FLAG_HIDDEN);
			if (g_yon && g_mk_usb_d) lv_obj_remove_flag(g_mk_usb_d, LV_OBJ_FLAG_HIDDEN);
		}
	}
	if (g_mk_n || yatay_pad)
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

static void makro_sek_cb(lv_event_t *e)
{
	int s = (int)(intptr_t)lv_event_get_user_data(e);
	if (!tap_ok() || s < 0 || s > 1) return;
	g_mk_sek = s;
	makro_ui();
}

static void makro_sayfa_cb(lv_event_t *e)
{
	int s = (int)(intptr_t)lv_event_get_user_data(e);
	if (!tap_ok() || s < 0 || s > 1) return;
	if (s * MAKRO_SAYFA_BOY < g_mk_n) {
		g_mk_sayfa = s;
		makro_ui();
	}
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
		usb_baslat(3, "", 0);	/* hid (Ana Makine varsa kk-usb-kip reddeder) */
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
	int slot = (int)(intptr_t)lv_event_get_user_data(e);
	int i = g_mk_sayfa * MAKRO_SAYFA_BOY + slot;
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
	if (makro_hedef_wink()) {
		int kbd_ok = 1, mouse_ok = 1, tcp_ok = 1;
		wink_uibc_yetenek_oku(&kbd_ok, &mouse_ok, &tcp_ok);
		if (!tcp_ok) {
			toast_goster("Win+K UIBC bağlantısı kapalı");
			snprintf(g_hid_hata, sizeof(g_hid_hata), "Win+K UIBC kapalı");
			makro_ui();
			return;
		}
		if (g_mk[i].medya && !kbd_ok) {
			toast_goster("Bu Win+K kaynağı HIDC Medya/Klavye desteklemiyor");
			snprintf(g_hid_hata, sizeof(g_hid_hata), "Kaynak HIDC Medya desteklemiyor");
			makro_ui();
			return;
		}
		if (makro_uibc_gonder(g_mk[i].dizi) == 0) {
			usb_kopya(g_hid_son, sizeof(g_hid_son), g_mk[i].ad);
			g_hid_hata[0] = '\0';
		} else {
			snprintf(g_hid_hata, sizeof(g_hid_hata), "UIBC iletilemedi");
		}
		makro_ui();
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
	static const char *const sek_ad[2] = { "Makrolar", "Dokunmatik yüzey" };
	static const char *const ypad_ad[4] = { "Sol tık", "Sağ tık", "Kaydır yukarı", "Kaydır aşağı" };
	static const int ypad_id[4] = { 0, 2, 3, 4 };

	g_pg_makro = sayfa_kap(g_scr, W, "Makro");

	/* G164-C: Yatay ust satir ogeleri (dikeyde gizli) */
	for (i = 0; i < 2; i++) {
		g_mk_sek_btn[i] = mk_dugme(g_pg_makro, 410 + i * 336, 20, i ? 360 : 320, 76, makro_sek_cb, i);
		g_mk_sek_et[i] = etiket(g_mk_sek_btn[i], f_k30, 0, sek_ad[i]);
		lv_obj_center(g_mk_sek_et[i]);
		lv_obj_add_flag(g_mk_sek_btn[i], LV_OBJ_FLAG_HIDDEN);
	}
	g_mk_hedef_et = etiket(g_pg_makro, f_28, 0, "USB HID");
	lv_label_set_long_mode(g_mk_hedef_et, LV_LABEL_LONG_DOT);
	lv_obj_set_width(g_mk_hedef_et, 460);
	lv_obj_set_style_text_align(g_mk_hedef_et, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_set_pos(g_mk_hedef_et, 1460, 42);
	lv_obj_add_flag(g_mk_hedef_et, LV_OBJ_FLAG_HIDDEN);
	g_mk_sw_y_et = mk_et(g_pg_makro, f_28, 1, "Gönderim");
	lv_obj_set_pos(g_mk_sw_y_et, 1950, 42);
	lv_obj_add_flag(g_mk_sw_y_et, LV_OBJ_FLAG_HIDDEN);
	g_mk_sw_y = kutu(g_pg_makro, 114, 60, 0, 30);
	lv_obj_set_pos(g_mk_sw_y, 2142, 28);
	lv_obj_add_flag(g_mk_sw_y, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(g_mk_sw_y, makro_sw_cb, LV_EVENT_CLICKED, NULL);
	g_mk_sw_yd = kutu(g_mk_sw_y, 48, 48, 0, 24);
	lv_obj_set_pos(g_mk_sw_yd, 6, 6);

	/* Dikey ust kontroller (yatayda gizli) */
	g_mk_sw_kart = k = mk_kart(g_pg_makro, KENAR, 136, KART_W, 132);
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

	for (i = 0; i < MAKRO_SAYFA_BOY; i++) {
		int col = i % 3, row = i / 3;

		g_mk_btn[i] = mk_dugme(g_pg_makro, KENAR + col * (cw + 22), 482 + row * (ch + 24), cw, ch, makro_dugme_cb, i);
		lv_obj_add_flag(g_mk_btn[i], LV_OBJ_FLAG_HIDDEN);
		g_mk_btn_sym[i] = kutu(g_mk_btn[i], 64, 64, 0, 0);
		lv_obj_set_style_bg_opa(g_mk_btn_sym[i], LV_OPA_TRANSP, 0);
		lv_obj_align(g_mk_btn_sym[i], LV_ALIGN_TOP_MID, 0, 36);
		lv_obj_add_event_cb(g_mk_btn_sym[i], makro_simge_cizim, LV_EVENT_DRAW_MAIN_END, (void *)(intptr_t)i);
		g_mk_btn_ad[i] = etiket(g_mk_btn[i], f_k30, 0, "");
		lv_label_set_long_mode(g_mk_btn_ad[i], LV_LABEL_LONG_WRAP);
		lv_obj_set_width(g_mk_btn_ad[i], cw - 28);
		lv_obj_set_style_text_align(g_mk_btn_ad[i], LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_align(g_mk_btn_ad[i], LV_ALIGN_CENTER, 0, 22);
		g_mk_btn_alt[i] = etiket(g_mk_btn[i], f_26, 0, "");
		lv_label_set_long_mode(g_mk_btn_alt[i], LV_LABEL_LONG_DOT);
		lv_obj_set_width(g_mk_btn_alt[i], cw - 28);
		lv_obj_set_style_text_align(g_mk_btn_alt[i], LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_align(g_mk_btn_alt[i], LV_ALIGN_BOTTOM_MID, 0, -24);
	}
	g_mk_sayfa_bar = kutu(g_pg_makro, 200, 44, 0, 0);
	lv_obj_set_style_bg_opa(g_mk_sayfa_bar, LV_OPA_TRANSP, 0);
	lv_obj_set_pos(g_mk_sayfa_bar, 1056, 856);
	for (i = 0; i < 2; i++) {
		g_mk_nokta[i] = kutu(g_mk_sayfa_bar, 26, 26, 0, 13);
		lv_obj_set_pos(g_mk_nokta[i], 56 + i * 62, 9);
		lv_obj_add_flag(g_mk_nokta[i], LV_OBJ_FLAG_CLICKABLE);
		lv_obj_add_event_cb(g_mk_nokta[i], makro_sayfa_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
	}
	lv_obj_add_flag(g_mk_sayfa_bar, LV_OBJ_FLAG_HIDDEN);

	/* G164-C: Yatay Dokunmatik yuzey sekmesi (solda genis alan, sagda 4 buyuk dugme) */
	g_mk_pad_kap = kutu(g_pg_makro, 2200, 770, 0, 0);
	lv_obj_set_style_bg_opa(g_mk_pad_kap, LV_OPA_TRANSP, 0);
	lv_obj_set_pos(g_mk_pad_kap, KENAR, 132);
	lv_obj_add_flag(g_mk_pad_kap, LV_OBJ_FLAG_HIDDEN);
	g_mk_pad_alan = kutu(g_mk_pad_kap, 1580, 760, 0, 36);
	lv_obj_set_pos(g_mk_pad_alan, 0, 0);
	lv_obj_add_flag(g_mk_pad_alan, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_mk_pad_alan, pad_cb, LV_EVENT_ALL, NULL);
	g_mk_pad_ipucu = etiket(g_mk_pad_alan, f_32, 0, "Önce sağ üstten gönderimi açın");
	lv_obj_center(g_mk_pad_ipucu);
	for (i = 0; i < 4; i++) {
		g_mk_pad_btn[i] = mk_dugme(g_mk_pad_kap, 1608, i * 194, 592, 174, pad_tik_cb, ypad_id[i]);
		g_mk_pad_btn_et[i] = etiket(g_mk_pad_btn[i], f_k30, 0, ypad_ad[i]);
		lv_obj_center(g_mk_pad_btn_et[i]);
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
enum { KM_YUZ, KM_GIR, KM_AYAR1, KM_AYAR2, KM_SYSRQ };
static lv_obj_t *g_klt, *g_kl_yuz, *g_kl_pad, *g_kl_saat, *g_kl_tarih, *g_kl_ipucu;
static lv_obj_t *g_kl_p_saat, *g_kl_p_tarih;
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
	yazi_if(g_kl_baslik, mod == KM_GIR ? "PIN girin" :
			     (mod == KM_SYSRQ ? "SysRq için PIN girin" :
			     (mod == KM_AYAR1 ? "Yeni PIN" : "PIN'i tekrar girin")));
	yazi_if(g_kl_tus_et[12], mod == KM_GIR ? "Geri" : "Vazgeç");
	if ((mod == KM_GIR || mod == KM_SYSRQ) && (sn = kilit_bekle_sn(&g_kl_say, mono_ms())) > 0)
		kilit_bekle_yaz(sn);
	else
		kilit_mesaj(mod == KM_GIR ? "" :
			    (mod == KM_SYSRQ ? "Acil S-U-B yalnız PIN ile açılır" :
			    (mod == KM_AYAR1 ? "4–8 rakam seçin" : "Aynı PIN'i yeniden girin")));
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
	panel_y_ayarla(-panel_yuk());
	lv_obj_add_flag(g_panel, LV_OBJ_FLAG_HIDDEN);
	g_surukle_acik = 0;
	kip_vazgec();
	usb_onay_vazgec();
	host_sysrq_vazgec();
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
	if (g_kl_mod == KM_GIR || g_kl_mod == KM_SYSRQ) {
		int sysrq_m = (g_kl_mod == KM_SYSRQ);
		if (kilit_bekle_sn(&g_kl_say, mono_ms()) > 0)
			return;
		if (kilit_pin_dogru(g_kl_giris)) {
			g_kl_say.yanlis = 0;
			kilit_log(sysrq_m ? "sysrq pin dogru" : "pin dogru, acildi");
			kilit_kapat();
			if (sysrq_m)
				host_sysrq_pin_tamam();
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
	if (g_kl_p_saat) yazi_if(g_kl_p_saat, saat);
	if (g_kl_p_tarih) yazi_if(g_kl_p_tarih, tarih);
	if (g_kl_mod == KM_YUZ) {
		yazi_if(g_kl_saat, saat);
		yazi_if(g_kl_tarih, tarih);
	} else if (g_kl_mod == KM_GIR || g_kl_mod == KM_SYSRQ) {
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
	for (int j = 0; j < 3; j++) {
		if (!g_tit_seg[j]) continue;
		int sec = (g_tit_dokun == j);
		lv_obj_set_style_bg_color(g_tit_seg[j], lv_color_hex(sec ? t->vurgu : t->seg_kapali), 0);
		if (g_tit_seg_et[j])
			yazi_renk(g_tit_seg_et[j], sec ? t->seg_acik_tx : t->sayfa_metin);
	}
}

static void tit_seg_cb(lv_event_t *e)
{
	int yeni = (int)(intptr_t)lv_event_get_user_data(e);
	static const char *const adlar[3] = { "Kapalı", "Hafif (18 ms)", "Güçlü (25 ms)" };
	char msg[64];

	if (!tap_ok() || yeni < 0 || yeni > 2)
		return;
	if (titresim_dokun_kaydet(yeni) == 0) {
		g_tit_dokun = yeni;
		if (yeni > 0)
			titresim_darbe(yeni == 2 ? 25 : 18);
		snprintf(msg, sizeof(msg), "Dokunma titreşimi: %s", adlar[yeni]);
		toast_goster(msg);
	} else {
		titresim_hata();
		toast_goster("Titreşim ayarı kaydedilemedi");
	}
	kilit_ayar_boya();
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
	g_kl_p_saat = mk_et(g_kl_pad, f_k120, 0, "--:--");
	lv_obj_add_flag(g_kl_p_saat, LV_OBJ_FLAG_HIDDEN);
	g_kl_p_tarih = mk_et(g_kl_pad, f_34, 1, "");
	lv_obj_add_flag(g_kl_p_tarih, LV_OBJ_FLAG_HIDDEN);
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
	g_sis_kart_ana = k = mk_kart(g_pg_sis, KENAR, 140, KART_W, SIS_N * 112 + 40);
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

static void ay_wifi_cb(lv_event_t *e)
{
	(void)e;
	if (tap_ok())
		sayfa_ac(8);
}

static void ay_wssh_cb(lv_event_t *e)
{
	(void)e;
	if (tap_ok())
		sayfa_ac(9);
}

static void ay_bt_cb(lv_event_t *e)
{
	(void)e;
	if (tap_ok())
		sayfa_ac(11);
}

static void ay_satir_cb(lv_event_t *e)
{
	int b = (int)(intptr_t)lv_event_get_user_data(e);
	if (!tap_ok() || b < 0 || b >= AYAR_BOLUM_N)
		return;
	ayar_bolum_sec(b);
}

static void ayar_yatay_boya(void)
{
	const struct tema *t = &TM;

	if (!g_ay_sol_kap)
		return;
	lv_obj_set_style_bg_color(g_ay_sol_kap, lv_color_hex(t->zemin), 0);
	if (g_ay_ekran_kap)
		lv_obj_set_style_bg_color(g_ay_ekran_kap, lv_color_hex(t->zemin), 0);
	for (int i = 0; i < AYAR_BOLUM_N; i++) {
		int sec = (i == g_ay_bolum);
		lv_obj_set_style_bg_color(g_ay_sat[i], lv_color_hex(sec ? t->vurgu : t->panel), 0);
		lv_obj_set_style_border_width(g_ay_sat[i], t->kenar_w ? 2 : 0, 0);
		lv_obj_set_style_border_color(g_ay_sat[i], lv_color_hex(sec ? t->vurgu : t->panel_kenar), 0);
		lv_obj_set_style_bg_color(g_ay_sat_dot[i], lv_color_hex(sec ? t->seg_acik_tx : t->vurgu), 0);
		yazi_renk(g_ay_sat_ad[i], sec ? t->seg_acik_tx : t->sayfa_metin);
		yazi_renk(g_ay_sat_v[i], sec ? t->seg_acik_tx : t->sayfa_alt);
	}
}

static void ayar_bolum_sec(int b)
{
	if (b < 0 || b >= AYAR_BOLUM_N) b = 0;
	g_ay_bolum = b;
	wtara_klv_kapa();
	if (!g_yon || g_sayfa != 1) {
		ayar_yatay_boya();
		return;
	}
	for (int i = 0; i < AYAR_BOLUM_N; i++) {
		lv_obj_t *pg = ayar_bolum_pg(i);
		if (!pg) continue;
		if (i == b) {
			alt_sayfa_yerlestir(pg, 1);
			lv_obj_remove_flag(pg, LV_OBJ_FLAG_HIDDEN);
		} else {
			lv_obj_add_flag(pg, LV_OBJ_FLAG_HIDDEN);
		}
	}
	int mt = (b == 2) ? 1 : ((b == 5) ? 2 : ((b == 4) ? 3 : ((b == 3) ? 4 : 0)));
	maske_yaz(mt);
	if (b == 0) pil_sayfa_yenile();
	else if (b == 2) { wifi_tara_tetikle(); wtara_yenile(); }
	else if (b == 3) bt_yenile();
	else if (b == 4) wdisp_yenile();
	else if (b == 5) wssh_yenile();
	else if (b == 6) { host_oku(&g_host, time(NULL)); host_ui(); }
	else if (b == 7) usb_oku_simdi();
	else if (b == 8) sistem_sayfa_yenile();
	ayar_yatay_boya();
	lv_obj_invalidate(g_scr);
}

static void ayar_bolum_ac(int b)
{
	static const int dikey_s[AYAR_BOLUM_N] = { 2, 1, 8, 11, 10, 9, 7, 3, 4 };
	if (b < 0 || b >= AYAR_BOLUM_N) b = 0;
	if (g_yon) {
		g_ay_bolum = b;
		sayfa_ac(1);
	} else {
		g_pil_geri = (b == 0);
		sayfa_ac(dikey_s[b]);
	}
}

static void ayarlar_kur(int W)
{
	static const char *yak[2] = { "Ağ ve modem", "Güncellemeler" };
	static const char *const sol_ad[AYAR_BOLUM_N] = {
		"Pil", "Ekran", "Wi-Fi", "Bluetooth", "Kablosuz ekran",
		"Kablosuz hata ayıklama", "Ana Makine", "USB önyükleme", "Sistem"
	};
	lv_obj_t *k, *l;
	int i;

	g_pg_ayar = sayfa_kap(g_scr, W, "Ayarlar");

	g_ay_dikey_kart[0] = k = mk_kart(g_pg_ayar, KENAR, 140, KART_W, 150);	/* Pil */
	lv_obj_add_flag(k, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(k, ay_pil_cb, LV_EVENT_CLICKED, NULL);
	kart_baslik(k, "Pil", 150, &g_ay_pil_v);
	l = mk_et(k, f_k64, 1, "›");
	lv_obj_align(l, LV_ALIGN_RIGHT_MID, -36, -6);

	g_ay_ekran_kart = k = mk_kart(g_pg_ayar, KENAR, 310, KART_W, 1050);	/* Ekran (+ G158 yonu/kilidi + G178 titresim) */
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
	{
		static const char *const yad[4] = { "Otomatik", "Dikey", "Yatay sol", "Yatay sağ" };
		static const int yid[4] = { YON_OTO, YON_DIKEY, YON_YATAY_SOL, YON_YATAY_SAG };
		g_yon_ay_bas = l = mk_et(k, f_32, 1, "Ekran yönü");
		lv_obj_set_pos(l, 40, 730);
		for (i = 0; i < 4; i++) {
			g_yseg2[i] = kutu(k, 210, 92, 0, 28);
			lv_obj_add_flag(g_yseg2[i], LV_OBJ_FLAG_CLICKABLE);
			lv_obj_set_pos(g_yseg2[i], 40 + i * 226, 788);
			lv_obj_add_event_cb(g_yseg2[i], yon_sec_cb, LV_EVENT_CLICKED, (void *)(intptr_t)yid[i]);
			g_yseg2_et[i] = etiket(g_yseg2[i], f_k26, 0, yad[i]);
			lv_obj_center(g_yseg2_et[i]);
		}
	}
	{
		static const char *const tad[3] = { "Kapalı", "Hafif (18 ms)", "Güçlü (25 ms)" };
		l = mk_et(k, f_32, 1, "Dokunma titreşimi");
		lv_obj_set_pos(l, 40, 896);
		for (i = 0; i < 3; i++) {
			g_tit_seg[i] = kutu(k, 284, 84, 0, 26);
			lv_obj_add_flag(g_tit_seg[i], LV_OBJ_FLAG_CLICKABLE);
			lv_obj_set_pos(g_tit_seg[i], 40 + i * 300, 948);
			lv_obj_add_event_cb(g_tit_seg[i], tit_seg_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
			g_tit_seg_et[i] = etiket(g_tit_seg[i], f_k26, 0, tad[i]);
			lv_obj_center(g_tit_seg_et[i]);
		}
	}

	g_ay_dikey_kart[1] = k = mk_kart(g_pg_ayar, KENAR, 1380, KART_W, 250);	/* Wi-Fi */
	lv_obj_add_flag(k, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(k, ay_wifi_cb, LV_EVENT_CLICKED, NULL);
	l = mk_et(k, f_k40, 0, "Wi-Fi");
	lv_obj_set_pos(l, 40, 24);
	l = mk_et(k, f_k64, 1, "›");
	lv_obj_align(l, LV_ALIGN_TOP_RIGHT, -36, 12);
	g_ay_wifi_v = mk_et(k, f_32, 1, "");
	lv_obj_set_pos(g_ay_wifi_v, 40, 84);
	g_ay_wifi_y = mk_et(k, f_32, 1, "");
	lv_obj_set_pos(g_ay_wifi_y, 40, 132);
	g_ay_wifi_h = mk_et(k, f_32, 1, "");
	lv_obj_set_pos(g_ay_wifi_h, 40, 180);
	lv_label_set_long_mode(g_ay_wifi_h, LV_LABEL_LONG_CLIP);
	lv_obj_set_width(g_ay_wifi_h, KART_W - 80);

	g_ay_dikey_kart[2] = k = mk_kart(g_pg_ayar, KENAR, 1650, KART_W, 150);	/* Sistem */
	lv_obj_add_flag(k, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(k, ay_sis_cb, LV_EVENT_CLICKED, NULL);
	kart_baslik(k, "Sistem", 150, &g_ay_sys);
	l = mk_et(k, f_k64, 1, "›");
	lv_obj_align(l, LV_ALIGN_RIGHT_MID, -36, -6);

	g_ay_dikey_kart[3] = k = mk_kart(g_pg_ayar, KENAR, 1820, KART_W, 150);	/* Kablosuz hata ayiklama */
	lv_obj_add_flag(k, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(k, ay_wssh_cb, LV_EVENT_CLICKED, NULL);
	kart_baslik(k, "Kablosuz hata ayıklama", 150, &g_ay_wssh);
	l = mk_et(k, f_k64, 1, "›");
	lv_obj_align(l, LV_ALIGN_RIGHT_MID, -36, -6);

	g_ay_dikey_kart[4] = k = mk_kart(g_pg_ayar, KENAR, 1990, KART_W, 150);	/* Bluetooth */
	lv_obj_add_flag(k, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(k, ay_bt_cb, LV_EVENT_CLICKED, NULL);
	kart_baslik(k, "Bluetooth", 150, &g_ay_bt);
	l = mk_et(k, f_k64, 1, "›");
	lv_obj_align(l, LV_ALIGN_RIGHT_MID, -36, -6);

	for (i = 0; i < 2; i++) {
		g_ay_dikey_kart[5 + i] = k = mk_kart(g_pg_ayar, KENAR, 2160 + i * 120, KART_W, 100);	/* yakinda */
		kart_baslik(k, yak[i], 100, NULL);
		l = mk_et(k, f_28, 1, "yakında");
		lv_obj_align(l, LV_ALIGN_RIGHT_MID, -40, 0);
	}

	/* G164-D: Yatay iki bolmeli Ayarlar — sol liste (x=56..760, w=704) + Ekran sag bolme kabi */
	g_ay_sol_kap = kutu(g_pg_ayar, 704, 836, 0, 0);
	lv_obj_set_pos(g_ay_sol_kap, KENAR, 112);
	lv_obj_add_flag(g_ay_sol_kap, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_set_scroll_dir(g_ay_sol_kap, LV_DIR_VER);
	lv_obj_set_style_pad_bottom(g_ay_sol_kap, 24, 0);
	for (i = 0; i < AYAR_BOLUM_N; i++) {
		g_ay_sat[i] = mk_dugme(g_ay_sol_kap, 0, i * 86, 704, 78, ay_satir_cb, i);
		g_ay_sat_dot[i] = kutu(g_ay_sat[i], 18, 18, 0, 9);
		lv_obj_align(g_ay_sat_dot[i], LV_ALIGN_LEFT_MID, 24, 0);
		g_ay_sat_ad[i] = etiket(g_ay_sat[i], f_k30, 0, sol_ad[i]);
		lv_label_set_long_mode(g_ay_sat_ad[i], LV_LABEL_LONG_DOT);
		lv_obj_set_width(g_ay_sat_ad[i], 400);
		lv_obj_align(g_ay_sat_ad[i], LV_ALIGN_LEFT_MID, 58, 0);
		g_ay_sat_v[i] = etiket(g_ay_sat[i], f_26, 0, "");
		lv_label_set_long_mode(g_ay_sat_v[i], LV_LABEL_LONG_DOT);
		lv_obj_set_width(g_ay_sat_v[i], 210);
		lv_obj_set_style_text_align(g_ay_sat_v[i], LV_TEXT_ALIGN_RIGHT, 0);
		lv_obj_align(g_ay_sat_v[i], LV_ALIGN_RIGHT_MID, -22, 0);
	}
	g_ay_ekran_kap = kutu(g_scr, 1466, 970, 0, 0);
	lv_obj_set_pos(g_ay_ekran_kap, 790, UST_H);
	lv_obj_add_flag(g_ay_ekran_kap, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_set_scroll_dir(g_ay_ekran_kap, LV_DIR_VER);
	lv_obj_set_style_pad_bottom(g_ay_ekran_kap, 40, 0);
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
		g_pg_kart[i] = g_pil_kart_ust[i] = k;
		g_pg_sl[1][i] = mk_et(k, f_28, 1, bas[i]);
		lv_obj_set_pos(g_pg_sl[1][i], 32, 22);
		g_pg_sv[1][i] = mk_et(k, f_k46, 0, "—");
		lv_obj_set_pos(g_pg_sv[1][i], 32, 74);
	}
	g_pil_kart_alt = k = mk_kart(g_pg_pil, KENAR, 570, KART_W, 350);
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

	/* G182-A: Hizli sarj (9 V FCP) karti — varsayilan kapali + canli deneme degerleri */
	g_fcp_kart = mk_kart(g_pg_pil, KENAR, 1520, KART_W, 330);
	g_fcp_bas = mk_et(g_fcp_kart, f_k40, 0, "Hızlı şarj (9 V)");
	lv_obj_set_pos(g_fcp_bas, 32, 26);
	g_fcp_sw = mk_dugme(g_fcp_kart, 0, 20, 176, 66, fcp_sw_cb, 0);
	lv_obj_align(g_fcp_sw, LV_ALIGN_TOP_RIGHT, -32, 20);
	g_fcp_sw_et = etiket(g_fcp_sw, f_k30, 0, "Kapalı");
	lv_obj_center(g_fcp_sw_et);
	fcp_sw_boya();
	g_fcp_durum = mk_et(g_fcp_kart, f_32, 0, "Adaptör algılanmadı");
	lv_obj_set_pos(g_fcp_durum, 32, 102);
	lv_obj_set_width(g_fcp_durum, KART_W - 64);
	g_fcp_canli = mk_et(g_fcp_kart, f_26, 1, "VBUS: — · Giriş: — · ibat: —\nPil: — · Şarj yongası: —");
	lv_label_set_long_mode(g_fcp_canli, LV_LABEL_LONG_WRAP);
	lv_obj_set_pos(g_fcp_canli, 32, 162);
	lv_obj_set_width(g_fcp_canli, KART_W - 64);
}

/* ---------------------------------------------------------------- Ana Makine sayfasi + Acil SysRq (G139) */
static void host_sysrq_vazgec(void)
{
	g_tp_pin_ok = 0;
	g_tp_tutuyor = 0;
	if (g_tp_bar)
		lv_bar_set_value(g_tp_bar, 0, LV_ANIM_OFF);
	if (g_tp_onay)
		lv_obj_add_flag(g_tp_onay, LV_OBJ_FLAG_HIDDEN);
	if (g_tp_sysrq_ac)
		lv_obj_remove_flag(g_tp_sysrq_ac, LV_OBJ_FLAG_HIDDEN);
}

static void host_sysrq_pin_tamam(void)
{
	g_tp_pin_ok = 1;
	g_tp_pin_ms = mono_ms();
	g_tp_tutuyor = 0;
	if (g_tp_bar)
		lv_bar_set_value(g_tp_bar, 0, LV_ANIM_OFF);
	if (g_tp_sysrq_ac)
		lv_obj_add_flag(g_tp_sysrq_ac, LV_OBJ_FLAG_HIDDEN);
	if (g_tp_onay)
		lv_obj_remove_flag(g_tp_onay, LV_OBJ_FLAG_HIDDEN);
}

static int host_sysrq_onay_yaz(void)
{
	const char *p = yol("KK_SYSRQ_ONAY", "/run/kk-hid/sysrq-pin-onay");
	char tmp[320], b[64];
	const char *sl = strrchr(p, '/');
	struct timespec ts;
	int fd, n;

	if (sl && sl > p) {
		char d[300];
		size_t dl = (size_t)(sl - p);
		if (dl < sizeof(d)) {
			memcpy(d, p, dl);
			d[dl] = '\0';
			mkdir(d, 0755);
		}
	}
	clock_gettime(CLOCK_MONOTONIC, &ts);
	snprintf(tmp, sizeof(tmp), "%s.tmp", p);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return -1;
	n = snprintf(b, sizeof(b), "PIN_OK %ld\n", (long)ts.tv_sec + 8L);
	if (write(fd, b, (size_t)n) == n) {
		close(fd);
		if (rename(tmp, p) == 0)
			return 0;
	} else {
		close(fd);
	}
	unlink(tmp);
	return -1;
}

static void host_sysrq_tetikle(void)
{
	const char *av[3] = { hid_arac_yol(), "sysrq-sub", NULL };

	host_sysrq_vazgec();
	if (!g_hid_gonderim) {
		toast_goster("Önce Makro'dan gönderimi açın");
		return;
	}
	if (host_sysrq_onay_yaz() != 0) {
		toast_goster("SysRq onayı yazılamadı");
		return;
	}
	if (hid_calistir(av, "SysRq S-U-B") == 0)
		toast_goster("Acil SysRq S-U-B gönderiliyor");
	else
		toast_goster("SysRq gönderilemedi");
}

static void host_sysrq_ac_cb(lv_event_t *e)
{
	(void)e;
	if (!tap_ok())
		return;
	if (!g_k_pin_var) {
		toast_goster("Önce Ayarlar'dan PIN ayarlayın");
		return;
	}
	kilit_goster(KM_SYSRQ);
}

static void host_sysrq_vaz_cb(lv_event_t *e)
{
	(void)e;
	host_sysrq_vazgec();
}

static void host_sysrq_tut_cb(lv_event_t *e)
{
	lv_event_code_t k = lv_event_get_code(e);
	uint32_t simdi = mono_ms();

	if (!g_tp_pin_ok)
		return;
	if (k == LV_EVENT_PRESSED) {
		g_tp_tutuyor = 1;
		g_tp_tut_ms = simdi;
		if (g_tp_bar) lv_bar_set_value(g_tp_bar, 5, LV_ANIM_OFF);
	} else if (k == LV_EVENT_PRESSING && g_tp_tutuyor) {
		uint32_t gec = simdi - g_tp_tut_ms;
		int yuzde = (int)((gec * 100u) / 3000u);
		if (yuzde > 100) yuzde = 100;
		if (g_tp_bar) lv_bar_set_value(g_tp_bar, yuzde, LV_ANIM_OFF);
		if (gec >= 3000u)
			host_sysrq_tetikle();
	} else if (k == LV_EVENT_RELEASED || k == LV_EVENT_PRESS_LOST) {
		if (g_tp_tutuyor) {
			g_tp_tutuyor = 0;
			if (g_tp_bar) lv_bar_set_value(g_tp_bar, 0, LV_ANIM_OFF);
			toast_goster("3 sn basılı tutulmadı, iptal");
		}
	}
}

static void host_kart_boya(void)
{
	struct kart *k = &g_kart[5];

	if (!k->k)
		return;
	if (g_host.var && g_host.kesinti) {
		lv_obj_set_style_bg_color(k->pill, lv_color_hex(UYARI_RENK), 0);
		yazi_renk(k->pill_et, 0x0B0F14);
		yazi_if(k->pill_et, "Kesinti");
		lv_obj_remove_flag(k->pill, LV_OBJ_FLAG_HIDDEN);
	} else if (g_host.var) {
		lv_obj_set_style_bg_color(k->pill, lv_color_hex(TM.vurgu), 0);
		yazi_renk(k->pill_et, TM.seg_acik_tx);
		yazi_if(k->pill_et, "Canlı");
		lv_obj_remove_flag(k->pill, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_add_flag(k->pill, LV_OBJ_FLAG_HIDDEN);
	}
}

static void host_boya(void)
{
	const struct tema *t = &TM;
	int i;

	if (!g_pg_host)
		return;
	lv_obj_set_style_bg_color(g_pg_host, lv_color_hex(t->zemin), 0);
	for (i = 0; i < 2; i++) {
		lv_obj_set_style_bg_color(g_tp_kart[i], lv_color_hex(t->panel), 0);
		lv_obj_set_style_border_width(g_tp_kart[i], 2, 0);
		lv_obj_set_style_border_color(g_tp_kart[i], lv_color_hex(t->panel_kenar), 0);
	}
	yazi_renk(g_tp_durum, g_host.kesinti ? UYARI_RENK : (g_host.var ? t->vurgu : t->sayfa_alt));
	lv_obj_set_style_bg_color(g_tp_sysrq_ac, lv_color_hex(0x991B1B), 0);
	yazi_renk(g_tp_sysrq_ac_et, 0xFFFFFF);
	lv_obj_set_style_bg_color(g_tp_onay, lv_color_hex(t->panel), 0);
	lv_obj_set_style_border_width(g_tp_onay, 3, 0);
	lv_obj_set_style_border_color(g_tp_onay, lv_color_hex(0xDC2626), 0);
	lv_obj_set_style_bg_color(g_tp_tut, lv_color_hex(0xDC2626), 0);
	yazi_renk(g_tp_tut_et, 0xFFFFFF);
	lv_obj_set_style_bg_color(g_tp_vaz, lv_color_hex(t->seg_kapali), 0);
	yazi_renk(g_tp_vaz_et, t->sayfa_metin);
	host_kart_boya();
}

static void host_ui(void)
{
	char alt[96], oz[320], kes[512], yas[32];

	if (g_host.var) {
		if (g_host.yas_sn < 60)
			snprintf(yas, sizeof(yas), "%ld sn", g_host.yas_sn);
		else
			snprintf(yas, sizeof(yas), "%ld dk", g_host.yas_sn / 60);
		if (g_host.kesinti)
			snprintf(alt, sizeof(alt), "Nabız yok · %s", yas);
		else
			snprintf(alt, sizeof(alt), "Yük %s · %s °C · %s", g_host.yuk1, g_host.cpu_c, yas);
	} else {
		snprintf(alt, sizeof(alt), "Nabız bekleniyor");
	}
	yazi_if(g_kart[5].alt, alt);
	if (g_pg_host) {
		yazi_if(g_tp_durum, !g_host.var ? "Nabız bekleniyor" :
				    (g_host.kesinti ? "KESİNTİ — nabız gelmiyor" : "Çevrimiçi"));
		if (g_host.var) {
			snprintf(oz, sizeof(oz),
				 "Yük: %s / %s\nRAM boş: %u / %u MB\nCPU: %s °C  ·  /veri: %%%u\nServis: %s  ·  Son nabız: %s",
				 g_host.yuk1, g_host.yuk5, g_host.ram_bos, g_host.ram_top,
				 g_host.cpu_c, g_host.veri_yuzde, g_host.srv, yas);
		} else {
			snprintf(oz, sizeof(oz), "Ana Makine kullanıcı zamanlayıcısı henüz nabız göndermedi.");
		}
		yazi_if(g_tp_ozet, oz);
		host_kesinti_son3(kes, sizeof(kes));
		yazi_if(g_tp_kes, kes);
	}
	host_boya();
}

static void host_sayfa_kur(int W)
{
	lv_obj_t *p = sayfa_kap(g_scr, W, "Ana Makine");

	g_pg_host = p;
	g_tp_kart[0] = kutu(p, KART_W, 380, 0, 36);
	lv_obj_set_pos(g_tp_kart[0], KENAR, 140);
	g_tp_durum = etiket(g_tp_kart[0], f_k46, 0, "Nabız bekleniyor");
	lv_obj_set_pos(g_tp_durum, 36, 28);
	g_tp_ozet = mk_et(g_tp_kart[0], f_34, 0, "");
	lv_label_set_long_mode(g_tp_ozet, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(g_tp_ozet, KART_W - 72);
	lv_obj_set_pos(g_tp_ozet, 36, 108);

	g_tp_kart[1] = kutu(p, KART_W, 280, 0, 36);
	lv_obj_set_pos(g_tp_kart[1], KENAR, 552);
	lv_obj_set_pos(mk_et(g_tp_kart[1], f_k30, 1, "Son kesinti kayıtları"), 36, 24);
	g_tp_kes = mk_et(g_tp_kart[1], f_28, 0, "Kesinti kaydı yok");
	lv_label_set_long_mode(g_tp_kes, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(g_tp_kes, KART_W - 72);
	lv_obj_set_pos(g_tp_kes, 36, 78);

	g_tp_sysrq_ac = mk_dugme(p, KENAR, 880, KART_W, 120, host_sysrq_ac_cb, 0);
	g_tp_sysrq_ac_et = etiket(g_tp_sysrq_ac, f_k40, 0xFFFFFF, "Acil SysRq (S-U-B) — PIN");
	lv_obj_center(g_tp_sysrq_ac_et);

	g_tp_onay = kutu(p, KART_W, 340, 0, 36);
	lv_obj_set_pos(g_tp_onay, KENAR, 880);
	g_tp_tut = kutu(g_tp_onay, KART_W - 64, 130, 0xDC2626, 28);
	lv_obj_set_pos(g_tp_tut, 32, 28);
	lv_obj_add_flag(g_tp_tut, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(g_tp_tut, host_sysrq_tut_cb, LV_EVENT_ALL, NULL);
	g_tp_tut_et = etiket(g_tp_tut, f_k30, 0xFFFFFF, "3 sn basılı tut — S-U-B gönder");
	lv_obj_center(g_tp_tut_et);
	g_tp_bar = lv_bar_create(g_tp_onay);
	lv_obj_set_size(g_tp_bar, KART_W - 64, 24);
	lv_obj_set_pos(g_tp_bar, 32, 178);
	lv_bar_set_range(g_tp_bar, 0, 100);
	lv_bar_set_value(g_tp_bar, 0, LV_ANIM_OFF);
	g_tp_vaz = mk_dugme(g_tp_onay, 32, 224, KART_W - 64, 88, host_sysrq_vaz_cb, 0);
	g_tp_vaz_et = etiket(g_tp_vaz, f_k30, 0, "Vazgeç");
	lv_obj_center(g_tp_vaz_et);
	lv_obj_add_flag(g_tp_onay, LV_OBJ_FLAG_HIDDEN);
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
	host_sayfa_kur(W);
	wtara_sayfa_kur(W);
	wssh_sayfa_kur(W);
	wdisp_sayfa_kur(W);
	bt_sayfa_kur(W);
	arac_sayfa_kur(W);
	modem_sayfa_kur(W);
	pc_sayfa_kur(W);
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
	pil_fcp_konumla();
	kseg_boya();

	/* G182-A: Hizli sarj (9 V FCP) durumu + canli deneme telemetrisi */
	fcp_oku_tazele();
	fcp_nabiz_besle();
	if (g_fcp_kart) {
		char fd_y[128], fc_y[256], vb_s[24], pil_s[24], cip_s[24];
		fcp_etiket_tr(&g_fcp, fd_y, sizeof(fd_y));
		yazi_if(g_fcp_durum, fd_y);
		if (g_fcp.var) {
			fcp_sw_boya();
			if (g_fcp.vbus_mv > 0)
				snprintf(vb_s, sizeof(vb_s), "%d,%02d V", g_fcp.vbus_mv / 1000, (g_fcp.vbus_mv % 1000) / 10);
			else
				snprintf(vb_s, sizeof(vb_s), g_fcp.vbus_var ? "~5,0 V" : "0 V");
			if (g_fcp.pil_mc > -900000)
				snprintf(pil_s, sizeof(pil_s), "%d,%d °C", g_fcp.pil_mc / 1000, abs(g_fcp.pil_mc % 1000) / 100);
			else
				snprintf(pil_s, sizeof(pil_s), "—");
			if (g_fcp.chip_mc > -900000)
				snprintf(cip_s, sizeof(cip_s), "%d,%d °C", g_fcp.chip_mc / 1000, abs(g_fcp.chip_mc % 1000) / 100);
			else
				snprintf(cip_s, sizeof(cip_s), "—");
			snprintf(fc_y, sizeof(fc_y),
				 "VBUS: %s · Giriş: %d mA · ibat: %d mA\nPil: %s · Şarj yongası: %s%s",
				 vb_s, g_fcp.iin_ma, g_fcp.ibat_ma, pil_s, cip_s,
				 g_fcp.v_dinlenik_mv > 0 ? "" : "");
			if (g_fcp.v_dinlenik_mv > 0)
				snprintf(fc_y, sizeof(fc_y),
					 "VBUS: %s · Giriş: %d mA · Vdin: %d,%02d V (R=%d mΩ)\nPil: %s · Şarj yongası: %s",
					 vb_s, g_fcp.iin_ma, g_fcp.v_dinlenik_mv / 1000,
					 (g_fcp.v_dinlenik_mv % 1000) / 10, g_fcp.r_mohm, pil_s, cip_s);
			yazi_if(g_fcp_canli, fc_y);
		} else {
			yazi_if(g_fcp_canli, "VBUS: — · Giriş: — · ibat: —\nPil: — · Şarj yongası: —");
		}
	}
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
	modem_yenile();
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
	if (g_usb_kip_dur) {
		if (!g_goruntu_modu) {
			char r[128];
			if (arac_komut_calistir("usb-kip-durum", r, sizeof(r)) >= 0 && r[0]) {
				size_t ll = strcspn(r, "\r\n");
				r[ll] = 0;
				snprintf(g_usb_kip_metin, sizeof(g_usb_kip_metin), "%s", r);
			}
		} else {
			snprintf(g_usb_kip_metin, sizeof(g_usb_kip_metin), "Ethernet (NCM) · Ana Makine koruması etkin");
		}
		yazi_if(g_usb_kip_dur, g_usb_kip_metin);
	}
	usb_boya();
	makro_boya();
	host_boya();
	wtara_boya();
	wssh_boya();
	wdisp_boya();
	bt_boya();
	arac_boya();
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
	ayar_yatay_boya();
	wink_baloncuk_boya();
}

static void ana_dur_cb(lv_event_t *e)
{
	static const int bmap[4] = { 0, 2, 8, 8 }; /* Pil, Wi-Fi, Islemci->Sistem, Calisma->Sistem */
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	if (!tap_ok() || i < 0 || i >= 4)
		return;
	ayar_bolum_ac(bmap[i]);
}

/* ---------------------------------------------------------------- G164-F3: Arka plan Win+K baloncugu */
static void wink_komut_yaz(const char *komut)
{
	const char *p = yol("KK_MICE_KOMUT", "/run/kk-mice/komut");
	char b[32];
	snprintf(b, sizeof(b), "%s\n", komut);
	(void)dosya_yaz(p, b);
}

static void wink_bal_simge_cb(lv_event_t *e)
{
	lv_obj_t *o = lv_event_get_target_obj(e);
	lv_layer_t *ly = lv_event_get_layer(e);
	uint32_t c = TM.seg_acik_tx;
	lv_area_t a;
	int32_t ox, oy;

	lv_obj_get_coords(o, &a);
	ox = a.x1;
	oy = a.y1;
	/* 140x140 daire icinde yansitma (monitor + yay) simgesi */
	cizgi(ly, ox, oy, 38, 42, 102, 42, 5, c, 1);
	cizgi(ly, ox, oy, 102, 42, 102, 88, 5, c, 1);
	cizgi(ly, ox, oy, 38, 42, 38, 60, 5, c, 1);
	cizgi(ly, ox, oy, 72, 88, 102, 88, 5, c, 1);
	yay(ly, ox, oy, 42, 92, 14, 270, 360, 4, c);
	yay(ly, ox, oy, 42, 92, 26, 270, 360, 4, c);
	daire(ly, ox, oy, 42, 92, 5, 0, c);
}

static void wink_menu_kapa(void)
{
	if (g_wb_menu)
		lv_obj_add_flag(g_wb_menu, LV_OBJ_FLAG_HIDDEN);
}

static void wink_menu_cb(lv_event_t *e)
{
	int id = (int)(intptr_t)lv_event_get_user_data(e);
	wink_menu_kapa();
	if (id == 0) {
		wink_komut_yaz("onplan");
	} else {
		wink_komut_yaz("kes");
		toast_goster("Kablosuz ekran bağlantısı kesiliyor");
	}
}

static void wink_bal_cb(lv_event_t *e)
{
	lv_event_code_t c = lv_event_get_code(e);
	lv_indev_t *in = lv_indev_active();
	lv_point_t p;

	if (!in)
		return;
	lv_indev_get_point(in, &p);
	if (c == LV_EVENT_PRESSED) {
		g_wb_surukle = 0;
		g_wb_uzun = 0;
		g_wb_x0 = p.x;
		g_wb_y0 = p.y;
		g_wb_bx0 = lv_obj_get_x(g_wb_bal);
		g_wb_by0 = lv_obj_get_y(g_wb_bal);
	} else if (c == LV_EVENT_PRESSING) {
		int dx = p.x - g_wb_x0, dy = p.y - g_wb_y0;
		if (!g_wb_surukle && (abs(dx) > 18 || abs(dy) > 18)) {
			g_wb_surukle = 1;
			wink_menu_kapa();
		}
		if (g_wb_surukle) {
			int LW = g_yon ? 2312 : 1080;
			int LH = g_yon ? 1080 : 2312;
			int nx = g_wb_bx0 + dx, ny = g_wb_by0 + dy;
			if (nx < 56) nx = 56;
			if (nx > LW - 196) nx = LW - 196;
			if (ny < UST_H + 8) ny = UST_H + 8;
			if (ny > LH - 196) ny = LH - 196;
			lv_obj_set_pos(g_wb_bal, nx, ny);
		}
	} else if (c == LV_EVENT_LONG_PRESSED) {
		if (!g_wb_surukle && g_wb_menu) {
			int LW = g_yon ? 2312 : 1080;
			int LH = g_yon ? 1080 : 2312;
			int bx = lv_obj_get_x(g_wb_bal), by = lv_obj_get_y(g_wb_bal);
			int mx = (bx > LW / 2) ? (bx - 376) : (bx + 156);
			int my = by - 30;
			if (mx < 56) mx = 56;
			if (mx > LW - 416) mx = LW - 416;
			if (my < UST_H + 8) my = UST_H + 8;
			if (my > LH - 236) my = LH - 236;
			lv_obj_set_pos(g_wb_menu, mx, my);
			lv_obj_remove_flag(g_wb_menu, LV_OBJ_FLAG_HIDDEN);
			g_wb_uzun = 1;
		}
	} else if (c == LV_EVENT_RELEASED) {
		if (!g_wb_surukle && !g_wb_uzun) {
			wink_menu_kapa();
			wink_komut_yaz("onplan");
		}
		g_wb_surukle = 0;
	}
}

static void wink_baloncuk_boya(void)
{
	const struct tema *t = &TM;
	if (!g_wb_bal)
		return;
	lv_obj_set_style_bg_color(g_wb_bal, lv_color_hex(t->vurgu), 0);
	lv_obj_set_style_border_width(g_wb_bal, 4, 0);
	lv_obj_set_style_border_color(g_wb_bal, lv_color_hex(t->sayfa_metin), 0);
	lv_obj_invalidate(g_wb_bal);
	if (g_wb_menu) {
		lv_obj_set_style_bg_color(g_wb_menu, lv_color_hex(t->panel), 0);
		lv_obj_set_style_border_width(g_wb_menu, 3, 0);
		lv_obj_set_style_border_color(g_wb_menu, lv_color_hex(t->vurgu), 0);
		lv_obj_set_style_bg_color(g_wb_m_don, lv_color_hex(t->vurgu), 0);
		yazi_renk(g_wb_m_don_et, t->seg_acik_tx);
		lv_obj_set_style_bg_color(g_wb_m_kes, lv_color_hex(0xE24B4A), 0);
		yazi_renk(g_wb_m_kes_et, 0xFFFFFF);
	}
}

static void wink_baloncuk_kur(void)
{
	lv_obj_t *top = lv_layer_top();

	g_wb_bal = kutu(top, 140, 140, 0x378ADD, 70);
	lv_obj_set_pos(g_wb_bal, 1080 - 196, 1700);
	lv_obj_add_flag(g_wb_bal, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
	lv_obj_add_event_cb(g_wb_bal, wink_bal_cb, LV_EVENT_ALL, NULL);
	lv_obj_add_event_cb(g_wb_bal, wink_bal_simge_cb, LV_EVENT_DRAW_MAIN_END, NULL);

	g_wb_menu = kutu(top, 360, 208, 0x1E1E1E, 28);
	lv_obj_add_flag(g_wb_menu, LV_OBJ_FLAG_HIDDEN);
	g_wb_m_don = mk_dugme(g_wb_menu, 20, 20, 320, 76, wink_menu_cb, 0);
	g_wb_m_don_et = etiket(g_wb_m_don, f_k30, 0x0b1016, "Yansıtmaya dön");
	lv_obj_center(g_wb_m_don_et);
	g_wb_m_kes = mk_dugme(g_wb_menu, 20, 112, 320, 76, wink_menu_cb, 1);
	g_wb_m_kes_et = etiket(g_wb_m_kes, f_k30, 0xFFFFFF, "Bağlantıyı kes");
	lv_obj_center(g_wb_m_kes_et);
	wink_baloncuk_boya();
}

static void wink_arkaplan_tik(void)
{
	const char *p = yol("KK_MICE_ARKAPLAN", "/run/kk-mice/arkaplan");
	char b[32];
	int var = (oku(p, b, sizeof(b)) > 0 && b[0] == '1') ? 1 : 0;

	if (var && strstr(b, ":wifi")) {
		(void)dosya_yaz(p, "1\n");
		ayar_bolum_ac(2); /* Wi-Fi ayarlarini ac, oturum arka planda surer */
	}
	if (var != g_wb_gorunur) {
		g_wb_gorunur = var;
		if (g_wb_bal) {
			if (var) {
				int LW = g_yon ? 2312 : 1080;
				int LH = g_yon ? 1080 : 2312;
				int bx = lv_obj_get_x(g_wb_bal), by = lv_obj_get_y(g_wb_bal);
				if (bx < 56 || bx > LW - 196) bx = LW - 196;
				if (by < UST_H + 8 || by > LH - 196) by = LH - 220;
				lv_obj_set_pos(g_wb_bal, bx, by);
				lv_obj_remove_flag(g_wb_bal, LV_OBJ_FLAG_HIDDEN);
			} else {
				lv_obj_add_flag(g_wb_bal, LV_OBJ_FLAG_HIDDEN);
				wink_menu_kapa();
			}
		}
		wdisp_yenile();
		if (g_sayfa == 5)
			makro_ui();
	}
}

static void arayuz_kur(void)
{
	static const char *ad[8] = { "Kablosuz ekran", "Araçlar", "Ayarlar", "USB önyükleme", "Makro", "Ana Makine", "Modem modu", "Bilgisayarlar" };
	static const char *alt[8] = { "Win+K ile yansıt", "HID · Wi-Fi · BLE · Ağ · USB", "Parlaklık, Wi-Fi, sistem", "imaj yok", "Kısayol ve dokunmatik", "Nabız bekleniyor", "Kapalı", "Yerel ağ bekleniyor" };
	lv_obj_t *top = lv_layer_top(), *ust;
	int W = (int)lv_display_get_horizontal_resolution(g_disp), i;

	g_scr = lv_screen_active();
	lv_obj_set_style_bg_opa(g_scr, LV_OPA_COVER, 0);
	lv_obj_remove_flag(g_scr, LV_OBJ_FLAG_SCROLLABLE);

	/* ust cubuk: saat + Wi-Fi | sicaklik + gerilim + pil (centik x 440-640 bos) */
	g_ust = ust = kutu(g_scr, W, UST_H, 0, 0);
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

	/* sekiz kart (G179-C Modem modu + G181-B Bilgisayarlar dahil) */
	for (i = 0; i < 8; i++) {
		kart_kur(g_scr, &g_kart[i], i, ad[i], alt[i], i >= 3);
		lv_obj_set_size(g_kart[i].k, KART_W, 186);
		lv_obj_set_pos(g_kart[i].k, KENAR, BIL_Y + BIL_H + 16 + i * 202);
		lv_obj_align(g_kart[i].baslik, LV_ALIGN_TOP_LEFT, 200, 30);
		lv_obj_align(g_kart[i].alt, LV_ALIGN_TOP_LEFT, 200, 102);
	}
	/* G164-B: Yatay sol sutun 4 durum kutusu (Pil, Wi-Fi, Islemci sicakligi, Calisma suresi) */
	{
		static const char *const dad[4] = { "Pil", "Wi-Fi", "İşlemci", "Çalışma süresi" };
		for (i = 0; i < 4; i++) {
			g_ana_dur[i] = mk_kart(g_scr, KENAR + (i % 2) * 332, 356 + (i / 2) * 212, 312, 192);
			lv_obj_add_flag(g_ana_dur[i], LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
			lv_obj_add_event_cb(g_ana_dur[i], ana_dur_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
			g_ana_dur_ad[i] = mk_et(g_ana_dur[i], f_28, 1, dad[i]);
			lv_obj_set_pos(g_ana_dur_ad[i], 26, 24);
			g_ana_dur_v[i] = mk_et(g_ana_dur[i], f_k30, 0, "—");
			lv_label_set_long_mode(g_ana_dur_v[i], LV_LABEL_LONG_WRAP);
			lv_obj_set_width(g_ana_dur_v[i], 260);
			lv_obj_set_pos(g_ana_dur_v[i], 26, 76);
		}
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
	lv_label_set_text(g_kart[5].pill_et, "Canlı");
	lv_obj_add_flag(g_kart[5].pill, LV_OBJ_FLAG_HIDDEN);
	lv_label_set_text(g_kart[6].pill_et, "4G");
	lv_obj_add_flag(g_kart[6].pill, LV_OBJ_FLAG_HIDDEN);
	lv_label_set_text(g_kart[7].pill_et, "0/3");
	lv_obj_add_flag(g_kart[7].pill, LV_OBJ_FLAG_HIDDEN);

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
	lv_obj_set_pos(g_par_et, KENAR, 120);
	g_par_yuzde = etiket(g_panel, f_46, 0, "%50");
	lv_obj_align(g_par_yuzde, LV_ALIGN_TOP_RIGHT, -KENAR, 120);
	g_slider = lv_slider_create(g_panel);
	lv_obj_set_size(g_slider, KART_W - 40, 36);
	lv_slider_set_range(g_slider, 0, KK_PAR_ADIM);
	lv_slider_set_value(g_slider, 50, LV_ANIM_OFF);
	lv_obj_align(g_slider, LV_ALIGN_TOP_MID, 0, 212);
	lv_obj_set_style_pad_all(g_slider, 16, LV_PART_KNOB);
	lv_obj_add_event_cb(g_slider, slider_cb, LV_EVENT_ALL, NULL);
	g_tema_et = etiket(g_panel, f_k40, 0, "Tema");
	lv_obj_set_pos(g_tema_et, KENAR, 290);
	for (i = 0; i < 2; i++) {
		g_seg[i] = kutu(g_panel, (KART_W - 32) / 2, 92, 0, 32);
		lv_obj_add_flag(g_seg[i], LV_OBJ_FLAG_CLICKABLE);
		lv_obj_set_pos(g_seg[i], KENAR + i * ((KART_W - 32) / 2 + 32), 354);
		lv_obj_add_event_cb(g_seg[i], tema_sec_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		g_seg_et[i] = etiket(g_seg[i], f_k40, 0, i ? "Renkli" : "Koyu");
		lv_obj_center(g_seg_et[i]);
	}
	g_yon_et = etiket(g_panel, f_k40, 0, "Ekran yönü");
	lv_obj_set_pos(g_yon_et, KENAR, 476);
	{
		static const char *const yad[4] = { "Otomatik", "Dikey", "Yatay sol", "Yatay sağ" };
		static const int yid[4] = { YON_OTO, YON_DIKEY, YON_YATAY_SOL, YON_YATAY_SAG };
		for (i = 0; i < 4; i++) {
			g_yseg[i] = kutu(g_panel, 228, 92, 0, 28);
			lv_obj_add_flag(g_yseg[i], LV_OBJ_FLAG_CLICKABLE);
			lv_obj_set_pos(g_yseg[i], KENAR + i * 246, 540);
			lv_obj_add_event_cb(g_yseg[i], yon_sec_cb, LV_EVENT_CLICKED, (void *)(intptr_t)yid[i]);
			g_yseg_et[i] = etiket(g_yseg[i], f_k26, 0, yad[i]);
			lv_obj_center(g_yseg_et[i]);
		}
	}
	g_wifi_et = etiket(g_panel, f_34, 0, "Wi-Fi");
	lv_obj_set_pos(g_wifi_et, KENAR, 668);
	lv_label_set_long_mode(g_wifi_et, LV_LABEL_LONG_CLIP);
	lv_obj_set_width(g_wifi_et, 500);
	g_bt_btn = kutu(g_panel, 440, 88, 0, 30);
	lv_obj_add_flag(g_bt_btn, LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_pos(g_bt_btn, KENAR + 528, 648);
	lv_obj_add_event_cb(g_bt_btn, bt_degistir_cb, LV_EVENT_CLICKED, NULL);
	g_bt_btn_et = etiket(g_bt_btn, f_k30, 0, "Bluetooth: Kapalı");
	lv_obj_center(g_bt_btn_et);
	g_tut = kutu(g_panel, 180, 14, 0, 7);
	lv_obj_align(g_tut, LV_ALIGN_BOTTOM_MID, 0, -28);

	kilit_kur(W);	/* en ustte: panel ve toast'in da ustunde */
	wink_baloncuk_kur();
}

/* ---------------------------------------------------------------- G158-C1/C2 + G166-A: Ekran yonu, kilidi ve otomatik dondurme */
static const char *yon_dosya(void) { return yol("KK_YON_DOSYA", "/var/lib/kk-kok/ekran-yon"); }
static const char *yon_oto_dosya(void) { return yol("KK_YON_OTO_DOSYA", "/var/lib/kk-kok/ekran-yon-oto"); }
static const char *accel_dir(void) { return yol("KK_ACCEL_DIR", "/sys/devices/platform/soc/fff22000.iomcu-accel"); }

static int yon_oku_dosya(void)
{
	char b[32];

	if (oku(yon_dosya(), b, sizeof(b)) > 0)
		return yon_coz_str(b);
	return YON_DIKEY;
}

static int yon_yaz_dosya(int y)
{
	char s[24];
	snprintf(s, sizeof(s), "%s\n", yon_ad(y));
	return dosya_yaz(yon_dosya(), s);
}

static int yon_oto_oku(void)
{
	char b[16];
	return (oku(yon_oto_dosya(), b, sizeof(b)) > 0 && b[0] == '1') ? 1 : 0;
}

static void yon_oto_yaz(int acik)
{
	(void)dosya_yaz(yon_oto_dosya(), acik ? "1\n" : "0\n");
}

static int accel_durum_oku(int *sh5_out, int *acik_out)
{
	char p[256], b[256];

	snprintf(p, sizeof(p), "%s/durum", accel_dir());
	if (oku(p, b, sizeof(b)) <= 0)
		return -1;
	if (sh5_out)
		*sh5_out = (strstr(b, "sh=111111") != NULL) ? 1 : 0;
	if (acik_out)
		*acik_out = (strstr(b, "acik=1") != NULL) ? 1 : 0;
	return 0;
}

static void accel_hazirla_yokla(void)
{
	int sh5 = 0, acik = 0;

	if (accel_durum_oku(&sh5, &acik) < 0) {
		g_accel_var = 0;
		g_accel_acik = 0;
		fprintf(stderr, "kk-kabuk: oto-yon: durum okunamadi (%s/durum): %s\n",
			accel_dir(), strerror(errno));
		return;
	}
	g_accel_var = sh5;
	g_accel_acik = acik;
	if (sh5) {
		g_accel_bekle_log = 0;
		fprintf(stderr, "kk-kabuk: oto-yon: hazir (SH5_OK sh=111111 acik=%d yon_oto=%d)\n",
			acik, g_yon_oto);
	} else {
		fprintf(stderr, "kk-kabuk: oto-yon: SH5_OK henuz yok (acma ertelendi; yon_oto=%d)\n",
			g_yon_oto);
	}
}

static void accel_ac(int ac)
{
	char kp[256];
	int sh5 = 0, gercek = 0;

	if (accel_durum_oku(&sh5, &gercek) < 0) {
		if (ac)
			fprintf(stderr, "kk-kabuk: oto-yon: durum okunamadi (%s/durum): %s\n",
				accel_dir(), strerror(errno));
		return;
	}
	if (ac && !sh5) {
		g_accel_var = 0;
		if (!g_accel_bekle_log) {
			fprintf(stderr, "kk-kabuk: oto-yon: SH5_OK gelmeden acilmiyor, bekleniyor\n");
			g_accel_bekle_log = 1;
		}
		return;
	}
	if (gercek == ac) {
		g_accel_acik = ac;
		if (g_accel_t) {
			if (ac) lv_timer_resume(g_accel_t);
			else lv_timer_pause(g_accel_t);
		}
		return;
	}
	snprintf(kp, sizeof(kp), "%s/komut", accel_dir());
	if (sysfs_yaz(kp, ac ? "sh6_ac\n" : "sh6_kapat\n") < 0) {
		fprintf(stderr, "kk-kabuk: oto-yon: %s yazma hatasi (%s): %s\n",
			ac ? "sh6_ac" : "sh6_kapat", kp, strerror(errno));
		return;
	}
	gercek = -1;
	(void)accel_durum_oku(&sh5, &gercek);
	if (gercek == ac) {
		g_accel_acik = ac;
		g_oto_aday = -1;
		g_oto_say = 0;
		if (g_accel_t) {
			if (ac) lv_timer_resume(g_accel_t);
			else lv_timer_pause(g_accel_t);
		}
		fprintf(stderr, "kk-kabuk: oto-yon: sensor %s (acik=%d)\n",
			ac ? "acildi" : "kapatildi", gercek);
	} else {
		g_accel_acik = (gercek == 1) ? 1 : 0;
		if (g_accel_t) {
			if (g_accel_acik) lv_timer_resume(g_accel_t);
			else lv_timer_pause(g_accel_t);
		}
		fprintf(stderr, "kk-kabuk: oto-yon: %s geri okuma tutmadi (istenen=%d gercek=%d)\n",
			ac ? "sh6_ac" : "sh6_kapat", ac, gercek);
	}
}

static void yon_dugme_diz(lv_obj_t *seg[4], int x0, int y0, int top_w, int h, int aralik);
static void yon_boya(void);

static void accel_senkron(void)
{
	/* G166-A / G174-A: sensor yalniz ekran acik (!g_pasif) ve Otomatik seciliyken acik;
	 * SH5_OK sonradan gelirse (acilis sirasi) otomatik algilayip acar. */
	int ist = (g_yon_oto && !g_pasif) ? 1 : 0;

	if (!g_accel_var) {
		int sh5 = 0, acik = 0;
		if (accel_durum_oku(&sh5, &acik) == 0 && sh5) {
			g_accel_var = 1;
			g_accel_acik = acik;
			g_accel_bekle_log = 0;
			fprintf(stderr, "kk-kabuk: oto-yon: SH5_OK hazir (acik=%d)\n", acik);
			yon_dugme_diz(g_yseg, KENAR, 540, KART_W, 92, 16);
			yon_dugme_diz(g_yseg2, 40, 788, KART_W - 80, 92, 16);
			yon_boya();
		} else if (ist) {
			if (!g_accel_bekle_log) {
				fprintf(stderr, "kk-kabuk: oto-yon: SH5_OK bekleniyor (yeniden denenecek)\n");
				g_accel_bekle_log = 1;
			}
			return;
		}
	}
	accel_ac(ist);
}

static void yon_duzen_uygula(void);

static void accel_tik_cb(lv_timer_t *t)
{
	char xp[256], b[96];
	int x = 0, y = 0, z = 0, h;
	unsigned say = 0;

	(void)t;
	if (!g_accel_acik || !g_yon_oto || g_pasif) {
		accel_senkron();
		return;
	}
	snprintf(xp, sizeof(xp), "%s/xyz", accel_dir());
	if (oku(xp, b, sizeof(b)) <= 0)
		return;
	if (sscanf(b, "%d %d %d %u", &x, &y, &z, &say) < 4)
		return;
	if (say == g_accel_son_say)
		return;
	g_accel_son_say = say;
	h = accel_hedef_yon(x, y, z);
	if (h >= 0 && h != g_yon) {
		if (h == g_oto_aday)
			g_oto_say++;
		else {
			g_oto_aday = h;
			g_oto_say = 1;
		}
		if (g_oto_say >= 3) {	/* 3 * 250 ms = 0.75 sn gecikme -> titreme yok */
			g_yon = h;
			g_oto_say = 0;
			g_oto_aday = -1;
			fprintf(stderr, "kk-kabuk: oto-yon: yon degisti -> %s (x=%d y=%d z=%d say=%u)\n",
				yon_ad(g_yon), x, y, z, say);
			(void)yon_yaz_dosya(g_yon);
			yon_duzen_uygula();
		}
	} else {
		g_oto_say = 0;
		g_oto_aday = -1;
	}
}

static void yon_dugme_diz(lv_obj_t *seg[4], int x0, int y0, int top_w, int h, int aralik)
{
	int i, n = g_accel_var ? 4 : 3, bw;

	if (!seg[0])
		return;
	if (g_accel_var) lv_obj_remove_flag(seg[0], LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(seg[0], LV_OBJ_FLAG_HIDDEN);
	bw = (top_w - (n - 1) * aralik) / n;
	for (i = 0; i < n; i++) {
		int idx = g_accel_var ? i : (i + 1);
		if (!seg[idx]) continue;
		lv_obj_set_size(seg[idx], bw, h);
		lv_obj_set_pos(seg[idx], x0 + i * (bw + aralik), y0);
	}
}

static void yon_boya(void)
{
	static const int yid[4] = { YON_OTO, YON_DIKEY, YON_YATAY_SOL, YON_YATAY_SAG };
	const struct tema *t = &TM;
	int i;

	if (g_yon_et)
		yazi_renk(g_yon_et, t->sayfa_metin);
	if (g_yon_ay_bas)
		yazi_if(g_yon_ay_bas, (g_yon_oto && g_accel_var) ? "Ekran yönü (otomatik)" : "Ekran yönü (kilitli)");
	for (i = 0; i < 4; i++) {
		int sec = (g_yon_oto && g_accel_var) ? (yid[i] == YON_OTO) : (yid[i] == g_yon);
		if (g_yseg[i]) {
			lv_obj_set_style_bg_color(g_yseg[i], lv_color_hex(sec ? t->vurgu : t->seg_kapali), 0);
			yazi_renk(g_yseg_et[i], sec ? t->seg_acik_tx : t->sayfa_metin);
		}
		if (g_yseg2[i]) {
			lv_obj_set_style_bg_color(g_yseg2[i], lv_color_hex(sec ? t->vurgu : t->seg_kapali), 0);
			yazi_renk(g_yseg2_et[i], sec ? t->seg_acik_tx : t->sayfa_metin);
		}
	}
}

static void alt_sayfa_yerlestir(lv_obj_t *pg, int sag_bolme)
{
	int LW = g_yon ? 2312 : 1080;
	int LH = g_yon ? 1080 : 2312;
	int px = sag_bolme ? 790 : 0;
	int pw = sag_bolme ? 1466 : LW;
	int cw = sag_bolme ? 1418 : (g_yon ? 2200 : KART_W);
	int lx = sag_bolme ? 24 : KENAR;
	int top_y = sag_bolme ? 16 : 128;
	int i;

	if (!pg)
		return;
	lv_obj_set_pos(pg, px, UST_H);
	lv_obj_set_size(pg, (pg == g_pg_ayar && g_yon) ? 780 : pw, LH - UST_H);
	lv_obj_set_style_pad_left(pg, 0, 0);
	sayfa_baslik_goster(pg, !sag_bolme);

	if (pg == g_ay_ekran_kap && g_ay_ekran_kart) {
		lv_obj_set_parent(g_ay_ekran_kart, g_ay_ekran_kap);
		lv_obj_set_pos(g_ay_ekran_kart, 24, 16);
		lv_obj_set_size(g_ay_ekran_kart, 1418, 1030);
		lv_obj_remove_flag(g_ay_ekran_kart, LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_width(g_slider2, 1318);
		for (i = 0; i < 2; i++) {
			lv_obj_set_size(g_seg2[i], 648, 92);
			lv_obj_set_pos(g_seg2[i], 40 + i * 690, 308);
		}
		for (i = 0; i < 2; i++) {
			lv_obj_set_size(g_kl_pd[i], 648, 86);
			lv_obj_set_pos(g_kl_pd[i], 40 + i * 690, 608);
		}
		yon_dugme_diz(g_yseg2, 40, 784, 1338, 88, 18);
		for (i = 0; i < 3; i++) {
			if (!g_tit_seg[i]) continue;
			lv_obj_set_size(g_tit_seg[i], 434, 80);
			lv_obj_set_pos(g_tit_seg[i], 40 + i * 452, 938);
		}
		return;
	}

	if (pg == g_pg_pc && g_pc_k[0]) {
		if (!g_yon) {
			for (i = 0; i < PC_MAX; i++) {
				lv_obj_set_size(g_pc_k[i], KART_W, 340);
				lv_obj_set_pos(g_pc_k[i], KENAR, 140 + i * 368);
				lv_obj_set_width(g_pc_metin[i], KART_W - 64);
				lv_obj_set_width(g_pc_alt[i], KART_W - 64);
			}
			lv_obj_set_size(g_pc_det_kap, 920, 860);
			lv_obj_set_size(g_pc_det_scroll, 848, 610);
			lv_obj_set_width(g_pc_det_icerik, 836);
		} else {
			int cw_p = 708;
			for (i = 0; i < PC_MAX; i++) {
				lv_obj_set_size(g_pc_k[i], cw_p, 740);
				lv_obj_set_pos(g_pc_k[i], KENAR + (i % 3) * (cw_p + 34), 140 + (i / 3) * 768);
				lv_obj_set_width(g_pc_metin[i], cw_p - 64);
				lv_obj_set_width(g_pc_alt[i], cw_p - 64);
			}
			lv_obj_set_size(g_pc_det_kap, 1240, 740);
			lv_obj_set_size(g_pc_det_scroll, 1168, 490);
			lv_obj_set_width(g_pc_det_icerik, 1156);
		}
		lv_obj_center(g_pc_det_kap);
		return;
	}

	if (pg == g_pg_modem && g_md_k_dur) {
		if (!g_yon) {
			lv_obj_set_pos(g_md_k_dur, KENAR, 148); lv_obj_set_size(g_md_k_dur, KART_W, 340);
			lv_obj_set_width(g_md_alt, KART_W - 72);
			lv_obj_set_width(g_md_veri, KART_W - 72);
			lv_obj_set_pos(g_md_ipucu, KENAR + 12, 508);
			lv_obj_set_pos(g_md_ana_btn, KENAR, 566); lv_obj_set_size(g_md_ana_btn, KART_W, 128);
			lv_obj_set_pos(g_md_rtr_btn, KENAR, 720); lv_obj_set_size(g_md_rtr_btn, 470, 108);
			lv_obj_set_pos(g_md_ag_btn, KENAR + 498, 720); lv_obj_set_size(g_md_ag_btn, 470, 108);
			lv_obj_set_pos(g_md_esik_btn, KENAR, 854); lv_obj_set_size(g_md_esik_btn, KART_W, 92);
		} else {
			int colw = (cw - 32) / 2;
			lv_obj_set_pos(g_md_k_dur, lx, top_y); lv_obj_set_size(g_md_k_dur, colw, 380);
			lv_obj_set_width(g_md_alt, colw - 72);
			lv_obj_set_width(g_md_veri, colw - 72);
			lv_obj_set_pos(g_md_ipucu, lx + 8, top_y + 402);
			lv_obj_set_pos(g_md_ana_btn, lx + colw + 32, top_y); lv_obj_set_size(g_md_ana_btn, colw, 128);
			lv_obj_set_pos(g_md_rtr_btn, lx + colw + 32, top_y + 154); lv_obj_set_size(g_md_rtr_btn, (colw - 24) / 2, 112);
			lv_obj_set_pos(g_md_ag_btn, lx + colw + 32 + (colw - 24) / 2 + 24, top_y + 154); lv_obj_set_size(g_md_ag_btn, (colw - 24) / 2, 112);
			lv_obj_set_pos(g_md_esik_btn, lx + colw + 32, top_y + 290); lv_obj_set_size(g_md_esik_btn, colw, 90);
		}
		if (g_md_qr_kap) lv_obj_center(g_md_qr_kap);
		return;
	}

	if (pg == g_pg_wdisp) {
		if (!g_yon) {
			/* Dikey 1 sutun */
			int ys[9] = { 140, 404, 560, 716, 876, 1100, 1310, 1520, 1730 };
			int hs[9] = { 240, 136, 136, 136, 200, 190, 190, 190, 190 };
			for (i = 0; i < 9; i++) {
				lv_obj_set_pos(g_wd_kart[i], KENAR, ys[i]);
				lv_obj_set_size(g_wd_kart[i], KART_W, hs[i]);
			}
			lv_obj_set_pos(g_wd_btn, KART_W - 220, 66);
			lv_obj_set_width(g_wd_bas, KART_W - 260);
			lv_obj_set_width(g_wd_alt, KART_W - 280);
			lv_obj_set_width(g_wd_kaynak, KART_W - 72);
			lv_obj_set_width(g_wd_pen, KART_W - 72);
			for (i = 0; i < 3; i++) {
				lv_obj_set_size(g_wd_olcek[i], 288, 92); lv_obj_set_pos(g_wd_olcek[i], 36 + i * 304, 78);
				lv_obj_set_size(g_wd_uibc[i], 288, 88); lv_obj_set_pos(g_wd_uibc[i], 36 + i * 304, 72);
				lv_obj_set_size(g_wd_mod[i], 288, 88); lv_obj_set_pos(g_wd_mod[i], 36 + i * 304, 72);
			}
			for (i = 0; i < 2; i++) {
				lv_obj_set_size(g_wd_akic[i], 440, 88); lv_obj_set_pos(g_wd_akic[i], 36 + i * 456, 72);
				lv_obj_set_size(g_wd_yp[i], 440, 88); lv_obj_set_pos(g_wd_yp[i], 36 + i * 456, 72);
			}
		} else {
			/* G164-E: Yatay Kablosuz ekran 2 sutun (tam ekranda w=1080x2, sag bolmede w=696x2) */
			int gap = 28;
			int colw = (cw - gap) / 2;
			int x0 = lx, x1 = lx + colw + gap;
			int y0 = top_y;
			lv_obj_set_pos(g_wd_kart[0], x0, y0); lv_obj_set_size(g_wd_kart[0], colw, 206);
			lv_obj_set_pos(g_wd_kart[1], x0, y0 + 224); lv_obj_set_size(g_wd_kart[1], colw, 128);
			lv_obj_set_pos(g_wd_kart[2], x0, y0 + 370); lv_obj_set_size(g_wd_kart[2], colw, 128);
			lv_obj_set_pos(g_wd_kart[3], x0, y0 + 516); lv_obj_set_size(g_wd_kart[3], colw, 128);

			lv_obj_set_pos(g_wd_btn, colw - 208, 52);
			lv_obj_set_size(g_wd_btn, 176, 98);
			lv_obj_set_width(g_wd_bas, colw - 248);
			lv_obj_set_width(g_wd_alt, colw - 248);
			lv_obj_set_width(g_wd_kaynak, colw - 72);
			lv_obj_set_width(g_wd_pen, colw - 72);

			int r_ys[5] = { 0, 162, 324, 486, 648 };
			for (i = 0; i < 5; i++) {
				lv_obj_set_pos(g_wd_kart[4 + i], x1, y0 + r_ys[i]);
				lv_obj_set_size(g_wd_kart[4 + i], colw, 146);
			}
			int b3 = (colw - 72 - 24) / 3;
			int b2 = (colw - 72 - 16) / 2;
			for (i = 0; i < 3; i++) {
				lv_obj_set_size(g_wd_olcek[i], b3, 72); lv_obj_set_pos(g_wd_olcek[i], 36 + i * (b3 + 12), 58);
				lv_obj_set_size(g_wd_uibc[i], b3, 72); lv_obj_set_pos(g_wd_uibc[i], 36 + i * (b3 + 12), 58);
				lv_obj_set_size(g_wd_mod[i], b3, 72); lv_obj_set_pos(g_wd_mod[i], 36 + i * (b3 + 12), 58);
			}
			for (i = 0; i < 2; i++) {
				lv_obj_set_size(g_wd_akic[i], b2, 72); lv_obj_set_pos(g_wd_akic[i], 36 + i * (b2 + 16), 58);
				lv_obj_set_size(g_wd_yp[i], b2, 72); lv_obj_set_pos(g_wd_yp[i], 36 + i * (b2 + 16), 58);
			}
		}
		return;
	}

	if (pg == g_pg_pil) {
		g_pil_sag_bolme = sag_bolme;
		if (!g_yon) {
			lv_obj_align(g_pg_yuzde, LV_ALIGN_TOP_MID, 0, 128);
			lv_obj_align(g_pg_durum, LV_ALIGN_TOP_MID, 0, 300);
			for (i = 0; i < 2; i++) {
				lv_obj_set_pos(g_pil_kart_ust[i], KENAR + i * 500, 390);
				lv_obj_set_size(g_pil_kart_ust[i], 468, 150);
			}
			lv_obj_set_pos(g_pil_kart_alt, KENAR, 570);
			lv_obj_set_size(g_pil_kart_alt, KART_W, 350);
			lv_obj_set_pos(g_pg_ipucu, KENAR, 940);
			lv_obj_set_width(g_pg_ipucu, KART_W);
			lv_obj_set_pos(g_kip_blok, KENAR, 1070);
			lv_obj_set_width(g_kip_blok, KART_W);
			for (i = 0; i < 2; i++) { lv_obj_set_size(g_kseg[i], 468, 170); lv_obj_set_pos(g_kseg[i], i * 500, 70); }
			lv_obj_set_width(g_kip_onay, KART_W);
			lv_obj_set_width(g_kip_onay_alt, KART_W - 64);
			lv_obj_set_size(g_kip_ok, 436, 80); lv_obj_set_pos(g_kip_ok, 32, 150);
			lv_obj_set_size(g_kip_vaz, 436, 80); lv_obj_set_pos(g_kip_vaz, 500, 150);
			lv_obj_set_width(g_kip_not, KART_W);
			if (g_fcp_kart) {
				lv_obj_set_x(g_fcp_kart, KENAR);
				lv_obj_set_size(g_fcp_kart, KART_W, 330);
				lv_obj_set_width(g_fcp_durum, KART_W - 64);
				lv_obj_set_width(g_fcp_canli, KART_W - 64);
			}
		} else {
			int gap = 28, colw = (cw - gap) / 2;
			int x0 = lx, x1 = lx + colw + gap;
			lv_obj_align(g_pg_yuzde, LV_ALIGN_TOP_LEFT, x0 + 20, top_y);
			lv_obj_align(g_pg_durum, LV_ALIGN_TOP_LEFT, x0 + 26, top_y + 132);
			for (i = 0; i < 2; i++) {
				int hw = (colw - 20) / 2;
				lv_obj_set_pos(g_pil_kart_ust[i], x0 + i * (hw + 20), top_y + 210);
				lv_obj_set_size(g_pil_kart_ust[i], hw, 144);
			}
			lv_obj_set_pos(g_pil_kart_alt, x0, top_y + 374);
			lv_obj_set_size(g_pil_kart_alt, colw, 340);
			lv_obj_set_pos(g_pg_ipucu, x0, top_y + 730);
			lv_obj_set_width(g_pg_ipucu, colw);
			lv_obj_set_pos(g_kip_blok, x1, top_y + 10);
			lv_obj_set_width(g_kip_blok, colw);
			{
				int kw = (colw - 20) / 2;
				for (i = 0; i < 2; i++) {
					lv_obj_set_size(g_kseg[i], kw, 166);
					lv_obj_set_pos(g_kseg[i], i * (kw + 20), 68);
				}
				lv_obj_set_width(g_kip_onay, colw);
				lv_obj_set_width(g_kip_onay_alt, colw - 64);
				int bw = (colw - 84) / 2;
				lv_obj_set_size(g_kip_ok, bw, 78); lv_obj_set_pos(g_kip_ok, 28, 152);
				lv_obj_set_size(g_kip_vaz, bw, 78); lv_obj_set_pos(g_kip_vaz, 56 + bw, 152);
				lv_obj_set_width(g_kip_not, colw);
				if (g_fcp_kart) {
					lv_obj_set_x(g_fcp_kart, x1);
					lv_obj_set_size(g_fcp_kart, colw, 330);
					lv_obj_set_width(g_fcp_durum, colw - 64);
					lv_obj_set_width(g_fcp_canli, colw - 64);
				}
			}
		}
		pil_fcp_konumla();
		return;
	}

	if (pg == g_pg_wtara) {
		int w = cw;
		lv_obj_set_pos(g_wt_ust_kart, lx, top_y);
		lv_obj_set_size(g_wt_ust_kart, w, 96);
		lv_obj_set_width(g_wt_bilgi, w - 440);
		if (g_wt_guv_btn) lv_obj_set_pos(g_wt_guv_btn, w - 404, 12);
		lv_obj_set_pos(g_wt_yen_btn, w - 192, 12);
		for (i = 0; i < WTARA_MAX; i++) {
			if (!g_yon) {
				lv_obj_set_pos(g_wt_kart[i], KENAR, 252 + i * 196);
				lv_obj_set_size(g_wt_kart[i], KART_W, 176);
				lv_obj_set_width(g_wt_ssid[i], 640);
			} else {
				int colw = (w - 24) / 2;
				int col = i % 2, row = i / 2;
				lv_obj_set_pos(g_wt_kart[i], lx + col * (colw + 24), top_y + 114 + row * 158);
				lv_obj_set_size(g_wt_kart[i], colw, 142);
				lv_obj_set_width(g_wt_ssid[i], colw - 284);
			}
		}
		return;
	}

	if (pg == g_pg_bt) {
		int w = cw;
		lv_obj_set_pos(g_bt_k0, lx, top_y);
		lv_obj_set_size(g_bt_k0, w, 196);
		lv_obj_set_width(g_bt_alt, w - 280);
		lv_obj_set_pos(g_bt_ac_btn, w - 220, 50);
		lv_obj_set_pos(g_bt_k1, lx, top_y + 216);
		lv_obj_set_size(g_bt_k1, w, 112);
		lv_obj_set_pos(g_bt_tara_btn, w - 220, 14);
		for (i = 0; i < BT_CIHAZ_MAX; i++) {
			if (!g_yon) {
				lv_obj_set_pos(g_bt_kart[i], KENAR, 520 + i * 116);
				lv_obj_set_size(g_bt_kart[i], KART_W, 100);
				lv_obj_set_width(g_bt_kart_et[i], KART_W - 72);
			} else {
				int colw = (w - 24) / 2;
				lv_obj_set_pos(g_bt_kart[i], lx + (i % 2) * (colw + 24), top_y + 348 + (i / 2) * 108);
				lv_obj_set_size(g_bt_kart[i], colw, 92);
				lv_obj_set_width(g_bt_kart_et[i], colw - 64);
			}
		}
		lv_obj_set_pos(g_bt_bos, lx + 16, top_y + 360);
		return;
	}

	if (pg == g_pg_wssh) {
		int w = cw;
		lv_obj_set_pos(g_wssh_k0, lx, top_y);
		lv_obj_set_size(g_wssh_k0, w, 196);
		lv_obj_set_width(g_wssh_alt, w - 280);
		lv_obj_set_pos(g_wssh_btn, w - 220, 44);
		lv_obj_set_pos(g_wssh_k1, lx, top_y + 216);
		lv_obj_set_size(g_wssh_k1, w, 124);
		lv_obj_set_pos(g_wssh_liste_bas, lx, top_y + 360);
		for (i = 0; i < WSSH_MAX; i++) {
			lv_obj_set_pos(g_wssh_kart[i], lx, top_y + 420 + i * 164);
			lv_obj_set_size(g_wssh_kart[i], w, 148);
			lv_obj_set_width(g_wssh_ad[i], w - 280);
			lv_obj_set_width(g_wssh_fp[i], w - 280);
			lv_obj_set_pos(g_wssh_sil[i], w - 224, 28);
		}
		return;
	}

	if (pg == g_pg_host) {
		if (!g_yon) {
			lv_obj_set_pos(g_tp_kart[0], KENAR, 140); lv_obj_set_size(g_tp_kart[0], KART_W, 380);
			lv_obj_set_width(g_tp_ozet, KART_W - 72);
			lv_obj_set_pos(g_tp_kart[1], KENAR, 552); lv_obj_set_size(g_tp_kart[1], KART_W, 280);
			lv_obj_set_width(g_tp_kes, KART_W - 72);
			lv_obj_set_pos(g_tp_sysrq_ac, KENAR, 880); lv_obj_set_size(g_tp_sysrq_ac, KART_W, 120);
			lv_obj_set_pos(g_tp_onay, KENAR, 880); lv_obj_set_size(g_tp_onay, KART_W, 340);
		} else {
			int colw = (cw - 28) / 2;
			lv_obj_set_pos(g_tp_kart[0], lx, top_y); lv_obj_set_size(g_tp_kart[0], colw, 420);
			lv_obj_set_width(g_tp_ozet, colw - 72);
			lv_obj_set_pos(g_tp_kart[1], lx + colw + 28, top_y); lv_obj_set_size(g_tp_kart[1], colw, 420);
			lv_obj_set_width(g_tp_kes, colw - 72);
			lv_obj_set_pos(g_tp_sysrq_ac, lx, top_y + 448); lv_obj_set_size(g_tp_sysrq_ac, cw, 116);
			lv_obj_set_pos(g_tp_onay, lx, top_y + 448); lv_obj_set_size(g_tp_onay, cw, 340);
			lv_obj_set_width(g_tp_tut, cw - 64);
			lv_obj_set_width(g_tp_bar, cw - 64);
			lv_obj_set_width(g_tp_vaz, cw - 64);
		}
		return;
	}

	if (pg == g_pg_usb) {
		if (!g_yon) {
			lv_obj_set_pos(g_usb_kart_lst, KENAR, 140); lv_obj_set_size(g_usb_kart_lst, KART_W, 508);
			for (i = 0; i < USB_IMAJ_MAX; i++) { lv_obj_set_width(g_ub_sat[i], KART_W - 48); lv_obj_set_width(g_ub_sat_ad[i], 600); }
			lv_obj_set_pos(g_usb_kart_sw, KENAR, 680); lv_obj_set_size(g_usb_kart_sw, KART_W, 120);
			lv_obj_set_pos(g_usb_sw_not, KENAR, 820); lv_obj_set_width(g_usb_sw_not, KART_W);
			lv_obj_set_pos(g_usb_kart_dur, KENAR, 930); lv_obj_set_size(g_usb_kart_dur, KART_W, 150);
			lv_obj_set_width(g_ub_durum, KART_W - 80);
			lv_obj_set_pos(g_ub_dugme, KENAR, 1110); lv_obj_set_size(g_ub_dugme, KART_W, 130);
			lv_obj_set_pos(g_ub_onay, KENAR, 1110); lv_obj_set_size(g_ub_onay, KART_W, 340);
			lv_obj_set_pos(g_usb_kart_th, KENAR, 1480); lv_obj_set_size(g_usb_kart_th, KART_W, 470);
			lv_obj_set_width(g_ub_th_ozet, KART_W - 72);
			if (g_usb_kart_kip) {
				int bw = (KART_W - 88) / 2;
				lv_obj_set_pos(g_usb_kart_kip, KENAR, 1974); lv_obj_set_size(g_usb_kart_kip, KART_W, 240);
				lv_obj_set_width(g_usb_kip_dur, KART_W - 72);
				lv_obj_set_size(g_usb_kip_btn[0], bw, 80); lv_obj_set_pos(g_usb_kip_btn[0], 36, 132);
				lv_obj_set_size(g_usb_kip_btn[1], bw, 80); lv_obj_set_pos(g_usb_kip_btn[1], 52 + bw, 132);
			}
		} else {
			int colw = (cw - 28) / 2;
			int x0 = lx, x1 = lx + colw + 28;
			lv_obj_set_pos(g_usb_kart_lst, x0, top_y); lv_obj_set_size(g_usb_kart_lst, colw, 480);
			for (i = 0; i < USB_IMAJ_MAX; i++) { lv_obj_set_width(g_ub_sat[i], colw - 48); lv_obj_set_width(g_ub_sat_ad[i], colw - 260); }
			lv_obj_set_pos(g_usb_kart_sw, x0, top_y + 500); lv_obj_set_size(g_usb_kart_sw, colw, 112);
			lv_obj_set_pos(g_usb_sw_not, x0, top_y + 626); lv_obj_set_width(g_usb_sw_not, colw);
			lv_obj_set_pos(g_usb_kart_dur, x1, top_y); lv_obj_set_size(g_usb_kart_dur, colw, 136);
			lv_obj_set_width(g_ub_durum, colw - 80);
			lv_obj_set_pos(g_ub_dugme, x1, top_y + 156); lv_obj_set_size(g_ub_dugme, colw, 116);
			lv_obj_set_pos(g_ub_onay, x1, top_y + 156); lv_obj_set_size(g_ub_onay, colw, 300);
			lv_obj_set_width(g_ub_onay_alt, colw - 64);
			{
				int bw = (colw - 84) / 2;
				lv_obj_set_size(g_ub_ok, bw, 76); lv_obj_set_pos(g_ub_ok, 28, 204);
				lv_obj_set_size(g_ub_vaz, bw, 76); lv_obj_set_pos(g_ub_vaz, 56 + bw, 204);
			}
			lv_obj_set_pos(g_usb_kart_th, x1, top_y + 292); lv_obj_set_size(g_usb_kart_th, colw, 420);
			lv_obj_set_width(g_ub_th_ozet, colw - 72);
			if (g_usb_kart_kip) {
				int bw = (colw - 88) / 2;
				lv_obj_set_pos(g_usb_kart_kip, x0, top_y + 724); lv_obj_set_size(g_usb_kart_kip, colw, 224);
				lv_obj_set_width(g_usb_kip_dur, colw - 72);
				lv_obj_set_size(g_usb_kip_btn[0], bw, 74); lv_obj_set_pos(g_usb_kip_btn[0], 36, 126);
				lv_obj_set_size(g_usb_kip_btn[1], bw, 74); lv_obj_set_pos(g_usb_kip_btn[1], 52 + bw, 126);
			}
		}
		return;
	}

	if (pg == g_pg_sis) {
		int w = cw;
		lv_obj_set_pos(g_sis_kart_ana, lx, top_y);
		lv_obj_set_width(g_sis_kart_ana, w);
		for (i = 0; i < SIS_N; i++)
			lv_obj_set_width(g_sis_v[i], w - 80);
		lv_obj_set_pos(g_sis_uy, lx, top_y + SIS_N * 112 + 64);
		lv_obj_set_width(g_sis_uy, w);
		lv_obj_set_width(g_sis_uy_ust, w - 80);
		lv_obj_set_width(g_sis_uy_alt, w - 80);
		return;
	}

	if (pg == g_pg_makro) {
		for (i = 0; i < g_sayfa_say; i++)
			if (g_sayfalar[i] == g_pg_makro && g_sayfa_bas[i])
				lv_obj_set_width(g_sayfa_bas[i], g_yon ? 256 : 780);
		if (!g_yon) {
			int dcw = (KART_W - 44) / 3, dch = 300;
			lv_obj_remove_flag(g_mk_sw_kart, LV_OBJ_FLAG_HIDDEN);
			lv_obj_set_pos(g_mk_usb_d, KENAR, 290);
			lv_obj_set_size(g_mk_usb_d, (KART_W - 24) / 2, 114);
			lv_obj_remove_flag(g_mk_usb_d, LV_OBJ_FLAG_HIDDEN);
			lv_obj_remove_flag(g_mk_pad_d, LV_OBJ_FLAG_HIDDEN);
			lv_obj_remove_flag(g_mk_durum, LV_OBJ_FLAG_HIDDEN);
			for (i = 0; i < 2; i++) lv_obj_add_flag(g_mk_sek_btn[i], LV_OBJ_FLAG_HIDDEN);
			lv_obj_add_flag(g_mk_hedef_et, LV_OBJ_FLAG_HIDDEN);
			lv_obj_add_flag(g_mk_sw_y_et, LV_OBJ_FLAG_HIDDEN);
			lv_obj_add_flag(g_mk_sw_y, LV_OBJ_FLAG_HIDDEN);
			lv_obj_add_flag(g_mk_pad_kap, LV_OBJ_FLAG_HIDDEN);
			for (i = 0; i < MAKRO_SAYFA_BOY; i++) {
				int col = i % 3, row = i / 3;
				lv_obj_set_size(g_mk_btn[i], dcw, dch);
				lv_obj_set_pos(g_mk_btn[i], KENAR + col * (dcw + 22), 482 + row * (dch + 24));
				lv_obj_set_width(g_mk_btn_ad[i], dcw - 28);
				lv_obj_set_width(g_mk_btn_alt[i], dcw - 28);
			}
		} else {
			/* G164-C: Yatay Makro (ust satir sekmeler + hedef + anahtar; 6x2 buyuk dugme izgarasi) */
			int ycw = 350, ych = 330;
			lv_obj_add_flag(g_mk_sw_kart, LV_OBJ_FLAG_HIDDEN);
			lv_obj_add_flag(g_mk_pad_d, LV_OBJ_FLAG_HIDDEN);
			lv_obj_add_flag(g_mk_durum, LV_OBJ_FLAG_HIDDEN);
			lv_obj_set_pos(g_mk_usb_d, KENAR, 846);
			lv_obj_set_size(g_mk_usb_d, 360, 72);
			lv_obj_remove_flag(g_mk_usb_d, LV_OBJ_FLAG_HIDDEN);
			for (i = 0; i < 2; i++) lv_obj_remove_flag(g_mk_sek_btn[i], LV_OBJ_FLAG_HIDDEN);
			lv_obj_remove_flag(g_mk_hedef_et, LV_OBJ_FLAG_HIDDEN);
			lv_obj_remove_flag(g_mk_sw_y_et, LV_OBJ_FLAG_HIDDEN);
			lv_obj_remove_flag(g_mk_sw_y, LV_OBJ_FLAG_HIDDEN);
			for (i = 0; i < MAKRO_SAYFA_BOY; i++) {
				int col = i % 6, row = i / 6;
				lv_obj_set_size(g_mk_btn[i], ycw, ych);
				lv_obj_set_pos(g_mk_btn[i], KENAR + col * (ycw + 20), 132 + row * (ych + 22));
				lv_obj_set_width(g_mk_btn_ad[i], ycw - 24);
				lv_obj_set_width(g_mk_btn_alt[i], ycw - 24);
			}
		}
		makro_ui();
		return;
	}
}

static void yon_duzen_uygula(void)
{
	int LW = g_yon ? 2312 : 1080;
	int LH = g_yon ? 1080 : 2312;
	int i;

	if (!g_disp || !g_scr)
		return;
	lv_display_set_resolution(g_disp, LW, LH);
	if (!g_pasif && !g_dis_ekran)
		fb_siyah();

	/* Ust cubuk (x=56..LW-56, centik ve koselerden >= 48 px uzak) */
	if (g_ust) {
		lv_obj_set_size(g_ust, LW, UST_H);
		if (g_pil_alan)
			lv_obj_set_pos(g_pil_alan, LW - 420, 0);
	}

	/* G164-B: Ana sayfa — dikey degismez; yatay sol x=56..700 + sag 3x2 kart izgarasi x=760..2256 */
	if (!g_yon) {
		lv_obj_set_pos(g_baslik, KENAR, 140);
		lv_obj_set_pos(g_tarih, KENAR + 4, 296);
		lv_obj_set_pos(g_bil, KENAR, BIL_Y);
		lv_obj_set_width(g_bil, KART_W);
		lv_obj_set_pos(g_serit, KENAR, 2312 - KENAR - 84 - 20);
		lv_obj_set_width(g_serit, KART_W);
		for (i = 0; i < 8; i++) {
			lv_obj_set_size(g_kart[i].k, KART_W, 186);
			lv_obj_set_pos(g_kart[i].k, KENAR, BIL_Y + BIL_H + 16 + i * 202);
			lv_obj_align(g_kart[i].chip, LV_ALIGN_LEFT_MID, 40, 0);
			lv_obj_align(g_kart[i].baslik, LV_ALIGN_TOP_LEFT, 200, 30);
			lv_obj_set_style_text_font(g_kart[i].baslik, f_k46, 0);
			lv_obj_set_style_text_align(g_kart[i].baslik, LV_TEXT_ALIGN_LEFT, 0);
			lv_label_set_long_mode(g_kart[i].baslik, LV_LABEL_LONG_CLIP);
			lv_obj_set_width(g_kart[i].baslik, LV_SIZE_CONTENT);
			lv_obj_align(g_kart[i].alt, LV_ALIGN_TOP_LEFT, 200, 102);
			lv_obj_set_style_text_font(g_kart[i].alt, f_32, 0);
			lv_obj_set_style_text_align(g_kart[i].alt, LV_TEXT_ALIGN_LEFT, 0);
			lv_label_set_long_mode(g_kart[i].alt, LV_LABEL_LONG_CLIP);
			lv_obj_set_width(g_kart[i].alt, LV_SIZE_CONTENT);
			lv_obj_remove_flag(g_kart[i].ok, LV_OBJ_FLAG_HIDDEN);
			if (g_kart[i].pill) lv_obj_align(g_kart[i].pill, LV_ALIGN_TOP_RIGHT, -96, 20);
		}
		/* Dikey Ayarlar geri yukle */
		if (g_ay_sol_kap) lv_obj_add_flag(g_ay_sol_kap, LV_OBJ_FLAG_HIDDEN);
		if (g_ay_ekran_kap) lv_obj_add_flag(g_ay_ekran_kap, LV_OBJ_FLAG_HIDDEN);
		for (i = 0; i < 7; i++)
			if (g_ay_dikey_kart[i]) lv_obj_remove_flag(g_ay_dikey_kart[i], LV_OBJ_FLAG_HIDDEN);
		if (g_ay_ekran_kart) {
			lv_obj_set_parent(g_ay_ekran_kart, g_pg_ayar);
			lv_obj_set_pos(g_ay_ekran_kart, KENAR, 310);
			lv_obj_set_size(g_ay_ekran_kart, KART_W, 1050);
			lv_obj_set_width(g_slider2, KART_W - 100);
			for (i = 0; i < 2; i++) { lv_obj_set_size(g_seg2[i], 420, 100); lv_obj_set_pos(g_seg2[i], 40 + i * 468, 308); }
			for (i = 0; i < 2; i++) { lv_obj_set_size(g_kl_pd[i], 420, 90); lv_obj_set_pos(g_kl_pd[i], 40 + i * 468, 610); }
			yon_dugme_diz(g_yseg2, 40, 788, KART_W - 80, 92, 16);
			for (i = 0; i < 3; i++) {
				if (!g_tit_seg[i]) continue;
				lv_obj_set_size(g_tit_seg[i], 284, 84);
				lv_obj_set_pos(g_tit_seg[i], 40 + i * 300, 948);
			}
		}
	} else {
		lv_obj_set_pos(g_baslik, KENAR, 118);
		lv_obj_set_pos(g_tarih, KENAR + 4, 258);
		lv_obj_set_pos(g_bil, KENAR, 784);
		lv_obj_set_width(g_bil, 644);
		for (i = 0; i < 8; i++) {
			int col = i % 4, row = i / 4;
			lv_obj_set_size(g_kart[i].k, 356, 412);
			lv_obj_set_pos(g_kart[i].k, 760 + col * 380, 140 + row * 440);
			lv_obj_align(g_kart[i].chip, LV_ALIGN_TOP_MID, 0, 72);
			lv_obj_set_style_text_font(g_kart[i].baslik, f_k30, 0);
			lv_obj_set_style_text_align(g_kart[i].baslik, LV_TEXT_ALIGN_CENTER, 0);
			lv_label_set_long_mode(g_kart[i].baslik, LV_LABEL_LONG_DOT);
			lv_obj_set_width(g_kart[i].baslik, 324);
			lv_obj_align(g_kart[i].baslik, LV_ALIGN_TOP_MID, 0, 212);
			lv_obj_set_style_text_font(g_kart[i].alt, f_26, 0);
			lv_obj_set_style_text_align(g_kart[i].alt, LV_TEXT_ALIGN_CENTER, 0);
			lv_label_set_long_mode(g_kart[i].alt, LV_LABEL_LONG_DOT);
			lv_obj_set_width(g_kart[i].alt, 324);
			lv_obj_align(g_kart[i].alt, LV_ALIGN_TOP_MID, 0, 276);
			lv_obj_add_flag(g_kart[i].ok, LV_OBJ_FLAG_HIDDEN);
			if (g_kart[i].pill) lv_obj_align(g_kart[i].pill, LV_ALIGN_TOP_RIGHT, -16, 14);
		}
		/* Yatay iki bolmeli Ayarlar: dikey kartlari gizle, ekran kartini sag bolmeye tasi */
		for (i = 0; i < 7; i++)
			if (g_ay_dikey_kart[i]) lv_obj_add_flag(g_ay_dikey_kart[i], LV_OBJ_FLAG_HIDDEN);
		if (g_ay_ekran_kart && g_ay_ekran_kap)
			lv_obj_set_parent(g_ay_ekran_kart, g_ay_ekran_kap);
		if (g_ay_sol_kap) lv_obj_remove_flag(g_ay_sol_kap, LV_OBJ_FLAG_HIDDEN);
	}
	ana_goster(g_sayfa == 0);

	/* Tum alt sayfalarin boyut/yerlesimi */
	for (i = 0; i < g_sayfa_say; i++) {
		if (!g_sayfalar[i]) continue;
		alt_sayfa_yerlestir(g_sayfalar[i], 0);
	}
	if (g_yon && g_pg_ayar)
		lv_obj_set_width(g_pg_ayar, 780);
	if (g_yon && g_sayfa == 1)
		ayar_bolum_sec(g_ay_bolum);
	arac_duzen_uygula();

	/* Ekran klavyesi (iki yonde tam genislik) */
	wtara_klv_duzen_uygula();

	/* G164-E: Hizli acilir panel — dikey tek sutun, yatay 2 sutun (sol parlaklik+tema, sag yon+Wi-Fi+BT) */
	if (g_panel) {
		int32_t ph = panel_yuk();
		lv_obj_set_size(g_panel, LW, ph);
		if (!g_surukle_acik)
			panel_y_ayarla(-ph);
		if (!g_yon) {
			lv_obj_set_pos(g_par_et, KENAR, 120);
			lv_obj_align(g_par_yuzde, LV_ALIGN_TOP_RIGHT, -KENAR, 120);
			lv_obj_set_width(g_slider, KART_W - 40);
			lv_obj_align(g_slider, LV_ALIGN_TOP_MID, 0, 212);
			lv_obj_set_pos(g_tema_et, KENAR, 290);
			for (i = 0; i < 2; i++) {
				lv_obj_set_size(g_seg[i], (KART_W - 32) / 2, 92);
				lv_obj_set_pos(g_seg[i], KENAR + i * ((KART_W - 32) / 2 + 32), 354);
			}
			lv_obj_set_pos(g_yon_et, KENAR, 476);
			yon_dugme_diz(g_yseg, KENAR, 540, KART_W, 92, 16);
			lv_obj_set_pos(g_wifi_et, KENAR, 668);
			if (g_bt_btn) { lv_obj_set_size(g_bt_btn, 440, 88); lv_obj_set_pos(g_bt_btn, KENAR + 528, 648); }
		} else {
			/* Sol sutun: x=56..1116 (w=1060), Sag sutun: x=1196..2256 (w=1060) */
			lv_obj_set_pos(g_par_et, KENAR, 96);
			lv_obj_align(g_par_yuzde, LV_ALIGN_TOP_LEFT, 980, 96);
			lv_obj_set_width(g_slider, 1020);
			lv_obj_align(g_slider, LV_ALIGN_TOP_LEFT, KENAR + 20, 174);
			lv_obj_set_pos(g_tema_et, KENAR, 260);
			for (i = 0; i < 2; i++) {
				lv_obj_set_size(g_seg[i], 512, 92);
				lv_obj_set_pos(g_seg[i], KENAR + i * 548, 322);
			}
			lv_obj_set_pos(g_yon_et, 1196, 96);
			yon_dugme_diz(g_yseg, 1196, 158, 1060, 92, 16);
			lv_obj_set_pos(g_wifi_et, 1196, 286);
			lv_obj_set_width(g_wifi_et, 1040);
			if (g_bt_btn) { lv_obj_set_size(g_bt_btn, 520, 88); lv_obj_set_pos(g_bt_btn, 1196, 344); }
		}
		lv_obj_align(g_tut, LV_ALIGN_BOTTOM_MID, 0, -24);
	}

	/* Toast */
	if (g_toast) {
		lv_obj_set_size(g_toast, 840, 110);
		lv_obj_align(g_toast, LV_ALIGN_BOTTOM_MID, 0, -40);
	}

	/* G164-E: Kilit ekrani — yatay PIN'de solda saat+tarih, sagda PIN tuslari */
	if (g_klt) {
		static const int dizi[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 0, 11 };
		lv_obj_set_size(g_klt, LW, LH);
		lv_obj_set_size(g_kl_yuz, LW, LH);
		lv_obj_set_size(g_kl_pad, LW, LH);
		if (!g_yon) {
			lv_obj_add_flag(g_kl_p_saat, LV_OBJ_FLAG_HIDDEN);
			lv_obj_add_flag(g_kl_p_tarih, LV_OBJ_FLAG_HIDDEN);
			lv_obj_align(g_kl_saat, LV_ALIGN_TOP_MID, 0, 640);
			lv_obj_align(g_kl_tarih, LV_ALIGN_TOP_MID, 0, 800);
			lv_obj_align(g_kl_ipucu, LV_ALIGN_TOP_MID, 0, 1900);
			lv_obj_align(g_kl_baslik, LV_ALIGN_TOP_MID, 0, 250);
			lv_obj_set_width(g_kl_mesaj, KART_W);
			lv_obj_align(g_kl_mesaj, LV_ALIGN_TOP_MID, 0, 370);
			lv_obj_set_width(g_kl_yildiz, KART_W);
			lv_obj_align(g_kl_yildiz, LV_ALIGN_TOP_MID, 0, 480);
			for (i = 0; i < 12; i++) {
				int t = dizi[i];
				lv_obj_set_size(g_kl_tus[t], 296, 170);
				lv_obj_set_pos(g_kl_tus[t], KENAR + (i % 3) * 336, 640 + (i / 3) * 200);
			}
			lv_obj_set_size(g_kl_tus[12], KART_W, 110);
			lv_obj_set_pos(g_kl_tus[12], KENAR, 1500);
		} else {
			lv_obj_remove_flag(g_kl_p_saat, LV_OBJ_FLAG_HIDDEN);
			lv_obj_remove_flag(g_kl_p_tarih, LV_OBJ_FLAG_HIDDEN);
			lv_obj_align(g_kl_saat, LV_ALIGN_TOP_MID, 0, 240);
			lv_obj_align(g_kl_tarih, LV_ALIGN_TOP_MID, 0, 400);
			lv_obj_align(g_kl_ipucu, LV_ALIGN_TOP_MID, 0, 880);
			lv_obj_align(g_kl_p_saat, LV_ALIGN_TOP_LEFT, 96, 110);
			lv_obj_align(g_kl_p_tarih, LV_ALIGN_TOP_LEFT, 102, 250);
			lv_obj_align(g_kl_baslik, LV_ALIGN_TOP_LEFT, 96, 360);
			lv_obj_set_width(g_kl_mesaj, 920);
			lv_obj_set_style_text_align(g_kl_mesaj, LV_TEXT_ALIGN_LEFT, 0);
			lv_obj_align(g_kl_mesaj, LV_ALIGN_TOP_LEFT, 96, 460);
			lv_obj_set_width(g_kl_yildiz, 920);
			lv_obj_set_style_text_align(g_kl_yildiz, LV_TEXT_ALIGN_LEFT, 0);
			lv_obj_align(g_kl_yildiz, LV_ALIGN_TOP_LEFT, 96, 540);
			for (i = 0; i < 12; i++) {
				int t = dizi[i];
				lv_obj_set_size(g_kl_tus[t], 332, 180);
				lv_obj_set_pos(g_kl_tus[t], 1160 + (i % 3) * 356, 130 + (i / 3) * 206);
			}
			lv_obj_set_size(g_kl_tus[12], 760, 104);
			lv_obj_set_pos(g_kl_tus[12], 96, 740);
		}
	}

	yon_boya();
	ayar_yatay_boya();
	lv_obj_invalidate(g_scr);
	lv_obj_invalidate(lv_layer_top());
}

static void yon_sec_cb(lv_event_t *e)
{
	static const char *const tr[3] = { "Dikey", "Yatay (kablo solda)", "Yatay (kablo sağda)" };
	int y = (int)(intptr_t)lv_event_get_user_data(e);
	char m[64];

	if (!tap_ok() || y < 0 || y > 3)
		return;
	if (y == YON_OTO) {
		if (!g_accel_var)
			return;
		if (!g_yon_oto) {
			g_yon_oto = 1;
			yon_oto_yaz(1);
			accel_senkron();
			yon_boya();
			toast_goster("Ekran yönü: Otomatik");
		}
		return;
	}
	if (!g_yon_oto && y == g_yon)
		return;
	g_yon_oto = 0;
	yon_oto_yaz(0);
	accel_senkron();
	g_yon = y;
	(void)yon_yaz_dosya(y);
	yon_duzen_uygula();
	snprintf(m, sizeof(m), "Ekran yönü: %s (kilitli)", tr[y]);
	toast_goster(m);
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
	g.host_kesinti = g_host.var && g_host.kesinti;
	g.host_yas_sn = g_host.yas_sn;
	g.wifi_yok = !g_w.bagli;
	g.gecit_yok = (g_gsn == 0 && g_w.bagli) ? gecit_yok_oku() : 0;
	g.sdio_dustu = g_w.sdio.var && g_w.sdio.dustu;
	snprintf(g.sdio_neden, sizeof(g.sdio_neden), "%s", g_w.sdio.neden);
	g.tx_engel = g_w.sdio.tx_engel;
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
	if (tur == BIL_KESINTI && g_bil_tur != BIL_KESINTI)
		titresim_pil_uclu();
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
	for (i = 0; i < 8; i++) {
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
	if (g_usb_kart_kip) {
		lv_obj_set_style_bg_color(g_usb_kart_kip, lv_color_hex(t->panel), 0);
		lv_obj_set_style_border_width(g_usb_kart_kip, 2, 0);
		lv_obj_set_style_border_color(g_usb_kart_kip, lv_color_hex(t->panel_kenar), 0);
		yazi_renk(g_usb_kip_dur, t->sayfa_alt);
		for (i = 0; i < 2; i++) {
			lv_obj_set_style_bg_color(g_usb_kip_btn[i], lv_color_hex(t->panel), 0);
			lv_obj_set_style_border_width(g_usb_kip_btn[i], 2, 0);
			lv_obj_set_style_border_color(g_usb_kip_btn[i], lv_color_hex(t->panel_kenar), 0);
			yazi_renk(g_usb_kip_et[i], t->sayfa_metin);
		}
	}
	usb_kart_boya();
	makro_kart_boya();
	host_kart_boya();
	modem_boya();
	pc_boya();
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
	yon_boya();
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
		if (g_p.var) {
			static int s_onceki_gsn = -1;
			if (s_onceki_gsn >= 1 && g_gsn == 0)
				titresim_pil_uclu();
			s_onceki_gsn = g_gsn;
			guc_olay_isle(&g_guc, g_gsn, up_ilk, time(NULL));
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
	/* G164-B/D: Yatay ana sayfa 4 durum kutusu + Ayarlar sol liste kisa degerleri */
	if (g_ana_dur_v[0]) {
		char s0[48], s1[48], s2[32], s3[48];
		if (g_p.var)
			snprintf(s0, sizeof(s0), "%%%d · %s", g_p.yuzde,
				 g_gsn == 2 ? "Şarj" : (g_gsn == 1 ? "Harici" : "Pilde"));
		else
			snprintf(s0, sizeof(s0), "—");
		if (g_w.bagli && g_w.dbm_var)
			snprintf(s1, sizeof(s1), "Bağlı · −%d dBm", -g_w.dbm);
		else
			snprintf(s1, sizeof(s1), "%s", g_w.bagli ? "Bağlı" : "Yok");
		if (c > -1000)
			snprintf(s2, sizeof(s2), "%d °C", c);
		else
			snprintf(s2, sizeof(s2), "—");
		snprintf(s3, sizeof(s3), "%s", u);
		yazi_if(g_ana_dur_v[0], s0);
		yazi_if(g_ana_dur_v[1], s1);
		yazi_if(g_ana_dur_v[2], s2);
		yazi_if(g_ana_dur_v[3], s3);
		if (g_ay_sat_v[0]) {
			yazi_if(g_ay_sat_v[0], s0);
			yazi_if(g_ay_sat_v[1], (g_yon_oto && g_accel_var) ? "Otomatik" : (g_yon == YON_YATAY_SOL ? "Yatay sol" : (g_yon == YON_YATAY_SAG ? "Yatay sağ" : "Dikey")));
			yazi_if(g_ay_sat_v[2], g_w.bagli ? "Bağlı" : "Kapalı");
			yazi_if(g_ay_sat_v[3], g_bt.etkin ? "Açık" : "Kapalı");
			yazi_if(g_ay_sat_v[4], !g_wdisp.etkin ? "Kapalı" : ((!strcmp(g_wdisp.durum, "akis") || !strcmp(g_wdisp.durum, "arkaplan")) ? "Bağlı" : "Dinliyor"));
			yazi_if(g_ay_sat_v[5], g_wssh.acik ? "Açık" : "Kapalı");
			yazi_if(g_ay_sat_v[6], g_host.var ? (g_host.kesinti ? "Kesinti" : "Canlı") : "Bekliyor");
			yazi_if(g_ay_sat_v[7], g_ud.msc ? "Açık" : (g_ud.hid ? "HID" : "Kapalı"));
			yazi_if(g_ay_sat_v[8], s2);
		}
	}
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
static int g_fb_uyari;	/* karanlikta fb'ye baska birinin yazdigi: gunluge en cok 5 kez */

static int g_son_ask;	/* G149 C: karanlikta drm_askida() seyrek yoklama onbellegi */

static int g_inv_kapali;

static void inv_ayarla(int acik)
{
	int kapat = !acik;

	if (!g_disp || kapat == g_inv_kapali)
		return;
	g_inv_kapali = kapat;
	lv_display_enable_invalidation(g_disp, acik ? true : false);
}

static void tik_cb(lv_timer_t *t)
{
	time_t zt = time(NULL);
	char saat[16], tarih[64];
	int bl = parlak_oku(), dis = dis_ekran_aktif();
	int seyrek = (g_tur % (10000 / TIK_PASIF_MS) == 0);
	/* G149 C: bl==0 iken zaten pasif; kirin710-drm/durum (i2c3) okumasi karanlikta 10 sn'de bir yapilir */
	int ask = (bl > 0 || !g_pasif || seyrek) ? (g_son_ask = drm_askida()) : g_son_ask;
	int pasif = ask || bl == 0;
	long up = uptime_sn();
	int dk;

	(void)t;
	if (dis != g_dis_ekran) {
		g_dis_ekran = dis;
		inv_ayarla(!pasif && !g_dis_ekran);
		if (dis) {
			lv_timer_set_period(g_tik_t, TIK_DIS_MS);
			fprintf(stderr, "kk-kabuk: ekran dis goruntu alicisina devredildi\n");
		} else if (!pasif) {
			lv_timer_set_period(g_tik_t, TIK_AKTIF_MS);
			konsol_denetle();
			lv_obj_invalidate(lv_screen_active());
			lv_obj_invalidate(lv_layer_top());
			lv_refr_now(g_disp);
			g_dk = -1;
			g_son_sensor = 0;
			g_ub_son_ms = 0;
			fprintf(stderr, "kk-kabuk: ekran geri alindi\n");
		} else {
			lv_timer_set_period(g_tik_t, TIK_PASIF_MS);
		}
	}
	if (pasif != g_pasif) {
		g_pasif = pasif;
		accel_senkron();
		inv_ayarla(!pasif && !g_dis_ekran);
		lv_timer_set_period(g_tik_t, pasif ? TIK_PASIF_MS : TIK_AKTIF_MS);
		if (pasif) {	/* karardi: fb siyah (eski kare / konsol yazisi uyanista gorunmesin), kilit kurulur */
			konsol_denetle();
			kilit_kilitle();
			if (!g_dis_ekran)
				fb_siyah();
			g_fb_uyari = 0;
		} else if (!g_dis_ekran) {	/* uyanis: konsol grafik kipte mi, her seyi yeniden ciz, olcumleri tazele */
			girdi_uyanis_temizle();
			g_sw_oldu = 0;
			if (konsol_denetle() || fb_siyah_degil())
				fprintf(stderr, "kk-kabuk: uyanista fb ya da konsol kirliydi, yeniden cizildi\n");
			lv_obj_invalidate(lv_screen_active());
			lv_obj_invalidate(lv_layer_top());
			lv_refr_now(g_disp);
			g_dk = -1;
			g_son_sensor = 0;
			g_ub_son_ms = 0;
		}
	} else if (pasif && ask == 0 && !g_dis_ekran && g_fb_uyari < 5 && seyrek && (konsol_denetle() || fb_siyah_degil())) {
		/* karanlikta fb'ye ya da konsola baska biri yazdi: tekrar siyaha al, gunluge yaz (tani; 10 sn'de bir) */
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
	bt_toplama();
	usb_onay_zaman(mono_ms());
	if (pasif || g_dis_ekran)
		return;	/* isik kapali / askida / dis ekran aktif: cizim, etiket ve sensor yok */
	/* G174-A: SH5_OK gec gelirse ya da gecici hata olursa 2 sn'de bir yeniden dene */
	if ((g_yon_oto && !g_accel_acik) || (!g_accel_var && g_tur % 5 == 0)) {
		uint32_t sm = mono_ms();
		if (sm - g_accel_son_deneme_ms >= 2000u) {
			g_accel_son_deneme_ms = sm;
			accel_senkron();
		}
	}
	wink_arkaplan_tik();
	usb_tik();
	arac_tik();
	if (g_tp_pin_ok && !g_tp_tutuyor && mono_ms() - g_tp_pin_ms >= 15000u)
		host_sysrq_vazgec();
	if (g_tur % (g_sayfa == 7 ? 2 : 5) == 0) {
		host_oku(&g_host, zt);
		host_ui();
	}
	/* G181-B: Bilgisayarlar 4 sn'de bir yenilenir; ekran kapaliyken buraya hic gelinmez (yoklama durur) */
	if ((g_sayfa == 14 || g_sayfa == 0) && (g_tur % 4 == 0))
		pc_yenile();
	if ((g_sayfa == 8 || (g_yon && g_sayfa == 1 && g_ay_bolum == 2)) && g_wt_tara_ms && mono_ms() - g_wt_tara_ms >= 3500u) {
		g_wt_tara_ms = 0;
		wtara_yenile();
	} else if ((g_sayfa == 8 || (g_yon && g_sayfa == 1 && g_ay_bolum == 2)) && (g_tur % 10 == 0)) {
		wtara_yenile();
	}
	if ((g_sayfa == 9 || (g_yon && g_sayfa == 1 && g_ay_bolum == 5)) && g_wssh_sil_onay >= 0 && mono_ms() - g_wssh_sil_ms >= 8000u) {
		g_wssh_sil_onay = -1;
		wssh_yenile();
	}
	if ((g_sayfa == 10 || (g_yon && g_sayfa == 1 && g_ay_bolum == 4)) && (g_tur % 2 == 0)) {
		wdisp_yenile();
		if (g_wdisp.etkin && (g_tur % 20 == 0)) {
			char wb[64];
			(void)wdisp_komut("yenile", wb, sizeof(wb));
		}
	} else if ((g_sayfa == 0 || g_sayfa == 5) && (g_tur % 4 == 0)) {
		wdisp_yenile();
	}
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
	if (up - g_son_sensor >= (g_sayfa ? SAYFA_ARALIK_SN : (g_panel_y > -panel_yuk() ? 5 : 30))) {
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

		DENE(usb_ad_gecerli("Win-PE_1.2.img") && usb_ad_gecerli("a.img") && usb_ad_gecerli("A.b-c_d.img") && usb_ad_gecerli("kk-teshis.iso"),
		     "usb ad: gecerli (.img ve .iso)");
		DENE(!usb_ad_gecerli("") && !usb_ad_gecerli(".img") && !usb_ad_gecerli(".x.img") && !usb_ad_gecerli("a..img") && !usb_ad_gecerli(".iso"),
		     "usb ad: bos/nokta/..");
		DENE(!usb_ad_gecerli("a/b.img") && !usb_ad_gecerli("../a.img") && !usb_ad_gecerli("a b.img") && !usb_ad_gecerli("a.bin") &&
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
			DENE(n == 2 && l[0].boyut == 2048 && l[1].boyut == 1024 && l[0].cdrom == 0, "usb tara: boyutlar");
			/* G140: .iso 2048-hizali kabul, 1024 B bozuk .iso red */
			snprintf(y, sizeof(y), "%s/var/lib/kk-onyukleme/c_teshis.iso", dir);
			f = fopen(y, "w"); if (f) { char z[4096] = { 0 }; fwrite(z, 1, sizeof(z), f); fclose(f); }
			snprintf(y, sizeof(y), "%s/var/lib/kk-onyukleme/d_bozuk.iso", dir);
			f = fopen(y, "w"); if (f) { char z[1024] = { 0 }; fwrite(z, 1, sizeof(z), f); fclose(f); }
			n = usb_tara(l, USB_IMAJ_MAX);
			DENE(n == 3 && !strcmp(l[2].ad, "c_teshis.iso") && l[2].cdrom == 1, "usb tara: 2048 B .iso cdrom=1");
			{
				struct teshis_d td2;
				teshis_coz("", &td2);
				DENE(td2.var == 0, "teshis: bos -> var=0");
				teshis_coz("ts=100\nsonuc=IYI\ncpu=TestCPU (4 cek)\ncpu_c=48\nram_mb=8192\nram_test=TAMAM\npil_var=1\npil_yuzde=82\npil_saglik=91\npil_dongu=44\ndisk=nvme0n1:512GB(SSD)\nekran=1920x1080\n", &td2);
				DENE(td2.var == 1 && !strcmp(td2.sonuc, "IYI") && td2.ram_mb == 8192 && td2.pil_saglik == 91 && !strcmp(td2.ekran, "1920x1080"),
				     "teshis: gecerli rapor ayristirildi");
			}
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
			     !strcmp(alt, "Sonraki açılışta tam hız denenecek."),
		     "sdio uyari: sayi=1 metni");
		sdio_ayrisitir("kip=0 dustu=1 sayi=2\n", &sd);
		DENE(sdio_uyari_metin(&sd, ust, sizeof(ust), alt, sizeof(alt)) && !strcmp(alt, "Kalıcı; elle düzeltme gerekir."),
		     "sdio uyari: sayi=2 metni");
		sdio_ayrisitir("kip=0 dustu=1 sayi=0 neden=sdio-crc\n", &sd);
		DENE(sdio_uyari_metin(&sd, ust, sizeof(ust), alt, sizeof(alt)) && strstr(alt, "sdio-crc") != NULL,
		     "sdio uyari: neden=sdio-crc metni");
		memset(&sd, 0, sizeof(sd));
		sd.tx_engel = 3;
		DENE(sdio_uyari_metin(&sd, ust, sizeof(ust), alt, sizeof(alt)) && !strcmp(ust, "Wi-Fi: 3 komut engellendi"),
		     "sdio uyari: tx_engel=3");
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

	/* G138: dis ekran devretme (kk-mice-e3 PID dosyasi) */
	{
		char dp[96], pb[32];
		const char *td = getenv("TMPDIR") && *getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
		FILE *fp;

		snprintf(dp, sizeof(dp), "%s/kk-dene-mice-ekran.%d", td, (int)getpid());
		unlink(dp);
		setenv("KK_MICE_EKRAN_DOSYA", dp, 1);
		DENE(dis_ekran_aktif() == 0, "dis-ekran: dosya yok -> 0");
		if ((fp = fopen(dp, "w")) != NULL) { fputs("bozuk\n", fp); fclose(fp); }
		DENE(dis_ekran_aktif() == 0, "dis-ekran: sayisal degil -> 0");
		if ((fp = fopen(dp, "w")) != NULL) { fputs("1\n", fp); fclose(fp); }
		DENE(dis_ekran_aktif() == 0, "dis-ekran: pid<=1 -> 0");
		if ((fp = fopen(dp, "w")) != NULL) { fputs("4194300\n", fp); fclose(fp); }
		DENE(dis_ekran_aktif() == 0, "dis-ekran: olu pid -> 0");
		snprintf(pb, sizeof(pb), "%ld\n", (long)getpid());
		if ((fp = fopen(dp, "w")) != NULL) { fputs(pb, fp); fclose(fp); }
		DENE(dis_ekran_aktif() == 1, "dis-ekran: canli pid -> 1");
		unlink(dp);
		unsetenv("KK_MICE_EKRAN_DOSYA");
	}

	/* G139: Ana Makine nabiz ayristirma + 1. oncelik bildirim */
	{
		struct host_d td;
		struct bil_g bg;
		char bm[96];
		int uy = 0;

		host_coz("", 1000, &td);
		DENE(td.var == 0 && td.kesinti == 0, "host: bos metin -> var=0");
		host_coz("ts=950\nyuk1=0.45\nyuk5=0.30\nram_bos_mb=4096\nram_top_mb=16000\ncpu_c=52.1\nveri_yuzde=40\nsrv=2/2\ndurum=IYI\n", 1000, &td);
		DENE(td.var == 1 && td.kesinti == 0 && td.yas_sn == 50 && td.ram_bos == 4096 && !strcmp(td.yuk1, "0.45"), "host: canli 50 sn -> IYI");
		host_coz("ts=700\nyuk1=0.45\ndurum=IYI\n", 1000, &td);
		DENE(td.var == 1 && td.kesinti == 1 && td.yas_sn == 300, "host: 300 sn >= 180 -> KESINTI");
		host_coz("ts=990\ndurum=KESINTI\n", 1000, &td);
		DENE(td.var == 1 && td.kesinti == 1, "host: durum=KESINTI -> kesinti=1");
		memset(&bg, 0, sizeof(bg));
		bg.host_kesinti = 1; bg.host_yas_sn = 240; bg.wifi_yok = 1;
		DENE(bildirim_sec(&bg, bm, sizeof(bm), &uy) == BIL_HOST && uy == 1 && strstr(bm, "4 dk") != NULL, "host: 1. oncelik bildirim Wi-Fi'yi yener");
		DENE(bildirim_hedef(BIL_HOST) == 7, "host: bildirim hedefi sayfa 7");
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
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_KESINTI, "oncelik: 0 elektrik kesintisi (pilde + wifi yok)");
		bg.gsn = 1;
		DENE(bildirim_sec(&bg, m, sizeof(m), &uy) == BIL_WIFI, "oncelik: 1 wifi");
		bg.gsn = 0; bg.wifi_yok = 0;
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
		DENE(!strcmp(KABUK_SURUM, "G183-32"), "surum G183-32");
	}

	/* G144: Kablosuz ekran karti durum ayristirma + kural 22a maske 3 */
	{
		struct wdisp_durum wd2;
		char mf3[128], mb3[160];

		DENE(wdisp_durum_coz("etkin=1 durum=akis kaynak=Ornek_PC w=1280 h=720 fps_coz=30 fps_ciz=29 dusen=1 rtp=500 yenile=2 kalan=410", &wd2) == 1 &&
			     wd2.etkin == 1 && !strcmp(wd2.durum, "akis") && !strcmp(wd2.kaynak, "Ornek PC") &&
			     wd2.w == 1280 && wd2.h == 720 && wd2.fps_coz == 30 && wd2.fps_ciz == 29 && wd2.yenile == 2 && wd2.kalan == 410,
		     "wdisp: akis durumu cozuldu");
		DENE(wdisp_durum_coz("etkin=0 durum=kapali kaynak=- w=0 h=0 fps_coz=0 fps_ciz=0 dusen=0 rtp=0 yenile=0 kalan=0", &wd2) == 1 &&
			     wd2.etkin == 0 && !strcmp(wd2.durum, "kapali"),
		     "wdisp: kapali durumu cozuldu");
		snprintf(mf3, sizeof(mf3), "/tmp/kk-g144-maske-dene.%ld", (long)getpid());
		setenv("KK_MASKE_DOSYA", mf3, 1);
		maske_yaz(3);
		DENE(oku(mf3, mb3, sizeof(mb3)) > 0 && strstr(mb3, "56 420 968 180") != NULL, "wdisp: maske 3 yazildi");
		maske_yaz(0);
		unsetenv("KK_MASKE_DOSYA");
	}

	/* G148: Kablosuz hata ayiklama (durum + anahtar listesi + maske tip 2) */
	{
		struct wssh_durum wd;
		struct wssh_anahtar wa[WSSH_MAX];
		char mf2[128], mb2[160];
		int wn2;

		DENE(wssh_durum_coz("acik=1 ip=198.51.100.51 port=2222 dinliyor=1 anahtar_say=2", &wd) == 1 &&
			     wd.acik == 1 && wd.port == 2222 && wd.anahtar_say == 2 && !strcmp(wd.ip, "198.51.100.51"),
		     "wssh: durum acik");
		DENE(wssh_durum_coz("acik=0 ip=198.51.100.51 port=2222 dinliyor=1 anahtar_say=1", &wd) == 1 &&
			     wd.acik == 0 && wd.anahtar_say == 1,
		     "wssh: durum kapali");
		wn2 = wssh_anahtar_coz("1 1 ed25519 SHA256:ysOkA38sf2X6V user@host-example\n"
				       "2 0 ed25519 SHA256:NF6izFAyEEOLZ msi\n", wa, WSSH_MAX);
		DENE(wn2 == 2 && wa[0].korumali == 1 && !strcmp(wa[0].ad, "user@host-example") &&
			     wa[1].korumali == 0 && !strcmp(wa[1].ad, "msi"),
		     "wssh: 2 anahtar cozuldu");
		snprintf(mf2, sizeof(mf2), "/tmp/kk-g148-maske-dene.%ld", (long)getpid());
		setenv("KK_MASKE_DOSYA", mf2, 1);
		maske_yaz(2);
		DENE(oku(mf2, mb2, sizeof(mb2)) > 0 && strstr(mb2, "56 260 968 1560") != NULL, "wssh: maske 2 yazildi");
		maske_yaz(0);
		unsetenv("KK_MASKE_DOSYA");
	}

	/* G141: Flipper Wi-Fi tarayici (salt okuma, BSSID gizli) + kural 22a maske dosyasi */
	{
		struct wifi_ag al[WTARA_MAX];
		int b = 0, wn;
		char mf[128], mb[128];
		const char *ornek =
			"bssid / frequency / signal level / flags / ssid\n"
			"aa:bb:cc:dd:ee:01\t5500\t-52\t[WPA2-PSK-CCMP][ESS]\tDeneme5G\n"
			"aa:bb:cc:dd:ee:02\t2437\t-68\t[WPA2-PSK+SAE-CCMP][ESS]\tEvAgi\n"
			"aa:bb:cc:dd:ee:03\t2412\t-45\t[ESS]\tAcikAg\n"
			"aa:bb:cc:dd:ee:04\t5180\t-79\t[WPA2-PSK-CCMP][ESS]\t\n"
			"aa:bb:cc:dd:ee:05\t5500\t-61\t[WPA2-PSK-CCMP][ESS]\tDeneme5G\n";

		DENE(wifi_freq_kanal(2412, &b) == 1 && b == 2, "wtara: 2412 -> ch1 2.4G");
		DENE(wifi_freq_kanal(2484, &b) == 14 && b == 2, "wtara: 2484 -> ch14");
		DENE(wifi_freq_kanal(5500, &b) == 100 && b == 5, "wtara: 5500 -> ch100 5G");
		DENE(wifi_freq_kanal(1234, &b) == 0, "wtara: gecersiz frekans 0");
		wn = wifi_tara_coz(ornek, al, WTARA_MAX);
		DENE(wn == 4, "wtara: 4 benzersiz ag (yinelenen Deneme5G birlesti)");
		DENE(wn == 4 && !strcmp(al[0].ssid, "AcikAg") && al[0].rssi == -45 && !strcmp(al[0].guv, "Açık"), "wtara: en guclu ilk");
		DENE(wn == 4 && !strcmp(al[1].ssid, "Deneme5G") && al[1].rssi == -52 && al[1].kanal == 100 && !strcmp(al[1].guv, "WPA2"), "wtara: guclu RSSI korundu");
		DENE(wn == 4 && !strcmp(al[2].ssid, "EvAgi") && !strcmp(al[2].guv, "WPA3"), "wtara: SAE -> WPA3");
		DENE(wn == 4 && !strcmp(al[3].ssid, "<gizli>") && al[3].kanal == 36, "wtara: bos SSID -> <gizli>");
		snprintf(mf, sizeof(mf), "/tmp/kk-g141-maske-dene.%ld", (long)getpid());
		setenv("KK_MASKE_DOSYA", mf, 1);
		maske_yaz(1);
		DENE(oku(mf, mb, sizeof(mb)) > 0 && strstr(mb, "56 372 968 1548") != NULL, "wtara: maske dosyasi yazildi");
		maske_yaz(0);
		DENE(oku(mf, mb, sizeof(mb)) < 0, "wtara: maske dosyasi silindi");
		unsetenv("KK_MASKE_DOSYA");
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
			mn = makro_yukle_dosya(cf, ml, 12);
			DENE(mn == 12, "makro conf: en cok 12 dugme");
			{
				uint8_t mm = 0, mh = 0;
				DENE(makro_tus_to_hid("win+l", &mm, &mh) == 0 && mm == 0x08u && mh == 0x0fu, "g164: win+l -> 0x08/0x0f");
				DENE(makro_tus_to_hid("ctrl+shift+esc", &mm, &mh) == 0 && mm == 0x03u && mh == 0x29u, "g164: ctrl+shift+esc");
			}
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

	/* G149/G158/G159: Kablosuz ekran durum cozumleme (olcek + mod + uibc + akicilik + yanpanel) + ekran yonu */
	{
		struct wdisp_durum wd;
		int lx = 0, ly = 0;
		DENE(wdisp_durum_coz("etkin=1 durum=akis kaynak=Test_PC w=1280 h=720 fps_coz=55 fps_ciz=40 dusen=12 yenile=2 kalan=420 olcek=doldur mod=720p60 uibc=fare akicilik=akici yanpanel=kapali", &wd) &&
		     wd.etkin == 1 && !strcmp(wd.durum, "akis") && !strcmp(wd.kaynak, "Test PC") &&
		     wd.w == 1280 && wd.h == 720 && wd.fps_ciz == 40 && !strcmp(wd.olcek, "doldur") &&
		     !strcmp(wd.mod, "720p60") && !strcmp(wd.uibc, "fare") &&
		     !strcmp(wd.akicilik, "akici") && !strcmp(wd.yanpanel, "kapali"),
		     "wdisp: olcek+mod+uibc+akicilik+yanpanel cozumleme");
		DENE(yon_coz_str("dikey") == YON_DIKEY && yon_coz_str("yatay_sol") == YON_YATAY_SOL &&
		     yon_coz_str("yatay_sag") == YON_YATAY_SAG, "g158: yon_coz_str");
		DENE(accel_hedef_yon(50000, 20000, 1005000) == -1, "g166: accel duz masa koru");
		DENE(accel_hedef_yon(20000, 980000, 50000) == YON_DIKEY, "g166: accel dikey");
		DENE(accel_hedef_yon(-980000, 30000, 50000) == YON_YATAY_SOL, "g166: accel yatay_sol");
		DENE(accel_hedef_yon(980000, 30000, 50000) == YON_YATAY_SAG, "g166: accel yatay_sag");
		DENE(accel_hedef_yon(550000, 550000, 100000) == -1, "g166: accel olu bolge histerezis");
		yon_dokun_donustur(YON_DIKEY, 100, 200, 1080, 2312, &lx, &ly);
		DENE(lx == 100 && ly == 200, "g158: dokun dikey");
		yon_dokun_donustur(YON_YATAY_SOL, 0, 2311, 1080, 2312, &lx, &ly);
		DENE(lx == 0 && ly == 0, "g158: dokun yatay_sol sol-ust");
		yon_dokun_donustur(YON_YATAY_SOL, 1079, 0, 1080, 2312, &lx, &ly);
		DENE(lx == 2311 && ly == 1079, "g158: dokun yatay_sol sag-alt");
		yon_dokun_donustur(YON_YATAY_SAG, 1079, 0, 1080, 2312, &lx, &ly);
		DENE(lx == 0 && ly == 0, "g158: dokun yatay_sag sol-ust");
		yon_dokun_donustur(YON_YATAY_SAG, 0, 2311, 1080, 2312, &lx, &ly);
		DENE(lx == 2311 && ly == 1079, "g158: dokun yatay_sag sag-alt");
		char psk_m[64];
		wtara_psk_maskele(0, psk_m, sizeof(psk_m));
		DENE(strstr(psk_m, "8 karakter") != NULL, "wtara: bos sifre uyari");
		wtara_psk_maskele(10, psk_m, sizeof(psk_m));
		DENE(strlen(psk_m) == 30 && strstr(psk_m, "a") == NULL, "wtara: maskeli sifre (10 bullet)");
	}

	/* G151: uyanista bayat yut/act temizligi */
	{
		int eski_ng = g_ng;
		struct girdi eski0 = g_g[0];

		memset(&g_g[0], 0, sizeof(g_g[0]));
		g_g[0].fd = 99;
		g_g[0].act = 1u;
		g_g[0].nact = 1;
		g_g[0].yut = 1;
		g_g[0].yut_bitir = 1;
		g_g[0].bas = 0;
		g_ng = 1;
		girdi_uyanis_temizle();
		DENE(g_g[0].act == 0 && g_g[0].nact == 0 && g_g[0].yut == 0 && g_g[0].yut_bitir == 0,
		     "g151: uyanis bayat yut/act temizligi");
		g_g[0] = eski0;
		g_ng = eski_ng;
	}

	/* G160-B: Bluetooth durum/liste cozumleme ve Kural 22 MAC sizintisi korumasi */
	{
		struct bt_durum bd;
		char temiz[64];
		memset(&bd, 0, sizeof(bd));
		bt_durum_coz("etkin=1\nhci0=1\nrfkill_engel=0\n", &bd);
		DENE(bd.etkin == 1 && bd.hci0 == 1 && bd.rfkill == 0, "g160-bt: durum coz");
		bt_liste_coz("AD|Kulaklik AA:BB:CC:DD:EE:FF\nAD|11:22:33:44:55:66\nAD|Hoparlor Pro\nAD|Hoparlor Pro\n", &bd);
		DENE(bd.cihaz_say == 2 && !strcmp(bd.cihaz[0], "Kulaklik") && !strcmp(bd.cihaz[1], "Hoparlor Pro"),
		     "g160-bt: MAC suzuldu ve tekillestirildi");
		DENE(bt_ad_temizle("AA-BB-CC-DD-EE-FF", temiz, sizeof(temiz)) == 0, "g160-bt: saf MAC reddedildi");
	}

	/* G168: NFC durum ve kayitli etiket listesi cozumleme */
	{
		int na = -1;
		char nb[128], nad[4][40], nac[4][96];
		nfc_durum_coz("NFC_DURUM|KAPALI|etiket=0|besleme=kesik|i2c4=bekliyor\n", &na, nb, sizeof(nb));
		DENE(na == 0 && strstr(nb, "Kapalı") != NULL, "g168-nfc: kapali durum");
		nfc_durum_coz("NFC_DURUM|ACIK|etiket=2|acik=1 nci=2.0|acik=1\n", &na, nb, sizeof(nb));
		DENE(na == 1 && strstr(nb, "PN553") != NULL, "g168-nfc: acik durum");
		int nn = nfc_liste_coz("ETIKET|test-1|T2T|04112233|metin|Merhaba\nETIKET|kart-2|T4T|08AABBCC|uri|https://example.org\n", nad, nac, 4);
		DENE(nn == 2 && !strcmp(nad[0], "test-1") && strstr(nac[0], "Merhaba") && !strcmp(nad[1], "kart-2"),
		     "g168-nfc: etiket listesi coz");
	}

	/* G174-A: sysfs_yaz + SH5_OK bekleme + ac/kapat + geri okuma */
	{
		char td[] = "/tmp/kk-g174-acc-XXXXXX";
		if (mkdtemp(td)) {
			char dp[128], kp[128], kb[64];
			int ev = g_accel_var, ea = g_accel_acik, eo = g_yon_oto, ep = g_pasif;
			snprintf(dp, sizeof(dp), "%s/durum", td);
			snprintf(kp, sizeof(kp), "%s/komut", td);
			setenv("KK_ACCEL_DIR", td, 1);
			/* 1) SH5 yokken komut dosyasi hic yazilmamali */
			dosya_yaz(dp, "sh=111110 acik=0 tx=3 acc=0 son=\"SH4_OK\"\n");
			dosya_yaz(kp, "");
			g_accel_var = 0; g_accel_acik = 0; g_yon_oto = 1; g_pasif = 0;
			accel_senkron();
			kb[0] = 0; oku(kp, kb, sizeof(kb));
			DENE(g_accel_var == 0 && g_accel_acik == 0 && kb[0] == 0,
			     "g174-acc: SH5_OK yokken acmaz");
			/* 2) SH5 gelince dogrudan komut dosyasina sh6_ac yazar (tmp yok) */
			dosya_yaz(dp, "sh=111111 acik=0 tx=4 acc=0 son=\"SH5_OK\"\n");
			accel_senkron();
			kb[0] = 0; oku(kp, kb, sizeof(kb));
			DENE(g_accel_var == 1 && !strcmp(kb, "sh6_ac\n"),
			     "g174-acc: SH5_OK gelince dogrudan sh6_ac yazar");
			/* 3) Geri okuma acik=1 olunca g_accel_acik=1 olur */
			dosya_yaz(dp, "sh=111111 acik=1 tx=7 acc=12 son=\"SH6_ACIK\"\n");
			accel_senkron();
			DENE(g_accel_acik == 1, "g174-acc: acik=1 geri okuma");
			/* 4) Ekran kapaninca (g_pasif=1) sh6_kapat yazar */
			g_pasif = 1;
			accel_senkron();
			kb[0] = 0; oku(kp, kb, sizeof(kb));
			DENE(!strcmp(kb, "sh6_kapat\n"), "g174-acc: ekran kapaninca sh6_kapat yazar");
			unsetenv("KK_ACCEL_DIR");
			unlink(dp); unlink(kp); rmdir(td);
			g_accel_var = ev; g_accel_acik = ea; g_yon_oto = eo; g_pasif = ep;
		}
	}

	/* G176-B: Araclar v2 birim testleri */
	{
		char b1[96], b2[160];
		struct ar_sat_veri sv;
		DENE(ar_dbm_kademe(-45) == 4 && ar_dbm_kademe(-60) == 3 && ar_dbm_kademe(-74) == 2 && ar_dbm_kademe(-88) == 1,
		     "g176-arac: 4 kademe sinyal");
		nfc_sonuc_bicimle("OKU_TAMAM|T2T|NFC-A|04112233445566|4400|00|uri|https://example.com|NTAG215|504|Acik|1|-|Imzali|0\n",
				  b1, sizeof(b1), b2, sizeof(b2));
		DENE(strstr(b1, "NTAG215") && strstr(b1, "504") && strstr(b2, "UID (7 B): ••••") &&
		     !strstr(b2, "04112233"), "g177-arac: NFC v3 zengin kart maskeli (UID gizli)");
		memset(&sv, 0, sizeof(sv));
		ar_port_rozet_coz(&sv, "22, 8600");
		DENE(sv.rozet_n == 2 && sv.rozet_ok[0] == 1 && strstr(sv.rozet[0], "22") && strstr(sv.rozet[1], "8600"),
		     "g177-arac: ag port rozetleri acik");
		ar_ag_durum_rozet(&sv, "PORT_KAPALI", "Cihaz acik");
		DENE(sv.rozet_n == 1 && sv.rozet_ok[0] == 2 && strstr(sv.rozet[0], "Port kapalı"),
		     "g177-arac: ag durum port kapali");
		ar_ag_durum_rozet(&sv, "ULASILAMIYOR", "Zaman asimi");
		DENE(sv.rozet_n == 1 && sv.rozet_ok[0] == 0 && strstr(sv.rozet[0], "Ulaşılamıyor"),
		     "g177-arac: ag durum ulasilamiyor");
		ar_ag_durum_rozet(&sv, "AGDA_YOK", "Ulaşılamıyor");
		DENE(sv.rozet_n == 1 && sv.rozet_ok[0] == 4 && strstr(sv.rozet[0], "Ağda yok"),
		     "g177-arac: ag durum agda yok");
		/* G178-C: titresim birim denetimleri */
		{
			char ty[] = "/tmp/kk-tit-dene-XXXXXX";
			int tfd = mkstemp(ty);
			char tb[32] = "";
			if (tfd >= 0) {
				close(tfd);
				setenv("KK_TITRESIM", ty, 1);
				DENE(g_tit_dokun == 1, "g183-tit: dokunma titresimi varsayilan Hafif (18 ms)");
				DENE(titresim_darbe(45) == 0 && oku(ty, tb, sizeof(tb)) > 0 && strncmp(tb, "45", 2) == 0,
				     "g178-tit: 45 ms darbe sysfs yazimi");
				DENE(titresim_darbe(5) == 0 && oku(ty, tb, sizeof(tb)) > 0 && strncmp(tb, "10", 2) == 0,
				     "g179-tit: <10 ms tabana cekilir");
				DENE(titresim_darbe(18) == 0 && oku(ty, tb, sizeof(tb)) > 0 && strncmp(tb, "18", 2) == 0,
				     "g183-tit: 18 ms hafif darbe");
				DENE(titresim_darbe(501) < 0, "g178-tit: >500 ms red");
				unsetenv("KK_TITRESIM");
				unlink(ty);
			}
		}
	}

	/* G179-C/D + G183-E3/E6/E7: Modem modu, dokunma/kaydirma ayrimi ve 18 ms hafif titresim */
	DENE(titresim_dokun_sure(0, 0) == 0, "titresim kapali 0 ms");
	DENE(titresim_dokun_sure(1, 0) == 18, "g183-e7: titresim hafif 18 ms");
	DENE(titresim_dokun_sure(2, 0) == 25, "titresim guclu 25 ms");
	DENE(titresim_dokun_sure(1, 1) == 30, "titresim uzun basis 30 ms");
	DENE(dokun_kaydir_karar(0, 0, 80) == 1 && dokun_kaydir_karar(24, -20, 200) == 1, "g183-e3: <=24 px kisa dokunus = tap");
	DENE(dokun_kaydir_karar(25, 0, 100) == 0 && dokun_kaydir_karar(0, -30, 120) == 0 && dokun_kaydir_karar(5, 5, 700) == 0,
	     "g183-e3: >24 px veya uzun sure = kaydirma");
	{
		char py[] = "/tmp/kk-md-par-XXXXXX", pb[80] = "";
		int pfd = mkstemp(py);
		if (pfd >= 0) {
			close(pfd);
			setenv("KK_MODEM_PAROLA", py, 1);
			DENE(modem_parola_kaydet("kisa", 4) < 0, "g183-e6: <8 karakter parola reddi");
			DENE(modem_parola_kaydet("OrnekParola123", 14) == 0 && oku(py, pb, sizeof(pb)) > 0 && !strncmp(pb, "OrnekParola123", 14),
			     "g183-e6: gecerli parola 0600 kayit");
			unsetenv("KK_MODEM_PAROLA");
			unlink(py);
		}
	}
	DENE(modem_rsrp_kademe(-80) == 4 && modem_rsrp_kademe(-96) == 3 && modem_rsrp_kademe(-108) == 2 && modem_rsrp_kademe(-118) == 1 && modem_rsrp_kademe(-999) == 0, "modem rsrp kademe");
	{
		struct bil_g bg = { .pil_var = 1, .yuzde = 70, .gsn = 0, .wifi_yok = 1 };
		char bm[96]; int bu = 0;
		DENE(bildirim_sec(&bg, bm, sizeof(bm), &bu) == BIL_KESINTI && bu == 1 && strstr(bm, "Elektrik kesildi"), "elektrik kesintisi bildirimi (wifi_yok)");
		DENE(bildirim_hedef(BIL_KESINTI) == 13, "kesinti hedefi modem sayfasi 13");
		/* G180 B.5: vbus=0 + ag gecidi yanit vermiyor (wifi_yok=0, gecit_yok=1) */
		memset(&bg, 0, sizeof(bg));
		bg.pil_var = 1; bg.yuzde = 65; bg.gsn = 0; bg.wifi_yok = 0; bg.gecit_yok = 1;
		DENE(bildirim_sec(&bg, bm, sizeof(bm), &bu) == BIL_KESINTI && bu == 1 && strstr(bm, "Elektrik kesildi"), "g180-b5: vbus=0 + gecit_yok -> BIL_KESINTI");
		/* vbus=1 iken gecit_yok tek basina elektrik kesintisi degil */
		bg.gsn = 1;
		DENE(bildirim_sec(&bg, bm, sizeof(bm), &bu) != BIL_KESINTI, "g180-b5: vbus=1 + gecit_yok -> kesinti degil");
		/* vbus=0 + gecit canli -> kesinti degil */
		bg.gsn = 0; bg.gecit_yok = 0;
		DENE(bildirim_sec(&bg, bm, sizeof(bm), &bu) != BIL_KESINTI, "g180-b5: vbus=0 + gecit canli -> kesinti degil");
		/* /proc/net/route + /proc/net/arp ayristirma benzetimi */
		DENE(gecit_yok_coz("Iface\tDestination\tGateway\tFlags\nwlan0\t00000000\t016433C6\t0003\n",
				   "IP address HW type Flags HW address Mask Device\n198.51.100.1 0x1 0x2 02:4b:4b:00:00:01 * wlan0\n") == 0,
		     "g180-b5: gecit ARP 0x2 (tamam) -> gecit_yok=0");
		DENE(gecit_yok_coz("Iface\tDestination\tGateway\tFlags\nwlan0\t00000000\t016433C6\t0003\n",
				   "IP address HW type Flags HW address Mask Device\n198.51.100.1 0x1 0x0 02:4b:4b:00:00:01 * wlan0\n") == 1,
		     "g180-b5: gecit ARP 0x0 (eksik) -> gecit_yok=1");
		DENE(gecit_yok_coz("Iface\tDestination\tGateway\tFlags\nusb0\t00000000\t022A10AC\t0003\n", "") == 1,
		     "g180-b5: wlan0 varsayilan rota yok -> gecit_yok=1");
	}
	/* G180 B.1/B.3: SIM_YOK, ROUTER_YALNIZ, COKME_DURDURDU ayristirma denetimi */
	{
		char md_y[] = "/tmp/kk-md-dene-XXXXXX", cn_y[] = "/tmp/kk-cn-dene-XXXXXX";
		int fd1 = mkstemp(md_y), fd2 = mkstemp(cn_y);
		struct modem_d md;
		if (fd1 >= 0 && fd2 >= 0) {
			FILE *f;
			close(fd1); close(fd2);
			setenv("KK_MODEM_DURUM", md_y, 1);
			setenv("KK_MODEM_COKME_NEDEN", cn_y, 1);
			f = fopen(md_y, "w");
			if (f) { fputs("durum=SIM_YOK sim=0 rat=- bant=- rsrp=-999 sinr=-99 pa_mc=35000 soc_mc=39000 router=0 istemci=0 kanal=0 bant_ap=- oturum_b=0 toplam_b=0 esik_b=1073741824 kota_uyari=0 termal_uyari=0\n", f); fclose(f); }
			modem_durum_oku(&md);
			DENE(!strcmp(md.durum, "SIM_YOK") && md.sim == 0 && md.router == 0, "g180-b1: SIM_YOK ayristirma");
			f = fopen(md_y, "w");
			if (f) { fputs("durum=ROUTER_YALNIZ sim=0 rat=- bant=- rsrp=-999 sinr=-99 pa_mc=35000 soc_mc=39000 router=1 istemci=2 kanal=36 bant_ap=5G oturum_b=0 toplam_b=0 esik_b=1073741824 kota_uyari=0 termal_uyari=0\n", f); fclose(f); }
			modem_durum_oku(&md);
			DENE(!strcmp(md.durum, "ROUTER_YALNIZ") && md.router == 1 && md.istemci == 2 && md.kanal == 36, "g180-b1: ROUTER_YALNIZ ayristirma");
			f = fopen(md_y, "w");
			if (f) { fputs("durum=COKME_DURDURDU sim=0 rat=- bant=- rsrp=-999 sinr=-99 pa_mc=35000 soc_mc=39000 router=0 istemci=0 kanal=0 bant_ap=- oturum_b=0 toplam_b=0 esik_b=1073741824 kota_uyari=0 termal_uyari=0\n", f); fclose(f); }
			f = fopen(cn_y, "w");
			if (f) { fputs("pstore BFR(ana-don=1)\n", f); fclose(f); }
			modem_durum_oku(&md);
			DENE(!strcmp(md.durum, "COKME_DURDURDU") && strstr(md.cokme_neden, "pstore") && strstr(md.cokme_neden, "BFR"), "g180-b3: COKME_DURDURDU + neden ayristirma");
			unsetenv("KK_MODEM_DURUM");
			unsetenv("KK_MODEM_COKME_NEDEN");
			unlink(md_y); unlink(cn_y);
		}
	}
	/* G181-B: Bilgisayarlar JSON ayristirma & son gorulme bicimleme denetimi */
	{
		struct pc_bilgi pl[PC_MAX];
		char sg[40];
		const char *tj = "{\"ts\":1000,\"machines\":["
			"{\"name\":\"Makine-A\",\"online\":true,\"latency_ms\":18,\"last_seen_ts\":1000,"
			"\"host\":\"pc-a\",\"cpu_name\":\"Core i7\",\"cpu\":24.5,\"cpu_temp\":62.0,\"ram\":51.2,"
			"\"ram_used_mb\":8192,\"ram_total_mb\":16384,\"gpu_name\":\"RTX 3060\",\"gpu_temp\":48.0,\"gpu_util\":15.0,"
			"\"battery_pct\":82,\"battery_charging\":true,\"disk\":\"/ 41%\",\"net_type\":\"wifi\",\"net_down_kbs\":12.4,\"net_up_kbs\":3.1,\"uptime_s\":7200},"
			"{\"name\":\"Makine-B\",\"online\":false,\"latency_ms\":0,\"last_seen_ts\":640,\"error\":\"port 8600 kapali\"}"
			"]}";
		int pn = pc_json_coz(tj, pl, PC_MAX);
		DENE(pn == 2, "g181-pc: 2 makine cozuldu");
		DENE(pl[0].online == 1 && pl[0].cpu_10 == 245 && pl[0].cpu_t10 == 620 && pl[0].gpu_var == 1 && pl[0].pil_var == 1 && pl[0].pil_pct == 82 && pl[0].pil_sarj == 1, "g181-pc: cevrimici GPU+pil metrikleri");
		DENE(pl[1].online == 0 && pl[1].last_seen_ts == 640 && strstr(pl[1].hata, "8600"), "g181-pc: cevrimdisi + son gorulme");
		pc_son_gorulme_yazi(640, 1000, sg, sizeof(sg));
		DENE(strstr(sg, "6 dk"), "g181-pc: son gorulme 6 dk once");
		pc_son_gorulme_yazi(0, 1000, sg, sizeof(sg));
		DENE(strstr(sg, "henüz"), "g181-pc: hic gorulmedi metni");
	}
	/* Turkce glifler (normal + kalin yazi tipi) */
	/* G182-A: Hizli sarj (9 V FCP) durum cozumu + etiket + dogrudan sysfs yazma */
	{
		struct fcp_d fd;
		char et[96];
		DENE(fcp_durum_coz("durum=2 etiket=9V istek=1 kilit=0 dcp=1 fcp=1 vbus_var=1 vbus_mv=9020 iin_ma=1800 ichg_ma=1400 ibat_ma=-1320 vbat_mv=3910 pil_mc=28400 chip_mc=41200 soc_mc=40500 therm=0 dpm=0 neden=9v-aktif", &fd) == 1,
		     "g182-fcp: 9V satir cozumu");
		DENE(fd.vbus_mv == 9020 && fd.iin_ma == 1800 && fd.ibat_ma == -1320 && fd.pil_mc == 28400 && fd.chip_mc == 41200,
		     "g182-fcp: canli telemetri alanlari");
		fcp_etiket_tr(&fd, et, sizeof(et));
		DENE(strcmp(et, "9 V'ta") == 0, "g182-fcp: 9V Turkce etiket");
		fcp_durum_coz("durum=0 etiket=FCP_9V_HAZIR istek=0 kilit=0 dcp=1 fcp=1 vbus_var=1 vbus_mv=5010 iin_ma=470 ichg_ma=500 ibat_ma=-300 pil_mc=25000 chip_mc=33000 neden=kapali-5v", &fd);
		fcp_etiket_tr(&fd, et, sizeof(et));
		DENE(strcmp(et, "FCP 9 V hazır") == 0, "g182-fcp: FCP 9 V hazir etiketi");
		fcp_durum_coz("durum=0 etiket=ADAPTOR_YOK istek=0 kilit=0 vbus_var=0 neden=kablo-cikti", &fd);
		fcp_etiket_tr(&fd, et, sizeof(et));
		DENE(strcmp(et, "Adaptör algılanmadı") == 0, "g182-fcp: Adaptor algilanmadi etiketi");
		fcp_durum_coz("durum=3 etiket=5V istek=1 kilit=1 vbus_var=1 neden=sarj-cipi-sicak", &fd);
		fcp_etiket_tr(&fd, et, sizeof(et));
		DENE(strstr(et, "5 V") != NULL && strstr(et, "sarj-cipi-sicak") != NULL, "g182-fcp: 5 V kilit/neden gosterimi");
	}
	for (v = 0; v < 2; v++)
		for (i = 0; i < (int)(sizeof(k_tr) / sizeof(k_tr[0])); i++)
			DENE(lv_font_get_glyph_dsc(fl[v], &g, k_tr[i], 0), "glif");
	printf("kk-kabuk --dene: %d denetim, %d hata\n", g_dn, g_dh);
	return g_dh ? 1 : 0;
}

/* G164-I: Salt denetim/teslim goruntu ciktisi (100% maskeli ornek veri; Kural 22a) */
static void goruntu_ppm_yaz(const char *yol_p, int yon)
{
	int LW = yon ? 2312 : 1080;
	int LH = yon ? 1080 : 2312;
	FILE *f = fopen(yol_p, "wb");
	unsigned char *sat;
	int x, y;

	if (!f) return;
	fprintf(f, "P6\n%d %d\n255\n", LW, LH);
	sat = (unsigned char *)malloc((size_t)LW * 3u);
	if (!sat) { fclose(f); return; }
	for (y = 0; y < LH; y++) {
		for (x = 0; x < LW; x++) {
			int fx, fy;
			if (yon == YON_DIKEY) { fx = x; fy = y; }
			else if (yon == YON_YATAY_SOL) { fx = y; fy = 2311 - x; }
			else { fx = 1079 - y; fy = x; }
			uint32_t px = ((const uint32_t *)g_fb.p)[(size_t)fy * g_fb.w + (size_t)fx];
			sat[x * 3 + 0] = (unsigned char)((px >> 16) & 0xffu);
			sat[x * 3 + 1] = (unsigned char)((px >> 8) & 0xffu);
			sat[x * 3 + 2] = (unsigned char)(px & 0xffu);
		}
		fwrite(sat, 1, (size_t)LW * 3u, f);
	}
	free(sat);
	fclose(f);
}

/* G183-E2 + G186-D2: Otomatik LVGL cakisma + yazi kirpilmasi denetleyicisi */
static int g_cakisma_say;
static int g_kirpma_say;

static int cakisma_yoksay(lv_obj_t *o)
{
	/* Bilincli olarak ust uste duran katman/dolgu/simge/modal/dokunma alanlari */
	if (o == g_pil_alan || o == g_pil_dolgu || o == g_simsek || o == g_pil_et)
		return 1;
	if (o == g_ar_bilgi_kap || o == g_ar_mod_kap || o == g_md_qr_kap || o == g_pc_det_kap)
		return 1;
	if (o == g_wt_klv || o == g_panel || o == g_klt || o == g_toast || o == g_wb_bal || o == g_wb_menu)
		return 1;
	if (o == g_tp_onay || o == g_ub_onay)
		return 1;
	return 0;
}

static void kirpma_denetle(lv_obj_t *c, lv_obj_t *ata, const char *ekran)
{
	const char *txt;
	const lv_font_t *fnt;
	lv_area_t ca, pa;
	int32_t lh, ch, ph;

	if (!c || !ata || !lv_obj_check_type(c, &lv_label_class))
		return;
	txt = lv_label_get_text(c);
	if (!txt || !txt[0])
		return;
	/* Uzun metinli kaydirilabilir kutulari haric tut (bilincli scroll) */
	if (lv_obj_has_flag(ata, LV_OBJ_FLAG_SCROLLABLE) && (lv_obj_get_scroll_dir(ata) & LV_DIR_VER))
		return;
	fnt = lv_obj_get_style_text_font(c, LV_PART_MAIN);
	if (!fnt)
		return;
	lh = lv_font_get_line_height(fnt);
	lv_obj_get_coords(c, &ca);
	lv_obj_get_coords(ata, &pa);
	ch = ca.y2 - ca.y1 + 1;
	ph = pa.y2 - pa.y1 + 1;
	if ((ch > 0 && ch + 3 < lh) || (ph > 0 && ph + 2 < lh) ||
	    (ca.y2 > pa.y2 + 3) || (ca.y1 < pa.y1 - 3)) {
		g_kirpma_say++;
		printf("KIRPMA_HATA ekran=%s metin=\"%.32s\" ch=%d ph=%d lh=%d cy=(%d..%d) py=(%d..%d)\n",
		       ekran, txt, (int)ch, (int)ph, (int)lh,
		       (int)ca.y1, (int)ca.y2, (int)pa.y1, (int)pa.y2);
	}
}

static void cakisma_agac_tara(lv_obj_t *ata, const char *ekran)
{
	uint32_t n, i, j;
	lv_area_t ar[48];
	uint32_t vn = 0;

	if (!ata || lv_obj_has_flag(ata, LV_OBJ_FLAG_HIDDEN))
		return;
	n = lv_obj_get_child_count(ata);
	for (i = 0; i < n && vn < 48; i++) {
		lv_obj_t *c = lv_obj_get_child(ata, (int32_t)i);
		if (!c || lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN))
			continue;
		if (!cakisma_yoksay(c)) {
			lv_area_t a;
			lv_obj_get_coords(c, &a);
			if (a.x2 - a.x1 >= 8 && a.y2 - a.y1 >= 8)
				ar[vn++] = a;
			kirpma_denetle(c, ata, ekran);
		}
		cakisma_agac_tara(c, ekran);
	}
	for (i = 0; i < vn; i++) {
		for (j = i + 1; j < vn; j++) {
			int32_t ox = LV_MIN(ar[i].x2, ar[j].x2) - LV_MAX(ar[i].x1, ar[j].x1);
			int32_t oy = LV_MIN(ar[i].y2, ar[j].y2) - LV_MAX(ar[i].y1, ar[j].y1);
			if (ox > 6 && oy > 6) {
				g_cakisma_say++;
				printf("CAKISMA_HATA ekran=%s dx=%d dy=%d a=(%d,%d-%d,%d) b=(%d,%d-%d,%d)\n",
				       ekran, (int)ox, (int)oy,
				       (int)ar[i].x1, (int)ar[i].y1, (int)ar[i].x2, (int)ar[i].y2,
				       (int)ar[j].x1, (int)ar[j].y1, (int)ar[j].x2, (int)ar[j].y2);
			}
		}
	}
}

static void goruntu_denetle(const char *yol_p, int yon, const char *ad)
{
	lv_obj_t *kok = g_scr;
	lv_refr_now(g_disp);
	if (g_sayfa == 1 && g_yon && g_ay_ekran_kap && !lv_obj_has_flag(g_ay_ekran_kap, LV_OBJ_FLAG_HIDDEN))
		cakisma_agac_tara(g_ay_ekran_kap, ad);
	cakisma_agac_tara(kok, ad);
	goruntu_ppm_yaz(yol_p, yon);
}

static void goruntu_cek(const char *dizin)
{
	static const char *const yad[3] = { "dikey", "yatay_sol", "yatay_sag" };
	static const char *const tad[2] = { "koyu", "renkli" };
	static const char *const ay_ad[AYAR_BOLUM_N] = {
		"ayar_pil", "ayar_ekran", "ayar_wifi", "ayar_bt", "ayar_wdisp",
		"ayar_wssh", "ayar_host", "ayar_usb", "ayar_sistem"
	};
	char yol_p[320], ad_b[96];

	mkdir(dizin, 0755);
	g_goruntu_modu = 1;
	g_cakisma_say = 0;
	g_kirpma_say = 0;
	/* Maskeli ornek durum verisi (hicbir gercek SSID/MAC/IP/seri yok!) */
	g_p.var = 1; g_p.yuzde = 74; g_p.mv = 3920; g_p.ibat_var = 1; g_p.ibat = -240;
	g_p.c_var = 1; g_p.c10 = 312; g_p.sarj = 0; g_p.kip = 1; g_p.kap_mah = 3291;
	g_gsn = 1; g_cpu = 44;
	g_w.bagli = 1; g_w.dbm_var = 1; g_w.dbm = -54; g_w.yas_var = 1; g_w.yas_sn = 12;
	g_wdisp.etkin = 1; snprintf(g_wdisp.durum, sizeof(g_wdisp.durum), "bekliyor");
	snprintf(g_wdisp.kaynak, sizeof(g_wdisp.kaynak), "Ornek-PC");
	snprintf(g_wdisp.olcek, sizeof(g_wdisp.olcek), "sigdir");
	snprintf(g_wdisp.mod, sizeof(g_wdisp.mod), "720p60");
	snprintf(g_wdisp.uibc, sizeof(g_wdisp.uibc), "dokun");
	snprintf(g_wdisp.akicilik, sizeof(g_wdisp.akicilik), "hizli");
	snprintf(g_wdisp.yanpanel, sizeof(g_wdisp.yanpanel), "acik");
	g_wdisp.yenile = 1; g_wdisp.kalan = 490;
	g_bt.etkin = 1; g_bt.hci0 = 1; g_bt.cihaz_say = 2;
	snprintf(g_bt.cihaz[0], sizeof(g_bt.cihaz[0]), "Ornek Kulaklik");
	snprintf(g_bt.cihaz[1], sizeof(g_bt.cihaz[1]), "Ornek Klavye");
	g_wt_n = 3;
	snprintf(g_wt_ag[0].ssid, sizeof(g_wt_ag[0].ssid), "Ornek-Ag-5G"); g_wt_ag[0].kanal = 36; g_wt_ag[0].bant = 5; g_wt_ag[0].rssi = -52; snprintf(g_wt_ag[0].guv, sizeof(g_wt_ag[0].guv), "WPA2");
	snprintf(g_wt_ag[1].ssid, sizeof(g_wt_ag[1].ssid), "Ornek-Ag-2G"); g_wt_ag[1].kanal = 6; g_wt_ag[1].bant = 2; g_wt_ag[1].rssi = -64; snprintf(g_wt_ag[1].guv, sizeof(g_wt_ag[1].guv), "WPA2");
	snprintf(g_wt_ag[2].ssid, sizeof(g_wt_ag[2].ssid), "Misafir-Ag"); g_wt_ag[2].kanal = 11; g_wt_ag[2].bant = 2; g_wt_ag[2].rssi = -76; snprintf(g_wt_ag[2].guv, sizeof(g_wt_ag[2].guv), "WPA3");
	g_wssh.acik = 1; g_wssh.dinliyor = 1; g_wssh.port = 2222; g_wssh.anahtar_say = 1;
	snprintf(g_wssh.ip, sizeof(g_wssh.ip), "192.0.2.51");
	g_wssh_n = 1; g_wssh_a[0].idx = 1; g_wssh_a[0].korumali = 1;
	snprintf(g_wssh_a[0].ad, sizeof(g_wssh_a[0].ad), "ornek@masaustu");
	snprintf(g_wssh_a[0].fp, sizeof(g_wssh_a[0].fp), "SHA256:ORNEKPARMAKIZI");
	g_host.var = 1; g_host.kesinti = 0; g_host.yas_sn = 18; g_host.ram_bos = 8192; g_host.ram_top = 16384;
	snprintf(g_host.yuk1, sizeof(g_host.yuk1), "0.35");
	snprintf(g_host.cpu_c, sizeof(g_host.cpu_c), "48.0");
	g_host.veri_yuzde = 42u;
	snprintf(g_host.srv, sizeof(g_host.srv), "2/2");

	yazi_if(g_saat, "09:15"); yazi_if(g_baslik, "09:15"); yazi_if(g_tarih, "26 Aralık Cumartesi");
	yazi_if(g_pil_et, "%74"); yazi_if(g_pil_yazi, "31,2 °C · 3,92 V");
	yazi_if(g_ana_dur_v[0], "%74 · Harici"); yazi_if(g_ana_dur_v[1], "Bağlı · −54 dBm");
	yazi_if(g_ana_dur_v[2], "44 °C"); yazi_if(g_ana_dur_v[3], "3 sa 15 dk");
	wdisp_kart_guncelle();
	makro_yukle();
	g_hid_gonderim = 1;

	for (int ti = 0; ti < 2; ti++) {
	g_ti = ti;
	for (int y = 0; y < 2; y++) {
		g_yon = y;
		yon_duzen_uygula();
		tema_uygula();

		/* 1. Ana sayfa */
		sayfa_ac(0);
		wdisp_kart_guncelle();
		snprintf(yol_p, sizeof(yol_p), "%s/%s_01_ana_%s.ppm", dizin, tad[ti], yad[y]);
		snprintf(ad_b, sizeof(ad_b), "%s_ana_%s", tad[ti], yad[y]);
		goruntu_denetle(yol_p, y, ad_b);

		/* 2. Makro (Makrolar + Dokunmatik yuzey) */
		g_mk_sek = 0;
		sayfa_ac(5);
		makro_ui();
		snprintf(yol_p, sizeof(yol_p), "%s/%s_02_makro_%s.ppm", dizin, tad[ti], yad[y]);
		snprintf(ad_b, sizeof(ad_b), "%s_makro_%s", tad[ti], yad[y]);
		goruntu_denetle(yol_p, y, ad_b);

		if (y > 0) {
			g_mk_sek = 1;
			makro_ui();
		} else {
			sayfa_ac(6);
		}
		snprintf(yol_p, sizeof(yol_p), "%s/%s_03_dokunmatik_%s.ppm", dizin, tad[ti], yad[y]);
		snprintf(ad_b, sizeof(ad_b), "%s_dokunmatik_%s", tad[ti], yad[y]);
		goruntu_denetle(yol_p, y, ad_b);
		g_mk_sek = 0;

		/* 3. Kablosuz ekran (tam sayfa) */
		sayfa_ac(10);
		wdisp_boya();
		snprintf(yol_p, sizeof(yol_p), "%s/%s_04_wdisp_%s.ppm", dizin, tad[ti], yad[y]);
		snprintf(ad_b, sizeof(ad_b), "%s_wdisp_%s", tad[ti], yad[y]);
		goruntu_denetle(yol_p, y, ad_b);

		/* 4. Ayarlar (dikeyde ana + alt sayfalar, yatayda 9 bolumlu iki bolmeli) */
		if (y == 0) {
			sayfa_ac(1);
			snprintf(yol_p, sizeof(yol_p), "%s/%s_05_ayarlar_%s.ppm", dizin, tad[ti], yad[y]);
			snprintf(ad_b, sizeof(ad_b), "%s_ayarlar_%s", tad[ti], yad[y]);
			goruntu_denetle(yol_p, y, ad_b);
			int ds[7] = { 2, 8, 11, 9, 7, 3, 4 };
			const char *dn[7] = { "ayar_pil", "ayar_wifi", "ayar_bt", "ayar_wssh", "ayar_host", "ayar_usb", "ayar_sistem" };
			for (int k = 0; k < 7; k++) {
				sayfa_ac(ds[k]);
				if (ds[k] == 8) {
					g_wt_n = 3;
					yazi_if(g_wt_bilgi, "Seç ve bağlan · BSSID gizli · 3 ağ");
					for (int j = 0; j < g_wt_n; j++) {
						lv_obj_remove_flag(g_wt_kart[j], LV_OBJ_FLAG_HIDDEN);
						yazi_if(g_wt_ssid[j], g_wt_ag[j].ssid);
						yazi_if(g_wt_alt[j], j == 0 ? "Kanal 36 · 5 GHz · WPA2" : "Kanal 6 · 2,4 GHz · WPA2");
						yazi_if(g_wt_dbm[j], j == 0 ? "−52 dBm" : (j == 1 ? "−64 dBm" : "−76 dBm"));
					}
					lv_obj_add_flag(g_wt_bos, LV_OBJ_FLAG_HIDDEN);
					wtara_boya();
				}
				snprintf(yol_p, sizeof(yol_p), "%s/%s_06_%s_%s.ppm", dizin, tad[ti], dn[k], yad[y]);
				snprintf(ad_b, sizeof(ad_b), "%s_%s_%s", tad[ti], dn[k], yad[y]);
				goruntu_denetle(yol_p, y, ad_b);
			}
		} else {
			for (int b = 0; b < AYAR_BOLUM_N; b++) {
				g_ay_bolum = b;
				sayfa_ac(1);
				if (b == 2) {
					g_wt_n = 3;
					yazi_if(g_wt_bilgi, "Seç ve bağlan · BSSID gizli · 3 ağ");
					for (int j = 0; j < g_wt_n; j++) {
						lv_obj_remove_flag(g_wt_kart[j], LV_OBJ_FLAG_HIDDEN);
						yazi_if(g_wt_ssid[j], g_wt_ag[j].ssid);
						yazi_if(g_wt_alt[j], j == 0 ? "Kanal 36 · 5 GHz · WPA2" : "Kanal 6 · 2,4 GHz · WPA2");
						yazi_if(g_wt_dbm[j], j == 0 ? "−52 dBm" : (j == 1 ? "−64 dBm" : "−76 dBm"));
					}
					lv_obj_add_flag(g_wt_bos, LV_OBJ_FLAG_HIDDEN);
					wtara_boya();
				}
				snprintf(yol_p, sizeof(yol_p), "%s/%s_06_%s_%s.ppm", dizin, tad[ti], ay_ad[b], yad[y]);
				snprintf(ad_b, sizeof(ad_b), "%s_%s_%s", tad[ti], ay_ad[b], yad[y]);
				goruntu_denetle(yol_p, y, ad_b);
			}
		}

		/* 5. Araclar (Ana + Cevre + Ag + NFC + Modal) */
		g_ar_gorunum = 0; g_ar_bilgi_acik = 0; g_ar_mod = 0; g_ar_nfc_acik = 0; g_hid_gonderim = 0;
		sayfa_ac(12); arac_sekme_yenile(0);
		snprintf(yol_p, sizeof(yol_p), "%s/%s_07_araclar_ana_%s.ppm", dizin, tad[ti], yad[y]);
		snprintf(ad_b, sizeof(ad_b), "%s_araclar_ana_%s", tad[ti], yad[y]);
		goruntu_denetle(yol_p, y, ad_b);

		g_ar_gorunum = 1; g_ar_sek = 1; g_ar_cevre_alt = 0; g_ar_mod = 0; arac_sekme_yenile(0);
		snprintf(yol_p, sizeof(yol_p), "%s/%s_08_cevre_wifi_%s.ppm", dizin, tad[ti], yad[y]);
		snprintf(ad_b, sizeof(ad_b), "%s_cevre_wifi_%s", tad[ti], yad[y]);
		goruntu_denetle(yol_p, y, ad_b);

		g_ar_cevre_alt = 1; arac_sekme_yenile(0);
		snprintf(yol_p, sizeof(yol_p), "%s/%s_09_cevre_ble_%s.ppm", dizin, tad[ti], yad[y]);
		snprintf(ad_b, sizeof(ad_b), "%s_cevre_ble_%s", tad[ti], yad[y]);
		goruntu_denetle(yol_p, y, ad_b);

		g_ar_sek = 2; g_ar_ag_gorunum = 0; g_ar_mod = 0; arac_sekme_yenile(0);
		snprintf(yol_p, sizeof(yol_p), "%s/%s_10_ag_cihazlar_%s.ppm", dizin, tad[ti], yad[y]);
		snprintf(ad_b, sizeof(ad_b), "%s_ag_cihazlar_%s", tad[ti], yad[y]);
		goruntu_denetle(yol_p, y, ad_b);

		arac_ag_detay_ac("198.51.100.10", "Makine-A");
		snprintf(yol_p, sizeof(yol_p), "%s/%s_11_ag_detay_%s.ppm", dizin, tad[ti], yad[y]);
		snprintf(ad_b, sizeof(ad_b), "%s_ag_detay_%s", tad[ti], yad[y]);
		goruntu_denetle(yol_p, y, ad_b);
		g_ar_mod = 0;

		/* 6. Modem modu (Router + Ag bilgisi duz metin parola + QR) */
		snprintf(g_md.durum, sizeof(g_md.durum), "ROUTER_ACIK");
		g_md.sim = 1; snprintf(g_md.rat, sizeof(g_md.rat), "LTE"); snprintf(g_md.bant, sizeof(g_md.bant), "B1");
		g_md.rsrp = -96; g_md.sinr = 8; g_md.pa_mc = 41500; g_md.router = 1; g_md.istemci = 2;
		g_md.kanal = 36; snprintf(g_md.bant_ap, sizeof(g_md.bant_ap), "5G");
		g_md.oturum_b = 42ULL * 1048576ULL; g_md.toplam_b = 310ULL * 1048576ULL; g_md.esik_b = 0ULL;
		g_md_qr_acik = 0; g_md_qr_goster = 0;
		sayfa_ac(13); modem_boya();
		snprintf(yol_p, sizeof(yol_p), "%s/%s_12_modem_router_%s.ppm", dizin, tad[ti], yad[y]);
		snprintf(ad_b, sizeof(ad_b), "%s_modem_router_%s", tad[ti], yad[y]);
		goruntu_denetle(yol_p, y, ad_b);

		g_md_qr_acik = 1; g_md_qr_goster = 1;
		modem_qr_guncelle(); modem_boya();
		snprintf(yol_p, sizeof(yol_p), "%s/%s_13_modem_qr_%s.ppm", dizin, tad[ti], yad[y]);
		snprintf(ad_b, sizeof(ad_b), "%s_modem_qr_%s", tad[ti], yad[y]);
		goruntu_denetle(yol_p, y, ad_b);
		g_md_qr_acik = 0; g_md_qr_goster = 0;

		/* 7. Bilgisayarlar paneli + ferah detay */
		g_pc_n = 3;
		memset(g_pc, 0, sizeof(g_pc));
		snprintf(g_pc[0].ad, sizeof(g_pc[0].ad), "Makine-A");
		g_pc[0].online = 1; g_pc[0].latency_ms = 14; g_pc[0].last_seen_ts = 1798470000L;
		snprintf(g_pc[0].cpu_ad, sizeof(g_pc[0].cpu_ad), "Core i7"); snprintf(g_pc[0].gpu_ad, sizeof(g_pc[0].gpu_ad), "GPU-A");
		g_pc[0].cpu_10 = 184; g_pc[0].cpu_t10 = 640; g_pc[0].ram_10 = 425; g_pc[0].ram_u = 6963; g_pc[0].ram_t = 16384;
		g_pc[0].gpu_var = 1; g_pc[0].gpu_u10 = 120; g_pc[0].gpu_t10 = 460; g_pc[0].pil_var = 1; g_pc[0].pil_pct = 86; g_pc[0].pil_sarj = 1;
		snprintf(g_pc[0].disk, sizeof(g_pc[0].disk), "/ 54%% (210 GB bos)"); snprintf(g_pc[0].net_tip, sizeof(g_pc[0].net_tip), "Wi-Fi");
		g_pc[0].net_d10 = 45; g_pc[0].net_u10 = 12; g_pc[0].uptime_s = 18400;
		snprintf(g_pc[1].ad, sizeof(g_pc[1].ad), "Makine-B");
		g_pc[1].online = 1; g_pc[1].latency_ms = 8; g_pc[1].last_seen_ts = 1798470000L;
		snprintf(g_pc[1].cpu_ad, sizeof(g_pc[1].cpu_ad), "Core i7-7700HQ"); snprintf(g_pc[1].gpu_ad, sizeof(g_pc[1].gpu_ad), "GTX 1060");
		g_pc[1].cpu_10 = 120; g_pc[1].cpu_t10 = 580; g_pc[1].ram_10 = 250; g_pc[1].ram_u = 8192; g_pc[1].ram_t = 32768;
		g_pc[1].gpu_var = 1; g_pc[1].gpu_u10 = 0; g_pc[1].gpu_t10 = 430;
		snprintf(g_pc[2].ad, sizeof(g_pc[2].ad), "Makine-C");
		g_pc[2].online = 0; g_pc[2].last_seen_ts = 1798469100L;
		snprintf(g_pc[2].hata, sizeof(g_pc[2].hata), "Ulaşılamıyor");
		g_pc_det_idx = -1;
		sayfa_ac(14); pc_boya();
		snprintf(yol_p, sizeof(yol_p), "%s/%s_14_bilgisayarlar_%s.ppm", dizin, tad[ti], yad[y]);
		snprintf(ad_b, sizeof(ad_b), "%s_bilgisayarlar_%s", tad[ti], yad[y]);
		goruntu_denetle(yol_p, y, ad_b);

		g_pc_det_idx = 0; pc_boya();
		snprintf(yol_p, sizeof(yol_p), "%s/%s_15_bilgisayarlar_detay_%s.ppm", dizin, tad[ti], yad[y]);
		snprintf(ad_b, sizeof(ad_b), "%s_bilgisayarlar_detay_%s", tad[ti], yad[y]);
		goruntu_denetle(yol_p, y, ad_b);
		g_pc_det_idx = -1;

		/* 8. Pil > Mobil onay acik + Hizli sarj (9 V) — ust uste binme denetimi */
		fcp_durum_coz("durum=0 etiket=FCP_9V_HAZIR istek=0 kilit=0 dcp=1 fcp=1 vbus_var=1 vbus_mv=5040 iin_ma=1500 ichg_ma=500 ibat_ma=-480 vbat_mv=3890 pil_mc=26800 chip_mc=35400 soc_mc=39200 neden=kapali-5v", &g_fcp);
		sayfa_ac(2); sayfa_yenile();
		kip_iste(2);
		snprintf(yol_p, sizeof(yol_p), "%s/%s_16_pil_mobil_onay_%s.ppm", dizin, tad[ti], yad[y]);
		snprintf(ad_b, sizeof(ad_b), "%s_pil_mobil_onay_%s", tad[ti], yad[y]);
		goruntu_denetle(yol_p, y, ad_b);
		kip_vazgec();
	}
	}
	printf("GORUNTU_TAMAM dizin=%s CAKISMA_TOPLAM=%d KIRPMA_TOPLAM=%d\n",
	       dizin, g_cakisma_say, g_kirpma_say);
}

/* ---------------------------------------------------------------- ana */
int main(int argc, char **argv)
{
	int konsol = 1, i, dene_modu = 0;
	const char *goruntu_dir = NULL;
	long sure = 0, bitis = 0;
	uint8_t *tampon;
	size_t tboy;
	struct sigaction sa;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--konsol-yok")) konsol = 0;
		else if (!strcmp(argv[i], "--konsol-metin")) { konsol_mod(KD_TEXT); return 0; }
		else if (!strcmp(argv[i], "--dene")) dene_modu = 1;
		else if (!strcmp(argv[i], "--goruntu") && i + 1 < argc) { goruntu_dir = argv[++i]; konsol = 0; }
		else if (!strcmp(argv[i], "--sure") && i + 1 < argc) sure = strtol(argv[++i], NULL, 10);
		else { fprintf(stderr, "kullanim: kk-kabuk [--konsol-yok] [--sure SN] | --konsol-metin | --dene\n"); return 2; }
	}
	if (getenv("KK_FB_SINAMA"))
		konsol = 0;
	tz_kur(1);	/* saat yalniz kabukta Istanbul; sistem/kayit UTC kalir */
	if (goruntu_dir) {
		g_fb.w = 1080; g_fb.h = 2312; g_fb.satir = 1080 * 4;
		g_fb.boy = (size_t)g_fb.satir * g_fb.h;
		g_fb.p = (uint8_t *)calloc(1, g_fb.boy);
		g_fb.fd = -1;
		if (!g_fb.p) return 1;
	} else if (!dene_modu && fb_ac() < 0)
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
	tboy = (size_t)2312 * 120 * 4;	/* hem dikey (1080) hem yatay (2312) icin serit tamponu */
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
	lv_indev_set_scroll_limit(g_indev, DOKUN_ESIK_PX);
	lv_indev_add_event_cb(g_indev, sw_cb, LV_EVENT_PRESSED, NULL);
	lv_indev_add_event_cb(g_indev, sw_cb, LV_EVENT_PRESSING, NULL);
	lv_indev_add_event_cb(g_indev, sw_cb, LV_EVENT_RELEASED, NULL);
	lv_indev_add_event_cb(g_indev, sw_cb, LV_EVENT_CLICKED, NULL);
	lv_indev_add_event_cb(g_indev, sw_cb, LV_EVENT_LONG_PRESSED, NULL);
	lv_timer_set_period(lv_indev_get_read_timer(g_indev), 60000);

	g_ti = tema_oku();
	g_yon = yon_oku_dosya();
	g_yon_oto = yon_oto_oku();
	if (goruntu_dir)
		g_accel_var = 1;
	else
		accel_hazirla_yokla();
	g_par_kalici = par_dosya_oku();
	kilit_yukle();
	titresim_dokun_yukle();
	makro_yukle();
	hid_anahtar_yaz(0);	/* acilista her zaman kapali (guvenlik) */
	arayuz_kur();
	yon_dugme_diz(g_yseg, KENAR, 540, KART_W, 92, 16);
	yon_dugme_diz(g_yseg2, 40, 788, KART_W - 80, 92, 16);
	if (goruntu_dir) {
		goruntu_cek(goruntu_dir);
		free(g_fb.p);
		return 0;
	}
	if (g_yon != YON_DIKEY)
		yon_duzen_uygula();
	{
		char wb[64];
		(void)wdisp_komut("acilis-geri", wb, sizeof(wb));
	}
	bt_yenile();
	host_oku(&g_host, time(NULL));
	host_ui();
	makro_ui();
	tema_uygula();
	g_pasif = drm_askida() || parlak_oku() == 0;
	g_dis_ekran = dis_ekran_aktif();
	if (g_pasif || g_dis_ekran)
		inv_ayarla(0);
	girdi_tara();
	g_son_sensor = g_son_pil = -100;	/* G165-C2: acilisin 0. sn'sinde ana sayfa durum kutulari hemen dolsun */
	g_tik_t = lv_timer_create(tik_cb, g_pasif ? TIK_PASIF_MS : TIK_AKTIF_MS, NULL);
	g_accel_t = lv_timer_create(accel_tik_cb, 250, NULL);
	lv_timer_pause(g_accel_t);
	accel_senkron();
	tik_cb(NULL);	/* ilk degerler */

	if (konsol)
		konsol_mod(KD_GRAPHICS);
	if (sure > 0)
		bitis = (long)(mono_ms() / 1000) + sure;

	while (!g_dur) {
		struct pollfd pf[MAXG];
		int n = 0, ms, gelen = 0;
		uint32_t t0_lv = mono_ms();
		uint32_t gec = lv_timer_handler();
		uint32_t dt_lv = mono_ms() - t0_lv;
		if (dt_lv > 100u)
			kk_stall_kaydet("lv_timer_handler", dt_lv);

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

	/* G158-A4: kabuk yeniden baslarken Win+K durdurulmaz; Baslat/Durdur kalici hatirlanir */
	accel_ac(0);
	hid_anahtar_yaz(0);
	maske_yaz(0);
	uyanik_sil();
	if (konsol)
		konsol_mod(KD_TEXT);
	if (g_tty >= 0)
		close(g_tty);
	return 0;
}
