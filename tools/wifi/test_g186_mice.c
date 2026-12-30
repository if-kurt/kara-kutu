/* SPDX-License-Identifier: GPL-2.0 */
/* Kara Kutu G186-D4/E1/E2: UIBC medya/fare + oturum gunlugu + tampon derinligi birim testi */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "kk_uibc.h"
#include "kk_olcum_perf.h"

struct rx_buf {
	uint8_t pkts[16][320];
	size_t lens[16];
	int n;
};

static int rx_cb(const uint8_t *p, size_t l, void *ctx)
{
	struct rx_buf *r = (struct rx_buf *)ctx;
	assert(r->n < 16 && l <= sizeof(r->pkts[0]));
	memcpy(r->pkts[r->n], p, l);
	r->lens[r->n] = l;
	r->n++;
	return 0;
}

int main(void)
{
	struct kk_uibc_durum u;
	struct rx_buf r;
	struct kk_olcum o;
	const char *m3;

	/* 1. M3 satiri Mouse/USB + Keyboard/USB + MultiTouch/USB icerir */
	m3 = kk_uibc_m3_satir(1);
	assert(strstr(m3, "Mouse/USB") != NULL);
	assert(strstr(m3, "Keyboard/USB") != NULL);
	assert(strstr(m3, "MultiTouch/USB") != NULL);

	/* 2. M4'te hem MultiTouch hem Mouse/USB + Keyboard/USB -> dokunma MT kalir, mouse_var=1 */
	memset(&u, 0, sizeof(u));
	u.istendi = 1;
	u.etkin = 1;
	u.tcp_fd = 99;
	kk_uibc_cap_coz(&u, "input_category_list=HIDC; generic_cap_list=none; hidc_cap_list=MultiTouch/USB, Keyboard/USB, Mouse/USB; port=19010");
	assert(u.hidc == 1 && u.multitouch == 1 && u.hidc_fare == 0 && u.hidc_mouse_var == 1 && u.hidc_kbd == 1);

	/* 3. Klavye (Report ID 1, 9 B) + Medya (Consumer Control Report ID 2, 3 B: Vol+ 0x00E9) */
	memset(&r, 0, sizeof(r));
	assert(kk_uibc_klavye_tus(&u, 0x01, 0x06, 0, 0, rx_cb, &r) == 0);
	assert(r.n == 3); /* desc + down + up */
	assert(r.pkts[1][9] == 0x01 && r.pkts[1][10] == 0x01 && r.pkts[1][12] == 0x06);
	assert(kk_uibc_medya_tus(&u, 0x00E9u, rx_cb, &r) == 0);
	assert(r.n == 5); /* down + up (desc zaten gitti) */
	assert(r.pkts[3][9] == 0x02 && r.pkts[3][10] == 0xE9 && r.pkts[3][11] == 0x00);
	assert(r.pkts[4][9] == 0x02 && r.pkts[4][10] == 0x00 && r.pkts[4][11] == 0x00);
	assert(u.tx_key == 1 && u.tx_media == 1);

	/* 4. Goreli fare + tekerlek (Report ID 2, 5 B) */
	memset(&r, 0, sizeof(r));
	assert(kk_uibc_fare_goreli(&u, 15, -10, 0, 0, rx_cb, &r) == 0);
	assert(r.n == 2); /* mouse desc + rel move */
	assert(r.pkts[0][5] == KK_UIBC_HIDC_TIP_MOUSE && r.pkts[0][6] == KK_UIBC_HIDC_USG_DESC);
	assert(r.pkts[1][9] == 0x02 && r.pkts[1][10] == 0x00 && (int8_t)r.pkts[1][11] == 15 && (int8_t)r.pkts[1][12] == -10);
	assert(kk_uibc_fare_goreli(&u, 0, 0, 1, 0, rx_cb, &r) == 0); /* sol tik -> bas + birak */
	assert(r.n == 4);
	assert(r.pkts[2][10] == 0x01 && r.pkts[3][10] == 0x00);
	assert(u.tx_mouse == 2);

	/* 5. Mouse/USB desteklemeyen kaynak -> goreli fare red (-1) */
	u.hidc_mouse_var = 0;
	assert(kk_uibc_fare_goreli(&u, 5, 5, 0, 0, rx_cb, &r) == -1);

	/* 6. Oturum gunlugu otomatik ekleme + tampon derinligi + e2e */
	unlink("/tmp/test-g186-mice-oturum.log");
	setenv("KK_MICE_OTURUM_LOG", "/tmp/test-g186-mice-oturum.log", 1);
	kk_olcum_sifirla(&o, 1, "wlan0");
	o.lat_mgmt_destek = 1;
	o.lat_mgmt_aktif = 1;
	o.imlec_etkin = 1;
	o.imlec_ort_ms = 2.4;
	for (int i = 0; i < 20; i++) {
		kk_olcum_coz_ekle(&o, 4500u + (uint32_t)i * 50u);
		kk_olcum_ciz_ekle(&o, 1000000LL + (long long)i * 16667LL, 2100u, 8000u);
		kk_olcum_e2e_ekle(&o, 18000u + (uint32_t)i * 100u);
		kk_olcum_tampon_ekle(&o, (uint32_t)(i % 2));
	}
	kk_olcum_dosya_yaz(&o, 1, "wlan0", "/tmp/test-g186-run.txt", "/tmp/test-g186-kal.txt",
			   "hizli", 1, 1280, 720, 5000, 300, 298, 2, 1200, 0, 1, 1);
	FILE *f = fopen("/tmp/test-g186-mice-oturum.log", "r");
	assert(f != NULL);
	char line[512] = "";
	assert(fgets(line, sizeof(line), f) != NULL);
	fclose(f);
	assert(strstr(line, "kip=hizli") != NULL);
	assert(strstr(line, "e2e_p50_ms=") != NULL);
	assert(strstr(line, "tampon_ort=0.50") != NULL);
	assert(strstr(line, "tampon_max=1") != NULL);
	assert(strstr(line, "lat_mgmt=1/1") != NULL);
	assert(strstr(line, "imlec=1/2.40ms") != NULL);
	unlink("/tmp/test-g186-mice-oturum.log");
	unlink("/tmp/test-g186-run.txt");
	unlink("/tmp/test-g186-kal.txt");

	printf("test_g186_mice: TUM 6 GRUP GECTI (0 hata)\n");
	return 0;
}
