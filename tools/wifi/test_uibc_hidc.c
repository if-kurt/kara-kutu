/* SPDX-License-Identifier: GPL-2.0 */
/* Kara Kutu G154-A4: UIBC GENERIC + HIDC (USB Digitizer MultiTouch) host birim testi */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "kk_uibc.h"

struct rx_buf {
	uint8_t pkts[8][320];
	size_t lens[8];
	int n;
};

static int rx_cb(const uint8_t *p, size_t l, void *ctx)
{
	struct rx_buf *r = (struct rx_buf *)ctx;
	assert(r->n < 8 && l <= sizeof(r->pkts[0]));
	memcpy(r->pkts[r->n], p, l);
	r->lens[r->n] = l;
	r->n++;
	return 0;
}

int main(void)
{
	struct kk_uibc_durum u;
	struct rx_buf r;
	struct input_event ev;

	/* 1. M3 satiri GENERIC + HIDC + SingleTouch/USB + MultiTouch/USB icerir */
	const char *m3 = kk_uibc_m3_satir(1);
	assert(strstr(m3, "GENERIC, HIDC") != NULL);
	assert(strstr(m3, "SingleTouch/USB, MultiTouch/USB") != NULL);
	assert(strstr(kk_uibc_m3_satir(0), "none") != NULL);

	/* 2. M4 HIDC secimi ayristirma */
	memset(&u, 0, sizeof(u));
	kk_uibc_cap_coz(&u, "input_category_list=HIDC; generic_cap_list=none; hidc_cap_list=MultiTouch/USB; port=19010");
	assert(u.hidc == 1 && u.multitouch == 1 && u.port == 19010u);

	/* 3. HIDC dokunus -> once Report Descriptor (Usage=1), sonra Input Report (Usage=0, 32 B) */
	memset(&r, 0, sizeof(r));
	memset(&ev, 0, sizeof(ev));
	ev.type = EV_ABS; ev.code = ABS_MT_SLOT; ev.value = 0;
	kk_uibc_ev_besle(&u, &ev, 1, 0, 0, 1080, 2312, 1280, 720, rx_cb, &r);
	ev.code = ABS_MT_TRACKING_ID; ev.value = 1;
	kk_uibc_ev_besle(&u, &ev, 1, 0, 0, 1080, 2312, 1280, 720, rx_cb, &r);
	ev.code = ABS_MT_POSITION_X; ev.value = 540;
	kk_uibc_ev_besle(&u, &ev, 1, 0, 0, 1080, 2312, 1280, 720, rx_cb, &r);
	ev.code = ABS_MT_POSITION_Y; ev.value = 1156;
	kk_uibc_ev_besle(&u, &ev, 1, 0, 0, 1080, 2312, 1280, 720, rx_cb, &r);
	ev.type = EV_SYN; ev.code = SYN_REPORT; ev.value = 0;
	kk_uibc_ev_besle(&u, &ev, 1, 0, 0, 1080, 2312, 1280, 720, rx_cb, &r);

	assert(r.n == 2);
	/* Paket 0: HIDC Descriptor (InputCat=1, Path=1 USB, HIDType=4 MT, Usage=1 Desc) */
	assert(r.pkts[0][1] == KK_UIBC_CAT_HIDC && r.pkts[0][4] == 1 && r.pkts[0][5] == 4 && r.pkts[0][6] == 1);
	assert(r.lens[0] == 9u + sizeof(kk_uibc_hid_mt_desc));
	/* Paket 1: HIDC Report (Usage=0, 32 B, ReportID=1, TipSwitch|InRange=0x03, ContactCount=1) */
	assert(r.pkts[1][1] == KK_UIBC_CAT_HIDC && r.pkts[1][6] == 0 && r.lens[1] == 9u + 32u);
	assert(r.pkts[1][9] == 0x01 && r.pkts[1][10] == 0x03 && r.pkts[1][40] == 1);
	assert(u.tx_down == 1 && u.hidc_desc_gitti == 1);

	/* 4. GENERIC secilirse mevcut GENERIC yolu korunur */
	memset(&u, 0, sizeof(u));
	kk_uibc_cap_coz(&u, "input_category_list=GENERIC; generic_cap_list=SingleTouch, MultiTouch; hidc_cap_list=none; port=19011");
	assert(u.hidc == 0 && u.multitouch == 1 && u.port == 19011u);

	printf("test_uibc_hidc: TUM 4 GRUP GECTI (0 hata)\n");
	return 0;
}
