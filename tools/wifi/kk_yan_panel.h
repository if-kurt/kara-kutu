/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kara Kutu G159-D: Win+K Sigdir kipinde yan paneller (sol bilgi bandi + sag kontrol bandi).
 * - P30 Lite fiziksel panel 1080x2312; Sigdir 16:9 alani y=196..2116 (1080x1920).
 * - Guvenli bant kutulari (centik y=0..84 ve yuvarlak koselerden >= 76 px uzak):
 *     * Ust bant: x=76..1004 (928 px), y=88..190 (102 px)
 *     * Alt bant: x=76..1004 (928 px), y=2122..2224 (102 px)
 * - Yone gore yer degistirir:
 *     * yatay == 1 (yatay_sag / 90° CW):  SOL = Ust bant, SAG = Alt bant
 *     * yatay == 2 (yatay_sol / 270° CW): SOL = Alt bant, SAG = Ust bant
 * - Sol bant (1 Hz guncelleme): saat, pil % + sarj, Wi-Fi bandi + sinyali (SSID/MAC YOK!), SoC °C.
 * - Sag bant (6 dugme): WIN, ALT+TAB, KOPYA, YAPIS, KLAVYE (UIBC hazir degilse sonuk), KES (her zaman etkin).
 * - Sifir dis bagimlilik: gomulu 5x7 yazi tipi ile RGBA8888 (B,G,R,A -> prog_cur shader) tamponlari.
 */
#ifndef KK_YAN_PANEL_H
#define KK_YAN_PANEL_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

#define KK_YP_W		102u	/* Kullanici bakisinda genislik (ekran Y ekseni) */
#define KK_YP_H		928u	/* Kullanici bakisinda yukseklik (ekran X ekseni) */
#define KK_YP_X0	76u	/* Koselerden guvenli ic pay (76..1004) */
#define KK_YP_UST_Y0	88u	/* Centik (0..84) altinda guvenli baslangic (88..190) */
#define KK_YP_ALT_Y0	2122u	/* Alt siyah bant icinde guvenli baslangic (2122..2224) */
#define KK_YP_DUGME_N	6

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
	int yatay;		/* 1 = yatay_sag, 2 = yatay_sol */
	int uibc_hazir;		/* 1 = UIBC TCP bagli -> ilk 5 dugme etkin */
	int basili_dugme;	/* -1 veya 0..5 (gorsel vurgu) */

	/* Sol bant verileri (Kural 22: SSID/BSSID/MAC ASLA tutulmaz!) */
	char saat[8];		/* "HH:MM" */
	int pil_yuzde;		/* 0..100, -1=bilinmiyor */
	char pil_durum;		/* '+' sarj, '-' desarj, '=' dolu, '?' */
	int wifi_freq;		/* MHz (5500 / 2452 / 0) */
	int wifi_rssi;		/* dBm (-35 / 0) */
	int soc_c;		/* °C */

	unsigned long surum;
	/* Kullanici bakisinda (ux=0..101 soldan saga, uy=0..927 ustten alta) BGRA piksel tamponlari
	 * (prog_cur shader c.b,c.g,c.r,c.a okudugu icin LE uint32_t 0xAARRGGBB birebir dogru renk verir!) */
	uint32_t sol_px[KK_YP_W * KK_YP_H];
	uint32_t sag_px[KK_YP_W * KK_YP_H];
};

