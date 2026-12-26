/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G162-C: Win+K Sigdir kipinde Yan Panel v2 (tam 196x1080 sol bilgi + sag kontrol bandi).
 * - P30 Lite fiziksel panel 1080x2312; Sigdir 16:9 alani y=196..2116 (1080x1920).
 * - Iki bant da tam yukseklik (1080 px) ve tam genislikte (196 px):
 *     * Ust bant: x=0..1080, y=0..196    (centik y=0..76, orta x=470..610)
 *     * Alt bant: x=0..1080, y=2116..2312
 * - Yone gore yer degistirir:
 *     * yatay == 1 (yatay_sag / 90° CW):  SOL = Ust bant, SAG = Alt bant
 *     * yatay == 2 (yatay_sol / 270° CW): SOL = Alt bant, SAG = Ust bant
 * - Yazi tipi: 4-bpp antialias Turkce TTF (0x20-0x7E, 0xA0-0x17F) + LVGL montserrat_36 simgeleri (kk_yp_font.h).
 * - Windows logosu 4 kare (2x2) olarak cizilir; dBm yazisi yok (yalniz 4 sinyal cubugu).
 * - Renkler: zemin #1E1E1E, dugme #2C2C2C, basili #444444, yazi #EFEFEF, ikincil #B3B3B3, vurgu #378ADD, Kes #E24B4A.
 */
#ifndef KK_YAN_PANEL_H
#define KK_YAN_PANEL_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include "kk_yp_font.h"

#define KK_YP_W		196u	/* Kullanici bakisinda genislik (ekran Y ekseni: 0..196 ve 2116..2312) */
#define KK_YP_H		1080u	/* Kullanici bakisinda yukseklik (ekran X ekseni: 0..1080) */
#define KK_YP_X0	0u
#define KK_YP_UST_Y0	0u
#define KK_YP_ALT_Y0	2116u
#define KK_YP_PAD_Y	24u	/* Yuvarlak koselerden guvenli ust/alt pay (uy=24..1056, ic=1032 px) */
#define KK_YP_PAD_X	8u	/* Kutu kenar payi (ux=8..188, 180 px genislik) */
#define KK_YP_GAP_SOL	10u
#define KK_YP_GAP_SAG	6u
#define KK_YP_KUTU_R	12u
#define KK_YP_DUGME_N	7
#define KK_YP_KART_W	680u	/* G164-F1: en cok 700x600 px kucuk kart */
#define KK_YP_KART_H	560u
#define KK_YP_KART_UX	208u	/* Sol bandin hemen yaninda (kullanici X: 208..888) */
#define KK_YP_KART_UY	220u	/* Kullanici Y: 220..780 */

/* Renk paleti (BGRA LE 0xAARRGGBB -> prog_cur shader c.b,c.g,c.r,c.a) */
#define KK_YP_COL_ZEMIN		0xFF1E1E1Eu
#define KK_YP_COL_DUGME		0xFF2C2C2Cu
#define KK_YP_COL_BASILI	0xFF444444u
#define KK_YP_COL_SONUK_BG	0xFF232323u
#define KK_YP_COL_YAZI		0xFFEFEFEFu
#define KK_YP_COL_IKINCIL	0xFFB3B3B3u
#define KK_YP_COL_SONUK_TX	0xFF5E5E5Eu
#define KK_YP_COL_VURGU		0xFF378ADDu
#define KK_YP_COL_KES		0xFFE24B4Au
#define KK_YP_COL_KES_BAS	0xFFB83232u
#define KK_YP_COL_CUBUK_BOS	0xFF444444u
#define KK_YP_COL_SARJ		0xFF4CD964u

/* LVGL yerlesik simge kod noktalari (kk_yp_f_simge) */
#define KK_YP_SYM_KES		0xF00Du	/* LV_SYMBOL_CLOSE */
#define KK_YP_SYM_ALTTAB	0xF079u	/* LV_SYMBOL_LOOP */
#define KK_YP_SYM_KOPYA		0xF0C5u	/* LV_SYMBOL_COPY */
#define KK_YP_SYM_SARJ		0xF0E7u	/* LV_SYMBOL_CHARGE */
#define KK_YP_SYM_YAPIS		0xF0EAu	/* LV_SYMBOL_PASTE */
#define KK_YP_SYM_KLAVYE	0xF11Cu	/* LV_SYMBOL_KEYBOARD */
#define KK_YP_SYM_WIFI		0xF1EBu	/* LV_SYMBOL_WIFI */
#define KK_YP_SYM_PIL_TAM	0xF240u	/* LV_SYMBOL_BATTERY_FULL */
#define KK_YP_SYM_PIL_3		0xF241u	/* LV_SYMBOL_BATTERY_3 */
#define KK_YP_SYM_PIL_2		0xF242u	/* LV_SYMBOL_BATTERY_2 */
#define KK_YP_SYM_PIL_1		0xF243u	/* LV_SYMBOL_BATTERY_1 */
#define KK_YP_SYM_PIL_BOS	0xF244u	/* LV_SYMBOL_BATTERY_EMPTY */

enum kk_yp_dugme {
	KK_YP_WIN = 0,
	KK_YP_ALTTAB = 1,
	KK_YP_KOPYA = 2,
	KK_YP_YAPIS = 3,
	KK_YP_KLAVYE = 4,
	KK_YP_ANAEKRAN = 5,
	KK_YP_KES = 6
};

enum kk_yp_kart_tip {
	KK_YP_KART_YOK = 0,
	KK_YP_KART_PIL = 1,
	KK_YP_KART_WIFI = 2
};

enum kk_yp_kart_eylem {
	KK_YP_KE_DIS = 0,	/* Kart disi -> kapat */
	KK_YP_KE_IC = 1,	/* Kart ici bos alan -> yut */
	KK_YP_KE_SUNUCU = 10,	/* Pil karti: Sunucu kipi */
	KK_YP_KE_MOBIL = 11,	/* Pil karti: Mobil kipi */
	KK_YP_KE_WIFI_DEG = 20	/* Wi-Fi karti: Agi degistir */
};

