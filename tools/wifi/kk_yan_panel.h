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
#define KK_YP_GAP_SAG	8u
#define KK_YP_KUTU_R	12u
#define KK_YP_DUGME_N	6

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
	KK_YP_KES = 5
};

struct kk_yp_durum {
	int gorunur;		/* 1 = Sigdir + yanpanel_acik + yatay != 0 */
	int yatay;		/* 1 = yatay_sag (SOL=ust/centikli, SAG=alt), 2 = yatay_sol (SOL=alt, SAG=ust/centikli) */
	int uibc_hazir;		/* 1 = UIBC TCP bagli -> ilk 5 dugme etkin */
	int basili_dugme;	/* -1 veya 0..5 */

	/* Sol bant verileri (Kural 22: SSID/BSSID/MAC ASLA tutulmaz!) */
	char saat[8];		/* "HH:MM" (Europe/Istanbul) */
	char tarih[16];		/* "25 Ara" (Turkce kisa tarih) */
	int pil_yuzde;		/* 0..100, -1=bilinmiyor */
	char pil_durum;		/* '+' sarj, '=' dolu, '-' pil, '?' */
	int wifi_freq;		/* MHz (5500 / 2452 / 0) */
	int wifi_rssi;		/* dBm (yalniz cubuk hesabi; ekrana dBm yazilmaz!) */
	int soc_c;		/* °C */

	unsigned long surum;
	uint32_t sol_px[KK_YP_W * KK_YP_H];
	uint32_t sag_px[KK_YP_W * KK_YP_H];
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

static inline void kk_yp_ciz(struct kk_yp_durum *yp)
{
	static const char *const dugme_etk[KK_YP_DUGME_N] = {
		"Başlat", "Alt+Tab", "Kopyala", "Yapıştır", "Klavye", "Kes"
	};
	static const uint16_t dugme_sym[KK_YP_DUGME_N] = {
		0u, KK_YP_SYM_ALTTAB, KK_YP_SYM_KOPYA, KK_YP_SYM_YAPIS, KK_YP_SYM_KLAVYE, KK_YP_SYM_KES
	};
	char b1[24];
	int sol_ust = (yp->yatay == 1) ? 1 : 0;
	int sag_ust = (yp->yatay == 2) ? 1 : 0;
	uint32_t ic_h = KK_YP_H - 2u * KK_YP_PAD_Y;	/* 984 px */
	uint32_t kw = KK_YP_W - 2u * KK_YP_PAD_X;	/* 180 px */

	/* === SOL BILGI BANDI (4 esit kutu, bosluksuz, esit aralikli) === */
	kk_yp_kutu(yp->sol_px, 0, 0, KK_YP_W, KK_YP_H, KK_YP_COL_ZEMIN);

	uint32_t sh = (ic_h - 3u * KK_YP_GAP_SOL) / 4u; /* 238 px */
	for (int i = 0; i < 4; i++) {
		uint32_t y0 = KK_YP_PAD_Y + (uint32_t)i * (sh + KK_YP_GAP_SOL);
		uint32_t h = (i == 3) ? (KK_YP_PAD_Y + ic_h - y0) : sh;
		kk_yp_yuvarlak_kutu(yp->sol_px, KK_YP_PAD_X, y0, kw, h, KK_YP_KUTU_R, KK_YP_COL_DUGME);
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

	/* === SAG KONTROL BANDI (6 esit dugme, simge ustte + Turkce etiket altta) === */
	kk_yp_kutu(yp->sag_px, 0, 0, KK_YP_W, KK_YP_H, KK_YP_COL_ZEMIN);

	uint32_t dh = (ic_h - (KK_YP_DUGME_N - 1u) * KK_YP_GAP_SAG) / (uint32_t)KK_YP_DUGME_N; /* 157 px */
	for (int i = 0; i < KK_YP_DUGME_N; i++) {
		uint32_t y0 = KK_YP_PAD_Y + (uint32_t)i * (dh + KK_YP_GAP_SAG);
		uint32_t h = (i == KK_YP_DUGME_N - 1) ? (KK_YP_PAD_Y + ic_h - y0) : dh;
		int etkin = (i == KK_YP_KES) ? 1 : yp->uibc_hazir;
		int basili = (i == yp->basili_dugme && etkin);
		uint32_t bg, fg, simge_col;

		if (i == KK_YP_KES) {
			bg = basili ? KK_YP_COL_KES_BAS : KK_YP_COL_KES;
			fg = KK_YP_COL_YAZI;
			simge_col = KK_YP_COL_YAZI;
		} else if (etkin) {
			bg = basili ? KK_YP_COL_BASILI : KK_YP_COL_DUGME;
			fg = KK_YP_COL_YAZI;
			simge_col = (i == KK_YP_WIN) ? KK_YP_COL_VURGU : KK_YP_COL_YAZI;
		} else {
			bg = KK_YP_COL_SONUK_BG;
			fg = KK_YP_COL_SONUK_TX;
			simge_col = KK_YP_COL_SONUK_TX;
		}

		kk_yp_yuvarlak_kutu(yp->sag_px, KK_YP_PAD_X, y0, kw, h, KK_YP_KUTU_R, bg);
		int cx = kk_yp_centik_cx(sag_ust, yp->yatay, y0, h);
		int cy = (int)(y0 + h / 2u);
		if (i == KK_YP_WIN)
			kk_yp_win_logo_ciz(yp->sag_px, cx, cy - 22, 14, 4, simge_col);
		else
			kk_yp_simge_ciz(yp->sag_px, dugme_sym[i], cx, cy - 22, simge_col);
		kk_yp_metin_ciz(yp->sag_px, &kk_yp_f_etiket, dugme_etk[i], cx, cy + 28, fg);
	}

	yp->surum++;
}

/* Ekran fiziksel koordinati (tx: 0..1079, ty: 0..2311) yan bantlarda mi?
 * Donus: 1 = yan bantta (Windows'a ASLA gitmez!), 0 = orta 16:9 alaninda.
 * dugme_out: sag banttaki dugmeye bastiysa 0..5, yoksa -1.
 */
static inline int kk_yp_dokun_test(int tx, int ty, int yatay, uint32_t oy, uint32_t out_h, int *dugme_out)
{
	if (dugme_out)
		*dugme_out = -1;
	if (!yatay || oy < 100u)
		return 0;
	int ustte = (ty < (int)oy);
	int altta = (ty >= (int)(oy + out_h));
	if (!ustte && !altta)
		return 0;

	int sagda = (yatay == 1) ? altta : ustte;
	if (!sagda || !dugme_out)
		return 1;

	/* Kullanici yukari->asagi (uy: 0..1079) */
	uint32_t uy = (yatay == 1) ? (uint32_t)((int)(KK_YP_H - 1u) - tx) : (uint32_t)tx;
	uint32_t ic_h = KK_YP_H - 2u * KK_YP_PAD_Y;
	uint32_t dh = (ic_h - (KK_YP_DUGME_N - 1u) * KK_YP_GAP_SAG) / (uint32_t)KK_YP_DUGME_N;
	if (uy >= KK_YP_PAD_Y && uy < KK_YP_PAD_Y + ic_h) {
		uint32_t idx = (uy - KK_YP_PAD_Y) / (dh + KK_YP_GAP_SAG);
		if (idx >= (uint32_t)KK_YP_DUGME_N)
			idx = (uint32_t)(KK_YP_DUGME_N - 1);
		*dugme_out = (int)idx;
	}
	return 1;
}

#endif /* KK_YAN_PANEL_H */