/* Minimal 5x7 buyuk harf / rakam / sembol yazi tipi (her satir 5 bit, MSB solda) */
static inline void kk_yp_glip(char c, uint8_t out[7])
{
	static const uint8_t bos[7] = {0,0,0,0,0,0,0};
	if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
	switch (c) {
	case '0': { static const uint8_t g[7]={0x0e,0x11,0x13,0x15,0x19,0x11,0x0e}; memcpy(out,g,7); return; }
	case '1': { static const uint8_t g[7]={0x04,0x0c,0x04,0x04,0x04,0x04,0x0e}; memcpy(out,g,7); return; }
	case '2': { static const uint8_t g[7]={0x0e,0x11,0x01,0x06,0x08,0x10,0x1f}; memcpy(out,g,7); return; }
	case '3': { static const uint8_t g[7]={0x1e,0x01,0x01,0x0e,0x01,0x01,0x1e}; memcpy(out,g,7); return; }
	case '4': { static const uint8_t g[7]={0x02,0x06,0x0a,0x12,0x1f,0x02,0x02}; memcpy(out,g,7); return; }
	case '5': { static const uint8_t g[7]={0x1f,0x10,0x1e,0x01,0x01,0x11,0x0e}; memcpy(out,g,7); return; }
	case '6': { static const uint8_t g[7]={0x06,0x08,0x10,0x1e,0x11,0x11,0x0e}; memcpy(out,g,7); return; }
	case '7': { static const uint8_t g[7]={0x1f,0x01,0x02,0x04,0x08,0x08,0x08}; memcpy(out,g,7); return; }
	case '8': { static const uint8_t g[7]={0x0e,0x11,0x11,0x0e,0x11,0x11,0x0e}; memcpy(out,g,7); return; }
	case '9': { static const uint8_t g[7]={0x0e,0x11,0x11,0x0f,0x01,0x02,0x0c}; memcpy(out,g,7); return; }
	case 'A': { static const uint8_t g[7]={0x0e,0x11,0x11,0x1f,0x11,0x11,0x11}; memcpy(out,g,7); return; }
	case 'B': { static const uint8_t g[7]={0x1e,0x11,0x11,0x1e,0x11,0x11,0x1e}; memcpy(out,g,7); return; }
	case 'C': { static const uint8_t g[7]={0x0e,0x11,0x10,0x10,0x10,0x11,0x0e}; memcpy(out,g,7); return; }
	case 'D': { static const uint8_t g[7]={0x1c,0x12,0x11,0x11,0x11,0x12,0x1c}; memcpy(out,g,7); return; }
	case 'E': { static const uint8_t g[7]={0x1f,0x10,0x10,0x1e,0x10,0x10,0x1f}; memcpy(out,g,7); return; }
	case 'F': { static const uint8_t g[7]={0x1f,0x10,0x10,0x1e,0x10,0x10,0x10}; memcpy(out,g,7); return; }
	case 'G': { static const uint8_t g[7]={0x0e,0x11,0x10,0x17,0x11,0x11,0x0f}; memcpy(out,g,7); return; }
	case 'H': { static const uint8_t g[7]={0x11,0x11,0x11,0x1f,0x11,0x11,0x11}; memcpy(out,g,7); return; }
	case 'I': { static const uint8_t g[7]={0x0e,0x04,0x04,0x04,0x04,0x04,0x0e}; memcpy(out,g,7); return; }
	case 'K': { static const uint8_t g[7]={0x11,0x12,0x14,0x18,0x14,0x12,0x11}; memcpy(out,g,7); return; }
	case 'L': { static const uint8_t g[7]={0x10,0x10,0x10,0x10,0x10,0x10,0x1f}; memcpy(out,g,7); return; }
	case 'M': { static const uint8_t g[7]={0x11,0x1b,0x15,0x15,0x11,0x11,0x11}; memcpy(out,g,7); return; }
	case 'N': { static const uint8_t g[7]={0x11,0x19,0x15,0x13,0x11,0x11,0x11}; memcpy(out,g,7); return; }
	case 'O': { static const uint8_t g[7]={0x0e,0x11,0x11,0x11,0x11,0x11,0x0e}; memcpy(out,g,7); return; }
	case 'P': { static const uint8_t g[7]={0x1e,0x11,0x11,0x1e,0x10,0x10,0x10}; memcpy(out,g,7); return; }
	case 'R': { static const uint8_t g[7]={0x1e,0x11,0x11,0x1e,0x14,0x12,0x11}; memcpy(out,g,7); return; }
	case 'S': { static const uint8_t g[7]={0x0f,0x10,0x10,0x0e,0x01,0x01,0x1e}; memcpy(out,g,7); return; }
	case 'T': { static const uint8_t g[7]={0x1f,0x04,0x04,0x04,0x04,0x04,0x04}; memcpy(out,g,7); return; }
	case 'U': { static const uint8_t g[7]={0x11,0x11,0x11,0x11,0x11,0x11,0x0e}; memcpy(out,g,7); return; }
	case 'V': { static const uint8_t g[7]={0x11,0x11,0x11,0x11,0x11,0x0a,0x04}; memcpy(out,g,7); return; }
	case 'W': { static const uint8_t g[7]={0x11,0x11,0x11,0x15,0x15,0x1b,0x11}; memcpy(out,g,7); return; }
	case 'X': { static const uint8_t g[7]={0x11,0x11,0x0a,0x04,0x0a,0x11,0x11}; memcpy(out,g,7); return; }
	case 'Y': { static const uint8_t g[7]={0x11,0x11,0x0a,0x04,0x04,0x04,0x04}; memcpy(out,g,7); return; }
	case 'Z': { static const uint8_t g[7]={0x1f,0x01,0x02,0x04,0x08,0x10,0x1f}; memcpy(out,g,7); return; }
	case ':': { static const uint8_t g[7]={0x00,0x04,0x04,0x00,0x04,0x04,0x00}; memcpy(out,g,7); return; }
	case '.': { static const uint8_t g[7]={0x00,0x00,0x00,0x00,0x00,0x0c,0x0c}; memcpy(out,g,7); return; }
	case '-': { static const uint8_t g[7]={0x00,0x00,0x00,0x1f,0x00,0x00,0x00}; memcpy(out,g,7); return; }
	case '+': { static const uint8_t g[7]={0x00,0x04,0x04,0x1f,0x04,0x04,0x00}; memcpy(out,g,7); return; }
	case '=': { static const uint8_t g[7]={0x00,0x00,0x1f,0x00,0x1f,0x00,0x00}; memcpy(out,g,7); return; }
	case '%': { static const uint8_t g[7]={0x19,0x19,0x02,0x04,0x08,0x13,0x13}; memcpy(out,g,7); return; }
	case '^': { static const uint8_t g[7]={0x06,0x09,0x09,0x06,0x00,0x00,0x00}; memcpy(out,g,7); return; } /* derece */
	default: memcpy(out, bos, 7); return;
	}
}