struct kk_yp_durum {
	int gorunur;		/* 1 = Sigdir + yanpanel_acik + yatay != 0 (sol + sag) */
	int sag_gorunur;	/* 1 = Sag bant gorunur (yanpanel acik VEYA 5 sn gecici kaydirma) */
	int yatay;		/* 1 = yatay_sag (SOL=ust/centikli, SAG=alt), 2 = yatay_sol (SOL=alt, SAG=ust/centikli) */
	int uibc_hazir;		/* 1 = UIBC TCP bagli -> ilk 5 dugme etkin */
	int basili_dugme;	/* -1 veya 0..6 */

	/* Sol bant verileri */
	char saat[8];		/* "HH:MM" (Europe/Istanbul) */
	char tarih[16];		/* "25 Ara" (Turkce kisa tarih) */
	int pil_yuzde;		/* 0..100, -1=bilinmiyor */
	char pil_durum;		/* '+' sarj, '=' dolu, '-' pil, '?' */
	int wifi_freq;		/* MHz (5500 / 2452 / 0) */
	int wifi_rssi;		/* dBm (yalniz cubuk hesabi; ekrana dBm yazilmaz!) */
	int soc_c;		/* °C */

	/* G164-F1: Kucuk kart durumu (Pil / Wi-Fi) */
	int kart_tip;		/* enum kk_yp_kart_tip */
	int pil_mv;		/* mV */
	int pil_ma;		/* anlik akim mA (+ sarj, - desarj) */
	int pil_ort_ma;		/* son ~2,5 dk ortalama akim mA */
	int pil_temp_x10;	/* pil sicakligi x10 °C */
	int pil_vbus;		/* 1 = USB/adaptor var */
	int sarj_kip;		/* 0 = sunucu, 1 = mobil */
	int sarj_onay_kip;	/* -1 = yok, 0 = sunucu onay bekliyor, 1 = mobil onay bekliyor */
	int sarj_onay_kalan;	/* 1..10 sn geri sayim */
	char wifi_ssid[48];	/* YALNIZ cihaz ekraninda (Kural 22a); gunluge ASLA yazilmaz! */

	unsigned long surum;
	unsigned long kart_surum;
	uint32_t sol_px[KK_YP_W * KK_YP_H];
	uint32_t sag_px[KK_YP_W * KK_YP_H];
	uint32_t kart_px[KK_YP_KART_W * KK_YP_KART_H];
};

static inline uint32_t kk_yp_karistir(uint32_t bg, uint32_t fg, uint8_t a4)
{
	if (a4 == 0u) return bg;
	if (a4 >= 15u) return fg;
	uint32_t inv = 15u - (uint32_t)a4;
	uint32_t r = ((((bg >> 16) & 0xFFu) * inv + ((fg >> 16) & 0xFFu) * a4 + 7u) / 15u);
	uint32_t g = ((((bg >> 8)  & 0xFFu) * inv + ((fg >> 8)  & 0xFFu) * a4 + 7u) / 15u);
	uint32_t b = ((((bg)       & 0xFFu) * inv + ((fg)       & 0xFFu) * a4 + 7u) / 15u);
	return 0xFF000000u | (r << 16) | (g << 8) | b;
}

static inline void kk_yp_kutu(uint32_t *buf, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, uint32_t col)
{
	for (uint32_t y = y0; y < y0 + h && y < KK_YP_H; y++) {
		uint32_t *row = buf + y * KK_YP_W;
		for (uint32_t x = x0; x < x0 + w && x < KK_YP_W; x++)
			row[x] = col;
	}
}

static inline void kk_yp_yuvarlak_kutu(uint32_t *buf, uint32_t x0, uint32_t y0,
				       uint32_t w, uint32_t h, uint32_t r, uint32_t col)
{
	if (r * 2u > w) r = w / 2u;
	if (r * 2u > h) r = h / 2u;
	int r2 = (int)(r * r);

	for (uint32_t dy = 0; dy < h; dy++) {
		uint32_t py = y0 + dy;
		if (py >= KK_YP_H) break;
		uint32_t *row = buf + py * KK_YP_W;
		int cy = -1;
		if (dy < r) cy = (int)r - 1 - (int)dy;
		else if (dy >= h - r) cy = (int)dy - (int)(h - r);
		for (uint32_t dx = 0; dx < w; dx++) {
			uint32_t px = x0 + dx;
			if (px >= KK_YP_W) break;
			if (cy >= 0) {
				int cx = -1;
				if (dx < r) cx = (int)r - 1 - (int)dx;
				else if (dx >= w - r) cx = (int)dx - (int)(w - r);
				if (cx >= 0 && cx * cx + cy * cy > r2)
					continue;
			}
			row[px] = col;
		}
	}
}

static inline const struct kk_yp_glif *kk_yp_glif_bul(const struct kk_yp_yazi_tipi *ft, uint16_t cp)
{
	if (cp == 0x2013u || cp == 0x2014u)
		cp = '-';
	uint32_t lo = 0, hi = ft->n;
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2u;
		uint16_t v = ft->gl[mid].cp;
		if (v == cp) return &ft->gl[mid];
		if (v < cp) lo = mid + 1u;
		else hi = mid;
	}
	return NULL;
}

