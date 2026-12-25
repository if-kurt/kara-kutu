/* SPDX-License-Identifier: GPL-2.0 */
/* G156-B/E birim testi: UIBC Touch (ScanTime/Confidence/Phys), Mouse/USB yedegi, panel serit/sikistirma algisi + UIBC esleme */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "kk_uibc.h"
#include "kk_fb_sunum.h"

struct rx_kayit {
	uint8_t pkts[16][640];
	size_t lens[16];
	int n;
};

static int rx_cb(const uint8_t *p, size_t l, void *ctx)
{
	struct rx_kayit *r = (struct rx_kayit *)ctx;
	assert(r->n < 16 && l <= sizeof(r->pkts[0]));
	memcpy(r->pkts[r->n], p, l);
	r->lens[r->n] = l;
	r->n++;
	return 0;
}

static void gonder_dokun(struct kk_uibc_durum *u, int x, int y,
			 uint32_t sx0, uint32_t sy0, uint32_t scw, uint32_t sch,
			 struct rx_kayit *rk)
{
	struct input_event e[5];
	memset(e, 0, sizeof(e));
	e[0].type = EV_ABS; e[0].code = ABS_MT_SLOT; e[0].value = 0;
	e[1].type = EV_ABS; e[1].code = ABS_MT_TRACKING_ID; e[1].value = 42;
	e[2].type = EV_ABS; e[2].code = ABS_MT_POSITION_X; e[2].value = x;
	e[3].type = EV_ABS; e[3].code = ABS_MT_POSITION_Y; e[3].value = y;
	e[4].type = EV_SYN; e[4].code = SYN_REPORT; e[4].value = 0;
	for (int i = 0; i < 5; i++)
		kk_uibc_ev_besle_bolge(u, &e[i], 1, 0, 0, 1080, 2312,
				       sx0, sy0, scw, sch, 1920, 1080, rx_cb, rk);
	e[1].value = -1;
	kk_uibc_ev_besle_bolge(u, &e[0], 1, 0, 0, 1080, 2312, sx0, sy0, scw, sch, 1920, 1080, rx_cb, rk);
	kk_uibc_ev_besle_bolge(u, &e[1], 1, 0, 0, 1080, 2312, sx0, sy0, scw, sch, 1920, 1080, rx_cb, rk);
	kk_uibc_ev_besle_bolge(u, &e[4], 1, 0, 0, 1080, 2312, sx0, sy0, scw, sch, 1920, 1080, rx_cb, rk);
}