static inline void kk_yp_kutu(uint32_t *buf, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, uint32_t col)
{
	for (uint32_t y = y0; y < y0 + h && y < KK_YP_H; y++) {
		uint32_t *row = buf + y * KK_YP_W;
		for (uint32_t x = x0; x < x0 + w && x < KK_YP_W; x++)
			row[x] = col;
	}
}

static inline void kk_yp_cerceve(uint32_t *buf, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, uint32_t col)
{
	if (w < 2 || h < 2) return;
	kk_yp_kutu(buf, x0, y0, w, 2, col);
	kk_yp_kutu(buf, x0, y0 + h - 2, w, 2, col);
	kk_yp_kutu(buf, x0, y0, 2, h, col);
	kk_yp_kutu(buf, x0 + w - 2, y0, 2, h, col);
}

static inline void kk_yp_yazi(uint32_t *buf, const char *s, uint32_t cx, uint32_t cy,
			      uint32_t olc, uint32_t col)
{
	size_t n = strlen(s);
	if (!n || !olc) return;
	uint32_t gw = 5u * olc;
	uint32_t step = 6u * olc;
	uint32_t tw = (uint32_t)n * step - olc;
	uint32_t th = 7u * olc;
	int sx = (int)cx - (int)(tw / 2u);
	int sy = (int)cy - (int)(th / 2u);

	for (size_t i = 0; i < n; i++) {
		uint8_t g[7];
		kk_yp_glip(s[i], g);
		int gx0 = sx + (int)(i * step);
		for (uint32_t r = 0; r < 7u; r++) {
			for (uint32_t c = 0; c < 5u; c++) {
				if (!(g[r] & (1u << (4u - c))))
					continue;
				for (uint32_t dy = 0; dy < olc; dy++) {
					int py = sy + (int)(r * olc + dy);
					if (py < 0 || py >= (int)KK_YP_H) continue;
					for (uint32_t dx = 0; dx < olc; dx++) {
						int px = gx0 + (int)(c * olc + dx);
						if (px < 0 || px >= (int)KK_YP_W) continue;
						buf[(uint32_t)py * KK_YP_W + (uint32_t)px] = col;
					}
				}
			}
		}
	}
	(void)gw;
}