static inline uint32_t kk_yp_utf8_al(const char **ps)
{
	const unsigned char *s = (const unsigned char *)*ps;
	uint32_t cp;

	if (!s || !s[0]) return 0;
	if (s[0] < 0x80u) {
		*ps += 1;
		return s[0];
	}
	if ((s[0] & 0xE0u) == 0xC0u && (s[1] & 0xC0u) == 0x80u) {
		cp = ((uint32_t)(s[0] & 0x1Fu) << 6) | (uint32_t)(s[1] & 0x3Fu);
		*ps += 2;
		return cp;
	}
	if ((s[0] & 0xF0u) == 0xE0u && (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u) {
		cp = ((uint32_t)(s[0] & 0x0Fu) << 12) | ((uint32_t)(s[1] & 0x3Fu) << 6) | (uint32_t)(s[2] & 0x3Fu);
		*ps += 3;
		return cp;
	}
	*ps += 1;
	return '?';
}

static inline void kk_yp_glif_ciz(uint32_t *buf, const struct kk_yp_yazi_tipi *ft,
				  const struct kk_yp_glif *g, int x0, int y0, uint32_t col)
{
	if (!g || g->w == 0 || g->h == 0) return;
	const uint8_t *bm = ft->bmp + g->off;
	uint32_t idx = 0;

	for (uint32_t r = 0; r < g->h; r++) {
		int py = y0 + (int)r;
		for (uint32_t c = 0; c < g->w; c++, idx++) {
			uint8_t byte = bm[idx >> 1];
			uint8_t a4 = (idx & 1u) ? (byte & 0x0Fu) : ((byte >> 4) & 0x0Fu);
			if (!a4) continue;
			int px = x0 + (int)c;
			if (px < 0 || px >= (int)KK_YP_W || py < 0 || py >= (int)KK_YP_H) continue;
			uint32_t *dst = &buf[(uint32_t)py * KK_YP_W + (uint32_t)px];
			*dst = kk_yp_karistir(*dst, col, a4);
		}
	}
}

static inline int kk_yp_metin_genislik(const struct kk_yp_yazi_tipi *ft, const char *s)
{
	int w = 0;
	const char *p = s;
	while (p && *p) {
		uint32_t cp = kk_yp_utf8_al(&p);
		const struct kk_yp_glif *g = kk_yp_glif_bul(ft, (uint16_t)cp);
		if (!g) g = kk_yp_glif_bul(ft, ' ');
		if (g) w += (int)g->adv;
	}
	return w;
}

static inline void kk_yp_metin_ciz(uint32_t *buf, const struct kk_yp_yazi_tipi *ft,
				   const char *s, int cx, int cy, uint32_t col)
{
	if (!s || !s[0]) return;
	int tw = kk_yp_metin_genislik(ft, s);
	int x = cx - tw / 2;
	int y_top = cy - (int)(ft->ascent + ft->descent) / 2;
	const char *p = s;

	while (*p) {
		uint32_t cp = kk_yp_utf8_al(&p);
		const struct kk_yp_glif *g = kk_yp_glif_bul(ft, (uint16_t)cp);
		if (!g) g = kk_yp_glif_bul(ft, ' ');
		if (!g) continue;
		kk_yp_glif_ciz(buf, ft, g, x + g->xoff, y_top + g->yoff, col);
		x += (int)g->adv;
	}
}

static inline void kk_yp_simge_ciz(uint32_t *buf, uint16_t cp, int cx, int cy, uint32_t col)
{
	const struct kk_yp_glif *g = kk_yp_glif_bul(&kk_yp_f_simge, cp);
	if (!g) return;
	kk_yp_glif_ciz(buf, &kk_yp_f_simge, g, cx - (int)g->w / 2, cy - (int)g->h / 2, col);
}

/* Windows logosu: 4 kare (2x2 izgarasi) */
static inline void kk_yp_win_logo_ciz(uint32_t *buf, int cx, int cy, int kare, int ara, uint32_t col)
{
	int tot = 2 * kare + ara;
	int x0 = cx - tot / 2;
	int y0 = cy - tot / 2;
	if (x0 < 0 || y0 < 0) return;
	kk_yp_kutu(buf, (uint32_t)x0, (uint32_t)y0, (uint32_t)kare, (uint32_t)kare, col);
	kk_yp_kutu(buf, (uint32_t)(x0 + kare + ara), (uint32_t)y0, (uint32_t)kare, (uint32_t)kare, col);
	kk_yp_kutu(buf, (uint32_t)x0, (uint32_t)(y0 + kare + ara), (uint32_t)kare, (uint32_t)kare, col);
	kk_yp_kutu(buf, (uint32_t)(x0 + kare + ara), (uint32_t)(y0 + kare + ara), (uint32_t)kare, (uint32_t)kare, col);
}

/* 4 kademe sinyal cubugu (dBm yazisi yok!) */
static inline void kk_yp_sinyal_cubuk_ciz(uint32_t *buf, int cx, int y_alt, int rssi, uint32_t dolu_col)
{
	int kademe = 0;
	if (rssi < 0) {
		if (rssi >= -55) kademe = 4;
		else if (rssi >= -67) kademe = 3;
		else if (rssi >= -77) kademe = 2;
		else kademe = 1;
	}
	const int cw = 12, gap = 6;
	const int yuk[4] = { 10, 17, 24, 32 };
	int tot = 4 * cw + 3 * gap;
	int x0 = cx - tot / 2;

	for (int i = 0; i < 4; i++) {
		int x = x0 + i * (cw + gap);
		int y = y_alt - yuk[i];
		uint32_t col = (i < kademe) ? dolu_col : KK_YP_COL_CUBUK_BOS;
		if (x >= 0 && y >= 0)
			kk_yp_yuvarlak_kutu(buf, (uint32_t)x, (uint32_t)y, (uint32_t)cw, (uint32_t)yuk[i], 3u, col);
	}
}

static inline uint16_t kk_yp_pil_simge(int yuzde)
{
	if (yuzde < 0) return KK_YP_SYM_PIL_2;
	if (yuzde >= 85) return KK_YP_SYM_PIL_TAM;
	if (yuzde >= 60) return KK_YP_SYM_PIL_3;
	if (yuzde >= 35) return KK_YP_SYM_PIL_2;
	if (yuzde >= 15) return KK_YP_SYM_PIL_1;
	return KK_YP_SYM_PIL_BOS;
}

/* Centik koruma ofseti: ust bant y=0..76 (orta uy=460..620) centikli.
 * yatay==1 (yatay_sag): SOL ustte -> centik sol dis kenarda (ux=0..76) -> orta kutulari +24 px saga kaydir.
 * yatay==2 (yatay_sol): SAG ustte -> centik sag dis kenarda (ux=120..196) -> orta dugmeleri -24 px sola kaydir.
 */
static inline int kk_yp_centik_cx(int ust_bant, int yatay, uint32_t y0, uint32_t h)
{
	int cx = (int)(KK_YP_W / 2u);
	if (!ust_bant)
		return cx;
	uint32_t y1 = y0 + h;
	if (y1 > 450u && y0 < 630u)
		return (yatay == 1) ? (cx + 18) : (cx - 18);
	return cx;
}

/* Ev (Ana ekran) simgesi: cati + govde + kapi */
static inline void kk_yp_ev_simge_ciz(uint32_t *buf, int cx, int cy, uint32_t col, uint32_t bg)
{
	/* Cati ucgeni (yukseklik 14, taban 34) */
	for (int dy = 0; dy < 15; dy++) {
		int hw = dy + 2;
		int py = cy - 16 + dy;
		if (py < 0 || py >= (int)KK_YP_H) continue;
		for (int dx = -hw; dx <= hw; dx++) {
			int px = cx + dx;
			if (px >= 0 && px < (int)KK_YP_W)
				buf[(uint32_t)py * KK_YP_W + (uint32_t)px] = col;
		}
	}
	/* Govde (24x16) */
	if (cx >= 12 && cy >= 2)
		kk_yp_kutu(buf, (uint32_t)(cx - 12), (uint32_t)(cy - 1), 24u, 16u, col);
	/* Kapi oyugu (8x10) */
	if (cx >= 4 && cy >= 0)
		kk_yp_kutu(buf, (uint32_t)(cx - 4), (uint32_t)(cy + 5), 8u, 10u, bg);
}

/* Genel buffer (bw x bh) icin cizim yardimcilari (G164-F1 kucuk kartlar) */
static inline void kk_yp_buf_kutu(uint32_t *buf, uint32_t bw, uint32_t bh,
				  uint32_t x0, uint32_t y0, uint32_t w, uint32_t h,
				  uint32_t r, uint32_t col)
{
	if (r * 2u > w) r = w / 2u;
	if (r * 2u > h) r = h / 2u;
	int r2 = (int)(r * r);
	for (uint32_t dy = 0; dy < h; dy++) {
		uint32_t py = y0 + dy;
		if (py >= bh) break;
		uint32_t *row = buf + py * bw;
		int cy = -1;
		if (dy < r) cy = (int)r - 1 - (int)dy;
		else if (dy >= h - r) cy = (int)dy - (int)(h - r);
		for (uint32_t dx = 0; dx < w; dx++) {
			uint32_t px = x0 + dx;
			if (px >= bw) break;
			if (cy >= 0) {
				int cx = -1;
				if (dx < r) cx = (int)r - 1 - (int)dx;
				else if (dx >= w - r) cx = (int)dx - (int)(w - r);
				if (cx >= 0 && cx * cx + cy * cy > r2)
					continue;
			}
			row[px] = col;
		}
	}
}

static inline void kk_yp_buf_glif(uint32_t *buf, uint32_t bw, uint32_t bh,
				  const struct kk_yp_yazi_tipi *ft,
				  const struct kk_yp_glif *g, int x0, int y0, uint32_t col)
{
	if (!g || g->w == 0 || g->h == 0) return;
	const uint8_t *bm = ft->bmp + g->off;
	uint32_t idx = 0;
	for (uint32_t r = 0; r < g->h; r++) {
		int py = y0 + (int)r;
		for (uint32_t c = 0; c < g->w; c++, idx++) {
			uint8_t byte = bm[idx >> 1];
			uint8_t a4 = (idx & 1u) ? (byte & 0x0Fu) : ((byte >> 4) & 0x0Fu);
			if (!a4) continue;
			int px = x0 + (int)c;
			if (px < 0 || px >= (int)bw || py < 0 || py >= (int)bh) continue;
			uint32_t *dst = &buf[(uint32_t)py * bw + (uint32_t)px];
			*dst = kk_yp_karistir(*dst, col, a4);
		}
	}
}

static inline void kk_yp_buf_metin(uint32_t *buf, uint32_t bw, uint32_t bh,
				   const struct kk_yp_yazi_tipi *ft,
				   const char *s, int x0, int cy, int ortala, uint32_t col)
{
	if (!s || !s[0]) return;
	int tw = kk_yp_metin_genislik(ft, s);
	int x = ortala ? (x0 - tw / 2) : x0;
	int y_top = cy - (int)(ft->ascent + ft->descent) / 2;
	const char *p = s;
	while (*p) {
		uint32_t cp = kk_yp_utf8_al(&p);
		const struct kk_yp_glif *g = kk_yp_glif_bul(ft, (uint16_t)cp);
		if (!g) g = kk_yp_glif_bul(ft, ' ');
		if (!g) continue;
		kk_yp_buf_glif(buf, bw, bh, ft, g, x + g->xoff, y_top + g->yoff, col);
		x += (int)g->adv;
	}
}

static inline void kk_yp_buf_simge(uint32_t *buf, uint32_t bw, uint32_t bh,
				   uint16_t cp, int cx, int cy, uint32_t col)
{
	const struct kk_yp_glif *g = kk_yp_glif_bul(&kk_yp_f_simge, cp);
	if (!g) return;
	kk_yp_buf_glif(buf, bw, bh, &kk_yp_f_simge, g, cx - (int)g->w / 2, cy - (int)g->h / 2, col);
}

static inline void kk_yp_kart_ciz(struct kk_yp_durum *yp)
{
	uint32_t *px = yp->kart_px;
	const uint32_t W = KK_YP_KART_W, H = KK_YP_KART_H;
	char b[64];

	if (yp->kart_tip == KK_YP_KART_YOK)
		return;
	/* Seffaf dis zemin + yuvarlak koyu kart + vurgu cercevesi */
	memset(px, 0, sizeof(yp->kart_px));
	kk_yp_buf_kutu(px, W, H, 0, 0, W, H, 22u, KK_YP_COL_VURGU);
	kk_yp_buf_kutu(px, W, H, 3, 3, W - 6u, H - 6u, 20u, KK_YP_COL_ZEMIN);

	if (yp->kart_tip == KK_YP_KART_PIL) {
		int sarjda = (yp->pil_durum == '+');
		uint32_t pcol = sarjda ? KK_YP_COL_SARJ :
				((yp->pil_yuzde >= 0 && yp->pil_yuzde <= 20) ? KK_YP_COL_KES : KK_YP_COL_YAZI);
		kk_yp_buf_simge(px, W, H, kk_yp_pil_simge(yp->pil_yuzde), 56, 56, pcol);
		if (yp->pil_yuzde >= 0)
			snprintf(b, sizeof(b), "Pil  %%%d", yp->pil_yuzde);
		else
			snprintf(b, sizeof(b), "Pil  --%%");
		kk_yp_buf_metin(px, W, H, &kk_yp_f_saat, b, 98, 54, 0, pcol);
		const char *dst = sarjda ? "Şarj oluyor" :
				  (yp->pil_durum == '=' ? "Dolu" :
				  (yp->pil_vbus ? "Harici güç" : "Pilde"));
		kk_yp_buf_metin(px, W, H, &kk_yp_f_etiket, dst, (int)W - 36 - kk_yp_metin_genislik(&kk_yp_f_etiket, dst), 56, 0, KK_YP_COL_IKINCIL);

		/* 2x2 bilgi kutulari: Gerilim, Sicaklik, Akim, Tahmini sure */
		const uint32_t bw = 304u, bh = 104u;
		kk_yp_buf_kutu(px, W, H, 28, 108, bw, bh, 14u, KK_YP_COL_DUGME);
		kk_yp_buf_kutu(px, W, H, 348, 108, bw, bh, 14u, KK_YP_COL_DUGME);
		kk_yp_buf_kutu(px, W, H, 28, 224, bw, bh, 14u, KK_YP_COL_DUGME);
		kk_yp_buf_kutu(px, W, H, 348, 224, bw, bh, 14u, KK_YP_COL_DUGME);

		kk_yp_buf_metin(px, W, H, &kk_yp_f_alt, "Gerilim", 48, 136, 0, KK_YP_COL_IKINCIL);
		if (yp->pil_mv > 0)
			snprintf(b, sizeof(b), "%d,%02d V", yp->pil_mv / 1000, (yp->pil_mv % 1000) / 10);
		else
			snprintf(b, sizeof(b), "-- V");
		kk_yp_buf_metin(px, W, H, &kk_yp_f_deger, b, 48, 180, 0, KK_YP_COL_YAZI);

		kk_yp_buf_metin(px, W, H, &kk_yp_f_alt, "Sıcaklık", 368, 136, 0, KK_YP_COL_IKINCIL);
		if (yp->pil_temp_x10 > 0)
			snprintf(b, sizeof(b), "%d,%d\xC2\xB0" "C", yp->pil_temp_x10 / 10, yp->pil_temp_x10 % 10);
		else
			snprintf(b, sizeof(b), "--\xC2\xB0" "C");
		kk_yp_buf_metin(px, W, H, &kk_yp_f_deger, b, 368, 180, 0, KK_YP_COL_YAZI);

		kk_yp_buf_metin(px, W, H, &kk_yp_f_alt, "Akım", 48, 252, 0, KK_YP_COL_IKINCIL);
		/* Donanim isareti: + = pilden cekilen (desarj), - = sarj */
		if (yp->pil_ma < -5)
			snprintf(b, sizeof(b), "+%d mA", -yp->pil_ma);
		else if (yp->pil_ma > 5)
			snprintf(b, sizeof(b), "-%d mA", yp->pil_ma);
		else
			snprintf(b, sizeof(b), "0 mA");
		kk_yp_buf_metin(px, W, H, &kk_yp_f_deger, b, 48, 296, 0,
				yp->pil_ma < -15 ? KK_YP_COL_SARJ : KK_YP_COL_YAZI);

		kk_yp_buf_metin(px, W, H, &kk_yp_f_alt, "Tahmini süre", 368, 252, 0, KK_YP_COL_IKINCIL);
		{
			int ort = yp->pil_ort_ma; /* + = desarj, - = sarj */
			int kap = (yp->pil_yuzde >= 0) ? (3340 * yp->pil_yuzde) / 100 : -1;
			if (kap >= 0 && !yp->pil_vbus && ort > 15) {
				int dk = (kap * 60) / ort;
				if (dk > 99 * 60) dk = 99 * 60;
				snprintf(b, sizeof(b), "~%d sa %d dk", dk / 60, dk % 60);
			} else if (kap >= 0 && sarjda && ort < -15) {
				int eks = 3340 - kap;
				int dk = (eks > 0) ? ((eks * 60) / (-ort)) : 0;
				snprintf(b, sizeof(b), "Dolma ~%dsa %ddk", dk / 60, dk % 60);
			} else if (yp->pil_vbus && ort <= 15 && ort >= -15) {
				snprintf(b, sizeof(b), "Harici güç");
			} else if (kap >= 0 && ort > 15) {
				int dk = (kap * 60) / ort;
				if (dk > 99 * 60) dk = 99 * 60;
				snprintf(b, sizeof(b), "~%d sa %d dk", dk / 60, dk % 60);
			} else if (yp->pil_vbus) {
				snprintf(b, sizeof(b), "Harici güç");
			} else {
				snprintf(b, sizeof(b), "Hesaplanıyor");
			}
			kk_yp_buf_metin(px, W, H, &kk_yp_f_etiket, b, 368, 296, 0, KK_YP_COL_YAZI);
		}

		/* Alt bolum: Sarj kipi secimi (Sunucu / Mobil) + 10 sn onay */
		kk_yp_buf_metin(px, W, H, &kk_yp_f_alt, "Şarj kipi", 32, 360, 0, KK_YP_COL_IKINCIL);
		if (yp->sarj_onay_kip >= 0 && yp->sarj_onay_kalan > 0) {
			snprintf(b, sizeof(b), "Onay için tekrar dokun (%d sn)", yp->sarj_onay_kalan);
			kk_yp_buf_metin(px, W, H, &kk_yp_f_alt, b, 180, 360, 0, KK_YP_COL_VURGU);
		}
		uint32_t s_bg = (yp->sarj_kip == 0) ? KK_YP_COL_VURGU :
				((yp->sarj_onay_kip == 0) ? KK_YP_COL_BASILI : KK_YP_COL_DUGME);
		uint32_t m_bg = (yp->sarj_kip == 1) ? KK_YP_COL_VURGU :
				((yp->sarj_onay_kip == 1) ? KK_YP_COL_BASILI : KK_YP_COL_DUGME);
		kk_yp_buf_kutu(px, W, H, 28, 392, 304, 132, 16u, s_bg);
		kk_yp_buf_kutu(px, W, H, 348, 392, 304, 132, 16u, m_bg);
		kk_yp_buf_metin(px, W, H, &kk_yp_f_deger, "Sunucu", 180, 444, 1, KK_YP_COL_YAZI);
		kk_yp_buf_metin(px, W, H, &kk_yp_f_alt, "3,84–3,93 V", 180, 486, 1, KK_YP_COL_YAZI);
		kk_yp_buf_metin(px, W, H, &kk_yp_f_deger, "Mobil", 500, 444, 1, KK_YP_COL_YAZI);
		kk_yp_buf_metin(px, W, H, &kk_yp_f_alt, "4,22–4,28 V", 500, 486, 1, KK_YP_COL_YAZI);
	} else if (yp->kart_tip == KK_YP_KART_WIFI) {
		int g5 = (yp->wifi_freq >= 4900);
		uint32_t wcol = g5 ? KK_YP_COL_VURGU : (yp->wifi_freq > 0 ? KK_YP_COL_YAZI : KK_YP_COL_SONUK_TX);
		kk_yp_buf_simge(px, W, H, KK_YP_SYM_WIFI, 58, 60, wcol);
		kk_yp_buf_metin(px, W, H, &kk_yp_f_saat, "Wi-Fi", 104, 58, 0, KK_YP_COL_YAZI);

		kk_yp_buf_kutu(px, W, H, 28, 118, W - 56u, 116u, 14u, KK_YP_COL_DUGME);
		kk_yp_buf_metin(px, W, H, &kk_yp_f_alt, "Bağlı ağ", 52, 148, 0, KK_YP_COL_IKINCIL);
		kk_yp_buf_metin(px, W, H, &kk_yp_f_deger,
				yp->wifi_ssid[0] ? yp->wifi_ssid : "Bağlı değil", 52, 194, 0, KK_YP_COL_YAZI);

		kk_yp_buf_kutu(px, W, H, 28, 252, 304u, 116u, 14u, KK_YP_COL_DUGME);
		kk_yp_buf_kutu(px, W, H, 348, 252, 304u, 116u, 14u, KK_YP_COL_DUGME);
		kk_yp_buf_metin(px, W, H, &kk_yp_f_alt, "Bant", 52, 282, 0, KK_YP_COL_IKINCIL);
		snprintf(b, sizeof(b), "%s", g5 ? "5 GHz" : (yp->wifi_freq > 0 ? "2,4 GHz" : "Yok"));
		kk_yp_buf_metin(px, W, H, &kk_yp_f_deger, b, 52, 328, 0, wcol);

		kk_yp_buf_metin(px, W, H, &kk_yp_f_alt, "Sinyal", 372, 282, 0, KK_YP_COL_IKINCIL);
		{
			const char *ss = (yp->wifi_rssi >= -55) ? "Çok iyi" :
					 (yp->wifi_rssi >= -67) ? "İyi" :
					 (yp->wifi_rssi >= -77) ? "Orta" :
					 (yp->wifi_rssi < 0 ? "Zayıf" : "Yok");
			kk_yp_buf_metin(px, W, H, &kk_yp_f_deger, ss, 372, 328, 0, KK_YP_COL_YAZI);
		}

		/* Agi degistir dugmesi (ayarlar acilir, oturum arka planda surer) */
		kk_yp_buf_kutu(px, W, H, 28, 404, W - 56u, 120u, 16u, KK_YP_COL_VURGU);
		kk_yp_buf_metin(px, W, H, &kk_yp_f_deger, "Ağı değiştir", (int)(W / 2u), 464, 1, KK_YP_COL_YAZI);
	}
	yp->kart_surum++;
}

static inline void kk_yp_ciz(struct kk_yp_durum *yp)
{
	static const char *const dugme_etk[KK_YP_DUGME_N] = {
		"Başlat", "Alt+Tab", "Kopyala", "Yapıştır", "Klavye", "Ana ekran", "Kes"
	};
	static const uint16_t dugme_sym[KK_YP_DUGME_N] = {
		0u, KK_YP_SYM_ALTTAB, KK_YP_SYM_KOPYA, KK_YP_SYM_YAPIS, KK_YP_SYM_KLAVYE, 0u, KK_YP_SYM_KES
	};
	char b1[24];
	int sol_ust = (yp->yatay == 1) ? 1 : 0;
	int sag_ust = (yp->yatay == 2) ? 1 : 0;
	uint32_t ic_h = KK_YP_H - 2u * KK_YP_PAD_Y;	/* 1032 px */
	uint32_t kw = KK_YP_W - 2u * KK_YP_PAD_X;	/* 180 px */

	/* === SOL BILGI BANDI (4 esit kutu, bosluksuz, esit aralikli) === */
	kk_yp_kutu(yp->sol_px, 0, 0, KK_YP_W, KK_YP_H, KK_YP_COL_ZEMIN);

	uint32_t sh = (ic_h - 3u * KK_YP_GAP_SOL) / 4u;
	for (int i = 0; i < 4; i++) {
		uint32_t y0 = KK_YP_PAD_Y + (uint32_t)i * (sh + KK_YP_GAP_SOL);
		uint32_t h = (i == 3) ? (KK_YP_PAD_Y + ic_h - y0) : sh;
		uint32_t bg = ((i == 1 && yp->kart_tip == KK_YP_KART_PIL) ||
			       (i == 2 && yp->kart_tip == KK_YP_KART_WIFI))
			      ? KK_YP_COL_BASILI : KK_YP_COL_DUGME;
		kk_yp_yuvarlak_kutu(yp->sol_px, KK_YP_PAD_X, y0, kw, h, KK_YP_KUTU_R, bg);
	}

	/* 0: Saat + Tarih (Europe/Istanbul) */
	{
		uint32_t y0 = KK_YP_PAD_Y;
		int cx = kk_yp_centik_cx(sol_ust, yp->yatay, y0, sh);
		int cy = (int)(y0 + sh / 2u);
		kk_yp_metin_ciz(yp->sol_px, &kk_yp_f_saat,
				yp->saat[0] ? yp->saat : "--:--", cx, cy - 16, KK_YP_COL_YAZI);
		kk_yp_metin_ciz(yp->sol_px, &kk_yp_f_alt,
				yp->tarih[0] ? yp->tarih : "-- ---", cx, cy + 30, KK_YP_COL_IKINCIL);
	}

	/* 1: Pil simgesi + yuzde + sarjdayken simsek */
	{
		uint32_t y0 = KK_YP_PAD_Y + (sh + KK_YP_GAP_SOL);
		int cx = kk_yp_centik_cx(sol_ust, yp->yatay, y0, sh);
		int cy = (int)(y0 + sh / 2u);
		int sarjda = (yp->pil_durum == '+');
		uint32_t pcol = sarjda ? KK_YP_COL_SARJ :
				((yp->pil_yuzde >= 0 && yp->pil_yuzde <= 20) ? KK_YP_COL_KES : KK_YP_COL_YAZI);
		if (sarjda) {
			kk_yp_simge_ciz(yp->sol_px, kk_yp_pil_simge(yp->pil_yuzde), cx - 18, cy - 34, pcol);
			kk_yp_simge_ciz(yp->sol_px, KK_YP_SYM_SARJ, cx + 26, cy - 34, KK_YP_COL_SARJ);
		} else {
			kk_yp_simge_ciz(yp->sol_px, kk_yp_pil_simge(yp->pil_yuzde), cx, cy - 34, pcol);
		}
		if (yp->pil_yuzde >= 0)
			snprintf(b1, sizeof(b1), "%%%d", yp->pil_yuzde);
		else
			snprintf(b1, sizeof(b1), "--%%");
		kk_yp_metin_ciz(yp->sol_px, &kk_yp_f_deger, b1, cx, cy + 16, pcol);
		kk_yp_metin_ciz(yp->sol_px, &kk_yp_f_alt,
				sarjda ? "Şarj" : (yp->pil_durum == '=' ? "Dolu" : "Pil"),
				cx, cy + 52, KK_YP_COL_IKINCIL);
	}

	/* 2: Wi-Fi simgesi + bant + sinyal cubuklari (dBm yazisi YOK!) */
	{
		uint32_t y0 = KK_YP_PAD_Y + 2u * (sh + KK_YP_GAP_SOL);
		int cx = kk_yp_centik_cx(sol_ust, yp->yatay, y0, sh);
		int cy = (int)(y0 + sh / 2u);
		int g5 = (yp->wifi_freq >= 4900);
		uint32_t wcol = g5 ? KK_YP_COL_VURGU : (yp->wifi_freq > 0 ? KK_YP_COL_YAZI : KK_YP_COL_SONUK_TX);
		kk_yp_simge_ciz(yp->sol_px, KK_YP_SYM_WIFI, cx, cy - 48, wcol);
		snprintf(b1, sizeof(b1), "%s", g5 ? "5 GHz" : (yp->wifi_freq > 0 ? "2.4 GHz" : "Yok"));
		kk_yp_metin_ciz(yp->sol_px, &kk_yp_f_etiket, b1, cx, cy - 2, KK_YP_COL_YAZI);
		kk_yp_sinyal_cubuk_ciz(yp->sol_px, cx, cy + 62, yp->wifi_rssi, wcol);
	}

	/* 3: SoC sicakligi */
	{
		uint32_t y0 = KK_YP_PAD_Y + 3u * (sh + KK_YP_GAP_SOL);
		uint32_t h = KK_YP_PAD_Y + ic_h - y0;
		int cx = kk_yp_centik_cx(sol_ust, yp->yatay, y0, h);
		int cy = (int)(y0 + h / 2u);
		kk_yp_metin_ciz(yp->sol_px, &kk_yp_f_alt, "SoC", cx, cy - 26, KK_YP_COL_IKINCIL);
		if (yp->soc_c > 0)
			snprintf(b1, sizeof(b1), "%d\xC2\xB0" "C", yp->soc_c);
		else
			snprintf(b1, sizeof(b1), "--\xC2\xB0" "C");
		uint32_t scol = (yp->soc_c >= 60) ? KK_YP_COL_KES : KK_YP_COL_YAZI;
		kk_yp_metin_ciz(yp->sol_px, &kk_yp_f_deger, b1, cx, cy + 16, scol);
	}

	/* === SAG KONTROL BANDI (7 esit dugme: Baslat..Klavye, Ana ekran, Kes) === */
	kk_yp_kutu(yp->sag_px, 0, 0, KK_YP_W, KK_YP_H, KK_YP_COL_ZEMIN);

	uint32_t dh = (ic_h - (KK_YP_DUGME_N - 1u) * KK_YP_GAP_SAG) / (uint32_t)KK_YP_DUGME_N; /* ~142 px */
	for (int i = 0; i < KK_YP_DUGME_N; i++) {
		uint32_t y0 = KK_YP_PAD_Y + (uint32_t)i * (dh + KK_YP_GAP_SAG);
		uint32_t h = (i == KK_YP_DUGME_N - 1) ? (KK_YP_PAD_Y + ic_h - y0) : dh;
		int etkin = (i == KK_YP_KES || i == KK_YP_ANAEKRAN) ? 1 : yp->uibc_hazir;
		int basili = (i == yp->basili_dugme && etkin);
		uint32_t bg, fg, simge_col;

		if (i == KK_YP_KES) {
			bg = basili ? KK_YP_COL_KES_BAS : KK_YP_COL_KES;
			fg = KK_YP_COL_YAZI;
			simge_col = KK_YP_COL_YAZI;
		} else if (etkin) {
			bg = basili ? KK_YP_COL_BASILI : KK_YP_COL_DUGME;
			fg = KK_YP_COL_YAZI;
			simge_col = (i == KK_YP_WIN || i == KK_YP_ANAEKRAN) ? KK_YP_COL_VURGU : KK_YP_COL_YAZI;
		} else {
			bg = KK_YP_COL_SONUK_BG;
			fg = KK_YP_COL_SONUK_TX;
			simge_col = KK_YP_COL_SONUK_TX;
		}

		kk_yp_yuvarlak_kutu(yp->sag_px, KK_YP_PAD_X, y0, kw, h, KK_YP_KUTU_R, bg);
		int cx = kk_yp_centik_cx(sag_ust, yp->yatay, y0, h);
		int cy = (int)(y0 + h / 2u);
		if (i == KK_YP_WIN)
			kk_yp_win_logo_ciz(yp->sag_px, cx, cy - 20, 13, 4, simge_col);
		else if (i == KK_YP_ANAEKRAN)
			kk_yp_ev_simge_ciz(yp->sag_px, cx, cy - 18, simge_col, bg);
		else
			kk_yp_simge_ciz(yp->sag_px, dugme_sym[i], cx, cy - 20, simge_col);
		kk_yp_metin_ciz(yp->sag_px, &kk_yp_f_etiket, dugme_etk[i], cx, cy + 26, fg);
	}

	if (yp->kart_tip != KK_YP_KART_YOK)
		kk_yp_kart_ciz(yp);
	yp->surum++;
}

/* Fiziksel (tx: 0..1079, ty: 0..2311) -> yatay kullanici koordinati (ux: 0..2311, uy: 0..1079) */
static inline void kk_yp_fiz_to_kullanici(int tx, int ty, int yatay, int *ux_out, int *uy_out)
{
	if (yatay == 1) { /* yatay_sag (90 CW) */
		*ux_out = ty;
		*uy_out = (int)(KK_YP_H - 1u) - tx;
	} else { /* yatay_sol (270 CW) */
		*ux_out = 2311 - ty;
		*uy_out = tx;
	}
}

/* G164-F1: Acik kucuk kartta dokunma testi -> enum kk_yp_kart_eylem */
static inline int kk_yp_kart_dokun_test(int tx, int ty, int yatay, int kart_tip)
{
	if (!yatay || kart_tip == KK_YP_KART_YOK)
		return KK_YP_KE_DIS;
	int ux = 0, uy = 0;
	kk_yp_fiz_to_kullanici(tx, ty, yatay, &ux, &uy);
	if (ux < (int)KK_YP_KART_UX || ux >= (int)(KK_YP_KART_UX + KK_YP_KART_W) ||
	    uy < (int)KK_YP_KART_UY || uy >= (int)(KK_YP_KART_UY + KK_YP_KART_H))
		return KK_YP_KE_DIS;
	int lx = ux - (int)KK_YP_KART_UX;
	int ly = uy - (int)KK_YP_KART_UY;
	if (kart_tip == KK_YP_KART_PIL && ly >= 392 && ly < 524) {
		if (lx >= 28 && lx < 332) return KK_YP_KE_SUNUCU;
		if (lx >= 348 && lx < 652) return KK_YP_KE_MOBIL;
	} else if (kart_tip == KK_YP_KART_WIFI && ly >= 404 && ly < 524 && lx >= 28 && lx < 652) {
		return KK_YP_KE_WIFI_DEG;
	}
	return KK_YP_KE_IC;
}

/* G164-F1: Sol banttaki kutu tespiti (-1 = yok, 0=saat, 1=pil, 2=wifi, 3=soc) */
static inline int kk_yp_sol_kutu_test(int tx, int ty, int yatay)
{
	if (!yatay) return -1;
	int ux = 0, uy = 0;
	kk_yp_fiz_to_kullanici(tx, ty, yatay, &ux, &uy);
	if (ux < 0 || ux >= (int)KK_YP_W)
		return -1;
	uint32_t ic_h = KK_YP_H - 2u * KK_YP_PAD_Y;
	uint32_t sh = (ic_h - 3u * KK_YP_GAP_SOL) / 4u;
	if (uy >= (int)KK_YP_PAD_Y && uy < (int)(KK_YP_PAD_Y + ic_h)) {
		int idx = (int)(((uint32_t)uy - KK_YP_PAD_Y) / (sh + KK_YP_GAP_SOL));
		if (idx > 3) idx = 3;
		return idx;
	}
	return -1;
}

/* Ekran fiziksel koordinati (tx: 0..1079, ty: 0..2311) yan bantlarda mi?
 * sag_only=1 iken yalniz sag bant (2116..2312 kullanici ux) test edilir (5 sn kaydirma).
 */
static inline int kk_yp_dokun_test_ex(int tx, int ty, int yatay, uint32_t oy, uint32_t out_h,
				      int sag_only, int *dugme_out, int *sol_kutu_out)
{
	if (dugme_out) *dugme_out = -1;
	if (sol_kutu_out) *sol_kutu_out = -1;
	if (!yatay)
		return 0;
	int ux = 0, uy = 0;
	kk_yp_fiz_to_kullanici(tx, ty, yatay, &ux, &uy);
	int sagda = (ux >= (int)(2312u - KK_YP_W));
	int solda = (!sag_only && oy >= 100u && ux < (int)KK_YP_W && (ty < (int)oy || ty >= (int)(oy + out_h)));
	if (!sagda && !solda)
		return 0;

	if (solda) {
		if (sol_kutu_out)
			*sol_kutu_out = kk_yp_sol_kutu_test(tx, ty, yatay);
		return 1;
	}
	if (dugme_out) {
		uint32_t ic_h = KK_YP_H - 2u * KK_YP_PAD_Y;
		uint32_t dh = (ic_h - (KK_YP_DUGME_N - 1u) * KK_YP_GAP_SAG) / (uint32_t)KK_YP_DUGME_N;
		if (uy >= (int)KK_YP_PAD_Y && uy < (int)(KK_YP_PAD_Y + ic_h)) {
			uint32_t idx = ((uint32_t)uy - KK_YP_PAD_Y) / (dh + KK_YP_GAP_SAG);
			if (idx >= (uint32_t)KK_YP_DUGME_N)
				idx = (uint32_t)(KK_YP_DUGME_N - 1);
			*dugme_out = (int)idx;
		}
	}
	return 1;
}

static inline int kk_yp_dokun_test(int tx, int ty, int yatay, uint32_t oy, uint32_t out_h, int *dugme_out)
{
	return kk_yp_dokun_test_ex(tx, ty, yatay, oy, out_h, 0, dugme_out, NULL);
}

#endif /* KK_YAN_PANEL_H */