int main(void)
{
	/* 1. HIDC Touch Screen: Confidence + Physical + Scan Time + Feature Contact Count Max */
	{
		struct kk_uibc_durum u;
		struct rx_kayit rk;
		memset(&u, 0, sizeof(u));
		memset(&rk, 0, sizeof(rk));
		u.istendi = 1;
		kk_uibc_cap_coz(&u, "input_category_list=HIDC; generic_cap_list=none; hidc_cap_list=MultiTouch/USB; port=50000");
		assert(u.hidc == 1 && u.multitouch == 1 && u.hidc_fare == 0 && u.port == 50000);
		assert(kk_uibc_hidc_desc_gonder(&u, rx_cb, &rk) == 1);
		assert(rk.n == 1 && rk.pkts[0][5] == KK_UIBC_HIDC_TIP_MT && rk.pkts[0][6] == KK_UIBC_HIDC_USG_DESC);
		/* Descriptor icinde Confidence(09 47), ScanTime(09 56), PhysMax(46 0a 0a), ContactCountMax(09 55) var mi? */
		int f_conf = 0, f_scan = 0, f_phys = 0, f_cmax = 0;
		for (size_t i = 0; i + 2 < rk.lens[0]; i++) {
			if (rk.pkts[0][i] == 0x09 && rk.pkts[0][i+1] == 0x47) f_conf++;
			if (rk.pkts[0][i] == 0x09 && rk.pkts[0][i+1] == 0x56) f_scan++;
			if (rk.pkts[0][i] == 0x46 && rk.pkts[0][i+1] == 0x0a && rk.pkts[0][i+2] == 0x0a) f_phys++;
			if (rk.pkts[0][i] == 0x09 && rk.pkts[0][i+1] == 0x55) f_cmax++;
		}
		assert(f_conf == 5 && f_scan == 1 && f_phys == 5 && f_cmax == 1);

		gonder_dokun(&u, 540, 1156, 0, 0, 1920, 1080, &rk);
		assert(rk.n == 3 && u.tx_down == 1 && u.tx_up == 1);
		/* Report boyutu = 9 (hdr) + 34 (rpt) = 43 B */
		assert(rk.lens[1] == 43 && rk.lens[2] == 43);
		/* DOWN: ReportID=1, flags=0x07 (Confidence|Tip|InRange), ContactCount=1 */
		assert(rk.pkts[1][9] == 1 && rk.pkts[1][10] == 0x07 && rk.pkts[1][42] == 1);
		/* UP: flags=0x01 (Confidence|!Tip), ScanTime artmis olmali */
		assert(rk.pkts[2][10] == 0x01);
		uint16_t st1 = (uint16_t)(rk.pkts[1][40] | (rk.pkts[1][41] << 8));
		uint16_t st2 = (uint16_t)(rk.pkts[2][40] | (rk.pkts[2][41] << 8));
		assert(st2 != st1);
	}

	/* 2. HIDC Mouse/USB Absolute Pointer yedegi */
	{
		struct kk_uibc_durum u;
		struct rx_kayit rk;
		memset(&u, 0, sizeof(u));
		memset(&rk, 0, sizeof(rk));
		u.istendi = 3;
		assert(strstr(kk_uibc_m3_satir(3), "Mouse/USB") != NULL);
		kk_uibc_cap_coz(&u, "input_category_list=HIDC; generic_cap_list=none; hidc_cap_list=Mouse/USB; port=50000");
		assert(u.hidc == 1 && u.hidc_fare == 1);
		assert(kk_uibc_hidc_desc_gonder(&u, rx_cb, &rk) == 1);
		assert(rk.pkts[0][5] == KK_UIBC_HIDC_TIP_MOUSE && rk.pkts[0][6] == KK_UIBC_HIDC_USG_DESC);
		gonder_dokun(&u, 540, 1156, 0, 0, 1920, 1080, &rk);
		assert(rk.n == 3 && rk.lens[1] == 14 && rk.lens[2] == 14);
		assert(rk.pkts[1][9] == 0x01 && rk.pkts[2][9] == 0x00); /* sol tus basili -> birak */
	}

	/* 3. Panel kipi otomatik serit (letterbox 92 px) vs sikistirma algisi */
	{
		int w = 1920, h = 1080;
		uint8_t *ybuf = (uint8_t *)malloc((size_t)w * (size_t)h);
		assert(ybuf != NULL);
		/* a) Letterbox: ust 92 px ve alt 92 px siyah (Y=16), orta aktif (Y=180) */
		memset(ybuf, 16, (size_t)w * (size_t)h);
		memset(ybuf + (size_t)92 * (size_t)w, 180, (size_t)(h - 184) * (size_t)w);
		struct kk_yuv_kare k = { .y = ybuf, .sy = w, .w = w, .h = h, .fmt = KK_FMT_I420 };
		struct kk_panel_algi pa;
		memset(&pa, 0, sizeof(pa));
		assert(kk_panel_serit_tara(&pa, &k) == 1);
		assert(pa.serit == 1 && pa.aktif_y0 == 92 && pa.aktif_ch == 896);

		/* UIBC esleme: panel serit kirpmasinda ekranin ust-alt uclari aktif [92..987] araligina dusmeli! */
		uint16_t vx = 0, vy = 0;
		/* yatay=1: tx=0 -> alt (y=92+896-1=987), tx=1079 -> ust (y=92) */
		assert(kk_uibc_esle_bolge(0, 0, 1, 0, 0, 1080, 2312, 0, pa.aktif_y0, (uint32_t)w, pa.aktif_ch, w, h, &vx, &vy) == 1);
		assert(vx == 0 && vy == 987);
		assert(kk_uibc_esle_bolge(1079, 2311, 1, 0, 0, 1080, 2312, 0, pa.aktif_y0, (uint32_t)w, pa.aktif_ch, w, h, &vx, &vy) == 1);
		assert(vx == 1919 && vy == 92);

		/* b) Sikistirma (serit yok): tum kare aktif (Y=140) -> 3x15 karede gecis */
		memset(ybuf, 140, (size_t)w * (size_t)h);
		int deg = 0;
		for (int i = 0; i < 60; i++)
			if (kk_panel_serit_tara(&pa, &k)) deg = 1;
		assert(deg == 1 && pa.serit == 0 && pa.aktif_y0 == 0 && pa.aktif_ch == 1080);
		free(ybuf);
	}

	printf("test_g156_uibc_panel: TUM 3 GRUP GECTI (0 hata)\n");
	return 0;
}