static inline void kk_yp_ciz(struct kk_yp_durum *yp)
{
	static const char *const ust_etk[KK_YP_DUGME_N] = {
		"WIN", "ALT", "KOPYA", "YAPIS", "KLAV", "KES"
	};
	static const char *const alt_etk[KK_YP_DUGME_N] = {
		"BASL", "TAB", "CTRLC", "CTRLV", "WINO", "BAGL"
	};
	char b1[16], b2[16];

	/* Sol bilgi bandi */
	kk_yp_kutu(yp->sol_px, 0, 0, KK_YP_W, KK_YP_H, 0xFF101318u);
	kk_yp_cerceve(yp->sol_px, 2, 4, KK_YP_W - 4, KK_YP_H - 8, 0xFF283240u);

	/* 4 bilgi karti (saat, pil, wifi, soc) */
	uint32_t kh = (KK_YP_H - 40u) / 4u; /* ~222 px */
	for (int i = 0; i < 4; i++) {
		uint32_t y0 = 12u + (uint32_t)i * (kh + 6u);
		kk_yp_kutu(yp->sol_px, 6, y0, KK_YP_W - 12, kh - 4, 0xFF181E27u);
		kk_yp_cerceve(yp->sol_px, 6, y0, KK_YP_W - 12, kh - 4, 0xFF2E3A4Bu);
	}
	/* 0: Saat */
	kk_yp_yazi(yp->sol_px, "SAAT", KK_YP_W / 2u, 12u + kh / 2u - 30u, 2u, 0xFF8AA0B8u);
	kk_yp_yazi(yp->sol_px, yp->saat[0] ? yp->saat : "--:--", KK_YP_W / 2u, 12u + kh / 2u + 12u, 3u, 0xFFFFFFFFu);

	/* 1: Pil */
	uint32_t cy1 = 12u + (kh + 6u) + kh / 2u;
	kk_yp_yazi(yp->sol_px, "PIL", KK_YP_W / 2u, cy1 - 36u, 2u, 0xFF8AA0B8u);
	if (yp->pil_yuzde >= 0) {
		snprintf(b1, sizeof(b1), "%d%%", yp->pil_yuzde);
		snprintf(b2, sizeof(b2), "%s", yp->pil_durum == '+' ? "SARJ" : (yp->pil_durum == '=' ? "DOLU" : "PIL"));
	} else {
		snprintf(b1, sizeof(b1), "--%%");
		snprintf(b2, sizeof(b2), "-");
	}
	uint32_t pil_col = (yp->pil_durum == '+') ? 0xFF55E080u : ((yp->pil_yuzde >= 0 && yp->pil_yuzde <= 20) ? 0xFFFF6655u : 0xFFFFFFFFu);
	kk_yp_yazi(yp->sol_px, b1, KK_YP_W / 2u, cy1 + 2u, 3u, pil_col);
	kk_yp_yazi(yp->sol_px, b2, KK_YP_W / 2u, cy1 + 40u, 2u, 0xFFAAB8C8u);

	/* 2: Wi-Fi bandi ve sinyali (SSID/MAC YOK!) */
	uint32_t cy2 = 12u + 2u * (kh + 6u) + kh / 2u;
	kk_yp_yazi(yp->sol_px, "WIFI", KK_YP_W / 2u, cy2 - 36u, 2u, 0xFF8AA0B8u);
	snprintf(b1, sizeof(b1), "%s", yp->wifi_freq >= 4900 ? "5GHZ" : (yp->wifi_freq > 0 ? "2.4G" : "--"));
	if (yp->wifi_rssi < 0)
		snprintf(b2, sizeof(b2), "%dDB", yp->wifi_rssi);
	else
		snprintf(b2, sizeof(b2), "--DB");
	kk_yp_yazi(yp->sol_px, b1, KK_YP_W / 2u, cy2 + 2u, 3u, yp->wifi_freq >= 4900 ? 0xFF66D9FFu : 0xFFFFCC55u);
	kk_yp_yazi(yp->sol_px, b2, KK_YP_W / 2u, cy2 + 40u, 2u, 0xFFD0DCE8u);

	/* 3: SoC sicaklik */
	uint32_t cy3 = 12u + 3u * (kh + 6u) + kh / 2u;
	kk_yp_yazi(yp->sol_px, "SOC", KK_YP_W / 2u, cy3 - 30u, 2u, 0xFF8AA0B8u);
	if (yp->soc_c > 0)
		snprintf(b1, sizeof(b1), "%d^C", yp->soc_c);
	else
		snprintf(b1, sizeof(b1), "--^C");
	uint32_t soc_col = (yp->soc_c >= 60) ? 0xFFFF7744u : 0xFFE8F0F8u;
	kk_yp_yazi(yp->sol_px, b1, KK_YP_W / 2u, cy3 + 12u, 3u, soc_col);

	/* Sag kontrol bandi: 6 dugme */
	kk_yp_kutu(yp->sag_px, 0, 0, KK_YP_W, KK_YP_H, 0xFF101318u);
	kk_yp_cerceve(yp->sag_px, 2, 4, KK_YP_W - 4, KK_YP_H - 8, 0xFF283240u);

	uint32_t dh = (KK_YP_H - 48u) / (uint32_t)KK_YP_DUGME_N; /* ~146 px */
	for (int i = 0; i < KK_YP_DUGME_N; i++) {
		uint32_t y0 = 10u + (uint32_t)i * (dh + 6u);
		int etkin = (i == KK_YP_KES) ? 1 : yp->uibc_hazir;
		int basili = (i == yp->basili_dugme && etkin);
		uint32_t bg, bd, fg, fg2;
		if (i == KK_YP_KES) {
			bg = basili ? 0xFFCC2828u : 0xFF8E1C1Cu;
			bd = 0xFFFF5555u;
			fg = 0xFFFFFFFFu;
			fg2 = 0xFFFFCCCCu;
		} else if (etkin) {
			bg = basili ? 0xFF2E5E9Au : 0xFF1C2B3Eu;
			bd = 0xFF4A86C8u;
			fg = 0xFFFFFFFFu;
			fg2 = 0xFF9AC0E8u;
		} else {
			/* UIBC calismiyorsa sonuk */
			bg = 0xFF15181Du;
			bd = 0xFF262C34u;
			fg = 0xFF55606Cu;
			fg2 = 0xFF424A54u;
		}
		kk_yp_kutu(yp->sag_px, 6, y0, KK_YP_W - 12, dh - 2, bg);
		kk_yp_cerceve(yp->sag_px, 6, y0, KK_YP_W - 12, dh - 2, bd);
		kk_yp_yazi(yp->sag_px, ust_etk[i], KK_YP_W / 2u, y0 + dh / 2u - 16u, 2u, fg);
		kk_yp_yazi(yp->sag_px, alt_etk[i], KK_YP_W / 2u, y0 + dh / 2u + 18u, 2u, fg2);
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

	/* Sag bant hangisi? yatay==1 -> altta; yatay==2 -> ustte */
	int sagda = (yatay == 1) ? altta : ustte;
	if (!sagda || !dugme_out)
		return 1;

	/* Guvenli dugme alani icinde mi? */
	uint32_t by0 = altta ? KK_YP_ALT_Y0 : KK_YP_UST_Y0;
	if (tx < (int)KK_YP_X0 || tx >= (int)(KK_YP_X0 + KK_YP_H) ||
	    ty < (int)by0 || ty >= (int)(by0 + KK_YP_W))
		return 1;

	/* Kullanici yukari->asagi (uy: 0..KK_YP_H-1):
	 * yatay==1 (90° CW): ekran x=1004 (ust) -> x=76 (alt) => uy = (KK_YP_X0 + KK_YP_H - 1) - tx
	 * yatay==2 (270° CW): ekran x=76 (ust) -> x=1004 (alt) => uy = tx - KK_YP_X0
	 */
	uint32_t uy = (yatay == 1) ? (uint32_t)((int)(KK_YP_X0 + KK_YP_H - 1u) - tx)
				   : (uint32_t)(tx - (int)KK_YP_X0);
	uint32_t dh = (KK_YP_H - 48u) / (uint32_t)KK_YP_DUGME_N;
	if (uy >= 10u) {
		uint32_t idx = (uy - 10u) / (dh + 6u);
		if (idx < (uint32_t)KK_YP_DUGME_N)
			*dugme_out = (int)idx;
	}
	return 1;
}

#endif /* KK_YAN_PANEL_H */
